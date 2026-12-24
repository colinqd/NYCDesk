# P1-8 G1：Android → Windows 控制面联调（真机 → nycdesk_host 的 TCP 通道）
#
# 链路：probe APK（mode=input）明文 TCP 连到本机 LAN IP:port，按 framing.hpp 的
#       [u32 小端长度][JSON] 发 Input 消息；host 用 --echo-input 打出 `input_rx <json>`。
#
# 默认宿主参数带 --echo-only：只解码/统计/回声，**绝不注入**。真实注入必须由人执行，
# 本脚本只有在同时给出 -Inject -InjectHumanConfirmed 时才会去掉 --echo-only：
#   powershell -File tools\hil\android_input_probe.ps1 -Inject -InjectHumanConfirmed
# 单独 -Inject 会被门禁拒绝并退出码 3（打印"待人工执行"）。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\hil\android_input_probe.ps1
#   可选：-HostIp 192.168.110.228 -AdbTarget 192.168.110.7:5555 -BuildTools 36.1.0 -SkipBuild
#
# 端口说明：本机 Windows 防火墙只给既有的 NYCDeskHost47777 规则放行入站 TCP，
# 用 --listen 0.0.0.0:0 的随机端口会被防火墙丢包（真机 connect 6s 超时，已实测）。
# 非管理员无法临时加规则，故默认用 47777，并仍然解析 host 打印的 port= 行。
# 退出码：0 = PASS；1 = FAIL；2 = 环境错误；3 = 需要人工确认。

