# 人工验收会话启动器：把「信令 + host + Android App」一次拉起来，人只管在手机上操作。
#
# 为什么不复用 android_control_e2e.ps1：那个脚本会自己开一个铺满主屏的受控窗口
# （NYCDESK-E2E-TARGET）并自己注入，目的是把「点一下 → 真的点击了」变成机器判据。
# 人工验收要的恰好相反 —— 真实桌面、真人手指、人眼判断，所以这里只搭会话，不做任何注入。
#
# 用法：
#   powershell -File tools/test/manual-session.ps1              # 起会话（信令→host→App）
#   powershell -File tools/test/manual-session.ps1 -InstallApk  # 顺便重装当前 APK
#   powershell -File tools/test/manual-session.ps1 -Stop        # 收工，清进程
#
# 默认会接管信号端口：把端口上既有的 signaling-windows.exe 停掉再自己起一个，
# 因为复用到的可能是别的上下文（沙箱/受限 Job）启的进程，写不了身份库，
# 注册时会报「身份存储不可用 … Access is denied」并把锅甩给 host。
# 确实想复用既有信令，加 -KeepSignaling。
#
# 会话通道仍是 --insecure-plaintext（Android 壳没有 SPKI pin 来源，见 §9.3），
# 信令通道是真 TLS 1.3 + pin。

param(
    [switch]$Stop,
    [switch]$InstallApk,
    # 默认不复用端口上的既有信令：见下面「信令」段的说明。确实要复用再显式加这个开关。
    [switch]$KeepSignaling,
    [int]$SignalPort = 39000,
    [int]$HostPort = 47777,
    [string]$HostIp = "",
    [string]$DeviceSerial = "192.168.110.7:5555",
    [int]$Fps = 30,
    # 信令注册用配对码：显式传给宿主，不再从宿主日志里读回码值（NYCD-351 N-01）。
    [string]$PairCode = "246810"
)

$ErrorActionPreference = "Stop"
# 从 WSL/CI 调用时 stdout 被重定向，PS 5.1 会按 GBK 写，对端是 UTF-8 就成了乱码。
if ([Console]::IsOutputRedirected) {
    try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }
}

# 进程环境里同时存在 HTTPS_PROXY 与 https_proxy 这种「仅大小写不同」的重复键时，
# .NET 的 ProcessStartInfo.EnvironmentVariables（大小写不敏感 StringDictionary）继承父环境
# 会抛「已添加项」，Start-Process 连子进程都起不来（-UseNewEnvironment 也救不了，崩在读 getter）。
# SetEnvironmentVariable 大小写不敏感，删一个可能顺手删掉同组的另一种写法，所以每轮重枚举。
for ($pass = 0; $pass -lt 8; $pass++) {
    $dup = @([Environment]::GetEnvironmentVariables('Process').Keys) |
        Group-Object { $_.ToUpperInvariant() } | Where-Object { $_.Count -gt 1 }
    if ($dup.Count -eq 0) { break }
    foreach ($g in $dup) {
        for ($i = 1; $i -lt $g.Group.Count; $i++) {
            try { [Environment]::SetEnvironmentVariable($g.Group[$i], $null, 'Process') } catch { }
        }
    }
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "../..")).Path
$WorkDir = Join-Path $RepoRoot "build/e2e/manual"
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

# 注入诊断默认开：每次注入一行到 host.log.err，含 SendInput 返回值、GetLastError、
# 前台窗口、注入前后光标位置、线程桌面 vs 输入桌面。
# 判「点了没反应」只用看 cursor=前->后：相同 = 事件没落到桌面。
#   实测过的三种：① 进程在带 UI 限制的 Job 里（沙箱后台任务）→ ret=1 但光标不动；
#   ② 前台窗口完整性级别更高（UIPI）；③ 锁屏导致注入落到 Winlogon 桌面。
$env:NYCDESK_INPUT_DIAG = "1"

function Get-PortPid([int]$port) {
    foreach ($l in (netstat -ano | Select-String ":$port\s")) {
        if ($l -match "LISTENING\s+(\d+)\s*$") { return [int]$Matches[1] }
    }
    return $null
}

