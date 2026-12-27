# NYCDesk Windows portable 包（完整桌面 GUI + native runtime）。
# 仅负责收集已构建产物；不在此脚本中编译。验收构建必须传 -RequireDesktop。
[CmdletBinding()]
param(
    [string]$Version = '',
    [string]$OutDir = '',
    [switch]$RequireDesktop
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrWhiteSpace($Version)) {
    $Version = (Get-Content -LiteralPath (Join-Path $repoRoot 'VERSION') -Raw).Trim()
}
if ($Version -notmatch '^\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?$') {
    Write-Host ("FAIL: 非法版本号：{0}" -f $Version)
    exit 2
}
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $repoRoot 'packaging\dist' }
$OutDir = [System.IO.Path]::GetFullPath($OutDir)
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$binDir = Join-Path $repoRoot 'build\win_media'
# 当前 native 构建真实产物：不再依赖历史上已不存在的 nycdesk_peer.exe。
$nativeRequired = @('nycdesk_host.exe', 'nycdesk_client.exe', 'nycdesk_ffi.dll')
$toolRequired = @('signaling-windows.exe', 'nycdesk-devcert.exe')
# 随包签发 CA（NYCD-431 增量）：1809 降级取链第 2 级来源。权威源在仓库 pki/deploy/，
# 不从 binDir 取（native 怎么编出来的都要带）；漏拷的包在全新 1809 上仍 ChainIncomplete。
$bundledCa = Join-Path $repoRoot 'pki\deploy\signaling-ca.pem'
if (-not (Test-Path -LiteralPath $bundledCa)) {
    Write-Host 'FAIL: 缺少 pki\deploy\signaling-ca.pem（随包签发 CA 是交付必需物料，见 pki/deploy/README.md）'
    exit 2
}
foreach ($name in $nativeRequired) {
    if (-not (Test-Path -LiteralPath (Join-Path $binDir $name))) {
        Write-Host ("FAIL: 缺少 native 文件 {0}（先运行 tools/build/build_win_media.sh）" -f $name)
        exit 2
    }
}
foreach ($name in $toolRequired) {
    if (-not (Test-Path -LiteralPath (Join-Path $binDir $name))) {
        Write-Host ("FAIL: 缺少 Go 工具 {0}（需要构建 cmd/signaling-windows 与 cmd/devcert）" -f $name)
        exit 2
    }
}
$required = $nativeRequired + $toolRequired

$packageName = 'nycdesk-' + $Version + '-win-x64-portable'
$stage = Join-Path $OutDir $packageName
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
foreach ($name in $required) {
    if ($name -in @('signaling-windows.exe', 'nycdesk-devcert.exe')) { continue }
    Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $stage $name)
}
$toolsDir = Join-Path $stage 'tools'
New-Item -ItemType Directory -Force -Path $toolsDir | Out-Null
foreach ($name in @('signaling-windows.exe', 'nycdesk-devcert.exe')) {
    Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $toolsDir $name)
}
# 随包签发 CA：根目录覆盖 nycdesk_client.exe / nycdesk_host.exe / nycdesk_ffi.dll 三处运行形态。
Copy-Item -LiteralPath $bundledCa -Destination (Join-Path $stage 'signaling-ca.pem')
Copy-Item -LiteralPath (Join-Path $repoRoot 'packaging\windows\Start-NYCDesk-TestServer.ps1') -Destination (Join-Path $stage 'Start-NYCDesk-TestServer.ps1')
Copy-Item -LiteralPath (Join-Path $repoRoot 'README.md') -Destination (Join-Path $stage 'README.md')
$docsDir = Join-Path $stage 'docs'
New-Item -ItemType Directory -Force -Path $docsDir | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'docs\contracts.md') -Destination (Join-Path $docsDir 'contracts.md')
$acceptanceDoc = Join-Path $repoRoot 'DOC\plan\NYCDesk-实机验收清单-2026-12-15.md'
if (Test-Path -LiteralPath $acceptanceDoc) {
    Copy-Item -LiteralPath $acceptanceDoc -Destination (Join-Path $docsDir 'DEVICE-ACCEPTANCE.md')
}