[CmdletBinding()]
param(
    [string]$Sdk = "",
    [string]$Api = "android-34",
    [string]$BuildTools = "36.1.0",
    [string]$HostIp = "",
    [string]$AdbTarget = "",
    [string]$BuildDir = "",
    [int]$ListenPort = 47777,
    [int]$RunTimeoutSec = 25,
    [switch]$SkipBuild,
    [switch]$Inject,
    [switch]$InjectHumanConfirmed
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path

function Abs([string]$p) {
    if ([IO.Path]::IsPathRooted($p)) { return $p }
    return (Join-Path $root $p)
}

if ($Inject -and -not $InjectHumanConfirmed) {
    Write-Output "待人工执行：真实注入会劫持本机键鼠，必须由人在场确认。"
    Write-Output "确认后请显式执行：powershell -File tools\hil\android_input_probe.ps1 -Inject -InjectHumanConfirmed"
    exit 3
}

if (-not $Sdk) {
    if ($env:ANDROID_SDK_ROOT) { $Sdk = $env:ANDROID_SDK_ROOT }
    elseif ($env:ANDROID_HOME) { $Sdk = $env:ANDROID_HOME }
    else { $Sdk = "D:\Program Files\Android\SDK" }
}
if (-not $BuildDir) { $BuildDir = Join-Path $root "build\win_media" } else { $BuildDir = Abs $BuildDir }
$hostExe = Join-Path $BuildDir "nycdesk_host.exe"
$adb = Join-Path $Sdk "platform-tools\adb.exe"
$apk = Join-Path $root "build\android-probe\nycdesk-probe.apk"
$evDir = Join-Path $root "reports\evidence\p1-android-input"

foreach ($f in @($hostExe, $adb)) {
    if (-not (Test-Path $f)) { Write-Output "FAIL: 缺少 $f"; exit 2 }
}

# 默认用局域网 192.168.110.x 地址：手机必须连 LAN IP，不能连 127.0.0.1
if (-not $HostIp) {
    $lan = Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
        Where-Object { $_.IPAddress -match '^192\.168\.110\.' } | Select-Object -First 1
    if (-not $lan) {
        $lan = Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
            Where-Object { $_.IPAddress -notmatch '^(127\.|169\.254\.)' -and $_.PrefixOrigin -ne 'WellKnown' } |
            Select-Object -First 1
    }
    if (-not $lan) { Write-Output "FAIL: 找不到本机 LAN IPv4，请用 -HostIp 指定"; exit 2 }
    $HostIp = $lan.IPAddress
}

# ---------------- adb 设备 ----------------
$prevEap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
& $adb start-server 2>&1 | Out-Null
$devices = (& $adb devices) -join "`n"
$ErrorActionPreference = $prevEap
if (-not $AdbTarget) {
    $m = [regex]::Match($devices, '(?m)^(\S+)\s+device\s*$')
    if (-not $m.Success) {
        Write-Output "FAIL: 没有在线 adb 设备：`n$devices"
        Write-Output "提示：USB 掉线时用 adb connect <手机IP>:5555 走无线调试。"
        exit 2
    }
    $AdbTarget = $m.Groups[1].Value
}
$adbArgs = @("-s", $AdbTarget)

# 无线调试会因息屏/空闲掉线：目标不在列表且形如 host:port 时补一次 adb connect
if ((& $adb devices) -notmatch [regex]::Escape($AdbTarget + "`tdevice") -and $AdbTarget -match ':') {
    $ErrorActionPreference = 'Continue'
    & $adb connect $AdbTarget 2>&1 | Out-Null
    $ErrorActionPreference = $prevEap
    Start-Sleep -Seconds 1
}
if (((& $adb devices) -join "`n") -notmatch [regex]::Escape($AdbTarget + "`tdevice")) {
    Write-Output "FAIL: adb 目标不在线：$AdbTarget"
    exit 2
}

Write-Output "device=$AdbTarget host_lan_ip=$HostIp"

# 不自动唤醒/解锁/改息屏：这些动作会打扰用户正在用的手机，且改过的系统设置会残留。
# 改为要求手机已经由用户解锁并保持亮屏；不满足就明确报错，不替用户动设备。
$prevEap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
$powerState = (& $adb @($adbArgs + @("shell", "dumpsys", "power")) 2>&1) -join "`n"
$windowState = (& $adb @($adbArgs + @("shell", "dumpsys", "window")) 2>&1) -join "`n"
$ErrorActionPreference = $prevEap
if ($powerState -notmatch 'mWakefulness=Awake') {
    Write-Output "FAIL: 手机未处于唤醒状态：请先在手机上解锁并保持屏幕常亮（本脚本不再发 KEYCODE_WAKEUP/dismiss-keyguard）"
    exit 2
}
if ($windowState -match 'mShowingLockscreen=true|mDreamingLockscreen=true') {
    Write-Output "FAIL: 手机处于锁屏状态：请先在手机上解锁（本脚本不再发 dismiss-keyguard）"
    exit 2
}

# ---------------- 构建 APK ----------------
if (-not $SkipBuild) {
    $buildScript = Join-Path $PSScriptRoot "build_android_probe.ps1"
    Write-Output "build: $buildScript -BuildOnly -BuildTools $BuildTools"
    & powershell -NoProfile -ExecutionPolicy Bypass -File $buildScript -BuildOnly -Sdk $Sdk -Api $Api -BuildTools $BuildTools
    if ($LASTEXITCODE -ne 0) { Write-Output "FAIL: APK 构建失败"; exit 2 }
}
if (-not (Test-Path $apk)) { Write-Output "FAIL: 缺少 APK $apk"; exit 2 }
$apkHash = (Get-FileHash $apk -Algorithm SHA256).Hash
$apkSize = (Get-Item $apk).Length

# ---------------- 安装 ----------------
$deviceLog = @()
function Invoke-Adb([string[]]$argsList) {
    $out = (& $adb @($adbArgs + $argsList)) -join "`n"
    return $out
}
$deviceLog += "adb $($adbArgs -join ' ') install -r -t $apk"
$installOut = Invoke-Adb @("install", "-r", "-t", $apk)
$deviceLog += $installOut
Write-Output $installOut
if ($installOut -notmatch "Success") { Write-Output "FAIL: 安装失败"; exit 1 }

$model = (Invoke-Adb @("shell", "getprop", "ro.product.model")).Trim()
$serial = (Invoke-Adb @("shell", "getprop", "ro.serialno")).Trim()
$androidRel = (Invoke-Adb @("shell", "getprop", "ro.build.version.release")).Trim()
$deviceLog += "model=$model serial=$serial android=$androidRel"
Start-Sleep -Milliseconds 500

# ---------------- 启动 host（默认 echo-only，不注入） ----------------
# 会话通道默认 TLS，而真机探针（Java）还没有 SPKI pin 来源：这里显式声明明文。
# 探针验的是「Android 侧能不能把 Input 发到 host」，不是传输加密；加密路径由
# native 侧 nycdesk_connect_tls + session_tls 用例覆盖。
$hostArgs = @("--listen", "0.0.0.0:$ListenPort", "--print-port", "--echo-input", "--insecure-plaintext", "--allow-unauthenticated")
if (-not $Inject) { $hostArgs += "--echo-only" }
$hostCmd = "$hostExe $($hostArgs -join ' ')"
Write-Output "host: $hostCmd"

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $hostExe
$psi.Arguments = ($hostArgs -join ' ')
$psi.UseShellExecute = $false
$psi.CreateNoWindow = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$hostProcess = New-Object System.Diagnostics.Process
$hostProcess.StartInfo = $psi
[void]$hostProcess.Start()

$portLineTask = $hostProcess.StandardOutput.ReadLineAsync()
if (-not $portLineTask.Wait(10000)) {
    Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    Write-Output "FAIL: 10s 内没读到 host 的 port= 行"
    exit 1
}
$portLine = $portLineTask.Result
if ($null -eq $portLine) {
    $err = $hostProcess.StandardError.ReadToEnd()
    Write-Output "FAIL: host 提前退出：$err"
    exit 1
}
$pm = [regex]::Match($portLine, '^port=(\d+)')
if (-not $pm.Success) {
    Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    Write-Output "FAIL: host 第一行不是 port=<N>：$portLine"
    exit 1
}
$port = [int]$pm.Groups[1].Value
$hostOutTask = $hostProcess.StandardOutput.ReadToEndAsync()
$hostErrTask = $hostProcess.StandardError.ReadToEndAsync()
Write-Output "host: pid=$($hostProcess.Id) port=$port mode=$(if ($Inject) { 'REAL-INJECT' } else { 'echo-only' })"

# ---------------- 启动 probe（mode=input） ----------------
$startLog = @()
$startLog += Invoke-Adb @("shell", "am", "force-stop", "com.nycdesk.probe")
$startLog += Invoke-Adb @("logcat", "-c")
$startLog += Invoke-Adb @("shell", "am", "start", "-W", "-n", "com.nycdesk.probe/.MainActivity",
    "--es", "host", $HostIp, "--ei", "port", "$port", "--es", "mode", "input")
$startOut = $startLog -join "`n"
Write-Output $startOut

# ---------------- 收集 logcat ----------------
$deadline = (Get-Date).AddSeconds($RunTimeoutSec)
$probeLog = ""
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 1
    $probeLog = ((& $adb @($adbArgs + @("logcat", "-d"))) |
        Select-String "NYCDESK_PROBE" | ForEach-Object { $_.Line }) -join "`n"
    if ($probeLog -match "INPUT_RESULT=") { break }
}