function Stop-Session {
    Get-Process nycdesk_host -ErrorAction SilentlyContinue | ForEach-Object {
        Write-Output ("停止 host pid=" + $_.Id); $_ | Stop-Process -Force -ErrorAction SilentlyContinue
    }
    foreach ($port in @($SignalPort, $HostPort)) {
        $procId = Get-PortPid $port
        if ($procId) {
            Write-Output ("停止监听 $port 的进程 pid=$procId")
            Stop-Process -Id $procId -Force -ErrorAction SilentlyContinue
        }
    }
    $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    & adb shell am force-stop com.nycdesk.app 2>&1 | Out-Null
    $ErrorActionPreference = $prev
    Write-Output "已清理：host / 信令 / App"
}

if ($Stop) { Stop-Session; exit 0 }

# ------------------------------------------------------------------ 前置
$sigExe = Join-Path $RepoRoot "bin/signaling-windows.exe"
$hostExe = Join-Path $RepoRoot "build/win_media/nycdesk_host.exe"
$apk = Join-Path $RepoRoot "apps/android/app/build/outputs/apk/debug/app-debug.apk"
$devTls = Join-Path $RepoRoot "build/dev-tls"
$pinFile = Join-Path $devTls "server.pin"
foreach ($p in @($sigExe, $hostExe, (Join-Path $devTls "server.key"), $pinFile)) {
    if (-not (Test-Path $p)) { Write-Error "缺少 $p"; exit 2 }
}
$pin = (Get-Content $pinFile -Raw).Trim()
$chain = Join-Path $devTls "server-chain.pem"
$certFile = if (Test-Path $chain) { $chain } else { Join-Path $devTls "server.pem" }

if ([string]::IsNullOrWhiteSpace($HostIp)) {
    $addr = Get-NetIPAddress -AddressFamily IPv4 |
        Where-Object { $_.IPAddress -like "192.168.*" } |
        Select-Object -First 1
    if ($null -eq $addr) { Write-Error "找不到 192.168.x.x 的局域网地址，请用 -HostIp 指定"; exit 2 }
    $HostIp = $addr.IPAddress
}

# 无线 adb 一断就整轮卡住，这里统一兜底重连。
# 注意：adb 会把 "daemon not running / 设备警告" 写到 stderr，在 ErrorActionPreference=Stop
# 下会被当成终止错误；所以这里的每条 adb 调用都临时降级到 Continue。
function Ensure-Device([int]$Attempts = 3) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        for ($i = 0; $i -lt $Attempts; $i++) {
            $list = (& adb devices 2>&1 | Out-String)
            if ($list -match "(?m)^\S+\s+device\b") { return $true }
            Write-Output ("adb: 设备不在线，重连 $DeviceSerial（第 " + ($i + 1) + " 次）")
            & adb connect $DeviceSerial 2>&1 | Out-Null
            Start-Sleep -Seconds 2
        }
        return $false
    } finally {
        $ErrorActionPreference = $prev
    }
}

function Invoke-Adb([string[]]$argv) {
    $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    try {
        $out = & adb @argv 2>&1
        $text = ($out | Out-String)
        if ($text -match 'device offline|device not found|no devices/emulators found') {
            if (Ensure-Device) { $text = (& adb @argv 2>&1 | Out-String) }
        }
        return $text
    } finally { $ErrorActionPreference = $prev }
}

if (-not (Ensure-Device)) { Write-Error "找不到 Android 设备：USB 插线开调试，或无线调试配对后用 -DeviceSerial 指定"; exit 2 }
Write-Output ("设备：" + ((Invoke-Adb @("devices")).Trim() -split "`n" | Select-Object -Last 1))

