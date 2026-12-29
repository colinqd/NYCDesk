# NYCDesk Windows portable 包（完整桌面 GUI + native runtime）。
# 仅负责收集已构建产物；不在此脚本中编译。验收构建必须传 -RequireDesktop。
#
# 体积压缩布局（便携包瘦身批，全部有 sha256/实测数据支撑）：
#   - 根目录不再拷 host/client/ffi/CA 的「独立运行形态」副本：桌面包里它们与 desktop/
#     内的同名文件逐字节相同（sha256 实证一致），白占 ~4.4MB 压缩前体积。桌面运行形态
#     的 host/ffi/CA 全都在 desktop/ 内，能力不变。legacy CLI-only（无桌面壳）时根副本
#     仍是唯一运行形态，照旧保留根目录布局。
#   - Go 信令工具（signaling-windows.exe / nycdesk-devcert.exe，解压 ~10.9MB）不进
#     portable 包，改随 nycdesk-<v>-win-x64-tools.zip 交付；包内 scripts/fetch-tools.ps1
#     负责安装，Start-NYCDesk-TestServer.ps1 发现缺工具时自动装一次。测试服务器能力不丢。
#   - 同一份 stage 额外产一份 .7z（LZMA2，py7zr 可用时）：比 zip 再小 ~2MB。Windows 10
#     与 1809 的资源管理器解不了 .7z，所以 zip 永远保留为兼容形态，.7z 是给能解它的
#     环境（Win11 23H2+ / 装 7-Zip）省流量的可选件；py7zr 缺席时 WARN 并只交 zip。
# 自检：-SelfTestSums（临时目录产出 SHA256SUMS.txt 并跑 sha256sum -c，不打包）。
[CmdletBinding()]
param(
    [string]$Version = '',
    [string]$OutDir = '',
    [switch]$RequireDesktop,
    [switch]$SelfTestSums
)

$ErrorActionPreference = 'Stop'

function Write-Sha256SumsFile {
    param([string]$Path, [string[]]$Lines)
    # 统一 LF（含末行）：Set-Content 在 Windows 上给末行补 CRLF、行间却是 LF，
    # sha256sum -c 会把末行的 \r 当成文件名的一部分（报 No such file）。
    $text = (($Lines -join "`n") + "`n")
    [System.IO.File]::WriteAllText($Path, $text, [System.Text.Encoding]::ASCII)
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -eq 0 -or $bytes[$bytes.Length - 1] -ne 10 -or [Array]::IndexOf($bytes, [byte]13) -ge 0) {
        throw "SHA256SUMS 行尾不是纯 LF：$Path"
    }
}

