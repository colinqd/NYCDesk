# E6 长稳（P2-B5：先 30 分钟门，再 8 小时夜间门）。
#   host: real desktop capture -> H.264 (MF software) -> framed send (unlimited frames)
#   client: continuous receive -> decode, prints one video_progress line per interval
#   harness: samples host/client WorkingSet every -SampleSeconds, then computes
#            interval-fps p05, RSS drift, reconnect count and error rate.
#   P2-B3：所有指标只从结构化事件（video.progress / video.rx / video.tx /
#          capture.state / input.stats / session.done）读取，不再用自然语言正则。
#
# Usage:
#   30 分钟门: powershell -ExecutionPolicy Bypass -File tools/test/longrun-video.ps1 -Minutes 30
#   8 小时门 : powershell -ExecutionPolicy Bypass -File tools/test/longrun-video.ps1 -Minutes 480 -Tag nightly-YYYYMMDD
# Exit: 0 = all criteria PASS; 1 = assertion failure; 2 = environment/setup failure.
# 门限固定（frames>=90%、fps_p05>=20、RSS 泄漏判据（末 5 分钟均值 vs 首 5 分钟均值 ≥5% 且单调增长；
# 峰值 ≥5% 仅黄色警告）、decode/assemble/reconnect=0），不得为了适配失败数据而修改。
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
. (Join-Path $PSScriptRoot 'e2e_isolation.ps1')
. (Join-Path $PSScriptRoot 'longrun_rss.ps1')
$isoArgs = Get-IsolatedHostArgs -Root $evidenceDir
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

# 结构化事件（P2-B2/B3）：只认 JSON 行里的 event 字段，不再用自然语言正则。
# 非 JSON 行与没有 event 字段的旧 JSON（如 {"host":"done"}）一律忽略。
function ConvertTo-Event {
  param([string]$Line)
  if (-not $Line.StartsWith('{')) { return $null }
  try {
    $parsed = $Line | ConvertFrom-Json -ErrorAction Stop
  } catch {
    return $null
  }
  if (($null -eq $parsed) -or ($null -eq $parsed.PSObject.Properties['event'])) { return $null }
  return $parsed
}

function Get-Events {
  param([object]$Lines, [string]$Name)
  $result = New-Object System.Collections.Generic.List[object]
  foreach ($line in $Lines) {
    $ev = ConvertTo-Event ([string]$line)
    if (($null -ne $ev) -and ($ev.event -eq $Name)) { $result.Add($ev) }
  }
  return $result
}

function Get-LastEvent {
  param([object]$Lines, [string]$Name)
  $events = Get-Events -Lines $Lines -Name $Name
  if ($events.Count -eq 0) { return $null }
  return $events[$events.Count - 1]
}

$receiveSeconds = $Minutes * 60
Write-Host ("== E6 long-run tag={0} minutes={1} capture=real-desktop" -f $Tag, $Minutes)

# ---- 1. Host (unlimited frames) ----
# --capture gdi：WGC 是事件驱动（桌面不变就不出帧），静态桌面下 30 分钟只出 ~2800 帧（1.5 fps），
# 长稳要测的是持续 30 fps 的视频链路，所以显式走轮询的 GDI 兜底路径（与 2026-11-25 旧证据
# capture_level=gdi 同一条路）。不传 --capture 时 WGC 正常但桌面静止，帧数门必红。
$hostArgs = @('--listen', '127.0.0.1:0', '--print-port', '--video',
              '--fps', "$Fps", '--bitrate', "$Bitrate", '--frames', '0', '--no-static-skip',
              '--capture', 'gdi',
              '--allow-unauthenticated') + $isoArgs
$hostChild = Start-Child -Exe $hostExe -Arguments $hostArgs -WorkDir $repoRoot
$hostProcess = $hostChild.Process

