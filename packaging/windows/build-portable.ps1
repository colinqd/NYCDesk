# W5.3：Windows portable 包（zip）。
#
# 只做「把已构建的产物 + 文档 + 版本清单打成一个可直接解压运行的目录」，
# 不重新编译 —— 版本号由参数给出，构建事实以 MANIFEST.txt 里的 SHA-256 为准。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-portable.ps1
#   powershell ... -Version 0.1.1-w5
# 退出码：0 = 成功；2 = 缺构建产物。

[CmdletBinding()]
param(
    [string]$Version = '0.1.0-w5',
    [string]$OutDir = ''
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $repoRoot 'packaging\dist' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$binDir = Join-Path $repoRoot 'build\win_media'
# FFI DLL 是桌面壳 LoadLibrary 的依赖，必须与 CLI 一起进包。
$required = @('nycdesk_peer.exe', 'nycdesk_host.exe', 'nycdesk_client.exe', 'nycdesk_ffi.dll')
foreach ($name in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $binDir $name))) {
        Write-Host ("FAIL: 缺少 {0}（在仓库根执行 bash tools/build/build_win_media.sh 生成 build/win_media 下的产物）" -f $name)
        exit 2
    }
}

$packageName = 'nycdesk-' + $Version + '-win-x64-portable'
$stage = Join-Path $OutDir $packageName
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

foreach ($name in $required) {
    Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $stage $name)
}
Copy-Item -LiteralPath (Join-Path $repoRoot 'README.md') -Destination (Join-Path $stage 'README.md')
$docsDir = Join-Path $stage 'docs'
New-Item -ItemType Directory -Force -Path $docsDir | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'docs\contracts.md') -Destination (Join-Path $docsDir 'contracts.md')

# 桌面壳（Flutter Windows runner）：整目录收进 desktop/，解压后可直接双击 GUI。
# 没构建桌面壳时只打 CLI（不阻塞既有 W5.3 门禁）。
$desktopSrc = Join-Path $repoRoot 'apps\desktop_ui\build\windows\x64\runner'
$desktopConfig = $null
foreach ($config in @('Release', 'Profile', 'Debug')) {
    $candidate = Join-Path $desktopSrc $config
    if (Test-Path -LiteralPath (Join-Path $candidate 'nycdesk_desktop_ui.exe')) {
        $desktopConfig = $config
        break
    }
}
if ($null -ne $desktopConfig) {
    $desktopDest = Join-Path $stage 'desktop'
    New-Item -ItemType Directory -Force -Path $desktopDest | Out-Null
    $desktopFiles = Join-Path (Join-Path $desktopSrc $desktopConfig) '*'
    Copy-Item -Path $desktopFiles -Destination $desktopDest -Recurse -Force
    Write-Host ("desktop_bundle={0}" -f $desktopConfig)
} else {
    Write-Host 'note=未找到桌面壳构建产物，portable 仅含 CLI（先 flutter build windows）'
}

Set-Content -LiteralPath (Join-Path $stage 'VERSION') -Value $Version -Encoding ASCII

$manifest = New-Object System.Collections.Generic.List[string]
$manifest.Add('NYCDesk portable package')
$manifest.Add('version=' + $Version)
$manifest.Add('built_at=' + (Get-Date).ToString('o'))
$manifest.Add('')
foreach ($file in (Get-ChildItem -LiteralPath $stage -Recurse -File | Sort-Object FullName)) {
    $relative = $file.FullName.Substring($stage.Length + 1).Replace('\', '/')
    $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $manifest.Add(('{0}  {1}' -f $hash, $relative))
}
Set-Content -LiteralPath (Join-Path $stage 'MANIFEST.txt') -Value ($manifest -join "`n") -Encoding UTF8

$zipPath = Join-Path $OutDir ($packageName + '.zip')
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal

$zipHash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$sumsPath = Join-Path $OutDir 'SHA256SUMS.txt'
$sumLine = $zipHash + '  ' + (Split-Path -Leaf $zipPath)
if (Test-Path -LiteralPath $sumsPath) {
    Set-Content -LiteralPath $sumsPath -Value ($sumLine + "`n" + (Get-Content -LiteralPath $sumsPath -Raw)) -Encoding ASCII
} else {
    Set-Content -LiteralPath $sumsPath -Value $sumLine -Encoding ASCII
}

Write-Host ("portable_zip={0}" -f $zipPath)
Write-Host ("sha256={0}" -f $zipHash)
exit 0
