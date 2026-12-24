# W5.3：Android APK 打包入口。
#
# 现状（如实）：
#   * debug 变体可以本地构建（复用 apps/android 已缓存的依赖），产物用 debug key 签名；
#   * release 变体的签名配置由 `app/build.gradle.kts` 从环境变量 `NYCDESK_KEYSTORE_PROPERTIES`
#     指向的 properties 文件读取（storeFile/storePassword/keyAlias/keyPassword）。
#     本脚本把 -Keystore/-StorePass/-KeyAlias/-KeyPass 写成临时 properties 文件并设该环境变量，
#     跑完在 finally 里恢复环境变量并删掉临时文件；没有 -Keystore 时以 DEFERRED 退出，
#     其余参数不全或 keystore 文件不存在时以前置失败（2）退出，不伪造「已签名 APK」。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File packaging/android/build-apk.ps1
#   powershell ... -Variant release -Keystore C:\path\release.jks -StorePass *** -KeyAlias nycdesk -KeyPass ***
# 退出码：0 = 已产出；1 = 构建失败；2 = 前置失败；3 = DEFERRED。

[CmdletBinding()]
param(
    [ValidateSet('debug', 'release')]
    [string]$Variant = 'debug',
    [string]$Keystore = '',
    [string]$StorePass = '',
    [string]$KeyAlias = '',
    [string]$KeyPass = ''
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$androidRoot = Join-Path $repoRoot 'apps\android'
$gradlew = Join-Path $androidRoot 'gradlew.bat'
$dist = Join-Path $repoRoot 'packaging\dist\android'
New-Item -ItemType Directory -Force -Path $dist | Out-Null

if (-not (Test-Path -LiteralPath $gradlew)) {
    Write-Host 'FAIL: 缺少 apps/android/gradlew.bat'
    exit 2
}

if ($Variant -eq 'release' -and [string]::IsNullOrWhiteSpace($Keystore)) {
    Write-Host 'DEFERRED: release 签名需要 -Keystore/-StorePass/-KeyAlias/-KeyPass（Gradle 从 NYCDESK_KEYSTORE_PROPERTIES 读）'
    Write-Host '解锁条件：提供 release keystore 与口令后重跑'
    exit 3
}

# Java Properties 的转义规则：反斜杠是转义符、行首空白会被吞、非 ASCII 要写成 \uXXXX
# （Gradle 用 Properties.load(InputStream) 按 ISO-8859-1 读，直接写 UTF-8 会乱码）。
function ConvertTo-JavaPropertiesValue([string]$Value) {
    $escaped = $Value.Replace('\', '\\')
    $escaped = $escaped.Replace("`t", '\t').Replace("`n", '\n').Replace("`r", '\r')
    if ($escaped.StartsWith(' ')) { $escaped = '\' + $escaped }
    $builder = New-Object System.Text.StringBuilder
    foreach ($ch in $escaped.ToCharArray()) {
        if ([int]$ch -lt 0x20 -or [int]$ch -gt 0x7e) {
            [void]$builder.Append(('\u{0:x4}' -f [int]$ch))
        } else {
            [void]$builder.Append($ch)
        }
    }
    return $builder.ToString()
}

$task = ':app:assembleDebug'
if ($Variant -eq 'release') { $task = ':app:assembleRelease' }

$arguments = @($task, '--no-daemon')
$savedEnv = @{}
$tempProps = $null
if ($Variant -eq 'release') {
    if ([string]::IsNullOrWhiteSpace($StorePass) -or [string]::IsNullOrWhiteSpace($KeyAlias) -or [string]::IsNullOrWhiteSpace($KeyPass)) {
        Write-Host 'FAIL: release 签名需要 -Keystore/-StorePass/-KeyAlias/-KeyPass 四个参数齐全'
        exit 2
    }
    $keystorePath = $Keystore
    if (-not [System.IO.Path]::IsPathRooted($keystorePath)) {
        $keystorePath = Join-Path (Get-Location).Path $keystorePath
    }
    $keystorePath = [System.IO.Path]::GetFullPath($keystorePath)
    if (-not (Test-Path -LiteralPath $keystorePath -PathType Leaf)) {
        Write-Host ("FAIL: 找不到 keystore 文件：{0}" -f $keystorePath)
        exit 2
    }

    # Gradle 只认 NYCDESK_KEYSTORE_PROPERTIES 指向的 properties 文件（app/build.gradle.kts），
    # 不读 -Pnycdesk.*；口令写进临时文件而不是命令行，避免进程列表/日志带出。
    # properties 里的相对路径按文件所在目录解析，所以 storeFile 写绝对路径。
    $tempProps = Join-Path ([System.IO.Path]::GetTempPath()) ("nycdesk-keystore-" + [guid]::NewGuid().ToString('N') + ".properties")
    $propsText = @(
        ("storeFile=" + (ConvertTo-JavaPropertiesValue $keystorePath))
        ("storePassword=" + (ConvertTo-JavaPropertiesValue $StorePass))
        ("keyAlias=" + (ConvertTo-JavaPropertiesValue $KeyAlias))
        ("keyPassword=" + (ConvertTo-JavaPropertiesValue $KeyPass))
    ) -join "`n"
    [System.IO.File]::WriteAllText($tempProps, $propsText + "`n", [System.Text.Encoding]::ASCII)

    $savedEnv['NYCDESK_KEYSTORE_PROPERTIES'] = [Environment]::GetEnvironmentVariable('NYCDESK_KEYSTORE_PROPERTIES', 'Process')
    [Environment]::SetEnvironmentVariable('NYCDESK_KEYSTORE_PROPERTIES', $tempProps, 'Process')
}

Write-Host ("== gradle {0}" -f $task)
Push-Location $androidRoot
try {
    & $gradlew @arguments
    $rc = $LASTEXITCODE
} finally {
    Pop-Location
    foreach ($name in $savedEnv.Keys) {
        [Environment]::SetEnvironmentVariable($name, $savedEnv[$name], 'Process')
    }
    if ($null -ne $tempProps) {
        Remove-Item -LiteralPath $tempProps -Force -ErrorAction SilentlyContinue
    }
}
if ($rc -ne 0) {
    Write-Host ("FAIL: gradle 退出码 {0}" -f $rc)
    exit 1
}

$pattern = '*-' + $Variant + '.apk'
$apk = Get-ChildItem -LiteralPath (Join-Path $androidRoot 'app\build\outputs\apk') -Recurse -Filter $pattern -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($null -eq $apk) {
    Write-Host ("FAIL: 未找到 {0} 产物" -f $pattern)
    exit 1
}
if ($Variant -eq 'release') {
    # 签名块魔数（APK Signature Scheme v2/v3）：没有它说明 Gradle 没读到签名配置，
    # 只产出未签名包——不能当成功交付。
    $bytes = [System.IO.File]::ReadAllBytes($apk.FullName)
    $tailLen = [Math]::Min(131072, $bytes.Length)
    $tail = [System.Text.Encoding]::ASCII.GetString($bytes, $bytes.Length - $tailLen, $tailLen)
    if (-not $tail.Contains('APK Sig Block 42')) {
        Write-Host 'FAIL: release APK 未签名（找不到 APK Signing Block）'
        exit 1
    }
}
$target = Join-Path $dist $apk.Name
Copy-Item -LiteralPath $apk.FullName -Destination $target -Force
$hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -LiteralPath ($target + '.sha256') -Value ($hash + '  ' + $apk.Name) -Encoding ASCII
Write-Host ("apk={0}" -f $target)
Write-Host ("sha256={0}" -f $hash)
exit 0