# 桌面壳是验收交付的必需组成；普通旧调用可不传 -RequireDesktop，但不能用于本次验收。
$desktopSrc = Join-Path $repoRoot 'apps\desktop_ui\build\windows\x64\runner'
$desktopConfig = $null
foreach ($config in @('Release', 'Profile', 'Debug')) {
    $candidate = Join-Path $desktopSrc $config
    if (Test-Path -LiteralPath (Join-Path $candidate 'nycdesk_desktop_ui.exe')) {
        $desktopConfig = $config
        break
    }
}
if ($null -eq $desktopConfig) {
    if ($RequireDesktop) {
        Write-Host 'FAIL: 缺少 nycdesk_desktop_ui.exe；验收包禁止退化为 CLI-only。'
        exit 2
    }
    Write-Host 'DEFERRED: 未找到 Flutter Windows 桌面壳；本包不具备桌面 GUI 验收条件。'
} else {
    $desktopDest = Join-Path $stage 'desktop'
    New-Item -ItemType Directory -Force -Path $desktopDest | Out-Null
    $desktopFiles = Join-Path (Join-Path $desktopSrc $desktopConfig) '*'
    Copy-Item -Path $desktopFiles -Destination $desktopDest -Recurse -Force
    foreach ($name in @('nycdesk_desktop_ui.exe', 'nycdesk_host.exe', 'nycdesk_ffi.dll')) {
        if (-not (Test-Path -LiteralPath (Join-Path $desktopDest $name))) {
            Write-Host ("FAIL: 桌面运行目录缺少 {0}，拒绝生成不完整验收包。" -f $name)
            exit 2
        }
    }
    # 桌面壳目录里的 ffi.dll / host.exe 同样按「模块旁」找随包 CA；陈旧的构建产物目录
    # 可能没有它（copy_runtime_deps 是构建期拷的），这里补一份而不是赌构建目录是新的。
    Copy-Item -LiteralPath $bundledCa -Destination (Join-Path $desktopDest 'signaling-ca.pem') -Force
    Write-Host ("desktop_bundle={0}" -f $desktopConfig)
}

Set-Content -LiteralPath (Join-Path $stage 'VERSION') -Value $Version -Encoding ASCII
$manifest = New-Object System.Collections.Generic.List[string]
$manifest.Add('NYCDesk Windows portable package')
$manifest.Add('version=' + $Version)
$manifest.Add('commit=' + $env:GITHUB_SHA)
$manifest.Add('built_at=' + (Get-Date).ToString('o'))
$manifest.Add('')
$stageRoot = (Get-Item -LiteralPath $stage).FullName.TrimEnd('\') + '\'
foreach ($file in (Get-ChildItem -LiteralPath $stage -Recurse -File | Sort-Object FullName)) {
    $filePath = (Get-Item -LiteralPath $file.FullName).FullName
    if (-not $filePath.StartsWith($stageRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "manifest file is outside package root: $filePath"
    }
    $relative = $filePath.Substring($stageRoot.Length).Replace('\', '/')
    $hash = (Get-FileHash -LiteralPath $filePath -Algorithm SHA256).Hash.ToLowerInvariant()
    $manifest.Add(('{0}  {1}' -f $hash, $relative))
}
Set-Content -LiteralPath (Join-Path $stage 'MANIFEST.txt') -Value ($manifest -join "`n") -Encoding UTF8

$zipPath = Join-Path $OutDir ($packageName + '.zip')
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal
$zipHash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$sumsPath = Join-Path $OutDir 'SHA256SUMS.txt'
$sumLine = $zipHash + '  ' + (Split-Path -Leaf $zipPath)
Set-Content -LiteralPath $sumsPath -Value $sumLine -Encoding ASCII
Write-Host ("portable_zip={0}" -f $zipPath)
Write-Host ("sha256={0}" -f $zipHash)
exit 0
