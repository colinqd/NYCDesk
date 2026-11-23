# E6 30-minute video long-run (G1 evidence).
#   host: real desktop capture -> H.264 (MF software) -> framed send (unlimited frames)
#   client: continuous receive -> decode, prints one video_progress line per interval
#   harness: samples host/client WorkingSet every -SampleSeconds, then computes
#            interval-fps p05, RSS drift and reconnect count.
#
# Usage: powershell -ExecutionPolicy Bypass -File tools/test/longrun-video.ps1 -Minutes 30
# Exit: 0 = all criteria PASS; 1 = assertion failure; 2 = environment/setup failure.
#
# NOTE: do not run other tests that use nycdesk_host.exe / nycdesk_client.exe at the same
# time; their cleanup (taskkill by image name) will kill this run. The host-exited-early
# guard below aborts fast and names the cause instead of waiting 20 minutes.

param(
  [int]$Minutes = 30,
  [int]$ProgressSeconds = 60,
  [int]$SampleSeconds = 30,
  [int]$Fps = 30,
  [int]$Bitrate = 8000,
  [string]$Tag = ''
)

$ErrorActionPreference = 'Stop'

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Split-Path -Parent (Split-Path -Parent $scriptRoot)
$hostExe = Join-Path $repoRoot 'build\win_media\nycdesk_host.exe'
$clientExe = Join-Path $repoRoot 'build\win_media\nycdesk_client.exe'