# ------------------------------------------------------------------ 信令
# 「端口上有监听就复用」是错的，踩过：复用到的信令是别处（沙箱里的后台任务）起的进程，
# 它的文件写权限受限，host 来注册身份时它写临时文件报 Access is denied，返 INTERNAL，
# 表现成「host 注册信令失败」，看着像 host 的问题，其实跟被测代码无关。
# 所以默认接管：只杀我们自己的 signaling-windows.exe，然后由本脚本起一个可写的。
$sigPid = Get-PortPid $SignalPort
if ($sigPid) {
    $sigProc = Get-Process -Id $sigPid -ErrorAction SilentlyContinue
    $sigName = if ($sigProc) { $sigProc.ProcessName } else { "" }
    if ($KeepSignaling) {
        Write-Output "信令：复用 pid=$sigPid（$sigName），按 -KeepSignaling 保留"
        Write-Output "  注意：若它是在别的上下文（沙箱/受限 Job）里起的，host 注册会因写权限失败。"
    } elseif ($sigName -eq "signaling-windows") {
        Write-Output "信令：接管端口 $SignalPort，停止既有 pid=$sigPid（$sigName）"
        Stop-Process -Id $sigPid -Force -ErrorAction SilentlyContinue
        for ($i = 0; $i -lt 25; $i++) {
            Start-Sleep -Milliseconds 200
            if (-not (Get-PortPid $SignalPort)) { break }
        }
        if (Get-PortPid $SignalPort) { Write-Error "端口 $SignalPort 仍被占用，请先手动停止该进程"; exit 1 }
    } else {
        Write-Error "端口 $SignalPort 被非信令进程占用（pid=$sigPid $sigName），请换 -SignalPort 或先释放"
        exit 1
    }
}

if (-not $KeepSignaling) {
    # 身份库默认落在 %APPDATA%\nycdesk\signaling，但那个路径在受限上下文（沙箱 / 带写策略的
    # Job / 受控文件夹访问）里会写不进去，信令就把「身份存储不可用 … Access is denied」返成
    # INTERNAL，host 报「注册信令失败」，看着像 host 的错。用 --identity-store 指到工作区：
    # ① 一定可写；② 人工验收不该污染真实的 TOFU 信任记录；③ 反复跑也稳定。
    $idPath = Join-Path $WorkDir "device_identities.json"
    $probe = Join-Path $WorkDir (".writeprobe-" + [Guid]::NewGuid().ToString("N") + ".tmp")
    try {
        [System.IO.File]::WriteAllText($probe, "x")
        [System.IO.File]::Delete($probe)
    } catch {
        Write-Error ("工作区不可写：$WorkDir`n  " + $_.Exception.Message)
        exit 2
    }
    $log = Join-Path $WorkDir "signaling.log"
    $p = Start-Process -FilePath $sigExe -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err" -ArgumentList @(
        "--listen", "[::]:$SignalPort",
        "--tls-cert", $certFile,
        "--tls-key", (Join-Path $devTls "server.key"),
        "--require-tls",
        "--identity-store", $idPath
    )
    Start-Sleep -Seconds 2
    if (-not (Get-PortPid $SignalPort)) { Write-Error "信令没起来，见 $log"; exit 1 }
    Write-Output "信令：pid=$($p.Id) 监听 $SignalPort（TLS 1.3 + pin，身份库 $idPath）"
}

# ------------------------------------------------------------------ APK
$pkgList = Invoke-Adb @("shell", "pm", "list", "packages", "com.nycdesk.app")
if ($InstallApk -or $pkgList -notmatch "com\.nycdesk\.app") {
    if (-not (Test-Path $apk)) { Write-Error "缺少 APK：$apk"; exit 2 }
    Write-Output "安装 APK …"
    $r = Invoke-Adb @("install", "-r", $apk)
    Write-Output ("  " + ($r.Trim() -split "`n" | Select-Object -Last 1))
}

# ------------------------------------------------------------------ host
Get-Process nycdesk_host -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300
$hostLog = Join-Path $WorkDir "host.log"
# 上一轮的日志先归档再删：input_diag / video.tx 这类证据一旦被覆盖就没了，
# 而"重新跑一遍"未必能复现同一个现象。
foreach ($f in @($hostLog, "$hostLog.err")) {
    if (Test-Path $f) {
        $stamp = (Get-Item $f).LastWriteTime.ToString("yyyyMMdd-HHmmss")
        $ext = if ($f -like "*.err") { ".err.log" } else { ".log" }
        $bak = Join-Path $WorkDir ("host-$stamp" + $ext)
        try { Move-Item -LiteralPath $f -Destination $bak -Force; Write-Output ("上一轮日志归档：" + (Split-Path $bak -Leaf)) } catch { }
    }
}

