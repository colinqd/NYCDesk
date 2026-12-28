# 启动本机局域网验收用的 TLS 信令服务。
# 仅供受控 LAN 测试；生成的 CA/私钥保存在 %LOCALAPPDATA% 下，不进安装包、不进仓库。
[CmdletBinding()]
param(
    [string]$LanAddress = '',
    [ValidateRange(1024,65535)][int]$Port = 39000,
    [string]$DataRoot = '',
    # 冒烟/CI 专用：监听 127.0.0.1 而不是 0.0.0.0。回环口不暴露局域网、不触发防火墙
    # 弹窗；真机验收不要用（手机连不到回环），所以不开默认。
    [switch]$BindLoopback
)
$ErrorActionPreference = 'Stop'
$packageRoot = $PSScriptRoot
$serverExe = Join-Path $packageRoot 'tools\signaling-windows.exe'
$devcertExe = Join-Path $packageRoot 'tools\nycdesk-devcert.exe'
if (-not (Test-Path -LiteralPath $serverExe -PathType Leaf) -or -not (Test-Path -LiteralPath $devcertExe -PathType Leaf)) {
    # 便携包不再内置信令工具（体积压缩批）：交付形态是 tools zip 放在包根或包根的
    # 上级目录，首次运行时自动装一次；找不到就给出明确的手工命令，不静默退化。
    $fetchScript = Join-Path $packageRoot 'scripts\fetch-tools.ps1'
    $toolsZip = $null
    foreach ($root in @($packageRoot, (Split-Path -Parent $packageRoot))) {
        $hit = Get-ChildItem -LiteralPath $root -Filter 'nycdesk-*-win-x64-tools.zip' -File -ErrorAction SilentlyContinue |
            Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if ($null -ne $hit) { $toolsZip = $hit.FullName; break }
    }
    if ((Test-Path -LiteralPath $fetchScript -PathType Leaf) -and ($null -ne $toolsZip)) {
        Write-Host ("便携包未内置信令工具，从 {0} 安装一次…" -f $toolsZip)
        & $fetchScript -FromZip $toolsZip -PackageRoot $packageRoot
        if ($LASTEXITCODE -ne 0) { throw "信令工具安装失败，exit=$LASTEXITCODE" }
    } else {
        throw '缺少信令工具（tools\signaling-windows.exe / nycdesk-devcert.exe）。' +
              '便携包不内置它们：把随批交付的 nycdesk-*-win-x64-tools.zip 放到包根或其上级目录后重跑，' +
              '或运行 scripts\fetch-tools.ps1 -FromZip <工具包路径>。'
    }
}
if (-not (Test-Path -LiteralPath $serverExe -PathType Leaf)) { throw "缺少信令服务：$serverExe" }
if (-not (Test-Path -LiteralPath $devcertExe -PathType Leaf)) { throw "缺少开发证书工具：$devcertExe" }
if ([string]::IsNullOrWhiteSpace($DataRoot)) { $DataRoot = Join-Path $env:LOCALAPPDATA 'NYCDesk\test-server' }

if ($BindLoopback) {
    $LanAddress = '127.0.0.1'
}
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
$hosts = if ($BindLoopback) { '127.0.0.1,localhost' } else { "$LanAddress,127.0.0.1,localhost" }
$certPath = Join-Path $certDir 'server.pem'
$keyPath = Join-Path $certDir 'server.key'
$pinPath = Join-Path $certDir 'server.pin'
$hostsPath = Join-Path $certDir 'hosts.txt'
$identityFiles = @($certPath, $keyPath, $pinPath, $hostsPath)
$existingIdentityFiles = @($identityFiles | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf })
if ($existingIdentityFiles.Count -gt 0 -and $existingIdentityFiles.Count -lt $identityFiles.Count) {
    throw '开发证书目录不完整。为避免静默更换服务器身份，请恢复缺失文件，或人工删除 certs 目录后重新生成。'
}

$certificateState = ''
if ($existingIdentityFiles.Count -eq $identityFiles.Count) {
    $savedHosts = (Get-Content -LiteralPath $hostsPath -Raw).Trim()
    $savedPin = (Get-Content -LiteralPath $pinPath -Raw).Trim()
    if ($savedHosts -eq $hosts) {
        if ($savedPin -notmatch '^[0-9a-fA-F]{64}$') { throw '现有 server.pin 格式损坏；拒绝自动更换服务器身份。' }
        $caPin = $savedPin.ToLowerInvariant()
        $certificateState = 'reused'
    } else {
        $certOutput = & $devcertExe -out $certDir -hosts $hosts 2>&1
        if ($LASTEXITCODE -ne 0) { $certOutput | ForEach-Object { Write-Host $_ }; throw "开发证书更新失败，exit=$LASTEXITCODE" }
        $caPin = (Get-Content -LiteralPath $pinPath -Raw).Trim().ToLowerInvariant()
        if ($caPin -notmatch '^[0-9a-f]{64}$') { throw '开发证书工具生成的 CA pin 格式错误。' }
        $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($hostsPath, $hosts + [Environment]::NewLine, $utf8NoBom)
        $certificateState = 'regenerated-address-changed'
    }
} else {
    $certOutput = & $devcertExe -out $certDir -hosts $hosts 2>&1
    if ($LASTEXITCODE -ne 0) { $certOutput | ForEach-Object { Write-Host $_ }; throw "开发证书生成失败，exit=$LASTEXITCODE" }
    if (-not (Test-Path -LiteralPath $pinPath)) { throw '开发证书工具未生成 server.pin，拒绝启动服务。' }
    $caPin = (Get-Content -LiteralPath $pinPath -Raw).Trim().ToLowerInvariant()
    if ($caPin -notmatch '^[0-9a-f]{64}$') { throw '开发证书工具生成的 CA pin 格式错误。' }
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
$bindAddr = if ($BindLoopback) { '127.0.0.1' } else { '0.0.0.0' }
& $serverExe --listen ($bindAddr + ':' + $Port) --tls-cert $certPath --tls-key $keyPath --require-tls --log-pin
if ($LASTEXITCODE -ne 0) { throw "信令服务退出，exit=$LASTEXITCODE" }
