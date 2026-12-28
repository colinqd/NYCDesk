# 把随批交付的 NYCDesk 信令工具安装进便携包。
#
# 便携包不再内置 tools\signaling-windows.exe / nycdesk-devcert.exe（解压 ~10.9MB，
# 是包体最大的一块）；它们随 nycdesk-<v>-win-x64-tools.zip 交付，本脚本负责解回
# portable 包根的 tools\ 目录，Start-NYCDesk-TestServer.ps1 发现缺工具时也会调用它。
#
# 为什么没有 -Url 联网下载：仓库私有，release 资产要鉴权，便携包没有可用的匿名源；
# 真有了公开托管再补 URL 入口（并给 zip 加离线校验之外的锚点）。
[CmdletBinding()]
param(
    [string]$FromZip = '',
    [string]$FromDir = '',
    [string]$PackageRoot = ''
)

$ErrorActionPreference = 'Stop'
# 本脚本随包放在 <pkg>\scripts\ 下；也支持仓库路径直接调用（此时 -PackageRoot 指包根）。
if ([string]::IsNullOrWhiteSpace($PackageRoot)) {
    $PackageRoot = Split-Path -Parent $PSScriptRoot
}
$ToolsDir = Join-Path $PackageRoot 'tools'
$required = @('signaling-windows.exe', 'nycdesk-devcert.exe')

function Confirm-ZipHash([string]$Zip) {
    # 完整性锚点：交付时 SHA256SUMS.txt 与 zip 同目录；有就核，没有就警告不拦装。
    # 工具包被换过而 sums 没换时必须拦下，避免把未知二进制装进包里。
    $sums = Join-Path (Split-Path -Parent $Zip) 'SHA256SUMS.txt'
    if (-not (Test-Path -LiteralPath $sums -PathType Leaf)) {
        Write-Host 'WARN: SHA256SUMS.txt 不在 tools zip 旁，跳过完整性核对'
        return
    }
    $want = (Get-FileHash -LiteralPath $Zip -Algorithm SHA256).Hash.ToLowerInvariant()
    $name = Split-Path -Leaf $Zip
    $hit = $null
    foreach ($line in Get-Content -LiteralPath $sums) {
        if ($line -match '^([0-9a-fA-F]{64})\s{2}(.+)$' -and ($Matches[2].Trim() -eq $name)) { $hit = $Matches[1].ToLowerInvariant(); break }
    }
    if ($null -eq $hit) {
        Write-Host 'WARN: SHA256SUMS.txt 里没有这个 tools zip 的条目，跳过完整性核对'
        return
    }
    if ($hit -ne $want) {
        throw ("tools zip sha256 不匹配：SUMS={0} 实际={1}（包可能被替换或下载不完整）" -f $hit, $want)
    }
    Write-Host 'tools zip sha256 与 SHA256SUMS.txt 一致'
}

if (-not (Test-Path -LiteralPath $ToolsDir -PathType Container)) {
    New-Item -ItemType Directory -Force -Path $ToolsDir | Out-Null
}

if ([string]::IsNullOrWhiteSpace($FromZip) -and [string]::IsNullOrWhiteSpace($FromDir)) {
    throw '用法：fetch-tools.ps1 -FromZip <nycdesk-*-win-x64-tools.zip> 或 -FromDir <含两个 exe 的目录>'
}

if (-not [string]::IsNullOrWhiteSpace($FromZip)) {
    if (-not (Test-Path -LiteralPath $FromZip -PathType Leaf)) { throw "tools zip 不存在：$FromZip" }
    Confirm-ZipHash $FromZip
    # zip 内是 tools\*.exe（与便携包内既有布局一致），解到包根即恢复 tools\。
    Expand-Archive -LiteralPath $FromZip -DestinationPath $PackageRoot -Force
} else {
    foreach ($name in $required) {
        $src = Join-Path $FromDir $name
        if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { throw "FromDir 缺少 $src" }
        Copy-Item -LiteralPath $src -Destination (Join-Path $ToolsDir $name) -Force
    }
}

foreach ($name in $required) {
    $installed = Join-Path $ToolsDir $name
    if (-not (Test-Path -LiteralPath $installed -PathType Leaf)) {
        throw "安装后仍缺少 $installed（zip 内容不是 tools\*.exe 布局？）"
    }
    $hash = (Get-FileHash -LiteralPath $installed -Algorithm SHA256).Hash.ToLowerInvariant()
    Write-Host ("installed {0}  sha256={1}" -f $installed, $hash)
}
Write-Host 'fetch-tools: 完成'
exit 0
