# NYCDesk Windows MSIX 包（未签名构建）。
# 安装仍需要受信任代码签名证书与 sideloading 策略；未签名 MSIX 不作为本轮真机验收交付物。
[CmdletBinding()]
param(
    [string]$Version = '',
    [string]$Publisher = 'CN=NYCDesk Dev',
    [string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrWhiteSpace($Version)) { $Version = (Get-Content -LiteralPath (Join-Path $repoRoot 'VERSION') -Raw).Trim() }
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $repoRoot 'packaging\dist' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$makeappx = Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\bin' -Recurse -Filter 'makeappx.exe' -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match '\\x64\\' } |
    Sort-Object { $_.Directory.Parent.Name } -Descending |
    Select-Object -First 1
if ($null -eq $makeappx) {
    Write-Host 'DEFERRED: 未找到 Windows SDK makeappx.exe。'
    exit 3
}

$binDir = Join-Path $repoRoot 'build\win_media'
foreach ($name in @('nycdesk_host.exe', 'nycdesk_client.exe', 'nycdesk_ffi.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $binDir $name))) {
        Write-Host ("FAIL: 缺少 {0}" -f $name)
        exit 2
    }
}
# 随包签发 CA（NYCD-431 增量）：MSIX 包里 exe/dll 同级必须有（1809 降级第 2 级来源）。
$bundledCa = Join-Path $repoRoot 'pki\deploy\signaling-ca.pem'
if (-not (Test-Path -LiteralPath $bundledCa)) {
    Write-Host 'FAIL: 缺少 pki\deploy\signaling-ca.pem（随包签发 CA 是交付必需物料，见 pki/deploy/README.md）'
    exit 2
}
$desktopSrc = Join-Path $repoRoot 'apps\desktop_ui\build\windows\x64\runner'
$desktopConfig = $null
foreach ($config in @('Release', 'Profile', 'Debug')) {
    $candidate = Join-Path $desktopSrc $config
    if (Test-Path -LiteralPath (Join-Path $candidate 'nycdesk_desktop_ui.exe')) { $desktopConfig = $config; break }
}
if ($null -eq $desktopConfig) {
    Write-Host 'FAIL: 缺少桌面 GUI 构建产物；MSIX 不允许只含 native CLI。'
    exit 2
}

$numeric = @([regex]::Matches($Version, '\d+') | ForEach-Object { $_.Value })
while ($numeric.Count -lt 4) { $numeric += '0' }
$appxVersion = ($numeric[0..3]) -join '.'
$stage = Join-Path $OutDir ('msix-stage-' + $Version)
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
$assets = Join-Path $stage 'Assets'
New-Item -ItemType Directory -Force -Path $assets | Out-Null
foreach ($name in @('nycdesk_host.exe', 'nycdesk_client.exe', 'nycdesk_ffi.dll')) {
    Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $stage $name)
}
Copy-Item -LiteralPath $bundledCa -Destination (Join-Path $stage 'signaling-ca.pem')
$desktopFiles = Join-Path (Join-Path $desktopSrc $desktopConfig) '*'
Copy-Item -Path $desktopFiles -Destination $stage -Recurse -Force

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
$manifestText = $manifestText.Replace('__VERSION__', $appxVersion).Replace('__PUBLISHER__', $Publisher)
Set-Content -LiteralPath (Join-Path $stage 'AppxManifest.xml') -Value $manifestText -Encoding UTF8

$msixPath = Join-Path $OutDir ('nycdesk-' + $Version + '-win-x64.msix')
if (Test-Path -LiteralPath $msixPath) { Remove-Item -LiteralPath $msixPath -Force }
& $makeappx.FullName pack /d $stage /p $msixPath /o
if ($LASTEXITCODE -ne 0) { Write-Host ("FAIL: makeappx 退出码 {0}" -f $LASTEXITCODE); exit 1 }
$hash = (Get-FileHash -LiteralPath $msixPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host ("msix={0}" -f $msixPath)
Write-Host ("sha256={0}" -f $hash)
Write-Host 'DEFERRED: 未签名 MSIX；需要受信任签名证书后才能作为常规安装包。'
exit 0
