# W5.3：Android APK 打包入口。
#
# 现状（如实）：
#   * debug 变体可以本地构建（复用 apps/android 已缓存的依赖），产物用 debug key 签名；
#   * release 变体需要 `app/build.gradle.kts` 里的 signingConfigs（属 W4 范围，本卡不允许改），
#     因此没有 keystore 配置时以 DEFERRED 退出，不伪造「已签名 APK」。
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
    Write-Host 'DEFERRED: release 签名需要 keystore + app/build.gradle.kts 的 signingConfigs（W4 范围）'
    Write-Host '解锁条件：W4 落地 release 签名配置后，用 -Keystore/-StorePass/-KeyAlias/-KeyPass 重跑'
    exit 3
}

$task = ':app:assembleDebug'
if ($Variant -eq 'release') { $task = ':app:assembleRelease' }

$arguments = @($task, '--no-daemon')
$savedEnv = @{}
if ($Variant -eq 'release') {
    $arguments += @('-Pnycdesk.storeFile=' + $Keystore,
                    '-Pnycdesk.keyAlias=' + $KeyAlias)
    # 口令不走命令行：进程列表和 Gradle daemon 日志都会带出 -P 参数。
    # Gradle 从 ORG_GRADLE_PROJECT_* 环境变量读取同名 project property；跑完在 finally 里恢复。
    $secretEnv = @{
        'ORG_GRADLE_PROJECT_nycdesk.storePassword' = $StorePass
        'ORG_GRADLE_PROJECT_nycdesk.keyPassword' = $KeyPass
    }
    foreach ($name in $secretEnv.Keys) {
        $savedEnv[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        [Environment]::SetEnvironmentVariable($name, $secretEnv[$name], 'Process')
    }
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
$target = Join-Path $dist $apk.Name
Copy-Item -LiteralPath $apk.FullName -Destination $target -Force
$hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -LiteralPath ($target + '.sha256') -Value ($hash + '  ' + $apk.Name) -Encoding ASCII
Write-Host ("apk={0}" -f $target)
Write-Host ("sha256={0}" -f $hash)
exit 0
