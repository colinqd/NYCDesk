# P1-5 video end-to-end smoke:
#   host (stimulus BMP -> encode -> fragment send) -> client (assemble -> decode -> save/measure).
#
# Uses System.Diagnostics.Process instead of Start-Process because Windows PowerShell 5.1's
# Start-Process -RedirectStandardOutput cannot surface the child ExitCode.
#
# Usage: powershell -ExecutionPolicy Bypass -File tools/test/smoke-video-e2e.ps1
# Exit: 0 = all PASS; 1 = assertion failure; 2 = environment/process setup failure.

$ErrorActionPreference = 'Stop'

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Split-Path -Parent (Split-Path -Parent $scriptRoot)
$mediaDir = Join-Path $repoRoot 'build\p1-media'
$bmpPath = Join-Path $mediaDir 'pattern.bmp'
$rxPath = Join-Path $mediaDir 'rx.bmp'
$hostExe = Join-Path $repoRoot 'build\win_media\nycdesk_host.exe'
$clientExe = Join-Path $repoRoot 'build\win_media\nycdesk_client.exe'
$probeExe = Join-Path $repoRoot 'build\win_media\mf_encode_probe.exe'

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

function Assert-Present {
  param([string]$Name, [bool]$Ok)
  if ($Ok) {
    Write-Host ("PASS  {0}" -f $Name)
  } else {
    Write-Host ("FAIL  {0}" -f $Name)
    $script:failures++
  }
}

function Get-Number {
  param([string]$Text, [string]$Pattern)
  $match = [regex]::Match($Text, $Pattern)
  if (-not $match.Success) { return $null }
  return [double]::Parse($match.Groups[1].Value, [System.Globalization.CultureInfo]::InvariantCulture)
}

if (-not (Test-Path $hostExe) -or -not (Test-Path $clientExe) -or -not (Test-Path $probeExe)) {
  Write-Host "Missing build artifacts: build build/win_media first."
  exit 2
}
New-Item -ItemType Directory -Force -Path $mediaDir | Out-Null
. (Join-Path $PSScriptRoot 'e2e_isolation.ps1')
$isoArgs = Get-IsolatedHostArgs -Root $mediaDir

# ---- 1. Stimulus bitmap (reuse if present) ----
if (-not (Test-Path $bmpPath)) {
  Write-Host "== generating stimulus BMP =="
  $makeOut = & $probeExe --make-bmp $bmpPath 2>&1
  $makeOut | ForEach-Object { Write-Host ("  " + $_) }
  if ($LASTEXITCODE -ne 0) {
    Write-Host "FAIL  mf_encode_probe --make-bmp exited $LASTEXITCODE"
    exit 2
  }
} else {
  Write-Host ("== reusing stimulus BMP {0} ==" -f $bmpPath)
}

# ---- 2. Start host, read back the real port ----
$hostArgs = (@(
  '--listen', '127.0.0.1:0',
  '--print-port',
  '--video',
  '--fps', '30',
  '--bitrate', '8000',
  '--frames', '60',
  '--stimulus-bmp', $bmpPath,
  '--no-static-skip',
  '--require-code', '395395'
) + $isoArgs) | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }

$hostInfo = New-Object System.Diagnostics.ProcessStartInfo
$hostInfo.FileName = $hostExe
$hostInfo.Arguments = ($hostArgs -join ' ')
$hostInfo.WorkingDirectory = $repoRoot
$hostInfo.UseShellExecute = $false
$hostInfo.RedirectStandardOutput = $true
$hostInfo.RedirectStandardError = $true
$hostProcess = New-Object System.Diagnostics.Process
$hostProcess.StartInfo = $hostInfo
[void]$hostProcess.Start()

$hostLines = New-Object System.Collections.Generic.List[string]
$port = $null
# 会话通道自 2026-11-26 起默认 TLS：host 在 port= 之后紧接着打印本端证书 SPKI pin，
# 客户端必须拿它做 --peer-tls-pin；没有它就只能明文，而明文要显式 --insecure-plaintext。
$hostPin = $null
while ($true) {
  $nextTask = $hostProcess.StandardOutput.ReadLineAsync()
  if (-not $nextTask.Wait(10000)) { break }
  $line = $nextTask.Result
  if ($null -eq $line) { break }
  $hostLines.Add($line)
  if ($line -match '^port=(\d+)$') { $port = [int]$Matches[1] }
  if ($line -match '^session_tls=on spki_pin=([0-9a-f]{64})$') { $hostPin = $Matches[1] }
  if ($null -ne $port -and $null -ne $hostPin) { break }
}
if ($null -eq $port) {
  try { $hostProcess.Kill() } catch { }
  Write-Host "FAIL  host startup: no port= line"
  Write-Host "---- host stdout ----"
  $hostLines | ForEach-Object { Write-Host $_ }
  exit 2
}
if ($null -eq $hostPin) {
  try { $hostProcess.Kill() } catch { }
  Write-Host "FAIL  host startup: no session_tls=on spki_pin= line（会话通道必须加密）"
  Write-Host "---- host stdout ----"
  $hostLines | ForEach-Object { Write-Host $_ }
  exit 2
}
Write-Host ("== host port {0} pin {1} ==" -f $port, $hostPin)
# 宿主 stdout 必须在客户端跑的时候就被异步抽干：管道只有 4KB，宿主每秒十几行日志，
# 没人读就会堵在 printf 里（实测 18.6s 慢拍，第 60 帧卡在发送队列里）。
$hostOutTask = $hostProcess.StandardOutput.ReadToEndAsync()
$hostErrTask = $hostProcess.StandardError.ReadToEndAsync()

