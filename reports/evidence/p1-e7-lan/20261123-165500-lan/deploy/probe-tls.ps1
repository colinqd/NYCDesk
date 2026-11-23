# 记录 .92 上 client 侧 TLS 1.3 凭据构造失败的原始错误（E7 阻塞取证）。
# 先起信令服务，再跑 client，最后按 PID 停服务。
$root = 'C:\nycdesk-e7'
$log = Join-Path $root 'logs'
$pin = (Get-Content -LiteralPath (Join-Path $root 'server.pin') -Raw).Trim()
$sig = Start-Process -FilePath (Join-Path $root 'nycdesk_signaling.exe') -ArgumentList @('-listen', '127.0.0.1:39000', '-tls-cert', (Join-Path $root 'server.pem'), '-tls-key', (Join-Path $root 'server.key'), '-tls-min', '1.3', '-require-tls') -WorkingDirectory $root -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $log 'probe.signaling.out.log') -RedirectStandardError (Join-Path $log 'probe.signaling.err.log')
for ($i = 0; $i -lt 80; $i++) {
  Start-Sleep -Milliseconds 250
  if ((Get-Content -LiteralPath (Join-Path $log 'probe.signaling.err.log') -Raw -ErrorAction SilentlyContinue) -match 'ready=') { break }
}
$out = Join-Path $log 'probe.client.out.log'
$err = Join-Path $log 'probe.client.err.log'
$p = Start-Process -FilePath (Join-Path $root 'nycdesk_client.exe') -ArgumentList @('--via-signaling', '127.0.0.1:39000', '--tls-pin', $pin, '--code', '123456', '--frames', '5') -WorkingDirectory $root -WindowStyle Hidden -PassThru -RedirectStandardOutput $out -RedirectStandardError $err
$done = $p.WaitForExit(60000)
$exit = -999
try { if ($p.HasExited) { $exit = $p.ExitCode } } catch { }
Set-Content -LiteralPath (Join-Path $log 'probe.client.exit.txt') -Value ('exit=' + $exit + ' finished=' + $done) -Encoding UTF8
try { if (-not $sig.HasExited) { Stop-Process -Id $sig.Id -Force } } catch { }
Set-Content -LiteralPath (Join-Path $log 'probe.signaling.pid.txt') -Value ('signaling_pid=' + $sig.Id) -Encoding UTF8
