# 启动本机局域网验收用的 TLS 信令服务。
# 仅供受控 LAN 测试；生成的 CA/私钥保存在 %LOCALAPPDATA% 下，不进安装包、不进仓库。
[CmdletBinding()]
param(
    [string]$LanAddress = '',
    [ValidateRange(1024,65535)][int]$Port = 39000,
    [string]$DataRoot = ''
)
$ErrorActionPreference = 'Stop'
$packageRoot = $PSScriptRoot
$serverExe = Join-Path $packageRoot 'tools\signaling-windows.exe'
$devcertExe = Join-Path $packageRoot 'tools\nycdesk-devcert.exe'
if (-not (Test-Path -LiteralPath $serverExe -PathType Leaf)) { throw "缺少信令服务：$serverExe" }
if (-not (Test-Path -LiteralPath $devcertExe -PathType Leaf)) { throw "缺少开发证书工具：$devcertExe" }
if ([string]::IsNullOrWhiteSpace($DataRoot)) { $DataRoot = Join-Path $env:LOCALAPPDATA 'NYCDesk\test-server' }

if ([string]::IsNullOrWhiteSpace($LanAddress)) {
    $route = Get-NetRoute -DestinationPrefix '0.0.0.0/0' -ErrorAction Stop |
        Sort-Object RouteMetric, InterfaceMetric | Select-Object -First 1
    if ($null -eq $route) { throw '找不到默认 IPv4 路由；请用 -LanAddress 指定电脑的局域网 IPv4。' }
    $candidate = Get-NetIPAddress -InterfaceIndex $route.InterfaceIndex -AddressFamily IPv4 -AddressState Preferred |
        Where-Object { $_.IPAddress -notmatch '^(127\.|169\.254\.)' } | Select-Object -First 1
    if ($null -eq $candidate) { throw '默认网络接口没有可用的局域网 IPv4；请用 -LanAddress 指定。' }
    $LanAddress = $candidate.IPAddress
}
[System.Net.IPAddress]$parsed = $null
if (-not [System.Net.IPAddress]::TryParse($LanAddress, [ref]$parsed) -or $parsed.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
    throw "LanAddress 必须是 IPv4 地址：$LanAddress"
}