$port = $null
# 会话通道默认 TLS：host 在 port= 之后打印本端证书 SPKI pin，客户端必须拿它做 --peer-tls-pin。
$hostPin = $null
$deadline = (Get-Date).AddSeconds(15)
while (((($null -eq $port) -or ($null -eq $hostPin))) -and ((Get-Date) -lt $deadline)) {
  Pump-Lines -Pump $hostChild.Out
  Pump-Lines -Pump $hostChild.Err
  foreach ($line in $hostChild.Out.Lines) {
    if ($line -match '^port=(\d+)$') { $port = [int]$Matches[1] }
    if ($line -match '^session_tls=on spki_pin=([0-9a-f]{64})$') { $hostPin = $Matches[1] }
  }
  if (($null -eq $port) -or ($null -eq $hostPin)) { Start-Sleep -Milliseconds 100 }
}
if ($null -eq $port) {
  try { $hostProcess.Kill() } catch { }
  Write-Host 'FAIL  host did not print port= within 15s'
  Write-Host ($hostChild.Out.Lines -join "`n")
  Write-Host ($hostChild.Err.Lines -join "`n")
  exit 2
}
if ($null -eq $hostPin) {
  try { $hostProcess.Kill() } catch { }
  Write-Host 'FAIL  host did not print session_tls=on spki_pin= within 15s（会话通道必须加密）'
  Write-Host ($hostChild.Out.Lines -join "`n")
  Write-Host ($hostChild.Err.Lines -join "`n")
  exit 2
}
Write-Host ("== host port {0} host_pid {1} tls=on" -f $port, $hostProcess.Id)

# ---- 2. Client (time-bounded receive) ----
$clientArgs = @('--host', '127.0.0.1', '--port', "$port", '--peer-tls-pin', $hostPin,
                '--receive-sec', "$receiveSeconds",
                '--stats-interval', "$ProgressSeconds",
                '--timeout-ms', '60000')
$clientChild = Start-Child -Exe $clientExe -Arguments $clientArgs -WorkDir $repoRoot
$clientProcess = $clientChild.Process

