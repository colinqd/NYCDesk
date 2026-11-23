# E7 局域网（.92 本机自环：信令 + host + client 全在 192.168.110.92 本地）。
# 由 .92 的交互式计划任务 NYCDesk_e7 调用；所有进程在本机启动，按 PID 清理。
$ErrorActionPreference = 'Continue'

$root = 'C:\nycdesk-e7'
$log = Join-Path $root 'logs'
New-Item -ItemType Directory -Force -Path $log | Out-Null
$runLog = Join-Path $log 'run.log'
Set-Content -LiteralPath $runLog -Value ('start ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz') + ' host=' + $env:COMPUTERNAME + ' user=' + $env:USERNAME) -Encoding UTF8

function Log([string]$Text) {
  Add-Content -LiteralPath $runLog -Value ((Get-Date -Format 'HH:mm:ss.fff') + ' ' + $Text) -Encoding UTF8
}

function Finish([int]$Code) {
  Log ('finish code=' + $Code)
  Set-Content -LiteralPath (Join-Path $log 'done.txt') -Value ('code=' + $Code + ' at=' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')) -Encoding UTF8
  exit $Code
}

function Stop-ByPid($Proc, [string]$Name) {
  if ($null -eq $Proc) { return }
  try {
    if (-not $Proc.HasExited) {
      Stop-Process -Id $Proc.Id -Force -ErrorAction Stop
      Log ('stopped ' + $Name + ' pid=' + $Proc.Id)
    } else {
      Log ($Name + ' already_exited pid=' + $Proc.Id + ' exit=' + $Proc.ExitCode)
    }
  } catch {
    Log ('stop_failed ' + $Name + ' pid=' + $Proc.Id + ' ' + $_.Exception.Message)
  }
}

function Read-Text([string]$Path) {
  if (-not (Test-Path -LiteralPath $Path)) { return '' }
  $t = Get-Content -LiteralPath $Path -Raw -ErrorAction SilentlyContinue
  if ($null -eq $t) { return '' }
  return $t
}

$pin = (Get-Content -LiteralPath (Join-Path $root 'server.pin') -Raw).Trim()
$wrongPin = ('0' * 64)
$hostExe = Join-Path $root 'nycdesk_host.exe'
$clientExe = Join-Path $root 'nycdesk_client.exe'
$sigExe = Join-Path $root 'nycdesk_signaling.exe'
$sig = $null
$hostProc = $null
$clientProc = $null

try {
  # 0) 端口占用：只报告，不按镜像名杀进程。
  $inUse = Get-NetTCPConnection -LocalAddress 127.0.0.1 -LocalPort 39000 -State Listen -ErrorAction SilentlyContinue
  if ($inUse) {
    Log ('ABORT port39000_in_use pid=' + $inUse.OwningProcess)
    Finish 2
  }

  # 1) 信令服务（TLS 1.3 强制）
  $sigOut = Join-Path $log 'signaling.out.log'
  $sigErr = Join-Path $log 'signaling.err.log'
  $sigArgs = @('-listen', '127.0.0.1:39000',
               '-tls-cert', (Join-Path $root 'server.pem'),
               '-tls-key', (Join-Path $root 'server.key'),
               '-tls-min', '1.3', '-require-tls')
  $sig = Start-Process -FilePath $sigExe -ArgumentList $sigArgs -WorkingDirectory $root -WindowStyle Hidden -PassThru -RedirectStandardOutput $sigOut -RedirectStandardError $sigErr
  Add-Content -LiteralPath (Join-Path $log 'pids.txt') -Value ('signaling=' + $sig.Id) -Encoding UTF8
  Log ('signaling_started pid=' + $sig.Id)
  $ready = $false
  for ($i = 0; $i -lt 80; $i++) {
    Start-Sleep -Milliseconds 250
    if ((Read-Text $sigErr) -match 'ready=') { $ready = $true; break }
    if ($sig.HasExited) { break }
  }
  if (-not $ready) {
    Log 'ABORT signaling_not_ready'
    Finish 2
  }
  Log 'signaling_ready'

  # 2) host 注册（--listen 0.0.0.0:0 时必须 --advertise；候选给 127.0.0.1）
  $hostOut = Join-Path $log 'host.out.log'
  $hostErr = Join-Path $log 'host.err.log'
  $hostArgs = @('--listen', '0.0.0.0:0', '--print-port', '--advertise', '127.0.0.1',
                '--via-signaling', '127.0.0.1:39000', '--tls-pin', $pin,
                '--video', '--frames', '90', '--echo-only')
  $hostProc = Start-Process -FilePath $hostExe -ArgumentList $hostArgs -WorkingDirectory $root -WindowStyle Hidden -PassThru -RedirectStandardOutput $hostOut -RedirectStandardError $hostErr
  Add-Content -LiteralPath (Join-Path $log 'pids.txt') -Value ('host=' + $hostProc.Id) -Encoding UTF8
  Log ('host_started pid=' + $hostProc.Id)
  $pairCode = ''
  $pairLine = ''
  for ($i = 0; $i -lt 120; $i++) {
    Start-Sleep -Milliseconds 250
    $text = Read-Text $hostOut
    if ($text -match 'pair_code=(\d{6})') {
      $pairCode = $Matches[1]
      foreach ($line in ($text -split "`r?`n")) {
        if ($line -match 'pair_code=') { $pairLine = $line; break }
      }
      break
    }
    if ($hostProc.HasExited) { break }
  }
  if ($pairCode -eq '') {
    Log 'ABORT host_no_pair_code'
    Finish 2
  }
  Log ('host_pair_line=' + $pairLine)

  # 3) 反证：错误 --tls-pin 必须握手失败，且不得连上 host
  $wpOut = Join-Path $log 'wrongpin.client.out.log'
  $wpErr = Join-Path $log 'wrongpin.client.err.log'
  $wpArgs = @('--via-signaling', '127.0.0.1:39000', '--tls-pin', $wrongPin, '--code', $pairCode, '--frames', '5')
  $wp = Start-Process -FilePath $clientExe -ArgumentList $wpArgs -WorkingDirectory $root -WindowStyle Hidden -PassThru -RedirectStandardOutput $wpOut -RedirectStandardError $wpErr
  Log ('wrongpin_started pid=' + $wp.Id)
  $wpDone = $wp.WaitForExit(60000)
  if (-not $wpDone) { try { Stop-Process -Id $wp.Id -Force } catch { } }
  $wpExit = -999
  try { if ($wp.HasExited) { $wpExit = $wp.ExitCode } } catch { }
  Log ('wrongpin_exit=' + $wpExit + ' finished=' + $wpDone)
  foreach ($line in ((Read-Text $wpErr) -split "`r?`n")) {
    if ($line -match 'pin|PIN|连接信令服务失败') { Log ('wrongpin_err_line=' + $line.Trim()) }
  }

  # 4) 正确 pin：端到端 90 帧
  $cliOut = Join-Path $log 'client.out.log'
  $cliErr = Join-Path $log 'client.err.log'
  $bmp = Join-Path $root 'e7.bmp'
  Remove-Item -LiteralPath $bmp -Force -ErrorAction SilentlyContinue
  $cliArgs = @('--via-signaling', '127.0.0.1:39000', '--tls-pin', $pin, '--code', $pairCode,
               '--frames', '90', '--save-frame', $bmp, '--save-frame-last', '--timeout-ms', '180000')
  $clientProc = Start-Process -FilePath $clientExe -ArgumentList $cliArgs -WorkingDirectory $root -WindowStyle Hidden -PassThru -RedirectStandardOutput $cliOut -RedirectStandardError $cliErr
  Add-Content -LiteralPath (Join-Path $log 'pids.txt') -Value ('client=' + $clientProc.Id) -Encoding UTF8
  Log ('client_started pid=' + $clientProc.Id)
  $cliDone = $clientProc.WaitForExit(300000)
  if (-not $cliDone) { try { Stop-Process -Id $clientProc.Id -Force } catch { } }
  $cliExit = -999
  try { if ($clientProc.HasExited) { $cliExit = $clientProc.ExitCode } } catch { }
  Log ('client_exit=' + $cliExit + ' finished=' + $cliDone)

  # 5) host 收到 Bye 后应自然退出
  $hostDone = $hostProc.WaitForExit(120000)
  if (-not $hostDone) { try { Stop-Process -Id $hostProc.Id -Force } catch { } }
  $hostExit = -999
  try { if ($hostProc.HasExited) { $hostExit = $hostProc.ExitCode } } catch { }
  Log ('host_exit=' + $hostExit + ' finished=' + $hostDone)

  # 6) 关键原始行进 run.log（最终 summary 另行生成）
  foreach ($line in ((Read-Text $cliOut) -split "`r?`n")) {
    if ($line -match 'pairing_ok|video_rx|saved ') { Log ('client_line=' + $line.Trim()) }
  }
  foreach ($line in ((Read-Text $hostOut) -split "`r?`n")) {
    if ($line -match 'host_state|video_tx') { Log ('host_line=' + $line.Trim()) }
  }
  foreach ($line in ((Read-Text $sigErr) -split "`r?`n")) {
    if ($line -match 'tls_session|register|lookup|connect') { Log ('signaling_line=' + $line.Trim()) }
  }

  $code = 0
  if ($cliExit -ne 0) { $code = 1 }
  if ($wpExit -eq 0) { $code = 1 }
  Finish $code
} finally {
  Stop-ByPid $clientProc 'client'
  Stop-ByPid $hostProc 'host'
  Stop-ByPid $sig 'signaling'
}
