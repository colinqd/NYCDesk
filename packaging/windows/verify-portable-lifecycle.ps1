# W5.3：portable 渠道的「安装 / 升级 / 回滚 / 卸载」四项证据。
#
# portable 的语义就是「解压即装、删目录即卸」：
#   install   = 解压 vA 到安装目录，VERSION 与包一致，peer --help 可运行
#   upgrade   = 用 vB 覆盖安装目录，VERSION 变成 vB，仍可运行
#   rollback  = 用 vA 覆盖回去，VERSION 回到 vA，仍可运行
#   uninstall = 删除目录，确认不存在
#
# 每一步都跑一次 nycdesk_peer.exe --help（退出码 0），证明包里的二进制没有缺依赖。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/verify-portable-lifecycle.ps1
# 退出码：0 = 四步全 PASS；1 = 有失败；2 = 前置失败。

[CmdletBinding()]
param(
    [string]$VersionA = '0.1.0-w5',
    [string]$VersionB = '0.1.1-w5',
    [string]$OutDir = ''
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $repoRoot 'packaging\dist' }
$evidenceDir = Join-Path $repoRoot 'packaging\evidence\20261125'
New-Item -ItemType Directory -Force -Path $evidenceDir | Out-Null

$builder = Join-Path $repoRoot 'packaging\windows\build-portable.ps1'
function Invoke-Native([string]$Exe, [string[]]$Arguments) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = & $Exe @Arguments 2>&1 | Out-String
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
    return [ordered]@{ rc = $rc; text = $text }
}

# 先构建两个版本（同一份二进制、不同 VERSION，用于演示覆盖升级/回滚）。
foreach ($version in @($VersionA, $VersionB)) {
    $build = Invoke-Native 'powershell' @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $builder, '-Version', $version)
    Write-Host $build.text
    if ($build.rc -ne 0) {
        Write-Host ("FAIL: 构建 portable {0} 失败 rc={1}" -f $version, $build.rc)
        exit 2
    }
}

$zipA = Join-Path $OutDir ('nycdesk-' + $VersionA + '-win-x64-portable.zip')
$zipB = Join-Path $OutDir ('nycdesk-' + $VersionB + '-win-x64-portable.zip')
$installDir = Join-Path $OutDir '_lifecycle-install'

$results = New-Object System.Collections.Generic.List[object]
function Add-Result([string]$Step, [bool]$Ok, [string]$Detail) {
    [void]$results.Add([ordered]@{ step = $Step; ok = $Ok; detail = $Detail })
    $status = 'PASS'
    if (-not $Ok) { $status = 'FAIL' }
    Write-Host ("[{0}] {1}: {2}" -f $status, $Step, $Detail)
}

function Get-InstalledVersion([string]$Dir) {
    $file = Join-Path $Dir 'VERSION'
    if (-not (Test-Path -LiteralPath $file)) { return $null }
    return (Get-Content -LiteralPath $file -Raw).Trim()
}

function Test-PeerRuns([string]$Dir) {
    $peer = Join-Path $Dir 'nycdesk_peer.exe'
    if (-not (Test-Path -LiteralPath $peer)) { return @{ ok = $false; detail = '缺少 nycdesk_peer.exe' } }
    $run = Invoke-Native $peer @('--help')
    $ok = ($run.rc -eq 0 -and $run.text -match '--both')
    return @{ ok = $ok; detail = ('rc=' + $run.rc + ' usage=' + [bool]($run.text -match '--both')) }
}

function Expand-Package([string]$Zip, [string]$Dir) {
    if (Test-Path -LiteralPath $Dir) { Remove-Item -LiteralPath $Dir -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $Dir | Out-Null
    Expand-Archive -LiteralPath $Zip -DestinationPath $Dir -Force
}

# 1) install
Expand-Package $zipA $installDir
$v = Get-InstalledVersion $installDir
$runs = Test-PeerRuns $installDir
Add-Result 'install' (($v -eq $VersionA) -and $runs.ok) ("version=" + $v + " peer=" + $runs.detail)

# 2) upgrade（覆盖解压到同一目录）
Expand-Archive -LiteralPath $zipB -DestinationPath $installDir -Force
$v = Get-InstalledVersion $installDir
$runs = Test-PeerRuns $installDir
Add-Result 'upgrade' (($v -eq $VersionB) -and $runs.ok) ("version=" + $v + " peer=" + $runs.detail)

# 3) rollback（把上一版覆盖回去）
Expand-Archive -LiteralPath $zipA -DestinationPath $installDir -Force
$v = Get-InstalledVersion $installDir
$runs = Test-PeerRuns $installDir
Add-Result 'rollback' (($v -eq $VersionA) -and $runs.ok) ("version=" + $v + " peer=" + $runs.detail)

# 4) uninstall
if (Test-Path -LiteralPath $installDir) { Remove-Item -LiteralPath $installDir -Recurse -Force }
Add-Result 'uninstall' (-not (Test-Path -LiteralPath $installDir)) ("dir_exists=" + (Test-Path -LiteralPath $installDir))

$failures = @($results | Where-Object { -not $_.ok })
$summary = [ordered]@{
    channel      = 'portable'
    version_a    = $VersionA
    version_b    = $VersionB
    install_dir  = $installDir
    zip_a_sha256 = (Get-FileHash -LiteralPath $zipA -Algorithm SHA256).Hash.ToLowerInvariant()
    zip_b_sha256 = (Get-FileHash -LiteralPath $zipB -Algorithm SHA256).Hash.ToLowerInvariant()
    steps        = $results.ToArray()
    status       = $(if ($failures.Count -eq 0) { 'PASS' } else { 'FAIL' })
    generated_at = (Get-Date).ToString('o')
}
($summary | ConvertTo-Json -Depth 5) | Set-Content -LiteralPath (Join-Path $evidenceDir 'portable-lifecycle.json') -Encoding UTF8

Write-Host ''
if ($failures.Count -eq 0) {
    Write-Host ("RESULT: ALL PASS（4 步，证据 {0}）" -f (Join-Path $evidenceDir 'portable-lifecycle.json'))
    exit 0
}
Write-Host ("RESULT: {0} FAILED" -f $failures.Count)
exit 1