$started = Get-Date
$watchdogSeconds = $receiveSeconds + 180
$samples = New-Object System.Collections.Generic.List[object]
$csv = New-Object System.Collections.Generic.List[string]
$csv.Add('elapsed_s,host_ws_mb,client_ws_mb,frames_total,interval_fps,dropped,decode_errors,assemble_errors,reconnects,send_queue_bytes,rx_queue_messages')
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
      $candidate = ConvertTo-Event ([string]$clientChild.Out.Lines[$i])
      if (($null -ne $candidate) -and ($candidate.event -eq 'video.progress')) {
        $latest = $candidate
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
    $sendQueueBytes = $null
    $rxQueueMessages = $null
    if ($null -ne $latest) {
      $framesTotal = $latest.frames_total
      $intervalFps = $latest.interval_fps
      $dropped = $latest.dropped
      $decodeErrors = $latest.decode_errors
      $assembleErrors = $latest.assemble_errors
      $reconnects = $latest.reconnects
      $sendQueueBytes = $latest.send_queue_bytes
      $rxQueueMessages = $latest.rx_queue_messages
    }
    $sample = New-Object psobject
    $sample | Add-Member -MemberType NoteProperty -Name Elapsed -Value $elapsed
    $sample | Add-Member -MemberType NoteProperty -Name HostMb -Value $hostMb
    $sample | Add-Member -MemberType NoteProperty -Name ClientMb -Value $clientMb
    $sample | Add-Member -MemberType NoteProperty -Name IntervalFps -Value $intervalFps
    $samples.Add($sample)
    $csv.Add(('{0},{1},{2},{3},{4},{5},{6},{7},{8},{9},{10}' -f $elapsed, $hostMb, $clientMb, $framesTotal, $intervalFps, $dropped, $decodeErrors, $assembleErrors, $reconnects, $sendQueueBytes, $rxQueueMessages))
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

# ---- 3. Metrics（全部来自结构化事件，P2-B3）----
$videoRx = Get-LastEvent -Lines $clientChild.Out.Lines -Name 'video.rx'
$videoTx = Get-LastEvent -Lines $hostChild.Out.Lines -Name 'video.tx'
$captureState = Get-LastEvent -Lines $hostChild.Out.Lines -Name 'capture.state'
$inputStats = Get-LastEvent -Lines $hostChild.Out.Lines -Name 'input.stats'
$clientDone = Get-LastEvent -Lines $clientChild.Out.Lines -Name 'session.done'
$progressEvents = @(Get-Events -Lines $clientChild.Out.Lines -Name 'video.progress')

$rxFrames = $null
$rxFps = $null
$rxDropped = $null
$rxDecode = $null
$rxAssemble = $null
$rxReconnects = $null
$rxBytes = $null
$rxReceiveErrors = $null
$rxSendRejected = $null
$avgKbps = $null
if ($null -ne $videoRx) {
  $rxFrames = $videoRx.frames
  $rxFps = $videoRx.fps
  $rxDropped = $videoRx.dropped
  $rxDecode = $videoRx.decode_errors
  $rxAssemble = $videoRx.assemble_errors
  $rxReconnects = $videoRx.reconnects
  $rxBytes = $videoRx.bytes
  $rxReceiveErrors = $videoRx.receive_errors
  $rxSendRejected = $videoRx.send_rejected
  if ($null -ne $videoRx.elapsed_s -and $videoRx.elapsed_s -gt 0) {
    $avgKbps = [math]::Round(($videoRx.bytes * 8.0 / 1000.0) / $videoRx.elapsed_s, 1)
  }
}
$txFrames = $null
if ($null -ne $videoTx) { $txFrames = $videoTx.frames }

# p05 of per-interval fps, skipping the first interval (decoder warm-up).
$fpsValues = @()
foreach ($event in $progressEvents) {
  if ($null -ne $event.interval_fps) { $fpsValues += [double]$event.interval_fps }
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

# RSS 判据（NYCD-414 follow-up）：泄漏 = 末 5 分钟均值相对首 5 分钟均值 >= +5% 且单调增长
# （Spearman >= 0.5，或斜率 > 0 且非降步 >= 70%）；或峰值出现在最后 10% 且末样本仍 >= 首样本*1.05。
# 旧峰值检查 (peak - first)/first 保留为黄色警告（peak_drift_pct），不参与失败判定。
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
$hostRss = Get-RssCriterion -Elapsed @($steadySamples | ForEach-Object { [double]$_.Elapsed }) -Values @($steadySamples | ForEach-Object { [double]$_.HostMb })
$clientRss = Get-RssCriterion -Elapsed @($steadySamples | ForEach-Object { [double]$_.Elapsed }) -Values @($steadySamples | ForEach-Object { [double]$_.ClientMb })
$hostDrift = $hostRss.peak_drift_pct
$clientDrift = $clientRss.peak_drift_pct

$lastReconnects = $null
$queueDepthBytes = $null
$rxQueueDepth = $null
if ($progressEvents.Count -gt 0) {
  $lastReconnects = $progressEvents[$progressEvents.Count - 1].reconnects
  $queueDepthBytes = $progressEvents[$progressEvents.Count - 1].send_queue_bytes
  $rxQueueDepth = $progressEvents[$progressEvents.Count - 1].rx_queue_messages
} elseif ($null -ne $clientDone) {
  $lastReconnects = $clientDone.reconnects
}

# 捕获降级（host 启动时上报一次；运行中降级尚无事件，见 README「未覆盖」）。
$captureLevel = $null
$captureDegraded = $null
if ($null -ne $captureState) {
  $captureLevel = $captureState.capture_level
  $captureDegraded = $captureState.degraded
}

# 输入：应用 / 拒绝 / 投递丢弃（dropped_stale 是过期事件的"投递错误"）。
$inputApplied = $null
$inputRejected = $null
$inputDroppedStale = $null
if ($null -ne $inputStats) {
  $inputApplied = $inputStats.applied
  $inputRejected = $inputStats.rejected
  $inputDroppedStale = $inputStats.dropped_stale
}

# RTT 只在消息回声模式采集；视频长稳没有业务往返，记 null（不伪造）。
$rttP50 = $null
$rttP95 = $null
if ($null -ne $clientDone -and $null -ne $clientDone.rtt_p50_us) {
  $rttP50 = $clientDone.rtt_p50_us
  $rttP95 = $clientDone.rtt_p95_us
}

# 错误率 = (解码 + 组帧 + 通道接收错误 + 发送被拒) / 接收帧数。
$errorCount = 0.0
foreach ($value in @($rxDecode, $rxAssemble, $rxReceiveErrors, $rxSendRejected)) {
  if ($null -ne $value) { $errorCount += [double]$value }
}
$errorDenominator = 1.0
if (($null -ne $rxFrames) -and ($rxFrames -gt 0)) { $errorDenominator = [double]$rxFrames }
$errorRatePct = [math]::Round(100.0 * $errorCount / $errorDenominator, 4)

$expectedFrames = $Fps * $receiveSeconds
Write-Host ''
Write-Host '---- summary ----'
Write-Host ("client_exit={0} host_exit={1} host_exited_naturally={2} host_exit_early={3}" -f $clientExit, $hostExit, $hostExitedNaturally, $hostExitEarly)
Write-Host ("video_tx_frames={0} video_rx_frames={1} overall_fps={2}" -f $txFrames, $rxFrames, $rxFps)
Write-Host ("interval_fps_p05={0} steady_intervals={1}" -f $p05, $steadyFps.Count)
Write-Host ("host_rss_drift_pct={0} client_rss_drift_pct={1}" -f $hostDrift, $clientDrift)
Write-Host (Format-RssCriterion -Name 'host' -Criterion $hostRss)
Write-Host (Format-RssCriterion -Name 'client' -Criterion $clientRss)
Write-Host ("dropped={0} decode_errors={1} assemble_errors={2} reconnects={3}/{4}" -f $rxDropped, $rxDecode, $rxAssemble, $rxReconnects, $lastReconnects)
Write-Host ("rx_bytes={0} avg_kbps={1} send_queue_bytes={2} rx_queue_messages={3} rtt_p50_us={4} rtt_p95_us={5}" -f $rxBytes, $avgKbps, $queueDepthBytes, $rxQueueDepth, $rttP50, $rttP95)
Write-Host ("capture_level={0} capture_degraded={1} input_applied={2} input_rejected={3} input_dropped_stale={4}" -f $captureLevel, $captureDegraded, $inputApplied, $inputRejected, $inputDroppedStale)
Write-Host ("error_rate_pct={0} structured_events=progress:{1} rx:{2} tx:{3}" -f $errorRatePct, $progressEvents.Count, ($null -ne $videoRx), ($null -ne $videoTx))
Write-Host ("evidence_dir={0}" -f $evidenceDir)

$metricsPath = Join-Path $evidenceDir 'metrics.json'
$metrics = [ordered]@{
  tag = $Tag
  minutes = $Minutes
  fps_target = $Fps
  client_exit = $clientExit
  host_exit = $hostExit
  frames_rx = $rxFrames
  frames_tx = $txFrames
  overall_fps = $rxFps
  interval_fps_p05 = $p05
  avg_kbps = $avgKbps
  dropped = $rxDropped
  decode_errors = $rxDecode
  assemble_errors = $rxAssemble
  receive_errors = $rxReceiveErrors
  send_rejected = $rxSendRejected
  reconnects = $rxReconnects
  send_queue_bytes = $queueDepthBytes
  rx_queue_messages = $rxQueueDepth
  rtt_p50_us = $rttP50
  rtt_p95_us = $rttP95
  capture_level = $captureLevel
  capture_degraded = $captureDegraded
  input_applied = $inputApplied
  input_rejected = $inputRejected
  input_dropped_stale = $inputDroppedStale
  error_rate_pct = $errorRatePct
  host_rss_drift_pct = $hostDrift
  client_rss_drift_pct = $clientDrift
  host_rss_peak_drift_pct = $hostRss.peak_drift_pct
  host_rss_end_drift_pct = $hostRss.end_drift_pct
  host_rss_end_vs_start_pct = $hostRss.end_vs_start_pct
  host_rss_start_mean_mb = $hostRss.start_mean_mb
  host_rss_end_mean_mb = $hostRss.end_mean_mb
  host_rss_slope_mb_per_min = $hostRss.slope_mb_per_min
  host_rss_spearman = $hostRss.spearman
  host_rss_nondec_pct = $hostRss.nondec_pct
  host_rss_verdict = $hostRss.verdict
  host_rss_warn = $hostRss.warn
  client_rss_peak_drift_pct = $clientRss.peak_drift_pct
  client_rss_end_drift_pct = $clientRss.end_drift_pct
  client_rss_end_vs_start_pct = $clientRss.end_vs_start_pct
  client_rss_start_mean_mb = $clientRss.start_mean_mb
  client_rss_end_mean_mb = $clientRss.end_mean_mb
  client_rss_slope_mb_per_min = $clientRss.slope_mb_per_min
  client_rss_spearman = $clientRss.spearman
  client_rss_nondec_pct = $clientRss.nondec_pct
  client_rss_verdict = $clientRss.verdict
  client_rss_warn = $clientRss.warn
  progress_events = $progressEvents.Count
}
($metrics | ConvertTo-Json -Depth 4) | Set-Content -Path $metricsPath -Encoding UTF8
Write-Host ("metrics_json={0}" -f $metricsPath)

Assert-True 'client_exit_0' ($clientExit -eq 0) ("exit=" + $clientExit)
Assert-True 'client_reported_video_rx' ($null -ne $videoRx) 'no video.rx event = killed externally or crashed'
Assert-True 'structured_progress_events' ($progressEvents.Count -gt 0) ("progress=" + $progressEvents.Count)
Assert-True 'host_exited_on_bye' (([bool]$hostExitedNaturally) -and (-not $hostExitEarly)) ''
Assert-True 'host_exit_0' (($null -ne $hostExit) -and ($hostExit -eq 0)) ("host_exit=" + $hostExit)
Assert-True 'frames_ge_90pct' (($null -ne $rxFrames) -and ($rxFrames -ge ($expectedFrames * 0.90))) ("frames=" + $rxFrames + " expected=" + $expectedFrames)
Assert-True 'fps_p05_ge_20' (($null -ne $p05) -and ($p05 -ge 20)) ("p05=" + $p05)
Assert-True 'host_rss_no_leak' (-not $hostRss.leak) ("verdict=" + $hostRss.verdict + " end_vs_start=" + $hostRss.end_vs_start_pct + "% peak=" + $hostRss.peak_drift_pct + "% spearman=" + $hostRss.spearman)
Assert-True 'client_rss_no_leak' (-not $clientRss.leak) ("verdict=" + $clientRss.verdict + " end_vs_start=" + $clientRss.end_vs_start_pct + "% peak=" + $clientRss.peak_drift_pct + "% spearman=" + $clientRss.spearman)
if ($hostRss.warn) {
  Write-Host ("WARN  host_rss_peak_transient  peak=" + $hostRss.peak_drift_pct + "% end_vs_start=" + $hostRss.end_vs_start_pct + "% spearman=" + $hostRss.spearman + "（旧峰值检查保留为黄色警告，不判失败）")
}
if ($clientRss.warn) {
  Write-Host ("WARN  client_rss_peak_transient  peak=" + $clientRss.peak_drift_pct + "% end_vs_start=" + $clientRss.end_vs_start_pct + "% spearman=" + $clientRss.spearman + "（旧峰值检查保留为黄色警告，不判失败）")
}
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
