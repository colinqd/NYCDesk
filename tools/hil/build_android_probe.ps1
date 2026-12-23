# NYCDesk Android 探针 APK 构建 + 真机安装/自检脚本（不依赖 Gradle/Flutter）
#
# 构建链路：aapt2 link -> javac -> d8 -> jar(加 classes.dex) -> zipalign -> apksigner
# 安装自检：adb install -> 启动 Activity -> 抓 logcat 里的 NYCDESK_PROBE 结果
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File tools\hil\build_android_probe.ps1
#   ... -BuildOnly                 只构建，不安装
#   ... -SkipServer                不启动信令服务（仅验证安装/启动）
#   ... -HostIp 192.168.110.228 -Port 39000

[CmdletBinding()]
param(
    [string]$Sdk = "",
    [string]$Api = "android-34",
    [string]$BuildTools = "37.0.0",
    [string]$OutDir = "",
    [string]$HostIp = "192.168.110.228",
    [int]$Port = 39000,
    [string]$CaPem = "build\p1-hil\tls-android\ca.pem",
    [string]$ServerCert = "build\p1-hil\tls-android\server.pem",
    [string]$ServerKey = "build\p1-hil\tls-android\server.key",
    [string]$ServerExe = "build\p1-hil\signaling-windows.exe",
    [switch]$BuildOnly,
    [switch]$SkipServer
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path

function Abs([string]$p) {
    if ([IO.Path]::IsPathRooted($p)) { return $p }
    return (Join-Path $root $p)
}

if (-not $Sdk) {
    if ($env:ANDROID_SDK_ROOT) { $Sdk = $env:ANDROID_SDK_ROOT }
    elseif ($env:ANDROID_HOME) { $Sdk = $env:ANDROID_HOME }
    else { $Sdk = Join-Path $env:LOCALAPPDATA "Android\Sdk" }
}
if (-not $OutDir) { $OutDir = Join-Path $root "build\android-probe" } else { $OutDir = Abs $OutDir }

$bt = Join-Path $Sdk "build-tools\$BuildTools"
$aapt2 = Join-Path $bt "aapt2.exe"
$d8 = Join-Path $bt "d8.bat"
$zipalign = Join-Path $bt "zipalign.exe"
$apksigner = Join-Path $bt "apksigner.bat"
$androidJar = Join-Path $Sdk "platforms\$Api\android.jar"
$adb = Join-Path $Sdk "platform-tools\adb.exe"
$probe = Join-Path $PSScriptRoot "android_probe"

foreach ($f in @($aapt2, $d8, $zipalign, $apksigner, $androidJar, $adb)) {
    if (-not (Test-Path $f)) { throw "缺少工具：$f" }
}

# 解析 JDK（PATH 里可能只有 java/javac 的 javapath 转发器，jar/keytool 需要回退到 JDK 目录）
$javac = (Get-Command javac -ErrorAction SilentlyContinue).Source
if (-not $javac) { throw "未找到 javac，请安装 JDK 17 并加入 PATH" }
$jdkBin = Split-Path $javac
$jar = Join-Path $jdkBin "jar.exe"
$keytool = Join-Path $jdkBin "keytool.exe"
if (-not (Test-Path $jar) -or -not (Test-Path $keytool)) {
    $cand = Get-ChildItem "C:\Program Files\Java\jdk-*\bin\jar.exe" -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1
    if (-not $cand) { throw "未找到 JDK 的 jar.exe/keytool.exe" }
    $jdkBin = Split-Path $cand.FullName
    $jar = $cand.FullName
    $keytool = Join-Path $jdkBin "keytool.exe"
}

$work = Join-Path $OutDir "work"
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
$classes = Join-Path $work "classes"
$dex = Join-Path $work "dex"
$assets = Join-Path $work "assets"
New-Item -ItemType Directory -Force -Path $OutDir, $work, $classes, $dex, $assets | Out-Null

$caAbs = Abs $CaPem
if (-not (Test-Path $caAbs)) { throw "缺少 CA：$caAbs（先运行 devcert 生成 tls-android 证书）" }
Copy-Item $caAbs (Join-Path $assets "ca.pem") -Force

$baseApk = Join-Path $work "base.apk"
$alignedApk = Join-Path $work "aligned.apk"
$signedApk = Join-Path $OutDir "nycdesk-probe.apk"

Write-Host "[1/6] aapt2 link"
& $aapt2 link -o $baseApk --manifest (Join-Path $probe "AndroidManifest.xml") -I $androidJar -A $assets --min-sdk-version 29 --target-sdk-version 34 --version-code 1 --version-name "0.1.0"
if ($LASTEXITCODE -ne 0) { throw "aapt2 link 失败" }

Write-Host "[2/6] javac"
$srcs = @(Get-ChildItem (Join-Path $probe "src") -Recurse -Filter *.java | ForEach-Object { $_.FullName })
& $javac -source 8 -target 8 -Xlint:-options -encoding UTF-8 -classpath $androidJar -d $classes @srcs
if ($LASTEXITCODE -ne 0) { throw "javac 失败" }

Write-Host "[3/6] d8"
$cls = @(Get-ChildItem $classes -Recurse -Filter *.class | ForEach-Object { $_.FullName })
& $d8 --lib $androidJar --min-api 29 --output $dex @cls
if ($LASTEXITCODE -ne 0) { throw "d8 失败" }

Write-Host "[4/6] 打包 classes.dex + zipalign"
& $jar uf $baseApk -C $dex classes.dex
if ($LASTEXITCODE -ne 0) { throw "jar 打包失败" }
& $zipalign -f 4 $baseApk $alignedApk
if ($LASTEXITCODE -ne 0) { throw "zipalign 失败" }

Write-Host "[5/6] apksigner"
$ks = Join-Path $OutDir "debug.keystore"
if (-not (Test-Path $ks)) {
    & $keytool -genkeypair -keystore $ks -storepass android -keypass android -alias androiddebugkey `
        -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US" -noprompt
    if ($LASTEXITCODE -ne 0) { throw "keytool 生成调试证书失败" }
}
& $apksigner sign --ks $ks --ks-key-alias androiddebugkey --ks-pass pass:android --key-pass pass:android --out $signedApk $alignedApk
if ($LASTEXITCODE -ne 0) { throw "apksigner sign 失败" }
& $apksigner verify --print-certs $signedApk
if ($LASTEXITCODE -ne 0) { throw "apksigner verify 失败" }

$hash = (Get-FileHash $signedApk -Algorithm SHA256).Hash
$size = (Get-Item $signedApk).Length
Write-Host ("[6/6] APK 完成：{0} ({1} bytes, sha256={2})" -f $signedApk, $size, $hash)

if ($BuildOnly) { exit 0 }

# ---------------- 真机安装与启动自检 ----------------
# 不自动唤醒/解锁/改息屏：这些动作会打扰用户正在用的手机，且改过的系统设置会残留。
# 改为要求手机已经由用户解锁并保持亮屏；不满足就明确报错，不替用户动设备。
Write-Host "[device] 等待 adb 在线"
# adb 把守护进程提示写到 stderr；$ErrorActionPreference=Stop 下会被当成错误抛出
$prevEap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
& $adb start-server 2>&1 | Out-Null
$ErrorActionPreference = $prevEap
$online = $false
for ($i = 0; $i -lt 30; $i++) {
    $devices = (& $adb devices) -join "`n"
    if ($devices -match "\tdevice") { $online = $true; break }
    Start-Sleep -Seconds 1
}
if (-not $online) { throw "adb 无在线设备，先确认手机已授权且 USB 用途为传输文件：`n$devices" }

$prevEap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
$powerState = (& $adb shell dumpsys power 2>&1) -join "`n"
$windowState = (& $adb shell dumpsys window 2>&1) -join "`n"
$ErrorActionPreference = $prevEap
if ($powerState -notmatch 'mWakefulness=Awake') {
    throw "手机未处于唤醒状态：请先在手机上解锁并保持屏幕常亮（本脚本不再发 KEYCODE_WAKEUP/dismiss-keyguard）"
}
if ($windowState -match 'mShowingLockscreen=true|mDreamingLockscreen=true') {
    throw "手机处于锁屏状态：请先在手机上解锁（本脚本不再发 dismiss-keyguard）"
}
Start-Sleep -Milliseconds 800

# 安装前再确认一次：从检查到安装之间设备仍可能掉线
for ($i = 0; $i -lt 10; $i++) {
    if (((& $adb devices) -join "`n") -match "\tdevice") { break }
    Start-Sleep -Seconds 1
}

Write-Host "[install] adb install -r -t"
$instOut = Join-Path $work "install.out.txt"
$instErr = Join-Path $work "install.err.txt"
$inst = Start-Process -FilePath $adb -ArgumentList "install", "-r", "-t", $signedApk `
    -RedirectStandardOutput $instOut -RedirectStandardError $instErr -PassThru -NoNewWindow
if (-not $inst.WaitForExit(120000)) {
    Stop-Process -Id $inst.Id -Force -ErrorAction SilentlyContinue
    throw "adb install 超时（120s），请在手机上确认 USB 安装"
}
$installOut = (@((Get-Content $instOut -Raw -ErrorAction SilentlyContinue), (Get-Content $instErr -Raw -ErrorAction SilentlyContinue)) -join "`n")
Write-Host $installOut
if ($installOut -notmatch "Success") { throw "APK 安装失败：$installOut" }

$srv = $null
$srvOut = Join-Path $work "server.out.txt"
$srvErr = Join-Path $work "server.err.txt"
if (-not $SkipServer) {
    $exe = Abs $ServerExe
    $cert = Abs $ServerCert
    $key = Abs $ServerKey
    foreach ($f in @($exe, $cert, $key)) { if (-not (Test-Path $f)) { throw "缺少信令服务文件：$f" } }
    Write-Host "[server] $exe on 0.0.0.0:$Port (TLS 1.3)"
    $srv = Start-Process -FilePath $exe -ArgumentList "-listen", "0.0.0.0:$Port", "-tls-cert", $cert,
        "-tls-key", $key, "-tls-min", "1.3", "-require-tls" `
        -RedirectStandardOutput $srvOut -RedirectStandardError $srvErr -PassThru -NoNewWindow
    $ready = $false
    for ($i = 0; $i -lt 50; $i++) {
        Start-Sleep -Milliseconds 200
        if ($srv.HasExited) { break }
        $t = ""
        if (Test-Path $srvOut) { $t += (Get-Content $srvOut -Raw) }
        if (Test-Path $srvErr) { $t += (Get-Content $srvErr -Raw) }
        if ($t -match "ready=") { $ready = $true; break }
    }
    if (-not $ready) {
        if ($srv -and -not $srv.HasExited) { Stop-Process -Id $srv.Id -Force -ErrorAction SilentlyContinue }
        throw "信令服务未就绪：$((Get-Content $srvOut -Raw -ErrorAction SilentlyContinue)) $((Get-Content $srvErr -Raw -ErrorAction SilentlyContinue))"
    }
}

Write-Host "[run] 启动 Activity"
Start-Sleep -Milliseconds 500
& $adb logcat -c | Out-Null
& $adb shell am force-stop com.nycdesk.probe | Out-Null
$startOut = (& $adb shell am start -W -n com.nycdesk.probe/.MainActivity --es host $HostIp --ei port $Port) -join "`n"
Write-Host $startOut

$lines = ""
for ($i = 0; $i -lt 20; $i++) {
    Start-Sleep -Seconds 1
    $lines = ((& $adb logcat -d) | Select-String "NYCDESK_PROBE" | ForEach-Object { $_.Line }) -join "`n"
    if ($lines -match "RESULT=") { break }
}

if ($srv) { Stop-Process -Id $srv.Id -Force -ErrorAction SilentlyContinue }

$evDir = Join-Path $root "reports\evidence\p1-hil"
New-Item -ItemType Directory -Force -Path $evDir | Out-Null
$ev = Join-Path $evDir "android-apk-install.txt"
$stamp = Get-Date -Format "yyyy-MM-dd HH:mm:ss"
$section = @()

$section += ""
$section += "### Android APK install test — $stamp"
$section += "apk=$signedApk size=$size sha256=$hash"
$section += "host=${HostIp}:${Port} skip_server=$($SkipServer.IsPresent)"
$section += "--- adb install ---"
$section += $installOut.Trim()
$section += "--- am start ---"
$section += $startOut.Trim()
$section += "--- logcat ---"
$section += $lines.Trim()
if (-not $SkipServer) {
    $section += "--- signaling server ---"
    if (Test-Path $srvOut) { $section += (Get-Content $srvOut -Raw).Trim() }
    if (Test-Path $srvErr) { $section += (Get-Content $srvErr -Raw).Trim() }
}
$section | Out-File $ev -Append -Encoding utf8

# 不调用 adb kill-server：adb server 是共享机器上所有线程共用的，杀掉会断开别人的无线连接。

Write-Host "--- logcat ---"
Write-Host $lines

if ($lines -match "RESULT=OK") {
    Write-Host "PASS"
    exit 0
}
Write-Host "FAIL"
exit 1
