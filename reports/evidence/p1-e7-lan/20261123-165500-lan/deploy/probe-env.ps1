# 记录 .92 的系统版本与 Schannel TLS 1.3 注册表状态（E7 阻塞取证）。
$root = 'C:\nycdesk-e7'
$log = Join-Path $root 'logs'
New-Item -ItemType Directory -Force -Path $log | Out-Null
$out = Join-Path $log 'osenv.txt'
$lines = @()
$os = Get-CimInstance Win32_OperatingSystem
$lines += 'os=' + $os.Caption + ' version=' + $os.Version + ' build=' + $os.BuildNumber
$lines += 'computer=' + $env:COMPUTERNAME + ' user=' + $env:USERNAME
$base = 'HKLM:\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols'
foreach ($v in @('TLS 1.3', 'TLS 1.2')) {
  $p = Join-Path $base $v
  $lines += ($v + '_key_exists=' + (Test-Path $p))
  foreach ($side in @('Client', 'Server')) {
    $sp = Join-Path $p $side
    $lines += ($v + '/' + $side + '_exists=' + (Test-Path $sp))
    if (Test-Path $sp) {
      $props = Get-ItemProperty -Path $sp
      $lines += ($v + '/' + $side + ' Enabled=' + $props.Enabled + ' DisabledByDefault=' + $props.DisabledByDefault)
    }
  }
}
$lines += ('schannel_ver=' + (Get-Item 'C:\Windows\System32\security.dll').VersionInfo.FileVersion)
Set-Content -LiteralPath $out -Value ($lines -join "`r`n") -Encoding UTF8
