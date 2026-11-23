# 以 SYSTEM 身份删除本次 E7 产生的计划任务，并按 PID 兜底清理 .92 上的进程。
$root = 'C:\nycdesk-e7'
$log = Join-Path $root 'logs'
$clean = Join-Path $log 'cleanup.log'
New-Item -ItemType Directory -Force -Path $log | Out-Null
Add-Content -LiteralPath $clean -Value ('cleanup_start ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')) -Encoding UTF8

foreach ($t in @('NYCDesk_e7', 'NYCDesk_e7_probe', 'NYCDesk_e7_ps', 'NYCDesk_e7_env', 'NYCDesk_e7_tls', 'NYCDesk_e7_boot')) {
  $r = & schtasks.exe /delete /tn $t /f 2>&1 | Out-String
  Add-Content -LiteralPath $clean -Value ('delete ' + $t + ': ' + $r.Trim()) -Encoding UTF8
}

$pidFiles = @((Join-Path $log 'pids.txt'), (Join-Path $log 'probe.signaling.pid.txt'))
foreach ($pf in $pidFiles) {
  if (Test-Path -LiteralPath $pf) {
    $text = Get-Content -LiteralPath $pf -Raw
    foreach ($m in [regex]::Matches($text, '(\d+)')) {
      $procId = [int]$m.Groups[1].Value
      $proc = Get-Process -Id $procId -ErrorAction SilentlyContinue
      if ($null -ne $proc) {
        try {
          Stop-Process -Id $procId -Force -ErrorAction Stop
          Add-Content -LiteralPath $clean -Value ('killed pid=' + $procId + ' name=' + $proc.ProcessName) -Encoding UTF8
        } catch {
          Add-Content -LiteralPath $clean -Value ('kill_failed pid=' + $procId + ' ' + $_.Exception.Message) -Encoding UTF8
        }
      } else {
        Add-Content -LiteralPath $clean -Value ('gone pid=' + $procId) -Encoding UTF8
      }
    }
  }
}
Add-Content -LiteralPath $clean -Value ('cleanup_done ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')) -Encoding UTF8