# ---- 3. Client receives frames ----
$clientArgs = @(
  '--host', '127.0.0.1',
  '--port', "$port",
  '--frames', '60',
  '--save-frame', $rxPath,
  '--reference-bmp', $bmpPath,
  '--peer-tls-pin', $hostPin,
  '--code', '395395'
) | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }

$clientInfo = New-Object System.Diagnostics.ProcessStartInfo
$clientInfo.FileName = $clientExe
$clientInfo.Arguments = ($clientArgs -join ' ')
$clientInfo.WorkingDirectory = $repoRoot
$clientInfo.UseShellExecute = $false
$clientInfo.RedirectStandardOutput = $true
$clientInfo.RedirectStandardError = $true
$clientProcess = New-Object System.Diagnostics.Process
$clientProcess.StartInfo = $clientInfo
[void]$clientProcess.Start()

$clientStdout = $clientProcess.StandardOutput.ReadToEnd()
$clientStderr = $clientProcess.StandardError.ReadToEnd()
if (-not $clientProcess.WaitForExit(60000)) {
  try { $clientProcess.Kill() } catch { }
  Write-Host "FAIL  client did not exit within 60s"
  exit 2
}
$clientExit = $clientProcess.ExitCode

# ---- 4. Drain remaining host output ----
$hostRest = $hostOutTask.Result
$hostStderr = $hostErrTask.Result
if (-not $hostProcess.WaitForExit(20000)) {
  try { $hostProcess.Kill() } catch { }
}
$hostOutput = ($hostLines -join "`n")
if ($hostRest.Length -gt 0) { $hostOutput += "`n" + $hostRest }

Write-Host ''
Write-Host '---- host stdout ----'
Write-Host $hostOutput
if ($hostStderr.Length -gt 0) {
  Write-Host '---- host stderr ----'
  Write-Host $hostStderr
}
Write-Host '---- client stdout ----'
Write-Host $clientStdout
if ($clientStderr.Length -gt 0) {
  Write-Host '---- client stderr ----'
  Write-Host $clientStderr
}
Write-Host ''

# ---- 5. Assertions ----
$frames = Get-Number $clientStdout 'video_rx frames=(\d+)'
$dropped = Get-Number $clientStdout 'dropped=(\d+)'
$psnr = Get-Number $clientStdout 'psnr_y_db=([0-9.]+)'
$ssim = Get-Number $clientStdout 'ssim_y=([0-9.]+)'
$nonBlack = Get-Number $clientStdout 'non_black_ratio=([0-9.]+)'

Assert-True 'client_exit_0' ($clientExit -eq 0) ("exit=" + $clientExit)
Assert-True 'frames_ge_55' ($null -ne $frames -and $frames -ge 55) ("frames=" + $frames)
Assert-True 'ssim_ge_0.90' ($null -ne $ssim -and $ssim -ge 0.90) ("ssim_y=" + $ssim)
Assert-True 'psnr_ge_35' ($null -ne $psnr -and $psnr -ge 35) ("psnr_y_db=" + $psnr)
Assert-True 'dropped_le_5' ($null -ne $dropped -and $dropped -le 5) ("dropped=" + $dropped)
Assert-Present 'host_printed_video_tx' ($hostOutput -match 'video_tx frames=\d+ bytes=\d+ keyframes=\d+')
Assert-True 'saved_frame_exists' (Test-Path $rxPath) $rxPath
Assert-True 'non_black_ratio_gt_0.5' ($null -ne $nonBlack -and $nonBlack -gt 0.5) ("non_black_ratio=" + $nonBlack)

Write-Host ''
if ($script:failures -eq 0) {
  Write-Host 'RESULT: ALL PASS'
  exit 0
}
Write-Host ("RESULT: {0} FAILED" -f $script:failures)
exit 1