if ($Tag -eq '') { $Tag = Get-Date -Format 'yyyyMMdd-HHmmss' }
$evidenceDir = Join-Path $repoRoot ("reports\evidence\p1-longrun\" + $Tag)
New-Item -ItemType Directory -Force -Path $evidenceDir | Out-Null
$clientOutPath = Join-Path $evidenceDir 'client.out'
$hostOutPath = Join-Path $evidenceDir 'host.out'
$samplesPath = Join-Path $evidenceDir 'samples.csv'

$script:failures = 0

function Assert-True {
  param([string]$Name, [bool]$Ok, [string]$Detail)
  if ($Ok) {
    Write-Host ("PASS  {0}  {1}" -f $Name, $Detail)
  } else {
    Write-Host ("FAIL  {0}  {1}" -f $Name, $Detail)
    $script:failures++
  }
}

if (-not (Test-Path $hostExe) -or -not (Test-Path $clientExe)) {
  Write-Host 'Missing build artifacts: build build/win_media first.'
  exit 2
}

# ReadLineAsync pump: drains the child's pipe without blocking the sampling loop.
# Without it the child stalls once the 4KB pipe buffer fills (~27 lines).
function New-LinePump {
  param([System.IO.StreamReader]$Reader)
  return @{
    Reader  = $Reader
    Pending = $Reader.ReadLineAsync()
    Lines   = (New-Object System.Collections.Generic.List[string])
  }
}

function Pump-Lines {
  param($Pump)
  while (($null -ne $Pump.Pending) -and $Pump.Pending.IsCompleted) {
    $line = $null
    try { $line = $Pump.Pending.Result } catch { $line = $null }
    if ($null -eq $line) {
      $Pump.Pending = $null
      break
    }
    $Pump.Lines.Add($line)
    $Pump.Pending = $Pump.Reader.ReadLineAsync()
  }
}

function Start-Child {
  param([string]$Exe, [string[]]$Arguments, [string]$WorkDir)
  $info = New-Object System.Diagnostics.ProcessStartInfo
  $info.FileName = $Exe
  $quoted = @()
  foreach ($arg in $Arguments) {
    if ($arg -match '\s') { $quoted += ('"' + $arg + '"') } else { $quoted += $arg }
  }
  $info.Arguments = ($quoted -join ' ')
  $info.WorkingDirectory = $WorkDir
  $info.UseShellExecute = $false
  $info.RedirectStandardOutput = $true
  $info.RedirectStandardError = $true
  $process = New-Object System.Diagnostics.Process
  $process.StartInfo = $info
  [void]$process.Start()
  $child = @{}
  $child.Process = $process
  $child.Out = New-LinePump -Reader $process.StandardOutput
  $child.Err = New-LinePump -Reader $process.StandardError
  return $child
}

function Get-WorkingSetMb {
  param($Child)
  try {
    $Child.Process.Refresh()
    if ($Child.Process.HasExited) { return $null }
    return [math]::Round($Child.Process.WorkingSet64 / 1MB, 1)
  } catch {
    return $null
  }
}

function Get-Number {
  param([string]$Text, [string]$Pattern)
  $match = [regex]::Match($Text, $Pattern)
  if (-not $match.Success) { return $null }
  return [double]::Parse($match.Groups[1].Value, [System.Globalization.CultureInfo]::InvariantCulture)
}

$receiveSeconds = $Minutes * 60
Write-Host ("== E6 long-run tag={0} minutes={1} capture=real-desktop" -f $Tag, $Minutes)

# ---- 1. Host (unlimited frames) ----
$hostArgs = @('--listen', '127.0.0.1:0', '--print-port', '--video',
              '--fps', "$Fps", '--bitrate', "$Bitrate", '--frames', '0')
$hostChild = Start-Child -Exe $hostExe -Arguments $hostArgs -WorkDir $repoRoot
$hostProcess = $hostChild.Process

$port = $null
$deadline = (Get-Date).AddSeconds(15)
while (($null -eq $port) -and ((Get-Date) -lt $deadline)) {
  Pump-Lines -Pump $hostChild.Out
  Pump-Lines -Pump $hostChild.Err
  foreach ($line in $hostChild.Out.Lines) {
    if ($line -match '^port=(\d+)$') { $port = [int]$Matches[1] }
  }
  if ($null -eq $port) { Start-Sleep -Milliseconds 100 }
}
if ($null -eq $port) {
  try { $hostProcess.Kill() } catch { }
  Write-Host 'FAIL  host did not print port= within 15s'
  Write-Host ($hostChild.Out.Lines -join "`n")
  Write-Host ($hostChild.Err.Lines -join "`n")
  exit 2
}
Write-Host ("== host port {0} host_pid {1}" -f $port, $hostProcess.Id)

# ---- 2. Client (time-bounded receive) ----
$clientArgs = @('--host', '127.0.0.1', '--port', "$port",
                '--receive-sec', "$receiveSeconds",
                '--stats-interval', "$ProgressSeconds",
                '--timeout-ms', '60000')
$clientChild = Start-Child -Exe $clientExe -Arguments $clientArgs -WorkDir $repoRoot
$clientProcess = $clientChild.Process

$started = Get-Date
$watchdogSeconds = $receiveSeconds + 180
$samples = New-Object System.Collections.Generic.List[object]
$csv = New-Object System.Collections.Generic.List[string]
$csv.Add('elapsed_s,host_ws_mb,client_ws_mb,frames_total,interval_fps,dropped,decode_errors,assemble_errors,reconnects')
$nextSampleAt = 0
$hostExitEarly = $false
$clientKilled = $false

while ($true) {
  Pump-Lines -Pump $clientChild.Out
  Pump-Lines -Pump $clientChild.Err
  Pump-Lines -Pump $hostChild.Out
  Pump-Lines -Pump $hostChild.Err
  if ($clientProcess.HasExited) { break }

  # Cross-test guard: another run doing taskkill by image name must abort this one fast.
  # Not a plain HasExited check: on a normal finish the host exits ~300ms after the client
  # sends Bye (the client drains its receive buffer first), so host-first is expected there.
  if ($hostProcess.HasExited) {
    Start-Sleep -Milliseconds 300
    Pump-Lines -Pump $clientChild.Out
    $clientFinished = $clientProcess.HasExited -or (($clientChild.Out.Lines -join "`n") -match 'video_rx frames=')
    if (-not $clientFinished) {
      $earlyCode = $null
      try { $earlyCode = $hostProcess.ExitCode } catch { }
      $nowSeconds = [int]((Get-Date) - $started).TotalSeconds
      Write-Host ("FAIL  host exited early (exit={0}) at t={1}s; aborting run" -f $earlyCode, $nowSeconds)
      $hostExitEarly = $true
      try { $clientProcess.Kill() } catch { }
      $clientKilled = $true
    }
    break
  }

  $elapsed = [int]((Get-Date) - $started).TotalSeconds
  if ($elapsed -ge $nextSampleAt) {
    $latest = $null
    for ($i = $clientChild.Out.Lines.Count - 1; $i -ge 0; $i--) {
      if ($clientChild.Out.Lines[$i] -match '^video_progress ') {
        $latest = $clientChild.Out.Lines[$i]
        break
      }
    }
    $hostMb = Get-WorkingSetMb -Child $hostChild
    $clientMb = Get-WorkingSetMb -Child $clientChild
    $framesTotal = $null
    $intervalFps = $null
    $dropped = $null
    $decodeErrors = $null
    $assembleErrors = $null
    $reconnects = $null
    if ($null -ne $latest) {
      $framesTotal = Get-Number $latest 'frames_total=(\d+)'
      $intervalFps = Get-Number $latest 'interval_fps=([0-9.]+)'
      $dropped = Get-Number $latest 'dropped=(\d+)'
      $decodeErrors = Get-Number $latest 'decode_errors=(\d+)'
      $assembleErrors = Get-Number $latest 'assemble_errors=(\d+)'
      $reconnects = Get-Number $latest 'reconnects=(\d+)'
    }
    $sample = New-Object psobject
    $sample | Add-Member -MemberType NoteProperty -Name Elapsed -Value $elapsed
    $sample | Add-Member -MemberType NoteProperty -Name HostMb -Value $hostMb
    $sample | Add-Member -MemberType NoteProperty -Name ClientMb -Value $clientMb
    $sample | Add-Member -MemberType NoteProperty -Name IntervalFps -Value $intervalFps
    $samples.Add($sample)
    $csv.Add(('{0},{1},{2},{3},{4},{5},{6},{7},{8}' -f $elapsed, $hostMb, $clientMb, $framesTotal, $intervalFps, $dropped, $decodeErrors, $assembleErrors, $reconnects))
    Write-Host ("  t={0,5}s host={1,7}MB client={2,7}MB fps={3} frames={4}" -f $elapsed, $hostMb, $clientMb, $intervalFps, $framesTotal)
    $nextSampleAt = $elapsed + $SampleSeconds
  }

  if ($elapsed -ge $watchdogSeconds) {
    Write-Host ("FAIL  client still running after {0}s watchdog" -f $watchdogSeconds)
    try { $clientProcess.Kill() } catch { }
    $clientKilled = $true
    break
  }
  Start-Sleep -Milliseconds 200
}

$clientExit = -1
if (-not $clientKilled) {
  # The client may still be draining its receive buffer after printing video_rx.
  if ($clientProcess.WaitForExit(5000)) {
    try { $clientExit = $clientProcess.ExitCode } catch { $clientExit = -1 }
  }
}
# Wait for the host to observe Bye and exit by itself (it prints video_tx on the way out).
$hostExitedNaturally = $hostProcess.WaitForExit(20000)
$hostExit = $null
if ($hostExitedNaturally) {
  try { $hostExit = $hostProcess.ExitCode } catch { }
} else {
  try { $hostProcess.Kill() } catch { }
}

# Drain the remaining buffered lines.
$pumps = @($clientChild.Out, $clientChild.Err, $hostChild.Out, $hostChild.Err)
foreach ($pump in $pumps) {
  $guard = 0
  while (($null -ne $pump.Pending) -and ($guard -lt 200)) {
    Pump-Lines -Pump $pump
    if (($null -ne $pump.Pending) -and (-not $pump.Pending.IsCompleted)) {
      if (-not $pump.Pending.Wait(200)) { break }
    }
    $guard++
  }
}

$clientStdout = $clientChild.Out.Lines -join "`n"
$clientStderr = $clientChild.Err.Lines -join "`n"
$hostStdout = $hostChild.Out.Lines -join "`n"
$hostStderr = $hostChild.Err.Lines -join "`n"
Set-Content -Path $clientOutPath -Value ($clientStdout + "`n---- stderr ----`n" + $clientStderr) -Encoding UTF8
Set-Content -Path $hostOutPath -Value ($hostStdout + "`n---- stderr ----`n" + $hostStderr) -Encoding UTF8
Set-Content -Path $samplesPath -Value ($csv -join "`n") -Encoding UTF8

Write-Host ''
Write-Host '---- host stdout ----'
Write-Host $hostStdout
if ($hostStderr.Length -gt 0) { Write-Host '---- host stderr ----'; Write-Host $hostStderr }
Write-Host '---- client stdout ----'
Write-Host $clientStdout
if ($clientStderr.Length -gt 0) { Write-Host '---- client stderr ----'; Write-Host $clientStderr }

# ---- 3. Metrics ----
$rxFrames = Get-Number $clientStdout 'video_rx frames=(\d+)'
$rxFps = Get-Number $clientStdout 'video_rx frames=\d+ bytes=\d+ fps=([0-9.]+)'
$rxDropped = Get-Number $clientStdout 'video_rx .*dropped=(\d+)'
$rxDecode = Get-Number $clientStdout 'video_rx .*decode_errors=(\d+)'
$rxAssemble = Get-Number $clientStdout 'video_rx .*assemble_errors=(\d+)'
$rxReconnects = Get-Number $clientStdout 'video_rx .*reconnects=(\d+)'
$txFrames = Get-Number $hostStdout 'video_tx frames=(\d+)'

# p05 of per-interval fps, skipping the first interval (decoder warm-up).
$fpsValues = @()
foreach ($line in $clientChild.Out.Lines) {
  if ($line -match '^video_progress ') {
    $value = Get-Number $line 'interval_fps=([0-9.]+)'
    if ($null -ne $value) { $fpsValues += $value }
  }
}
$steadyFps = @()
if ($fpsValues.Count -gt 1) {
  $steadyFps = @($fpsValues[1..($fpsValues.Count - 1)])
} else {
  $steadyFps = @($fpsValues)
}
$p05 = $null
if ($steadyFps.Count -gt 0) {
  $sorted = @($steadyFps | Sort-Object)
  $index = [int][math]::Floor(0.05 * ($sorted.Count - 1))
  $p05 = $sorted[$index]
}

# RSS drift = (peak - first steady sample) / first steady sample, after the first minute.
# Grow-in (encoder/decoder buffers) is excluded; sporadic working-set trims are not
# mistaken for leaks (hence peak-vs-first instead of max-minus-min).
function Get-RssDrift {
  param([object[]]$Values)
  $clean = @()
  foreach ($value in $Values) {
    if (($null -ne $value) -and ($value -gt 0)) { $clean += $value }
  }
  if ($clean.Count -lt 2) { return $null }
  $first = $clean[0]
  $peak = ($clean | Measure-Object -Maximum).Maximum
  if ($first -le 0) { return $null }
  return [math]::Round((($peak - $first) / $first) * 100.0, 2)
}
$steadySamples = @()
foreach ($sample in $samples) {
  if ($sample.Elapsed -ge 60) { $steadySamples += $sample }
}
if ($steadySamples.Count -lt 2) {
  $steadySamples = @()
  foreach ($sample in $samples) {
    if ($sample.Elapsed -ge 30) { $steadySamples += $sample }
  }
}
if ($steadySamples.Count -lt 2) { $steadySamples = @($samples) }
$hostDrift = Get-RssDrift -Values @($steadySamples | ForEach-Object { $_.HostMb })
$clientDrift = Get-RssDrift -Values @($steadySamples | ForEach-Object { $_.ClientMb })

$lastReconnects = $null
$progressReconnects = @()
foreach ($line in $clientChild.Out.Lines) {
  if ($line -match '^video_progress ') {
    $value = Get-Number $line 'reconnects=(\d+)'
    if ($null -ne $value) { $progressReconnects += $value }
  }
}
if ($progressReconnects.Count -gt 0) { $lastReconnects = $progressReconnects[-1] }

$expectedFrames = $Fps * $receiveSeconds
Write-Host ''
Write-Host '---- summary ----'
Write-Host ("client_exit={0} host_exit={1} host_exited_naturally={2} host_exit_early={3}" -f $clientExit, $hostExit, $hostExitedNaturally, $hostExitEarly)
Write-Host ("video_tx_frames={0} video_rx_frames={1} overall_fps={2}" -f $txFrames, $rxFrames, $rxFps)
Write-Host ("interval_fps_p05={0} steady_intervals={1}" -f $p05, $steadyFps.Count)
Write-Host ("host_rss_drift_pct={0} client_rss_drift_pct={1}" -f $hostDrift, $clientDrift)
Write-Host ("dropped={0} decode_errors={1} assemble_errors={2} reconnects={3}/{4}" -f $rxDropped, $rxDecode, $rxAssemble, $rxReconnects, $lastReconnects)
Write-Host ("evidence_dir={0}" -f $evidenceDir)

Assert-True 'client_exit_0' ($clientExit -eq 0) ("exit=" + $clientExit)
Assert-True 'client_reported_video_rx' ($clientStdout -match 'video_rx frames=') 'no video_rx line = killed externally or crashed'
Assert-True 'host_exited_on_bye' (([bool]$hostExitedNaturally) -and (-not $hostExitEarly)) ''
Assert-True 'host_exit_0' (($null -ne $hostExit) -and ($hostExit -eq 0)) ("host_exit=" + $hostExit)
Assert-True 'frames_ge_90pct' (($null -ne $rxFrames) -and ($rxFrames -ge ($expectedFrames * 0.90))) ("frames=" + $rxFrames + " expected=" + $expectedFrames)
Assert-True 'fps_p05_ge_20' (($null -ne $p05) -and ($p05 -ge 20)) ("p05=" + $p05)
Assert-True 'host_rss_drift_lt_5pct' (($null -ne $hostDrift) -and ($hostDrift -lt 5.0)) ("drift=" + $hostDrift + "%")
Assert-True 'client_rss_drift_lt_5pct' (($null -ne $clientDrift) -and ($clientDrift -lt 5.0)) ("drift=" + $clientDrift + "%")
Assert-True 'decode_errors_0' (($null -ne $rxDecode) -and ($rxDecode -eq 0)) ("decode_errors=" + $rxDecode)
Assert-True 'assemble_errors_0' (($null -ne $rxAssemble) -and ($rxAssemble -eq 0)) ("assemble_errors=" + $rxAssemble)
Assert-True 'no_reconnect_storm' (($null -ne $rxReconnects) -and ($rxReconnects -eq 0)) ("reconnects=" + $rxReconnects)
Assert-True 'host_reported_video_tx' (($null -ne $txFrames) -and ($txFrames -gt 0)) ("video_tx=" + $txFrames)

Write-Host ''
if ($script:failures -eq 0) {
  Write-Host 'RESULT: ALL PASS'
  exit 0
}
Write-Host ("RESULT: {0} FAILED" -f $script:failures)
exit 1
