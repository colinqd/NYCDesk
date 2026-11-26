# W5.3：Windows MSIX 包（未签名构建）。
#
# 依赖 Windows SDK 的 makeappx.exe（本机 10.0.26100.0 已验证存在）。
# 产物是**未签名** MSIX：可以证明清单/布局可打包；安装需要受信任证书与 sideloading 策略，
# 本环境无代码签名证书、也无管理员安装窗口 → 安装证据标 DEFERRED（见 docs/release.md）。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-msix.ps1
# 退出码：0 = 已构建；2 = 缺产物/缺 PNG 生成能力；3 = DEFERRED（无 makeappx）。

[CmdletBinding()]
param(
    [string]$Version = '0.1.0-w5',
    [string]$Publisher = 'CN=NYCDesk Dev',
    [string]$OutDir = ''
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $repoRoot 'packaging\dist' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$makeappx = Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\bin' -Recurse -Filter 'makeappx.exe' -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match '\\x64\\' } |
    Sort-Object { $_.Directory.Parent.Name } -Descending |
    Select-Object -First 1
if ($null -eq $makeappx) {
    Write-Host 'DEFERRED: 未找到 Windows SDK makeappx.exe（安装 Windows SDK 后可构建 MSIX）'
    exit 3
}

$binDir = Join-Path $repoRoot 'build\win_media'
foreach ($name in @('nycdesk_peer.exe', 'nycdesk_host.exe', 'nycdesk_client.exe', 'nycdesk_ffi.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $binDir $name))) {
        Write-Host ("FAIL: 缺少 {0}（在仓库根执行 bash tools/build/build_win_media.sh 生成 build/win_media 下的产物）" -f $name)
        exit 2
    }
}

# MSIX 的 Identity Version 必须是四段数字；把 '0.1.0-w5' 归一成 '0.1.0.0'。
$numeric = @([regex]::Matches($Version, '\d+') | ForEach-Object { $_.Value })
while ($numeric.Count -lt 4) { $numeric += '0' }
$appxVersion = ($numeric[0..3]) -join '.'

$stage = Join-Path $OutDir ('msix-stage-' + $Version)
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
$assets = Join-Path $stage 'Assets'
New-Item -ItemType Directory -Force -Path $assets | Out-Null
foreach ($name in @('nycdesk_peer.exe', 'nycdesk_host.exe', 'nycdesk_client.exe', 'nycdesk_ffi.dll')) {
    Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $stage $name)
}

# 桌面壳：有构建产物就一起进 MSIX，并在清单里注册第二个 Application。
$desktopSrc = Join-Path $repoRoot 'apps\desktop_ui\build\windows\x64\runner'
$desktopConfig = $null
foreach ($config in @('Release', 'Profile', 'Debug')) {
    $candidate = Join-Path $desktopSrc $config
    if (Test-Path -LiteralPath (Join-Path $candidate 'nycdesk_desktop_ui.exe')) {
        $desktopConfig = $config
        break
    }
}
$desktopApplication = ''
if ($null -ne $desktopConfig) {
    $desktopFiles = Join-Path (Join-Path $desktopSrc $desktopConfig) '*'
    Copy-Item -Path $desktopFiles -Destination $stage -Recurse -Force
    $desktopApplication = '<Application Id="Desktop" Executable="nycdesk_desktop_ui.exe" EntryPoint="Windows.FullTrustApplication"><uap:VisualElements DisplayName="NYCDesk Desktop" Description="NYCDesk desktop controller" BackgroundColor="transparent" Square150x150Logo="Assets\Square150x150Logo.png" Square44x44Logo="Assets\Square44x44Logo.png" /></Application>'
    Write-Host ("desktop_bundle={0}" -f $desktopConfig)
} else {
    Write-Host 'note=未找到桌面壳构建产物，MSIX 仅含 CLI（先 flutter build windows）'
}

# 用 System.Drawing 生成真实尺寸的占位图（1x1 过不了清单布局校验之外的任何人工检查）。
Add-Type -AssemblyName System.Drawing
function New-PlaceholderPng([int]$Size, [string]$Path) {
    $bitmap = New-Object System.Drawing.Bitmap $Size, $Size
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.Clear([System.Drawing.Color]::FromArgb(255, 24, 32, 48))
    $graphics.Dispose()
    $bitmap.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
}
New-PlaceholderPng 50 (Join-Path $assets 'StoreLogo.png')
New-PlaceholderPng 150 (Join-Path $assets 'Square150x150Logo.png')
New-PlaceholderPng 44 (Join-Path $assets 'Square44x44Logo.png')

$manifestPath = Join-Path $repoRoot 'packaging\windows\msix\AppxManifest.xml'
$manifestText = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8
$manifestText = $manifestText.Replace('__VERSION__', $appxVersion).Replace('__PUBLISHER__', $Publisher).Replace('__DESKTOP_APPLICATION__', $desktopApplication)
Set-Content -LiteralPath (Join-Path $stage 'AppxManifest.xml') -Value $manifestText -Encoding UTF8

$msixPath = Join-Path $OutDir ('nycdesk-' + $Version + '-win-x64.msix')
if (Test-Path -LiteralPath $msixPath) { Remove-Item -LiteralPath $msixPath -Force }
& $makeappx.FullName pack /d $stage /p $msixPath /o
$rc = $LASTEXITCODE
if ($rc -ne 0) {
    Write-Host ("FAIL: makeappx 退出码 {0}" -f $rc)
    exit 1
}
$hash = (Get-FileHash -LiteralPath $msixPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host ("msix={0}" -f $msixPath)
Write-Host ("sha256={0}" -f $hash)
Write-Host 'note=未签名：安装需受信任证书与 sideloading 策略（安装证据 DEFERRED）'
exit 0
