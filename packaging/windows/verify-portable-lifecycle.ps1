# Windows portable 安装 / 升级 / 工具安装 / 回环冒烟 / 回滚 / 卸载证据。
# 针对当前交付结构：桌面壳 + host/ffi/CA 都在 desktop\ 内（根目录无重复副本），
# 信令工具随独立 tools zip 交付，由包内 scripts/fetch-tools.ps1 安装。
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
$toolsZipB = Join-Path $OutDir ('nycdesk-' + $VersionB + '-win-x64-tools.zip')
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
    # 桌面包判据：桌面运行形态齐全 + 验收文档 + 启动脚本 + 工具安装脚本。
    # 根目录 host/client/ffi/CA 副本已删（与 desktop\ 内文件逐字节相同）；tools\ 由
    # fetch 步骤负责，不在安装时判。
    $required = @(
        'desktop/nycdesk_desktop_ui.exe',
        'desktop/nycdesk_host.exe',
        'desktop/nycdesk_ffi.dll',
        'desktop/signaling-ca.pem',
        'docs/DEVICE-ACCEPTANCE.md',
        'Start-NYCDesk-TestServer.ps1',
        'scripts/fetch-tools.ps1'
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
    if ($checked -lt 15) { return @{ ok = $false; detail = "manifest_entries=$checked" } }
    return @{ ok = $true; detail = "required_files=7 manifest_hashes=$checked" }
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
# 3. tools-fetch：信令工具不随包，从随批 tools zip 装进包根 tools\
$toolsOk = $false
$toolsDetail = ''
try {
    if (-not (Test-Path -LiteralPath $toolsZipB -PathType Leaf)) { throw "missing_tools_zip=$(Split-Path -Leaf $toolsZipB)" }
    $fetch = Join-Path $installDir 'scripts\fetch-tools.ps1'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $fetch -FromZip $toolsZipB -PackageRoot $installDir
    if ($LASTEXITCODE -ne 0) { throw "fetch-tools exit=$LASTEXITCODE" }
    foreach ($exe in @('signaling-windows.exe', 'nycdesk-devcert.exe')) {
        if (-not (Test-Path -LiteralPath (Join-Path $installDir ('tools\' + $exe)) -PathType Leaf)) { throw "missing=$exe" }
    }
    $toolsOk = $true
    $toolsDetail = 'from=' + (Split-Path -Leaf $toolsZipB)
} catch {
    $toolsDetail = $_.Exception.Message
}
Add-Result 'tools-fetch' $toolsOk $toolsDetail
# 4. tools-smoke：回环口起测试服务器（不暴露局域网、不触发防火墙弹窗），验「能起」后收工。
$smokeOk = $false
$smokeDetail = ''
$smokeData = Join-Path ([System.IO.Path]::GetTempPath()) ('NYCDesk-portable-smoke-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$smokePort = 0
for ($p = 39417; $p -lt 39427; $p++) {
    $busy = Get-NetTCPConnection -LocalPort $p -State Listen -ErrorAction SilentlyContinue
    if ($null -eq $busy) { $smokePort = $p; break }
}
if ($smokePort -eq 0) {
    $smokeDetail = 'no free port in 39417-39426'
} else {
    $startScript = Join-Path $installDir 'Start-NYCDesk-TestServer.ps1'
    $wrapper = Start-Process powershell -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $startScript,
        '-BindLoopback', '-Port', "$smokePort", '-DataRoot', $smokeData
    ) -PassThru -WindowStyle Hidden
    try {
        $deadline = (Get-Date).AddSeconds(60)
        $listening = $false
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 500
            $client = New-Object System.Net.Sockets.TcpClient
            try {
                if ($client.ConnectAsync('127.0.0.1', $smokePort).Wait(300)) { $listening = $true }
            } catch { }
            finally { $client.Dispose() }
            if ($listening -or $wrapper.HasExited) { break }
        }
        $connInfo = Join-Path $smokeData 'SERVER-CONNECTION.txt'
        $pinOk = $false
        if ($listening -and (Test-Path -LiteralPath $connInfo)) {
            $txt = Get-Content -LiteralPath $connInfo -Raw
            $pinOk = (($txt -match ('address=127\.0\.0\.1:' + $smokePort)) -and ($txt -match 'ca_pin=[0-9a-fA-F]{64}'))
        }
        $smokeOk = $listening -and $pinOk
        $smokeDetail = "port=$smokePort listening=$listening connection_info=$(Test-Path -LiteralPath $connInfo) pin_format=$pinOk"
        if (-not $smokeOk) { $smokeDetail += " wrapperExited=$($wrapper.HasExited)" }
    } finally {
        # 收工：只杀自己这次冒烟拉起的进程（按 DataRoot 匹配命令行，不按名字扫别人），
        # 然后确认端口释放、临时证书目录删除。
        Get-CimInstance Win32_Process -Filter "Name='signaling-windows.exe'" -ErrorAction SilentlyContinue |
            Where-Object { $_.CommandLine -like ("*" + $smokeData + "*") } |
            ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
        if (-not $wrapper.HasExited) { Stop-Process -Id $wrapper.Id -Force -ErrorAction SilentlyContinue }
        $freed = $false
        for ($i = 0; $i -lt 20; $i++) {
            Start-Sleep -Milliseconds 300
            $busy = Get-NetTCPConnection -LocalPort $smokePort -State Listen -ErrorAction SilentlyContinue
            if ($null -eq $busy) { $freed = $true; break }
        }
        if (-not $freed) { $smokeDetail += ' PORT_NOT_FREED'; $smokeOk = $false }
        if (Test-Path -LiteralPath $smokeData) { Remove-Item -LiteralPath $smokeData -Recurse -Force -ErrorAction SilentlyContinue }
    }
}
Add-Result 'tools-smoke' $smokeOk $smokeDetail
# 5. rollback（回滚会重新解 zipA，连冒烟改过的 desktop\signaling.json 一起覆盖回去）
Expand-Package $zipA $installDir $false
$v = Get-InstalledVersion $installDir; $check = Test-PortableBundle $installDir
Add-Result 'rollback' (($v -eq $VersionA) -and $check.ok) ("version=$v $($check.detail)")
# 6. uninstall
if (Test-Path -LiteralPath $installDir) { Remove-Item -LiteralPath $installDir -Recurse -Force }
Add-Result 'uninstall' (-not (Test-Path -LiteralPath $installDir)) ("dir_exists=" + (Test-Path -LiteralPath $installDir))

$failures = @($results | Where-Object { -not $_.ok })
$summary = [ordered]@{
    channel='portable'; version_a=$VersionA; version_b=$VersionB; install_dir=$installDir
    zip_a_sha256=(Get-FileHash -LiteralPath $zipA -Algorithm SHA256).Hash.ToLowerInvariant()
    zip_b_sha256=(Get-FileHash -LiteralPath $zipB -Algorithm SHA256).Hash.ToLowerInvariant()
    tools_zip_b_sha256=(Get-FileHash -LiteralPath $toolsZipB -Algorithm SHA256).Hash.ToLowerInvariant()
    steps=$results.ToArray(); status=$(if ($failures.Count -eq 0) { 'PASS' } else { 'FAIL' })
    generated_at=(Get-Date).ToString('o')
}
($summary | ConvertTo-Json -Depth 5) | Set-Content -LiteralPath (Join-Path $evidenceDir 'portable-lifecycle.json') -Encoding UTF8
if ($failures.Count -eq 0) { Write-Host 'RESULT: ALL PASS（6 steps）'; exit 0 }
Write-Host ("RESULT: {0} FAILED" -f $failures.Count)
exit 1