$hostArgs = @(
    "--listen", "0.0.0.0:$HostPort",
    "--via-signaling", "127.0.0.1:$SignalPort",
    "--tls-pin", $pin,
    "--pair-code", $PairCode,
    "--settings-file", (Join-Path $WorkDir "host-settings.json"),
    "--capture", "gdi",
    "--video",
    "--fps", "$Fps",
    "--frames", "0",
    "--echo-input",
    "--print-port",
    "--insecure-plaintext",
    "--allow-unauthenticated"
)
$hostProc = Start-Process -FilePath $hostExe -PassThru -WindowStyle Hidden `
    -RedirectStandardOutput $hostLog -RedirectStandardError "$hostLog.err" -ArgumentList $hostArgs

$code = $null
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 200
    if ($hostProc.HasExited) { break }
    if (Test-Path $hostLog) {
        $m = Select-String -Path $hostLog -Pattern "pair_code=<redacted>\s+pair_code_len=$($PairCode.Length)\s+device_id=" |
            Select-Object -First 1
        if ($m) { $code = $PairCode; break }
    }
}
if (-not $code) {
    $tail = if (Test-Path "$hostLog.err") { (Get-Content "$hostLog.err" -Tail 5 -Encoding UTF8) -join " / " } else { "" }
    Write-Error "host 没有打印脱敏的注册成功行（pair_code=<redacted>）：$tail"
    exit 1
}
Write-Output "host：pid=$($hostProc.Id) 监听 $HostPort，采集 gdi ${Fps}fps，配对码 <redacted>（len=$($PairCode.Length)）"

# ------------------------------------------------------------------ App
Invoke-Adb @("shell", "am", "force-stop", "com.nycdesk.app") | Out-Null
Start-Sleep -Milliseconds 400
Invoke-Adb @("shell", "am", "start", "-n", "com.nycdesk.app/.MainActivity",
    "--es", "host", $HostIp, "--ei", "port", "$SignalPort",
    "--es", "code", $code, "--ez", "auto_connect", "true",
    "--ez", "devtrust", "true") | Out-Null

# 会话成立：host 这个 pid 上有 ESTABLISHED（只按端口匹配会把残留连接当本轮，是假绿的经典来源）。
$ok = $false
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 300
    foreach ($l in (netstat -ano | Select-String ":$HostPort\s")) {
        if ($l -match ("ESTABLISHED\s+" + $hostProc.Id + "\s*$")) { $ok = $true; break }
    }
    if ($ok) { break }
}
if (-not $ok) {
    Write-Output ""
    Write-Output "会话未建立（20s 内）。可能原因：手机与电脑不在同一网段 / 防火墙未放行 $HostPort。"
    Write-Output "排查：手机浏览器打开 http://${HostIp}:$SignalPort 应被拒（TLS），能连上说明网络通。"
    exit 1
}
Write-Output "会话已建立：手机 → $HostIp`:$SignalPort（信令）→ 127.0.0.1:$HostPort（会话）"
Write-Output ""
Write-Output "==== 会话就绪，现在请在手机上按 M1–M4 操作（详见方案 §9.2）===="
Write-Output "  M1 拖记事本窗口左右移动 + 网页上下滚动      → 看是否糊/卡/撕裂"
Write-Output "  M2 点链接 / 双击正文 / 右键空白处 / 滚轮三页  → 看落点与方向"
Write-Output "  M3 切中文输入法输入 你好nycdesk              → 看候选框与上屏"
Write-Output "  M4 把电脑 Wi-Fi 关 10 秒再开                 → 看是否自己恢复"
Write-Output ""
Write-Output "点了没反应？先看这一行："
Write-Output ("  Select-String 'input_diag' " + $hostLog + ".err | Select-Object -Last 3")
Write-Output "  cursor=前->后 若前后相同，说明 SendInput 被系统收下但没落到桌面"
Write-Output "  （带 UI 限制的 Job / UIPI / 锁屏），不是链路丢了输入。"
Write-Output ""
Write-Output ("日志：" + $hostLog)
Write-Output "收工：powershell -File tools/test/manual-session.ps1 -Stop"