# host 在 probe 关闭连接后自行退出（打印 input_stats）
$hostExited = $hostProcess.WaitForExit(10000)
if (-not $hostExited) {
    Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    $hostExited = $hostProcess.WaitForExit(2000)
}
$hostText = $portLine + "`n" + $hostOutTask.Result
$hostErrText = $hostErrTask.Result

# ---------------- 判据 ----------------
$checks = New-Object System.Collections.ArrayList
function Add-Check([string]$Name, [bool]$Ok, [string]$Detail) {
    [void]$checks.Add([ordered]@{ name = $Name; ok = $Ok; detail = $Detail })
}
$rxLines = @($hostText -split "`r?`n" | Where-Object { $_ -like 'input_rx *' })
Add-Check 'probe_input_result_ok' ($probeLog -match 'INPUT_RESULT=OK') `
    (($probeLog -split "`r?`n" | Where-Object { $_ -match 'INPUT_RESULT=' }) -join ';')
Add-Check 'host_input_rx_count_5' ($rxLines.Count -eq 5) "input_rx 行数=$($rxLines.Count)"
Add-Check 'mouse_move_absolute' ((@($rxLines | Where-Object { $_ -match '"kind"\s*:\s*"MouseMove"' }).Count -eq 2)) `
    "MouseMove 行数=$(@($rxLines | Where-Object { $_ -match '"kind"\s*:\s*"MouseMove"' }).Count)"
