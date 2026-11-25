# Diagnostic only (not a W5 acceptance run).
# Samples BOTH WorkingSet64 and PrivateMemorySize64 for host/client, and timestamps
# child stderr lines, to distinguish OS working-set paging from real private allocation.
param(
  [int]$Minutes = 15,
  [int]$SampleSeconds = 30,
  [string]$Tag = 'rss-diag-20261125'
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)))
$hostExe = Join-Path $repoRoot 'build\win_media\nycdesk_host.exe'
$clientExe = Join-Path $repoRoot 'build\win_media\nycdesk_client.exe'
$evidenceDir = Join-Path $repoRoot ('reports\evidence\w5-2-rss-diagnostic\' + $Tag)
New-Item -ItemType Directory -Force -Path $evidenceDir | Out-Null

function New-Pump {
  param([System.IO.StreamReader]$Reader)
  return @{
    Reader  = $Reader
    Pending = $Reader.ReadLineAsync()
    Lines   = (New-Object System.Collections.Generic.List[string])
  }
}

function Pump-Lines {
  param($Pump)
  $newLines = @()
  while (($null -ne $Pump.Pending) -and $Pump.Pending.IsCompleted) {
    $line = $null
    try { $line = $Pump.Pending.Result } catch { $line = $null }
    if ($null -eq $line) { $Pump.Pending = $null; break }
    $Pump.Lines.Add($line)
    $newLines += $line
    $Pump.Pending = $Pump.Reader.ReadLineAsync()
  }
  return ,$newLines
}

function Start-Child {
  param([string]$Exe, [string[]]$Arguments)
  $info = New-Object System.Diagnostics.ProcessStartInfo
  $info.FileName = $Exe
  $info.Arguments = ($Arguments -join ' ')
  $info.WorkingDirectory = $repoRoot
  $info.UseShellExecute = $false
  $info.RedirectStandardOutput = $true
  $info.RedirectStandardError = $true
  $process = New-Object System.Diagnostics.Process
  $process.StartInfo = $info
  [void]$process.Start()
  return @{
    Process = $process
    Out     = New-Pump -Reader $process.StandardOutput
    Err     = New-Pump -Reader $process.StandardError
  }
}

$hostChild = Start-Child -Exe $hostExe -Arguments @(
  '--listen', '127.0.0.1:0', '--print-port', '--video',
  '--fps', '30', '--bitrate', '8000', '--frames', '0')
$port = $null
$deadline = (Get-Date).AddSeconds(15)
while (($null -eq $port) -and ((Get-Date) -lt $deadline)) {
  [void](Pump-Lines -Pump $hostChild.Out)
  [void](Pump-Lines -Pump $hostChild.Err)
  foreach ($line in $hostChild.Out.Lines) {
    if ($line -match '^port=(\d+)$') { $port = [int]$Matches[1] }
  }
  if ($null -eq $port) { Start-Sleep -Milliseconds 100 }
}
if ($null -eq $port) {
  Write-Host 'FAIL: host did not print port'
  try { $hostChild.Process.Kill() } catch { }
  exit 2
}

$receiveSeconds = $Minutes * 60
$clientChild = Start-Child -Exe $clientExe -Arguments @(
  '--host', '127.0.0.1', '--port', "$port",
  '--receive-sec', "$receiveSeconds",
  '--stats-interval', '60', '--timeout-ms', '60000')

$started = Get-Date
$csv = New-Object System.Collections.Generic.List[string]
$csv.Add('elapsed_s,host_ws_mb,host_private_mb,client_ws_mb,client_private_mb')
$stderrTimeline = New-Object System.Collections.Generic.List[string]
$nextSampleAt = 0
$watchdog = $receiveSeconds + 120

while ($true) {
  $elapsed = [int]((Get-Date) - $started).TotalSeconds
  foreach ($pump in @($hostChild.Out, $hostChild.Err, $clientChild.Out, $clientChild.Err)) {
    $newLines = Pump-Lines -Pump $pump
    foreach ($line in $newLines) {
      if ($pump -eq $hostChild.Err) { $stderrTimeline.Add(('{0}s HOST_ERR {1}' -f $elapsed, $line)) }
      elseif ($pump -eq $clientChild.Err) { $stderrTimeline.Add(('{0}s CLIENT_ERR {1}' -f $elapsed, $line)) }
    }
  }
  if ($clientChild.Process.HasExited -or $elapsed -ge $watchdog) { break }

  if ($elapsed -ge $nextSampleAt) {
    $h = $hostChild.Process
    $c = $clientChild.Process
    try { $h.Refresh(); $c.Refresh() } catch { }
    $hWs = [math]::Round($h.WorkingSet64 / 1MB, 1)
    $hPriv = [math]::Round($h.PrivateMemorySize64 / 1MB, 1)
    $cWs = [math]::Round($c.WorkingSet64 / 1MB, 1)
    $cPriv = [math]::Round($c.PrivateMemorySize64 / 1MB, 1)
    $csv.Add(('{0},{1},{2},{3},{4}' -f $elapsed, $hWs, $hPriv, $cWs, $cPriv))
    Write-Host ("{0}s host ws={1} priv={2} | client ws={3} priv={4}" -f $elapsed, $hWs, $hPriv, $cWs, $cPriv)
    $nextSampleAt = $elapsed + $SampleSeconds
  }
  Start-Sleep -Milliseconds 250
}

if (-not $hostChild.Process.HasExited) { try { $hostChild.Process.Kill() } catch { } }
$csv | Set-Content -LiteralPath (Join-Path $evidenceDir 'samples.csv') -Encoding UTF8
$stderrTimeline | Set-Content -LiteralPath (Join-Path $evidenceDir 'stderr_timeline.log') -Encoding UTF8
$summary = @(
  ('tag=' + $Tag),
  ('minutes=' + $Minutes),
  ('host_pid=' + $hostChild.Process.Id),
  ('client_pid=' + $clientChild.Process.Id),
  ('port=' + $port),
  ('elapsed_s=' + [int]((Get-Date) - $started).TotalSeconds),
  ('client_exit=' + $(try { $clientChild.Process.ExitCode } catch { 'n/a' })),
  ('head=' + (git -C $repoRoot rev-parse --short HEAD))
)
$summary | Set-Content -LiteralPath (Join-Path $evidenceDir 'run.txt') -Encoding UTF8
Write-Host ('DONE evidence=' + $evidenceDir)