if ($SelfTestSums) {
    # 自检：临时目录造三份文件，用同一份写盘逻辑产出 SHA256SUMS.txt，再交给 sha256sum -c 验。
    $tmp = Join-Path ([System.IO.Path]::GetTempPath()) ('nycdesk-sums-selftest-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    $code = 1
    try {
        $names = @(
            'nycdesk-selftest-win-x64-portable.zip',
            'nycdesk-selftest-win-x64-portable.7z',
            'nycdesk-selftest-win-x64-tools.zip'
        )
        $lines = New-Object System.Collections.Generic.List[string]
        foreach ($name in $names) {
            $path = Join-Path $tmp $name
            [System.IO.File]::WriteAllText($path, ('selftest ' + $name + "`n"), [System.Text.Encoding]::ASCII)
            $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
            $lines.Add($hash + '  ' + $name)
        }
        $sumsPath = Join-Path $tmp 'SHA256SUMS.txt'
        Write-Sha256SumsFile -Path $sumsPath -Lines $lines
        $sha256sum = Get-Command sha256sum -ErrorAction SilentlyContinue
        if ($null -eq $sha256sum) {
            Write-Host 'FAIL: 找不到 sha256sum（Git Bash 的 coreutils），无法做 sha256sum -c 自检'
        } else {
            Push-Location $tmp
            try {
                $out = & $sha256sum.Source -c 'SHA256SUMS.txt' 2>&1
                $rc = $LASTEXITCODE
            } finally {
                Pop-Location
            }
            $out | ForEach-Object { Write-Host $_ }
            $okCount = @($out | Where-Object { $_ -match ': OK$' }).Count
            if ($rc -eq 0 -and $okCount -eq $names.Count) {
                Write-Host ("PASS: SHA256SUMS 自检 {0}/{0} OK（全 LF）" -f $names.Count)
                $code = 0
            } else {
                Write-Host ("FAIL: sha256sum -c 未全 OK（rc={0}，OK={1}/{2}）" -f $rc, $okCount, $names.Count)
            }
        }
    } finally {
        Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    }
    exit $code
}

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
# Go 工具仍必须在 build\win_media：它进 tools 包，不进 portable 包。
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
$hasDesktop = $null -ne $desktopConfig
if ($RequireDesktop -and -not $hasDesktop) {
    Write-Host 'FAIL: 缺少 nycdesk_desktop_ui.exe；验收包禁止退化为 CLI-only。'
    exit 2
}

if (-not $hasDesktop) {
    # legacy CLI-only 包：根目录 exes/CA 是唯一运行形态，保留旧布局。
    Write-Host 'DEFERRED: 未找到 Flutter Windows 桌面壳；本包不具备桌面 GUI 验收条件。'
    foreach ($name in $nativeRequired) {
        Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $stage $name)
    }
    Copy-Item -LiteralPath $bundledCa -Destination (Join-Path $stage 'signaling-ca.pem')
} else {
    # 桌面包：host/ffi/client/CA 全在 desktop/（exe 旁）里，根目录不再重复拷贝。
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

Copy-Item -LiteralPath (Join-Path $repoRoot 'packaging\windows\Start-NYCDesk-TestServer.ps1') -Destination (Join-Path $stage 'Start-NYCDesk-TestServer.ps1')
$scriptsDir = Join-Path $stage 'scripts'
New-Item -ItemType Directory -Force -Path $scriptsDir | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'packaging\windows\fetch-tools.ps1') -Destination (Join-Path $scriptsDir 'fetch-tools.ps1')
Copy-Item -LiteralPath (Join-Path $repoRoot 'README.md') -Destination (Join-Path $stage 'README.md')
$docsDir = Join-Path $stage 'docs'
New-Item -ItemType Directory -Force -Path $docsDir | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'docs\contracts.md') -Destination (Join-Path $docsDir 'contracts.md')
$acceptanceDoc = Join-Path $repoRoot 'DOC\plan\NYCDesk-实机验收清单-2026-12-15.md'
if (Test-Path -LiteralPath $acceptanceDoc) {
    Copy-Item -LiteralPath $acceptanceDoc -Destination (Join-Path $docsDir 'DEVICE-ACCEPTANCE.md')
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

# tools 包：zip 内布局保持 tools\*，fetch-tools.ps1 把它解到 portable 包根即恢复 tools\。
$toolsStageName = 'nycdesk-' + $Version + '-win-x64-tools'
$toolsStage = Join-Path $OutDir $toolsStageName
if (Test-Path -LiteralPath $toolsStage) { Remove-Item -LiteralPath $toolsStage -Recurse -Force }
$toolsBin = Join-Path $toolsStage 'tools'
New-Item -ItemType Directory -Force -Path $toolsBin | Out-Null
foreach ($name in $toolRequired) {
    Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $toolsBin $name)
}

$zipPath = Join-Path $OutDir ($packageName + '.zip')
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal

# .7z（LZMA2 固实）尽力而为：py7zr 缺席时跳过并 WARN，zip 仍是完整交付物。
$sevenPath = Join-Path $OutDir ($packageName + '.7z')
if (Test-Path -LiteralPath $sevenPath) { Remove-Item -LiteralPath $sevenPath -Force }
$py = Get-Command python -ErrorAction SilentlyContinue
$made7z = $false
if ($null -eq $py) {
    Write-Host 'WARN: 找不到 python，跳过 .7z（zip 仍是交付物）'
} else {
    & $py.Source (Join-Path $PSScriptRoot 'make_7z.py') $stage $sevenPath
    if ($LASTEXITCODE -eq 0) {
        $made7z = $true
    } else {
        if (Test-Path -LiteralPath $sevenPath) { Remove-Item -LiteralPath $sevenPath -Force }
        Write-Host ("WARN: .7z 未生成（make_7z.py 退出码 {0}），zip 仍是交付物" -f $LASTEXITCODE)
    }
}

$toolsZipPath = Join-Path $OutDir ($toolsStageName + '.zip')
if (Test-Path -LiteralPath $toolsZipPath) { Remove-Item -LiteralPath $toolsZipPath -Force }
Compress-Archive -Path (Join-Path $toolsStage '*') -DestinationPath $toolsZipPath -CompressionLevel Optimal

$sums = New-Object System.Collections.Generic.List[string]
foreach ($artifact in @($zipPath, $toolsZipPath) + @($(if ($made7z) { $sevenPath } else { $null }))) {
    if ($null -eq $artifact) { continue }
    $hash = (Get-FileHash -LiteralPath $artifact -Algorithm SHA256).Hash.ToLowerInvariant()
    $sums.Add($hash + '  ' + (Split-Path -Leaf $artifact))
}
$sumsPath = Join-Path $OutDir 'SHA256SUMS.txt'
Write-Sha256SumsFile -Path $sumsPath -Lines $sums
Write-Host ("portable_zip={0}" -f $zipPath)
if ($made7z) { Write-Host ("portable_7z={0}" -f $sevenPath) }
Write-Host ("tools_zip={0}" -f $toolsZipPath)
Write-Host ("sha256={0}" -f ((Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()))
exit 0