Add-Check 'key_A_scan_code_30_down_up' ((@($rxLines | Where-Object { $_ -match '"scan_code"\s*:\s*30' }).Count -eq 2)) `
    "scan_code=30 行数=$(@($rxLines | Where-Object { $_ -match '"scan_code"\s*:\s*30' }).Count)"
Add-Check 'release_all' ((@($rxLines | Where-Object { $_ -match '"kind"\s*:\s*"ReleaseAll"' }).Count -eq 1)) `
    "ReleaseAll 行数=$(@($rxLines | Where-Object { $_ -match '"kind"\s*:\s*"ReleaseAll"' }).Count)"
Add-Check 'host_echo_roundtrip' ($probeLog -match 'ECHO .*"kind"') `
    (($probeLog -split "`r?`n" | Where-Object { $_ -match 'ECHO ' }) -join ';')

Write-Output ''
Write-Output '--- host stdout ---'
Write-Output $hostText.TrimEnd()
if (-not [string]::IsNullOrWhiteSpace($hostErrText)) {
    Write-Output '--- host stderr ---'
    Write-Output $hostErrText.TrimEnd()
}
Write-Output ''
Write-Output '--- logcat (NYCDESK_PROBE) ---'
Write-Output $probeLog.TrimEnd()
Write-Output ''
Write-Output '--- 判据 ---'
foreach ($c in $checks) {
    $status = 'FAIL'; if ($c.ok) { $status = 'PASS' }
    Write-Output ("[{0}] {1}: {2}" -f $status, $c.name, $c.detail)
}

# ---------------- 证据 ----------------
New-Item -ItemType Directory -Force -Path $evDir | Out-Null
$stamp = Get-Date -Format "yyyy-MM-dd HH:mm:ss"
$ev = Join-Path $evDir "android-input-e2e.txt"
$section = @()
$section += ""
$section += "### Android -> Windows Input E2E — $stamp"
$section += "device=$AdbTarget model=$model serial=$serial android=$androidRel"
$section += "apk=$apk versionName=0.1.0 versionCode=1 size=$apkSize sha256=$apkHash"
$section += "host_lan_ip=$HostIp port=$port inject=$($Inject.IsPresent)"
$section += "host_cmd=$hostCmd"
$section += "manual_inject_cmd=powershell -File tools\hil\android_input_probe.ps1 -Inject -InjectHumanConfirmed  【待人工执行，必须由人在场】"
$section += "--- adb install/start ---"
$section += ($deviceLog -join "`n")
$section += $startOut.Trim()
$section += "--- host stdout ---"
$section += $hostText.Trim()
if (-not [string]::IsNullOrWhiteSpace($hostErrText)) {
    $section += "--- host stderr ---"
    $section += $hostErrText.Trim()
}
$section += "--- logcat ---"
$section += $probeLog.Trim()
$section += "--- checks ---"
foreach ($c in $checks) {
    $status = 'FAIL'; if ($c.ok) { $status = 'PASS' }
    $section += ("[{0}] {1}: {2}" -f $status, $c.name, $c.detail)
}
$section | Out-File $ev -Append -Encoding utf8
Write-Output "证据：$ev"

$failures = @($checks | Where-Object { -not $_.ok })
if ($failures.Count -eq 0) { Write-Output "PASS"; exit 0 }
Write-Output "FAIL ($($failures.Count)/$($checks.Count))"
exit 1
