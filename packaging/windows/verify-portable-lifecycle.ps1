# Windows portable 安装 / 升级 / 回滚 / 卸载证据。
# 此验证针对当前真实交付结构（Flutter GUI + host/client/FFI），不再调用已不存在的 nycdesk_peer.exe。
[CmdletBinding()]
param(
    [string]$VersionA = '0.6.2',
    [string]$VersionB = '0.6.3',
    [string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $repoRoot 'packaging\dist' }
$OutDir = [System.IO.Path]::GetFullPath($OutDir)
$evidenceDir = Join-Path $repoRoot 'packaging\evidence\portable-lifecycle'
New-Item -ItemType Directory -Force -Path $evidenceDir | Out-Null
$builder = Join-Path $repoRoot 'packaging\windows\build-portable.ps1'

function Invoke-Builder([string]$Version) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $builder -Version $Version -OutDir $OutDir -RequireDesktop
    if ($LASTEXITCODE -ne 0) { throw "portable build failed for $Version (exit $LASTEXITCODE)" }
}
foreach ($version in @($VersionA, $VersionB)) { Invoke-Builder $version }

$zipA = Join-Path $OutDir ('nycdesk-' + $VersionA + '-win-x64-portable.zip')
$zipB = Join-Path $OutDir ('nycdesk-' + $VersionB + '-win-x64-portable.zip')
$installDir = Join-Path $OutDir '_lifecycle-install'
$results = New-Object System.Collections.Generic.List[object]
function Add-Result([string]$Step, [bool]$Ok, [string]$Detail) {
    [void]$results.Add([ordered]@{ step = $Step; ok = $Ok; detail = $Detail })
    Write-Host ("[{0}] {1}: {2}" -f $(if ($Ok) { 'PASS' } else { 'FAIL' }), $Step, $Detail)
}
function Get-InstalledVersion([string]$Dir) {
    $file = Join-Path $Dir 'VERSION'
    if (-not (Test-Path -LiteralPath $file)) { return $null }
    return (Get-Content -LiteralPath $file -Raw).Trim()
}
function Test-PortableBundle([string]$Dir) {
    $required = @(
        'desktop/nycdesk_desktop_ui.exe',
        'desktop/nycdesk_host.exe',
        'desktop/nycdesk_ffi.dll',
        'desktop/signaling-ca.pem',
        'nycdesk_host.exe',
        'nycdesk_client.exe',
        'nycdesk_ffi.dll',
        'signaling-ca.pem',
        'docs/DEVICE-ACCEPTANCE.md',
        'Start-NYCDesk-TestServer.ps1',
        'tools/signaling-windows.exe',
        'tools/nycdesk-devcert.exe'
    )
    foreach ($relative in $required) {
        $path = Join-Path $Dir ($relative -replace '/', '\')
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
            return @{ ok = $false; detail = "missing=$relative" }
        }
    }
    $manifestPath = Join-Path $Dir 'MANIFEST.txt'
    if (-not (Test-Path -LiteralPath $manifestPath)) { return @{ ok = $false; detail = 'missing=MANIFEST.txt' } }
    $checked = 0
    foreach ($line in Get-Content -LiteralPath $manifestPath) {
        if ($line -match '^([0-9a-f]{64})  (.+)$') {
            $expected = $Matches[1]
            $relative = $Matches[2]
            $path = Join-Path $Dir ($relative -replace '/', '\')
            if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return @{ ok = $false; detail = "manifest_missing=$relative" } }
            $actual = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actual -ne $expected) { return @{ ok = $false; detail = "hash_mismatch=$relative" } }
            $checked++
        }
    }
    if ($checked -lt 9) { return @{ ok = $false; detail = "manifest_entries=$checked" } }
    return @{ ok = $true; detail = "required_files=12 manifest_hashes=$checked" }
}
function Expand-Package([string]$Zip, [string]$Dir, [bool]$Fresh) {
    if ($Fresh -and (Test-Path -LiteralPath $Dir)) { Remove-Item -LiteralPath $Dir -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $Dir | Out-Null
    Expand-Archive -LiteralPath $Zip -DestinationPath $Dir -Force
}

# 1. install
Expand-Package $zipA $installDir $true
$v = Get-InstalledVersion $installDir; $check = Test-PortableBundle $installDir
Add-Result 'install' (($v -eq $VersionA) -and $check.ok) ("version=$v $($check.detail)")
# 2. upgrade
Expand-Package $zipB $installDir $false
$v = Get-InstalledVersion $installDir; $check = Test-PortableBundle $installDir
Add-Result 'upgrade' (($v -eq $VersionB) -and $check.ok) ("version=$v $($check.detail)")
# 3. rollback
Expand-Package $zipA $installDir $false
$v = Get-InstalledVersion $installDir; $check = Test-PortableBundle $installDir
Add-Result 'rollback' (($v -eq $VersionA) -and $check.ok) ("version=$v $($check.detail)")
# 4. uninstall
if (Test-Path -LiteralPath $installDir) { Remove-Item -LiteralPath $installDir -Recurse -Force }
Add-Result 'uninstall' (-not (Test-Path -LiteralPath $installDir)) ("dir_exists=" + (Test-Path -LiteralPath $installDir))

$failures = @($results | Where-Object { -not $_.ok })
$summary = [ordered]@{
    channel='portable'; version_a=$VersionA; version_b=$VersionB; install_dir=$installDir
    zip_a_sha256=(Get-FileHash -LiteralPath $zipA -Algorithm SHA256).Hash.ToLowerInvariant()
    zip_b_sha256=(Get-FileHash -LiteralPath $zipB -Algorithm SHA256).Hash.ToLowerInvariant()
    steps=$results.ToArray(); status=$(if ($failures.Count -eq 0) { 'PASS' } else { 'FAIL' })
    generated_at=(Get-Date).ToString('o')
}
($summary | ConvertTo-Json -Depth 5) | Set-Content -LiteralPath (Join-Path $evidenceDir 'portable-lifecycle.json') -Encoding UTF8
if ($failures.Count -eq 0) { Write-Host 'RESULT: ALL PASS（4 steps）'; exit 0 }
Write-Host ("RESULT: {0} FAILED" -f $failures.Count)
exit 1