$certDir = Join-Path $DataRoot 'certs'
$logDir = Join-Path $DataRoot 'logs'
New-Item -ItemType Directory -Force -Path $certDir,$logDir | Out-Null
$hosts = "$LanAddress,127.0.0.1,localhost"
$certPath = Join-Path $certDir 'server.pem'
$keyPath = Join-Path $certDir 'server.key'
$pinPath = Join-Path $certDir 'server.pin'
$hostsPath = Join-Path $certDir 'hosts.txt'
$reuseCertificate = $false
if ((Test-Path -LiteralPath $certPath) -and (Test-Path -LiteralPath $keyPath) -and
    (Test-Path -LiteralPath $pinPath) -and (Test-Path -LiteralPath $hostsPath)) {
    $savedHosts = (Get-Content -LiteralPath $hostsPath -Raw).Trim()
    $savedPin = (Get-Content -LiteralPath $pinPath -Raw).Trim()
    if ($savedHosts -eq $hosts -and $savedPin -match '^[0-9a-fA-F]{64}

$desktopDir = Join-Path $packageRoot 'desktop'
if (Test-Path -LiteralPath (Join-Path $desktopDir 'nycdesk_desktop_ui.exe')) {
    $desktopConfig = [ordered]@{ addr = ($LanAddress + ':' + $Port); ca_pin = $caPin } | ConvertTo-Json
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText((Join-Path $desktopDir 'signaling.json'), $desktopConfig + [Environment]::NewLine, $utf8NoBom)
}
$connectionInfo = @(
    'NYCDesk LAN test signaling endpoint',
    ('address=' + $LanAddress + ':' + $Port),
    ('ca_pin=' + $caPin),
    ('certificate_state=' + $certificateState),
    ('certificate=' + $certPath),
    ('log_dir=' + $logDir),
    'security=TLS 1.3 required; development CA; private LAN only'
) -join [Environment]::NewLine
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText((Join-Path $DataRoot 'SERVER-CONNECTION.txt'), $connectionInfo + [Environment]::NewLine, $utf8NoBom)

Write-Host ''
Write-Host 'NYCDesk 本机验收信令服务'
Write-Host ('局域网地址：' + $LanAddress + ':' + $Port)
Write-Host ('CA pin：' + $caPin)
Write-Host ('证书状态：' + $certificateState + '（相同局域网 IP 会复用；IP 变化会重新生成 pin）')
Write-Host ('连接信息：' + (Join-Path $DataRoot 'SERVER-CONNECTION.txt'))
Write-Host ('日志目录：' + $logDir)
Write-Host '请在 Android App 的信令服务器列表中添加上面的地址和 CA pin。'
Write-Host '首次信任确认时核对 pin；Windows 防火墙只允许专用网络访问 TCP 39000。'
Write-Host '服务将在当前窗口前台运行；验收结束按 Ctrl+C 停止。'
Write-Host ''
& $serverExe --listen ("0.0.0.0:" + $Port) --tls-cert $certPath --tls-key $keyPath --require-tls --log-pin
if ($LASTEXITCODE -ne 0) { throw "信令服务退出，exit=$LASTEXITCODE" }
) { $reuseCertificate = $true }
}
if ($reuseCertificate) {
    $caPin = $savedPin.ToLowerInvariant()
    $certificateState = 'reused'
} else {
    $certOutput = & $devcertExe -out $certDir -hosts $hosts 2>&1
    if ($LASTEXITCODE -ne 0) { $certOutput | ForEach-Object { Write-Host $_ }; throw "开发证书生成失败，exit=$LASTEXITCODE" }
    if (-not (Test-Path -LiteralPath $pinPath)) { throw '开发证书工具未生成 server.pin，拒绝启动服务。' }
    $caPin = (Get-Content -LiteralPath $pinPath -Raw).Trim().ToLowerInvariant()
    if ($caPin -notmatch '^[0-9a-f]{64}

$desktopDir = Join-Path $packageRoot 'desktop'
if (Test-Path -LiteralPath (Join-Path $desktopDir 'nycdesk_desktop_ui.exe')) {
    $desktopConfig = [ordered]@{ addr = ($LanAddress + ':' + $Port); ca_pin = $caPin } | ConvertTo-Json
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText((Join-Path $desktopDir 'signaling.json'), $desktopConfig + [Environment]::NewLine, $utf8NoBom)
}
$connectionInfo = @(
    'NYCDesk LAN test signaling endpoint',
    ('address=' + $LanAddress + ':' + $Port),
    ('ca_pin=' + $caPin),
    ('certificate=' + $certPath),
    ('log_dir=' + $logDir),
    'security=TLS 1.3 required; development CA; private LAN only'
) -join [Environment]::NewLine
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText((Join-Path $DataRoot 'SERVER-CONNECTION.txt'), $connectionInfo + [Environment]::NewLine, $utf8NoBom)

Write-Host ''
Write-Host 'NYCDesk 本机验收信令服务'
Write-Host ('局域网地址：' + $LanAddress + ':' + $Port)
Write-Host ('CA pin：' + $caPin)
Write-Host ('连接信息：' + (Join-Path $DataRoot 'SERVER-CONNECTION.txt'))
Write-Host ('日志目录：' + $logDir)
Write-Host '请在 Android App 的信令服务器列表中添加上面的地址和 CA pin。'
Write-Host '首次信任确认时核对 pin；Windows 防火墙只允许专用网络访问 TCP 39000。'
Write-Host '服务将在当前窗口前台运行；验收结束按 Ctrl+C 停止。'
Write-Host ''
& $serverExe --listen ("0.0.0.0:" + $Port) --tls-cert $certPath --tls-key $keyPath --require-tls --log-pin
if ($LASTEXITCODE -ne 0) { throw "信令服务退出，exit=$LASTEXITCODE" }
) { throw '开发证书工具生成的 CA pin 格式错误。' }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($hostsPath, $hosts + [Environment]::NewLine, $utf8NoBom)
    $certificateState = 'generated'
}
if (-not (Test-Path -LiteralPath $certPath) -or -not (Test-Path -LiteralPath $keyPath)) { throw '证书链或私钥文件缺失。' }

$desktopDir = Join-Path $packageRoot 'desktop'
if (Test-Path -LiteralPath (Join-Path $desktopDir 'nycdesk_desktop_ui.exe')) {
    $desktopConfig = [ordered]@{ addr = ($LanAddress + ':' + $Port); ca_pin = $caPin } | ConvertTo-Json
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText((Join-Path $desktopDir 'signaling.json'), $desktopConfig + [Environment]::NewLine, $utf8NoBom)
}
$connectionInfo = @(
    'NYCDesk LAN test signaling endpoint',
    ('address=' + $LanAddress + ':' + $Port),
    ('ca_pin=' + $caPin),
    ('certificate=' + $certPath),
    ('log_dir=' + $logDir),
    'security=TLS 1.3 required; development CA; private LAN only'
) -join [Environment]::NewLine
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText((Join-Path $DataRoot 'SERVER-CONNECTION.txt'), $connectionInfo + [Environment]::NewLine, $utf8NoBom)

Write-Host ''
Write-Host 'NYCDesk 本机验收信令服务'
Write-Host ('局域网地址：' + $LanAddress + ':' + $Port)
Write-Host ('CA pin：' + $caPin)
Write-Host ('连接信息：' + (Join-Path $DataRoot 'SERVER-CONNECTION.txt'))
Write-Host ('日志目录：' + $logDir)
Write-Host '请在 Android App 的信令服务器列表中添加上面的地址和 CA pin。'
Write-Host '首次信任确认时核对 pin；Windows 防火墙只允许专用网络访问 TCP 39000。'
Write-Host '服务将在当前窗口前台运行；验收结束按 Ctrl+C 停止。'
Write-Host ''
& $serverExe --listen ("0.0.0.0:" + $Port) --tls-cert $certPath --tls-key $keyPath --require-tls --log-pin
if ($LASTEXITCODE -ne 0) { throw "信令服务退出，exit=$LASTEXITCODE" }
