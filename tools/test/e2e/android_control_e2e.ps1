# NYCDesk Android 主控 → Windows 被控 真实注入 E2E 驱动
#
# 目的：把「Android 上点一下 → Windows 上真的发生了一次点击」变成**可复现的实测证据**，
# 而不是目测。整套流程只碰一个受控目标窗口（tools/test/e2e/win32_target.cpp 编出的
# NYCDESK-E2E-TARGET，铺满主屏且置顶），注入落点永远落在它身上，不会打进用户的其它窗口。
#
# 前提（脚本会自检，缺哪个报哪个）：
#   * adb 能看到设备（$env:ANDROID_HOME\platform-tools\adb.exe，或已在 PATH）；
#   * 仓库已构建：build/win_media/nycdesk_host.exe、build/win_media/.e2e/win32_target.exe、
#     apps/android/app/build/outputs/apk/debug/app-debug.apk；
#   * 信令服务在跑（scripts 会自己判断；也可先手工启动，见 tools/test/android-control-e2e.md）；
#   * 防火墙已放行 47777（host 必须 --listen 0.0.0.0:47777，否则手机连不上）。
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File tools/test/e2e/android_control_e2e.ps1 `
#       -AllowRealInjection -HostIp 192.168.110.228
#
# 安全：真实注入会移动鼠标、点击、打字。脚本拒绝在没有 -AllowRealInjection 的情况下运行。
#
# 三轮结构（为什么不再是一轮量到底）：
#   1) 几何轮（fps=2）：只为拿控件位置，fps 不是判据；
#   2) 测量轮：**不传 --capture**，走产品自己的捕获阶梯（wgc → dxgi → wgc_window → gdi），
#      真注入跑全部用例 + 稳态帧率；
#   3) 显式 GDI 轮：`--capture gdi`（capture_forced=1，只试一级、失败不降级），
#      只量稳态帧率 —— 覆盖「WGC 不可用时的兜底路径」。
#   两轮的帧率**分开报**，不取优、不平均：它们是两条后端路径的两种能力。
#   每条判据行都带 capture_level / fps_target / adaptive_level —— 「这次跑的是哪个后端、
#   帧率上限是不是被自适应自己按住了」必须写在数字旁边，不能回头去翻日志猜。
param(
    [switch]$AllowRealInjection,
    [string]$HostIp = "192.168.110.228",
    [int]$Fps = 30,
    [int]$GeometryFps = 2,
    # 稳态运动激励：`input swipe` 的 duration 就是**连续运动**时长，期间不抬手、不复位，
    # 静止检测不会插进来。旧写法是 4 次 300ms 短拖、每次之间约 2s 抬手 + 复位 ——
    # 2026-12-03 真机那轮 9 个 video_live 窗口**没有一个干净**，于是「取最大值」成了
    # 唯一还给得出数字的口径。一次拖 250 pad px（≈445 桌面 px）保证整窗平移够快，
    # 慢到静止检测看不见的拖等同于没动。
    [int]$SteadyDrags = 5,
    [int]$SteadyDragMs = 2000,
    [int]$SteadyDragPadPx = 250,
    # 帧率判据：下限**不动**（15 fps，它就是自适应阶梯的第二档 30→15→10），
    # 只把口径从「所有采样里的最大值」换成「稳态窗口的中位数 + p95 帧间隔」。
    # 判定逻辑与离线重算共用 tools/test/e2e/video_fps_stats.ps1。
    [double]$FpsFloor = 15,
    [double]$FpsP95CapMs = 0,          # 0 = 按下限推导：1000/15 ≈ 66.7 ms
    [int]$MinSteadyWindows = 6,
    # 证据目录默认落在仓库内（build/e2e/…）：受控目标窗口由**子进程自己写**状态文件，
    # 而本机沙箱不允许子进程写工作区之外的路径（%TEMP% 会被拒："无法写日志"）。
    [string]$WorkDir = "",
    [int]$SignalPort = 39000,
    [int]$HostPort = 47777,
    # Wi-Fi ADB 的地址。掉线时驱动会自己 `adb connect` 这个地址再重试。
    [string]$DeviceSerial = "192.168.110.7:5555",
    # 信令注册用配对码：由本脚本显式给出并传给宿主（日志里只会有脱敏占位，NYCD-351 N-01）。
    [string]$PairCode = "246810"
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$script:checks = New-Object System.Collections.ArrayList

# 帧率的解析与判定只写一份：在线这一轮用它，拿日志离线重算也用它。
# 两处若各写一份，出现分歧时谁也说服不了谁 —— 这正是旧判据「取最大值」藏了半年的土壤。
. (Join-Path $PSScriptRoot "video_fps_stats.ps1")

# 当前轮的宿主日志。每条判据行都要在**当时**带上「哪个后端、自适应哪一档」，
# 不能等汇总时再回头看：那时三轮的日志已经混在一起，说清"哪一轮"的成本比当时打一行高得多。
$script:activeHostLog = $null
# 逐轮的捕获事实与帧率统计，落进 summary.json 的 rounds 字段。
$script:rounds = New-Object System.Collections.ArrayList

# 本机环境里同时存在 `HTTPS_PROXY` 与 `https_proxy`（Windows 的变量名不区分大小写，
# 但两个键在进程环境块里各占一份）。`Start-Process` 组装子进程环境时把两者塞进同一个
# 字典，抛 `已添加项。字典中的关键字:"HTTPS_PROXY"` —— 与被测代码无关，是宿主环境问题，
# 表现却是「信令起不来」，很容易被当成回归去查。脚本只连本机与局域网，直接摘掉代理变量。
foreach ($proxyName in @("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY", "NO_PROXY")) {
    [Environment]::SetEnvironmentVariable($proxyName, $null, "Process")
}

# 「这次跑的是哪个后端」不再靠猜：host 自己打 `host_state capture_level=… capture_degraded=…`。
# capture_degraded=1 表示阶梯已经降过级 —— 那是运行时事实而不是缺陷，但必须可见：
# 悄悄降级之后拿 GDI 的数字去说「WGC 行不行」，正是这轮要修的病。
function Get-CaptureFacts([string]$logPath) {
    $facts = [pscustomobject]@{
        CaptureLevel = "unknown"; CaptureDegraded = "unknown"; Encoder = "unknown"
        FpsTarget = 0; HasLive = $false
    }
    if ([string]::IsNullOrWhiteSpace($logPath) -or -not (Test-Path $logPath)) { return $facts }
    $state = Select-String -Path $logPath -Pattern '^host_state capture_level=(\S+) capture_degraded=(\d+) encoder=(\S+)' |
        Select-Object -Last 1
    if ($state) {
        $facts.CaptureLevel = $state.Matches[0].Groups[1].Value
        $facts.CaptureDegraded = [int]$state.Matches[0].Groups[2].Value
        $facts.Encoder = $state.Matches[0].Groups[3].Value
    }
    $live = Select-String -Path $logPath -Pattern '^video_live fps=[\d.]+ kbps=[\d.]+ target_kbps=\d+ fps_target=(\d+)' |
        Select-Object -Last 1
    if ($live) {
        $facts.FpsTarget = [int]$live.Matches[0].Groups[1].Value
        $facts.HasLive = $true
    }
    return $facts
}

function Format-CaptureFacts($facts) {
    $level = if ($facts.HasLive) { Format-AdaptiveFpsLevel -FpsTarget $facts.FpsTarget } else { "n/a" }
    return ("capture_level={0} capture_degraded={1} encoder={2} fps_target={3} adaptive_level={4}" -f `
            $facts.CaptureLevel, $facts.CaptureDegraded, $facts.Encoder,
            $(if ($facts.HasLive) { $facts.FpsTarget } else { "n/a（还没出现 video_live）" }), $level)
}

function Add-Check([string]$name, [bool]$ok, [string]$detail) {
    # 每条判据都拖一条「这一轮的后端与自适应档位」：注入判据、时延判据、帧率判据全都受后端影响，
    # 只给数字不给上下文，读的人还得回去翻日志才知道是哪条路径跑出来的。
    $full = "$detail · " + (Format-CaptureFacts (Get-CaptureFacts $script:activeHostLog))
    [void]$script:checks.Add([pscustomobject]@{ check = $name; ok = $ok; detail = $full })
    $tag = if ($ok) { "PASS" } else { "FAIL" }
    Write-Output ("[{0}] {1} — {2}" -f $tag, $name, $full)
}

if (-not $AllowRealInjection) {
    Write-Error "拒绝运行：本脚本会真实注入鼠标/键盘到本机桌面。确认只在这台机器的受控环境下跑，再加 -AllowRealInjection。"
    exit 2
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "../../..")).Path
$HostExe = Join-Path $RepoRoot "build/win_media/nycdesk_host.exe"
$TargetExe = Join-Path $RepoRoot "build/win_media/.e2e/win32_target.exe"
$Apk = Join-Path $RepoRoot "apps/android/app/build/outputs/apk/debug/app-debug.apk"
$DevTls = Join-Path $RepoRoot "build/dev-tls"
$Adb = "adb"

if ([string]::IsNullOrWhiteSpace($WorkDir)) { $WorkDir = Join-Path $RepoRoot "build/e2e/android-control" }
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

if (-not (Test-Path $TargetExe)) {
    # 受控目标窗口是测试工具，用 MinGW 编（不需要 MSVC / Windows SDK）。
    $targetDir = Join-Path $RepoRoot "build/win_media/.e2e"
    New-Item -ItemType Directory -Force -Path $targetDir | Out-Null
    Write-Host "构建受控目标窗口 → $TargetExe"
    # -limm32：win32_target 用 ImmAssociateContext/ImmDisableIME 关 IME；
    # MinGW（WinLibs UCRT 16.x）不会经 user32 传递依赖带进 imm32，缺它就链接失败。
    & g++ -O2 -o $TargetExe (Join-Path $PSScriptRoot "win32_target.cpp") -lgdi32 -luser32 -limm32 -static
    if (-not (Test-Path $TargetExe)) { Write-Error "目标窗口构建失败（需要 MinGW g++ 在 PATH）"; exit 2 }
}
foreach ($path in @($HostExe, $TargetExe, $Apk)) {
    if (-not (Test-Path $path)) { Write-Error "缺少构建产物：$path（先按文档的两条构建命令构建）"; exit 2 }
}
if (-not (Test-Path (Join-Path $DevTls "server.pem"))) { Write-Error "缺少 devcert：$DevTls"; exit 2 }
# 客户端要钉的是**签发 CA** 的 SPKI 指纹（D-053），与 host `--tls-pin` 钉的叶子证书是两条。
# 这个值由 devcert 生成器写出（`build/dev-tls/server.pin`），不再在脚本里手抄一份。
$CaPinFile = Join-Path $DevTls "server.pin"
if (-not (Test-Path $CaPinFile)) { Write-Error "缺少 $CaPinFile（客户端要钉的签发 CA SPKI 指纹，见 tools/test/gen_dev_cert.sh）"; exit 2 }
$CaPin = (Get-Content -Raw -Path $CaPinFile).Trim().ToLowerInvariant()
if ($CaPin -notmatch '^[0-9a-f]{64}$') { Write-Error "server.pin 不是 64 位 hex：$CaPin"; exit 2 }
# host 连信令也要钉的是**签发 CA**（D-053 之后改了语义）：`native/common/include/nycdesk/
# signaling/signaling_client.hpp` 写得很直白——叶子的 pin 只对切换前的旧客户端有意义，
# 新客户端拿叶子 pin 会得到 TLS_PIN_MISMATCH（实测报错原文：「对象 中间CA」）。
# 本脚本以前抄的是叶子 pin（7a6707d8…），那是旧语义；现在统一从 server.pin 取。
$Pin = $CaPin

function Now-Ms { return [int64]([DateTime]::UtcNow - [DateTime]::new(1970,1,1,0,0,0,[DateTimeKind]::Utc)).TotalMilliseconds }

# Wi-Fi ADB 会瞬时掉线（`device offline`）。掉线后 adb 的每条命令都可能卡住，
# 让整轮测试停在半路；这里统一在调用点兜底：发现掉线就重连一次再重试该命令。
function Ensure-Device([int]$Attempts = 3) {
    for ($i = 0; $i -lt $Attempts; $i++) {
        $list = (& $Adb devices 2>&1 | Out-String)
        if ($list -match "(?m)^\S+\s+device\b") { return $true }
        Write-Host "adb: 设备不在线，重连 $DeviceSerial（第 $($i + 1) 次）"
        & $Adb connect $DeviceSerial 2>&1 | Out-Null
        Start-Sleep -Seconds 2
    }
    return $false
}

function Invoke-Adb([string[]]$argv) {
    # adb 会把设备的警告打到 stderr（例如 MIUI 的 theme_config 缺失），在
    # $ErrorActionPreference='Stop' 下会被当成终止错误。这里局部降级，只取输出。
    $previous = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = & $Adb @argv 2>&1
        $text = ($out | Out-String)
        if ($text -match 'device offline|device not found|no devices/emulators found') {
            if (Ensure-Device) {
                $out = & $Adb @argv 2>&1
                $text = ($out | Out-String)
            }
        }
        return $text
    } finally {
        $ErrorActionPreference = $previous
    }
}

# 只收宿主与 App，**不动受控目标窗口**：第三轮（显式 GDI）要复用同一个窗口做运动激励，
# 重新拉起会让窗口回到 0,0 之外的状态，帧率激励就换了个对象。
function Stop-Host {
    Get-Process nycdesk_host -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Sleep -Milliseconds 300
    Invoke-Adb @("shell", "am", "force-stop", "com.nycdesk.app") | Out-Null
}

function Stop-Stale {
    Get-Process win32_target -ErrorAction SilentlyContinue | Stop-Process -Force
    Stop-Host
}

function Start-SignalingIfNeeded {
    $listening = (netstat -ano | Select-String ":$SignalPort\s+.*LISTENING")
    if ($listening) { Write-Host "signaling: 已有进程监听 $SignalPort"; return $null }
    $signalingExe = Join-Path $RepoRoot "bin/signaling-windows.exe"
    if (-not (Test-Path $signalingExe)) { Write-Error "缺少 $signalingExe（cd server/signaling && go build -o ../../bin/signaling-windows.exe ./cmd/signaling-windows）"; exit 2 }
    $log = Join-Path $WorkDir "signaling.log"
    # 发**完整链**（叶子 + 签发 CA）：W1.5 之后 Android 钉的是签发 CA，
    # 只给叶子会报 TLS_CHAIN_INCOMPLETE（链不足两张），连不上。
    $chain = Join-Path $DevTls "server-chain.pem"
    $certFile = if (Test-Path $chain) { $chain } else { Join-Path $DevTls "server.pem" }
    $proc = Start-Process -FilePath $signalingExe -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err" -ArgumentList @(
        "--listen", "[::]:$SignalPort",
        "--tls-cert", $certFile,
        "--tls-key", "$DevTls/server.key",
        "--require-tls"
    )
    Start-Sleep -Seconds 2
    Write-Host "signaling: 已启动 pid=$($proc.Id) log=$log"
    return $proc
}

function Start-Host([int]$fps, [string]$tag, [string]$capture = "") {
    $log = Join-Path $WorkDir "host-$tag.log"
    if (Test-Path $log) { Remove-Item $log -Force }
    $args = @(
        "--listen", "0.0.0.0:$HostPort",
        "--via-signaling", "127.0.0.1:$SignalPort",
        "--tls-pin", $Pin,
        "--pair-code", $PairCode,
        "--settings-file", (Join-Path $WorkDir "host-$tag-settings.json"),
        "--video",
        "--fps", "$fps",
        "--frames", "0",
        "--echo-input",
        "--print-port",
        # 注入授权：2026-12-01 起两个平台都**默认拒绝**（长驻不等于默认放权），
        # 只给 --echo-input 不再等于能注入。本脚本 13 项判据里有 5 项靠真实注入，
        # 漏了这个开关的表现是「会话建起来了、画面也来了，但 input_stats applied=0」，
        # 与链路故障长得一模一样 —— 上一轮真机就是这么卡住的（host 日志
        # `input_authorization=denied reason=no-allow-input`）。
        "--allow-input",
        # 会话通道默认 TLS，但 Android 壳目前还没有 SPKI pin 来源（native 侧的
        # nycdesk_connect_tls 已就绪，Dart 绑定与 pin 配置尚未接）。这条联调因此显式
        # 走明文：不静默、不假装加密。壳接上 TLS 后改成 --peer-tls-pin。
        "--insecure-plaintext", "--allow-unauthenticated"
    )
    # 捕获后端**默认不传**：不传 `--capture` 时宿主走产品自己的阶梯
    # （Windows：wgc → dxgi → wgc_window → gdi，native/host/main.cpp:242），与桌面壳被控模式
    # 的行为一致。旧版这里写死 `--capture gdi`，而 `--capture` 会把 capture_forced 置真
    # （main.cpp:752），阶梯只剩一级、初始化失败也不降级（host_runner.cpp:542）——
    # 于是每轮量的都是「WGC 被策略禁用时才用」的兜底路径，产品默认那条从来没进过验收
    # （2026-12-03 之前所有 e2e 日志里 capture_level 一律是 gdi，没有一条是 wgc）。
    if (-not [string]::IsNullOrWhiteSpace($capture)) {
        $args += @("--capture", $capture)
    }
    # 注入闸门是**两道**（docs/test-injection-gate.md）：宿主 CLI 的 --allow-input（上面已给）
    # 加上平台层 WinInput::Send() 对进程环境 NYCDESK_ALLOW_INJECT=1 的判定。桌面壳走被控模式时
    # 由 controlled_host.dart 两样一起给，这里等价地给一份，缺一道的表现是 input_rx 一条不少、
    # 目标窗口却一动不动（input_authorization=denied reason=no-allow-inject-env）。
    # 只在**本脚本起的宿主进程**上生效：设完立刻还原，别污染 adb / 目标窗口那些子进程。
    $previousInject = [Environment]::GetEnvironmentVariable("NYCDESK_ALLOW_INJECT", "Process")
    [Environment]::SetEnvironmentVariable("NYCDESK_ALLOW_INJECT", "1", "Process")
    try {
        $proc = Start-Process -FilePath $HostExe -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err" -ArgumentList $args
    } finally {
        [Environment]::SetEnvironmentVariable("NYCDESK_ALLOW_INJECT", $previousInject, "Process")
    }
    $code = $null
    for ($i = 0; $i -lt 100; $i++) {
        Start-Sleep -Milliseconds 200
        if (Test-Path $log) {
            $line = Select-String -Path $log -Pattern "pair_code=<redacted>\s+pair_code_len=$($PairCode.Length)\s+device_id=" |
                Select-Object -First 1
            if ($line) { $code = $PairCode; break }
        }
    }
    if (-not $code) { Write-Error "host 没有打印脱敏的注册成功行（pair_code=<redacted>），见 $log" ; exit 1 }
    $captureLabel = if ([string]::IsNullOrWhiteSpace($capture)) { "<产品默认阶梯>" } else { $capture }
    Write-Host "host: pid=$($proc.Id) fps=$fps capture=$captureLabel pair_code=<redacted> pair_code_len=$($PairCode.Length) log=$log"
    return [pscustomobject]@{ Process = $proc; Log = $log; PairCode = $code; Args = @($args) }
}

# 一轮结束时的帧率判据 + 该轮的捕获事实。两轮（默认阶梯 / 显式 GDI）各调一次，
# **各出一条判据**：它们是两条后端路径的两种能力，取优或平均等于什么都没说。
# 注意它**不返回值**（记录进 $script:rounds）：判据行走 Add-Check 的 Write-Output，
# 一旦调用处写成 `$x = Add-VideoRoundChecks …`，那几行判据就被吞进变量、屏幕上什么都看不到。
function Add-VideoRoundChecks {
    param([string]$tag, [string]$label, [string]$fpsCheckName)

    $logPath = Join-Path $WorkDir "host-$tag.log"
    $videoLine = Select-String -Path $logPath -Pattern "video_tx frames=(\d+) bytes=(\d+) keyframes=(\d+)" | Select-Object -Last 1
    if (-not $videoLine) {
        Add-Check $fpsCheckName $false "host 没打印 video_tx（见 $logPath）"
        return
    }
    $frames = [int]$videoLine.Matches[0].Groups[1].Value
    # 静止跳过数取 video_tx 行上的累计 `skipped=`。旧脚本按 `video_static skipped=N` 这个
    # **不存在的前缀**解析（真机日志里是 `video_static leave skipped=291`），于是它永远打印
    # 「静止跳过 0 帧」：合法的「一帧都没跳」与「什么都没解析到」在那种判据下不可区分。
    $skippedMatch = [regex]::Match($videoLine.Line, "skipped=(\d+)")
    $staticSkipped = if ($skippedMatch.Success) { [int]$skippedMatch.Groups[1].Value } else { "未解析到" }

    $windows = @(Get-VideoLiveWindows -LogPath $logPath)
    $verdict = Get-VideoFpsVerdict -Windows $windows -FloorFps $FpsFloor -P95CapMs $FpsP95CapMs `
        -MinWindows $MinSteadyWindows -Label $label
    $detail = ("{0}：{1} · 会话共 {2} 帧 / 静止跳过 {3} 帧（静止不发媒体，端到端均值不可用）" -f `
            $label, $verdict.Detail, $frames, $staticSkipped)
    Add-Check $fpsCheckName $verdict.Ok $detail

    $facts = Get-CaptureFacts $logPath
    $record = [pscustomobject]@{
        round                = $label
        log                  = $logPath
        capture_level        = $facts.CaptureLevel
        capture_degraded     = $facts.CaptureDegraded
        encoder              = $facts.Encoder
        fps_target_end       = $(if ($facts.HasLive) { $facts.FpsTarget } else { $null })
        adaptive_level_end   = $(if ($facts.HasLive) { Format-AdaptiveFpsLevel -FpsTarget $facts.FpsTarget } else { "n/a" })
        frames               = $frames
        static_skipped       = $staticSkipped
        steady_ok            = $verdict.Ok
        steady_windows       = $verdict.SteadyCount
        log_windows          = $verdict.WindowsTotal
        warmup_excluded      = $verdict.WarmupOut
        static_excluded      = $verdict.StaticOut
        fps_median           = ConvertTo-ReportNumber $verdict.Stats.MedianFps
        median_interval_ms   = ConvertTo-ReportNumber $verdict.Stats.MedianMs 1
        p95_interval_ms      = ConvertTo-ReportNumber $verdict.Stats.P95Ms 1
        fps_floor            = $FpsFloor
        p95_cap_ms           = ConvertTo-ReportNumber $verdict.P95CapMs 1
        min_steady_windows   = $MinSteadyWindows
        reasons              = @($verdict.Reasons)
    }
    [void]$script:rounds.Add($record)
}

# 把本机 devcert 的身份按**产品自己的运维下发路径**交给 App：`filesDir/endpoint.json`。
#
# 为什么不再只靠 `--ez devtrust true`：debug APK 现在随包内置了一份**已签名**的 manifest
# （生产端点）。`ManifestTrust.resolve` 的规则是「内置那份验得通就不进开发信任值」，于是
# devtrust 只能让 trust 层不报错、拿不到这台 devcert 的 pin。而端点配置文件是产品里就有的
# 一层：它的 `pins` 会被连接页填进 pin 框，用户层（intent 给的 host/port）只覆盖地址、
# 身份继承配置层——两条链路都走产品代码，没有为测试开洞。
function Install-EndpointConfig {
    if ([string]::IsNullOrWhiteSpace($CaPin)) { throw "CaPin 为空" }
    $document = [ordered]@{
        schema        = 1
        version       = 20261202
        endpoints     = @(
            [ordered]@{ host = $HostIp; port = $SignalPort; pins = @($CaPin) }
        )
        valid_from    = "2026-12-02T00:00:00Z"
        valid_until   = "2099-12-31T00:00:00Z"
    }
    $local = Join-Path $WorkDir "endpoint.json"
    # 必须是无 BOM 的 UTF-8：App 侧按 UTF-8 解，BOM 不是合法 JSON 前缀。
    $json = $document | ConvertTo-Json -Depth 5 -Compress
    [System.IO.File]::WriteAllText($local, $json, (New-Object System.Text.UTF8Encoding($false)))
    $b64 = [Convert]::ToBase64String([System.IO.File]::ReadAllBytes($local))
    # files/ 目录在「刚装完 / pm clear 之后」还不存在（要等 App 第一次跑起来才建），
    # 而 run-as 的 cwd 就是 App 数据目录，所以先自己建一次——否则重定向会报
    # `cat: files/endpoint.json: No such file or directory`，看起来像 run-as 失败。
    Invoke-Adb @("shell", "run-as", "com.nycdesk.app", "mkdir", "-p", "files") | Out-Null
    # 用 base64 走 run-as：单纯 `adb push` 进 /data/local/tmp 还需要 App 进程能读那个目录，
    # 而 run-as 是 debug 构建自带的入口，不依赖 SELinux 对 app 域读 shell 临时目录的放行。
    Invoke-Adb @("shell", "run-as com.nycdesk.app sh -c 'echo $b64 | base64 -d > files/endpoint.json'") | Out-Null
    $check = (Invoke-Adb @("shell", "run-as", "com.nycdesk.app", "cat", "files/endpoint.json")).Trim()
    if ($check -notmatch '"pins"') {
        Write-Error "endpoint.json 没写进设备（run-as 失败？）：$check"
        exit 2
    }
    Write-Host "endpoint.json: 已下发 host=$HostIp port=$SignalPort pins=$CaPin"
}

# MIUI（com.lbe.security.miui）在「装完 / 清数据后首启」会弹它自己的通知授权框，
# 那**不是** Google 的 POST_NOTIFICATIONS，`pm grant` 挡不住；它会盖住 App 界面
# （topResumedActivity 变成 GrantPermissionsActivity），而 App 的 auto_connect 恰好在首帧
# 前后跑，于是「第一次连接」经常撞在对话框弹出那一拍上。这里把对话框点掉 —— 只点
# 「允许 / 始终允许」，不碰任何其它按钮。
function Approve-ConsentDialogs([int]$Rounds = 3) {
    for ($round = 0; $round -lt $Rounds; $round++) {
        $tapped = $false
        try {
            $path = Get-UiDump "ui-consent"
            [xml]$doc = Get-Content -Path $path -Encoding UTF8
            foreach ($node in (Get-Nodes $doc)) {
                if ($node.GetAttribute("class") -ne "android.widget.Button") { continue }
                $text = $node.GetAttribute("text")
                # 只认「允许 / 始终允许」这两个按钮。**不能用 `-match "允许"`**：
                # 「不允许」也含「允许」，匹配到它会点掉拒绝项（真机上会点出第二个问题）。
                if ($text -notmatch "^(始终允许|允许)$") { continue }
                $bounds = Get-Bounds $node
                if ($null -eq $bounds) { continue }
                $x = [int](($bounds.Left + $bounds.Right) / 2)
                $y = [int](($bounds.Top + $bounds.Bottom) / 2)
                Write-Host "系统对话框：点「$text」（$x,$y）"
                Invoke-Adb @("shell", "input", "tap", "$x", "$y") | Out-Null
                Start-Sleep -Milliseconds 600
                $tapped = $true
                break
            }
        } catch {
            # uiautomator 在 30fps 视频下取不到 idle state 是常态；这一拍放弃即可。
        }
        if (-not $tapped) { return }
    }
}

function Start-AppSession([string]$code) {
    # devtrust=true：debug 源集里唯一的开发身份入口（`--ez devtrust true`）；
    # plaintext=true：会话通道走明文。**必须显式请求**——2026-12-01 起 SessionTransport
    # 把「没有 session_pins 就静默降级明文」删了，不请求会被判成 Refused，而不是悄悄明文。
    # 本轮 host 用 `--insecure-plaintext`（会话通道 TLS 的 pin 还没有下发来源），两边一致。
    Invoke-Adb @("shell", "am", "start", "-n", "com.nycdesk.app/.MainActivity",
        "--es", "host", $HostIp, "--ei", "port", "$SignalPort",
        "--es", "code", $code, "--ez", "auto_connect", "true",
        "--ez", "devtrust", "true", "--ez", "plaintext", "true") | Out-Null
    # 首启的 MIUI 授权框若还在，auto_connect 会撞在它弹出那一刻（真机实测）。
    # 已经点过「始终允许」时这里什么都不做。
    Start-Sleep -Milliseconds 700
    Approve-ConsentDialogs -Rounds 1
}

# 左键锁存的一键切换：展开「更多」→ 点「按住左键」→ 收起。
# 为什么不是直接点常驻按钮：2026-11-30 起锁存键挪进了工具条的二级菜单（截图见
# build/e2e/android-control/ui-more.xml），菜单展开时会盖住采集板下半屏，所以点完必须收起。
function Invoke-LatchToggle($geometry) {
    Invoke-Tap $geometry.moreButton "更多"
    Start-Sleep -Milliseconds 400
    Invoke-Tap $geometry.latch "按住左键"
    Start-Sleep -Milliseconds 300
    Invoke-Tap $geometry.collapseButton "收起更多"
    Start-Sleep -Milliseconds 300
}

# 会话成立 = 本轮的 host 进程（按 pid 精确匹配）上有 ESTABLISHED。
# 只按端口匹配会把上一轮残留的连接当成本轮，这是最容易被忽略的一类假绿。
function Wait-Session([int]$hostPid, [int]$timeoutSec = 25) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $lines = netstat -ano | Select-String ":$HostPort\s"
        foreach ($line in $lines) {
            if ($line -match "ESTABLISHED\s+$hostPid\s*$") { return $true }
        }
        Start-Sleep -Milliseconds 300
    }
    return $false
}

# 只返回**本地路径**：PowerShell 的函数返回值会把 XmlDocument 拆散，
# 让调用方自己 [xml] 读文件最不容易出错。
function Get-UiDump([string]$name) {
    $remote = "/sdcard/$name.xml"
    $local = Join-Path $WorkDir "$name.xml"
    if (Test-Path $local) { Remove-Item $local -Force }
    Invoke-Adb @("shell", "rm", "-f", $remote) | Out-Null
    $dumpOut = (Invoke-Adb @("shell", "uiautomator", "dump", $remote)).Trim()
    Write-Host "uiautomator: $dumpOut"
    $pulled = Invoke-Adb @("pull", $remote, $local)
    if (-not (Test-Path $local)) { throw "UI dump 失败（$name）：$pulled" }
    return $local
}

function Get-Nodes($doc) { return $doc.SelectNodes("//node") }

# 读「画面：1920×1080 · …」这一行，拿到远端真实帧尺寸（LetterboxFit 的 aspect 来源）。
# 2026-11-30 起这行从会话状态行挪进了**信息面板**（工具条「信息」），所以要先把面板打开。
function Get-RemoteSize($doc) {
    foreach ($node in (Get-Nodes $doc)) {
        $text = $node.GetAttribute("text")
        if ($text -match "画面[：:\s]*(\d+)\s*×\s*(\d+)") {
            return [pscustomobject]@{ Width = [int]$Matches[1]; Height = [int]$Matches[2] }
        }
    }
    return $null
}

function Get-Bounds($node) {
    $b = $node.GetAttribute("bounds")
    if ($b -notmatch "\[(-?\d+),(-?\d+)\]\[(-?\d+),(-?\d+)\]") { return $null }
    return [pscustomobject]@{
        Left = [int]$Matches[1]; Top = [int]$Matches[2]; Right = [int]$Matches[3]; Bottom = [int]$Matches[4]
    }
}

# 采集板 = content-desc 为「输入采集板」的自定义 View。
# 不用「class=android.view.View 的最高那个」来猜：视频 Surface 的 accessibility class
# 也是 android.view.View，靠尺寸猜会把它当成采集板（踩过一次）。
function Get-PadRect($doc) {
    foreach ($node in (Get-Nodes $doc)) {
        if ($node.GetAttribute("content-desc") -eq "输入采集板") { return (Get-Bounds $node) }
    }
    return $null
}

function Get-NodeRectByText($doc, [string]$pattern) {
    foreach ($node in (Get-Nodes $doc)) {
        if ($node.GetAttribute("text") -match $pattern) { return (Get-Bounds $node) }
    }
    return $null
}

# 按 content-desc 找（前缀匹配）：工具条与浮动面板的按钮只有 desc 是稳定的，
# 文案会变（「更多」展开后变「收起」、「展开」变「最小化」），desc 不变。
function Get-NodeRectByDesc($doc, [string]$pattern) {
    foreach ($node in (Get-Nodes $doc)) {
        if ($node.GetAttribute("content-desc") -match $pattern) { return (Get-Bounds $node) }
    }
    return $null
}

function Get-RectCenter($rect) {
    if ($null -eq $rect) { return $null }
    return [pscustomobject]@{
        X = [int](($rect.Left + $rect.Right) / 2)
        Y = [int](($rect.Top + $rect.Bottom) / 2)
    }
}

function Invoke-Tap($rect, [string]$what) {
    $c = Get-RectCenter $rect
    if ($null -eq $c) { throw "找不到要点控件：$what" }
    Invoke-Adb @("shell", "input", "tap", "$($c.X)", "$($c.Y)") | Out-Null
}

function Get-NodeRectByClass($doc, [string]$classPattern) {
    foreach ($node in (Get-Nodes $doc)) {
        if ($node.GetAttribute("class") -match $classPattern) {
            $b = Get-Bounds $node
            if ($null -ne $b -and ($b.Bottom - $b.Top) -gt 20) { return $b }
        }
    }
    return $null
}

# 复刻 LetterboxFit.contain：采集板内「画面内容矩形」的位置，归一化只相对它算。
function Get-ContentRect($padRect, $remote) {
    $w = [double]($padRect.Right - $padRect.Left)
    $h = [double]($padRect.Bottom - $padRect.Top)
    $aspect = if ($remote -and $remote.Height -gt 0) { [double]$remote.Width / [double]$remote.Height } else { 16.0 / 9.0 }
    if (($w / $h) -gt $aspect) {
        $contentWidth = $h * $aspect
        $contentHeight = $h
        $offsetX = ($w - $contentWidth) / 2.0
        $offsetY = 0.0
    } else {
        $contentWidth = $w
        $contentHeight = $w / $aspect
        $offsetX = 0.0
        $offsetY = ($h - $contentHeight) / 2.0
    }
    return [pscustomobject]@{
        X = $padRect.Left + $offsetX; Y = $padRect.Top + $offsetY
        Width = $contentWidth; Height = $contentHeight
    }
}

# 远端归一化坐标 (0..10000) → 手机上要点的像素点
function ConvertTo-PadPixel($content, [int]$xNorm, [int]$yNorm) {
    return [pscustomobject]@{
        X = [int][math]::Round($content.X + ($xNorm / 10000.0) * $content.Width)
        Y = [int][math]::Round($content.Y + ($yNorm / 10000.0) * $content.Height)
    }
}

# 远端正屏幕像素 → 归一化坐标（与 host 侧 DisplayMap::ToPhysical 的 (w-1) 口径一致）
function ConvertTo-NormFromScreen([int]$x, [int]$y, [int]$screenWidth, [int]$screenHeight) {
    return [pscustomobject]@{
        X = [int][math]::Round($x * 10000.0 / ($screenWidth - 1))
        Y = [int][math]::Round($y * 10000.0 / ($screenHeight - 1))
    }
}

function Get-TargetState([string]$statePath) {
    if (-not (Test-Path $statePath)) { return $null }
    return (Get-Content -Raw -Path $statePath | ConvertFrom-Json)
}

function Set-TargetForeground([int64]$hwnd) {
    Add-Type -Namespace E2E -Name Win -MemberDefinition @'
[DllImport("user32.dll")] public static extern System.IntPtr SendMessage(System.IntPtr h, uint m, System.IntPtr w, System.IntPtr l);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(System.IntPtr h);
'@ -ErrorAction SilentlyContinue
    $h = [System.IntPtr]::new($hwnd)
    [void][E2E.Win]::SetForegroundWindow($h)
    [void][E2E.Win]::SendMessage($h, 0x8001, [System.IntPtr]::Zero, [System.IntPtr]::Zero)  # WM_APP+1 = 复位位置并置前
}

function Get-ScreenSize {
    Add-Type -Namespace E2E -Name Screen -MemberDefinition @'
[DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
'@ -ErrorAction SilentlyContinue
    return [pscustomobject]@{ Width = [E2E.Screen]::GetSystemMetrics(0); Height = [E2E.Screen]::GetSystemMetrics(1) }
}

# 设备的物理分辨率。**不能拿 uiautomator 的 bounds 当控件尺寸**：系统的可见区域被导航条
# 裁掉一条（本机 2400 → 2316），而主控的 stage 是 edge-to-edge、铺满整块物理屏，
# 于是 bounds 比控件实际高度少 84px。差这一条会让「画面内容矩形」整体上移 42px，
# 按它挑的 pad 点算出来的客户端落点偏低 75px —— 误差刚好够让点击从按钮上滑过去。
function Get-DeviceSize {
    $text = (Invoke-Adb @("shell", "wm", "size")).Trim()
    $match = [regex]::Match($text, "(\d+)x(\d+)")
    if (-not $match.Success) { return $null }
    return [pscustomobject]@{ Width = [int]$match.Groups[1].Value; Height = [int]$match.Groups[2].Value }
}

function Wait-Until([scriptblock]$condition, [int]$timeoutMs = 3000, [int]$pollMs = 50) {
    $deadline = (Get-Date).AddMilliseconds($timeoutMs)
    while ((Get-Date) -lt $deadline) {
        $value = & $condition
        if ($value) { return $value }
        Start-Sleep -Milliseconds $pollMs
    }
    return $null
}

function Get-InputRx([string]$logPath) {
    if (-not (Test-Path $logPath)) { return @() }
    $lines = Select-String -Path $logPath -Pattern "^input_rx (\{.*\}) at_us=(\d+)$"
    $result = @()
    foreach ($line in $lines) {
        $json = $line.Matches[0].Groups[1].Value
        $at = [int64]$line.Matches[0].Groups[2].Value
        $obj = $json | ConvertFrom-Json
        $result += [pscustomobject]@{ At = $at; Message = $obj }
    }
    return $result
}

function Get-TargetEvents([string]$path) {
    if (-not (Test-Path $path)) { return @() }
    $result = @()
    foreach ($line in (Get-Content -Path $path)) {
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        try { $result += ($line | ConvertFrom-Json) } catch { }
    }
    return $result
}

# ---------------------------------------------------------------------------
# 0) 准备
# ---------------------------------------------------------------------------
Write-Output "== 环境 =="
Write-Output "repo      : $RepoRoot"
Write-Output "work dir  : $WorkDir"
Stop-Stale
if (-not (Ensure-Device)) {
    $device = (Invoke-Adb @("devices")).Trim()
    Write-Error "adb 看不到设备：$device"; exit 2
}
$screen = Get-ScreenSize
Write-Output "主机屏幕  : $($screen.Width)x$($screen.Height)"
Invoke-Adb @("install", "-r", $Apk) | Out-Null
# 清一次 App 数据：上一轮留下的用户层（host/port）与手填会话 pin 会把本轮连到旧地址，
# 这类「看起来像 pin 不匹配」的假红排查成本很高。清完再下发本轮的端点配置。
Invoke-Adb @("shell", "pm", "clear", "com.nycdesk.app") | Out-Null
# Android 13+ 的通知权限不授权，首启会弹系统对话框把「自动连接」挡在后面（真机实测：
# topResumedActivity 停在 com.lbe.security.miui/...GrantPermissionsActivity，脚本就卡在
# Wait-Session 里）。这是系统权限、不是产品逻辑，HIL 里直接授权，别把「有没有点允许」
# 误测成链路故障。API < 33 上这条会报 Unknown permission，忽略即可。
Invoke-Adb @("shell", "pm", "grant", "com.nycdesk.app", "android.permission.POST_NOTIFICATIONS") | Out-Null
Install-EndpointConfig
# 先首启一次把 MIUI 自己的授权框点掉，再 force-stop：这样两轮会话启动时都不会有
# 对话框和 auto_connect 抢同一拍。点不到也不阻塞，后面 Start-AppSession 里还有一次。
Invoke-Adb @("shell", "am", "start", "-n", "com.nycdesk.app/.MainActivity") | Out-Null
Start-Sleep -Seconds 2
Approve-ConsentDialogs
Invoke-Adb @("shell", "am", "force-stop", "com.nycdesk.app") | Out-Null
Start-Sleep -Milliseconds 500
$signaling = Start-SignalingIfNeeded

# ---------------------------------------------------------------------------
# 1) 几何探针（低帧率）：uiautomator 在 30fps 视频下必然取不到 idle state，
#    所以先用 2fps 跑一轮把采集板/锁存键/输入框的位置读出来，再进 30fps 的测量轮。
#    几何与帧率无关，读数来自同一份布局代码。
# ---------------------------------------------------------------------------
Write-Output ""
Write-Output "== 1) 几何探针（fps=$GeometryFps）=="
Stop-Stale
$hostGeo = Start-Host -fps $GeometryFps -tag "geometry"
$script:activeHostLog = $hostGeo.Log
Start-AppSession -code $hostGeo.PairCode
if (-not (Wait-Session -hostPid $hostGeo.Process.Id -timeoutSec 25)) { Write-Error "几何轮：会话没建立（host 日志 $($hostGeo.Log)）"; exit 1 }
Start-Sleep -Seconds 3
$uiPath = Get-UiDump "ui-geometry"
[xml]$doc = Get-Content -Path $uiPath -Encoding UTF8
$padRect = Get-PadRect $doc
# 工具条三个入口的矩形：几何轮里一次取到，测量轮直接复用（同一份布局代码、
# 每次冷启动都回到默认锚点，所以两轮坐标一致 —— 这也是本脚本两轮结构的由来）。
$infoBtn = Get-NodeRectByDesc $doc "信息面板"
$moreBtn = Get-NodeRectByDesc $doc "更多"
$kbToggle = Get-NodeRectByDesc $doc "控制面板最小化"
if ($null -eq $infoBtn -or $null -eq $moreBtn -or $null -eq $kbToggle) {
    Write-Error "会话页工具条没取到（信息=$infoBtn 更多=$moreBtn 键盘面板=$kbToggle）；见 $uiPath"; exit 1
}

# 远端帧尺寸：打开「信息」面板读一行，读完立刻关掉（它会盖住采集板左上角）。
$remote = $null
Invoke-Tap $infoBtn "信息"
Start-Sleep -Milliseconds 500
$uiInfo = Get-UiDump "ui-info"
[xml]$docInfo = Get-Content -Path $uiInfo -Encoding UTF8
$remote = Get-RemoteSize $docInfo
Invoke-Tap (Get-NodeRectByDesc $docInfo "关闭信息面板") "关闭信息面板"
Start-Sleep -Milliseconds 300

# 左键锁存：2026-11-30 起从常驻按钮挪进工具条「更多」的二级菜单里。
# 展开 → 读「按住左键」与「收起」→ 收起回默认态（面板会盖住采集板下半屏）。
Invoke-Tap $moreBtn "更多"
Start-Sleep -Milliseconds 500
$uiMore = Get-UiDump "ui-more"
[xml]$docMore = Get-Content -Path $uiMore -Encoding UTF8
$latchRect = Get-NodeRectByText $docMore "按住左键|左键锁存中"
$collapseBtn = Get-NodeRectByDesc $docMore "更多：缩放档位"
if ($null -eq $latchRect) { Write-Error "「更多」菜单里没有「按住左键」；见 $uiMore"; exit 1 }
Invoke-Tap $collapseBtn "收起更多"
Start-Sleep -Milliseconds 300

# 软键盘输入框：控制面板默认是折叠的（只剩标题栏），点「展开」才拿得到 EditText。
Invoke-Tap $kbToggle "展开键盘面板"
Start-Sleep -Milliseconds 500
$uiKb = Get-UiDump "ui-keyboard"
[xml]$docKb = Get-Content -Path $uiKb -Encoding UTF8
$editRect = Get-NodeRectByClass $docKb "android.widget.EditText"
Invoke-Tap (Get-NodeRectByDesc $docKb "控制面板最小化") "最小化键盘面板"
Start-Sleep -Milliseconds 300

# 采集板的**真实**盒子：bounds 的右下角被系统栏裁过，贴上顶/贴左时高度按物理屏补齐
# （见 Get-DeviceSize 的说明）。位置、宽度仍然用 bounds 的数。
$padBox = $padRect
$deviceSize = Get-DeviceSize
if ($null -ne $padRect -and $null -ne $deviceSize -and
    $padRect.Left -eq 0 -and $padRect.Top -eq 0 -and
    $deviceSize.Height -gt ($padRect.Bottom - $padRect.Top)) {
    $padBox = [pscustomobject]@{
        Left = 0; Top = 0; Right = $padRect.Right; Bottom = $deviceSize.Height
    }
}

# 远端帧尺寸是归一化坐标的唯一分母，取不到就不许继续（否则落点全偏，报出来的
# 却是「点击没打中按钮」，排查方向整个跑偏）。
$geometry = [pscustomobject]@{
    remote = $remote
    pad = $padBox
    latch = $latchRect
    edit = $editRect
    infoButton = $infoBtn
    moreButton = $moreBtn
    kbToggle = $kbToggle
    collapseButton = $collapseBtn
    content = (Get-ContentRect $padBox $remote)
}
$geometry | ConvertTo-Json -Depth 4 | Set-Content -Path (Join-Path $WorkDir "geometry.json") -Encoding UTF8
Add-Check "geometry_pad" ($null -ne $padRect) ("采集板 = " + ($padRect | ConvertTo-Json -Compress))
Add-Check "geometry_latch" ($null -ne $latchRect) ("按住左键（更多菜单）= " + ($latchRect | ConvertTo-Json -Compress))
Add-Check "geometry_edit" ($null -ne $editRect) ("键盘输入框 = " + ($editRect | ConvertTo-Json -Compress))
Add-Check "geometry_remote" ($null -ne $remote) ("远端帧 = " + ($remote | ConvertTo-Json -Compress))
# 标定点挑选与后面的 ±2px 校验、拖动起止点都用这一份内容矩形：必须在标定**之前**赋值，
# 否则 Get-CalPadPoint 拿到 $null，算出来是 pad(0,0) —— 2026-12-03 第一次修完就踩了这个
# （标定点击全打到屏幕左上角，归一值恒为 0,0）。
$content = $geometry.content
if ($null -eq $padRect -or $null -eq $latchRect -or $null -eq $remote) { Write-Error "几何没取全，后续步骤无法定位；见 $WorkDir/ui-geometry.xml / ui-info.xml / ui-more.xml"; exit 1 }
Stop-Stale

# ---------------------------------------------------------------------------
# 2) 测量轮
# ---------------------------------------------------------------------------
Write-Output ""
Write-Output "== 2) 真实注入测量轮（fps=$Fps）=="
$hostRun = Start-Host -fps $Fps -tag "measure"
$script:activeHostLog = $hostRun.Log
$connectAt = Now-Ms
Start-AppSession -code $hostRun.PairCode
if (-not (Wait-Session -hostPid $hostRun.Process.Id -timeoutSec 25)) { Write-Error "测量轮：会话没建立（host 日志 $($hostRun.Log)）"; exit 1 }
$connectAt = Now-Ms

# 不要在测量轮复现滚动：采集板在 ScrollView 里，滚动是**惯性**行为，
# 两轮落点不可能逐像素一致；而几何轮取的是**未滚动**时的板子位置（滚动只为找输入框），
# 所以测量轮保持在顶部才是同一个布局。（真机实测：加滚动复现后点击直接打空，MouseButton=0）
$targetLog = Join-Path $WorkDir "target-events.jsonl"
$targetState = Join-Path $WorkDir "target-state.json"
# Remove-Item 在本机可能被安全删除钩子拦（文件不存在时抛错而不是静默），用 .NET 删更稳。
foreach ($stale in @($targetLog, $targetState)) { try { [System.IO.File]::Delete($stale) } catch {} }
$targetProc = Start-Process -FilePath $TargetExe -PassThru -ArgumentList @(
    "--log", $targetLog, "--state", $targetState, "--place"
)
$state = Wait-Until { Get-TargetState $targetState } 5000
if ($null -eq $state) { Write-Error "目标窗口没起来"; exit 1 }
$hwnd = [int64]$state.hwnd
Set-TargetForeground $hwnd
# 置前后给窗口 1.5s 稳定：抢前台是 AttachThreadInput + SetForegroundWindow，
# 紧接着的第一条注入在慢机上会落在"还没真正前台"的瞬间（真机实测过点击打空）。
Start-Sleep -Milliseconds 1500
$state = Get-TargetState $targetState
Add-Check "target_foreground" ([bool]$state.foreground) ("目标窗口 hwnd=$hwnd rect=" + ($state.rect -join ","))

# ---------------------------------------------------------------------------
# 坐标标定（pad 像素 → 目标窗口客户区像素）
#
# 为什么不再按 LetterboxFit 自己算：2026-11-30 之后采集板的 fit 走 RemoteViewport
# （本地缩放/平移与 fit 共用同一份状态），脚本里复刻的那套 contain 数学与它**不再等价**。
# 表现很隐蔽：拖动位移是对的（起止点用同一套错误映射，误差抵消），绝对点击却偏 100 px 左右
# —— 判据是绝对落点，于是报「没点中按钮」，而链路其实完全正常。
# 这里改成闭环标定：在两个已知 pad 点上各点一次，从目标窗口自己记录到的客户区坐标反解
# 线性映射。点在哪、偏移多少都由被测端自己报，脚本不再假设布局。
#
# 标定点必须落在**父窗口自己**的客户区里（2026-12-03 真机，12/14 那次）：
# 受控目标的子控件会吃掉 WM_LBUTTONDOWN —— 按钮在客户区 40,200 + 260×90，EDIT 在
# 40,320 + 760×44。上一版把第一个标定点放在 pad(400,1100)，它恰好落进 EDIT 那条带子
# （客户区 y≈331），父窗口一条 lbuttondown 都收不到；脚本当时按「事件条数变多」判成功，
# 于是把**热身点击**那条旧 lbuttondown 当成这一次的结果，反解出 ax=0.947/bx=573.3，
# 再把按钮中心反算成 pad x=-426（界外），点击一个都没落到按钮上、报「落点算错了」。
# 现在按**时间戳**认事件，且标定点只取屏幕 (900,550)/(900,750)：客户区 x≈892、y≈519/719，
# 离 EDIT 右边界(800)与下边界(364)都有 90px 以上余量，落哪都不会进子控件。
# ---------------------------------------------------------------------------
# 两个标定点必须在 x、y 上**都**不同：只变一个轴时另一轴的斜率是 0/0 = NaN，而 NaN 与任何
# 数比较都为假 —— `Abs(NaN) -lt 0.2`、`Abs(NaN - expect) -gt tol` 全都不成立，于是所有斜率
# 断言都会「通过」，再把按钮中心反算成 NaN 去 adb（2026-12-03 第二次真机跑就卡在这里，
# 和 coerceIn 对 NaN 不生效是同一个陷阱）。这里两点落在屏幕 (700,550)/(1100,750)：
# 客户区 (692,519)/(1092,719)，y 在 EDIT 带子(320..364)之外、x 在按钮之外，落哪都进父窗口。
$calScreen1 = [pscustomobject]@{ X = 700; Y = 550 }
$calScreen2 = [pscustomobject]@{ X = 1100; Y = 750 }
function Get-CalPadPoint([pscustomobject]$screenPoint) {
    $norm = ConvertTo-NormFromScreen $screenPoint.X $screenPoint.Y $screen.Width $screen.Height
    return (ConvertTo-PadPixel $content $norm.X $norm.Y)
}
$calP1 = Get-CalPadPoint $calScreen1
$calP2 = Get-CalPadPoint $calScreen2
# 目标窗口自己记的 lbuttondown 条数 / 最新一条。
# 判据用「**lbuttondown** 的条数变多」而不是「日志里的总条数变多」：后者会被任何无关事件
# （键盘、别的窗口、上一次点击）满足，于是把旧的那条当成这一下的结果 —— 2026-12-03 的
# ax=0.947/bx=573.3 就是这么来的。也不要拿时间戳当唯一判据：跨进程时钟对齐留给时延用例，
# 这里只关心「这一下有没有落进父窗口」，条数最稳。
function Get-LButtonDowns { return @(Get-TargetEvents $targetLog | Where-Object { $_.ev -eq "lbuttondown" }) }

function Invoke-CalibrationTap([int]$padX, [int]$padY, [int]$timeoutMs = 3000) {
    $before = @(Get-LButtonDowns).Count
    Invoke-Adb @("shell", "input", "tap", "$padX", "$padY") | Out-Null
    return (Wait-Until {
            $downs = @(Get-LButtonDowns)
            if ($downs.Count -gt $before) { return ($downs | Select-Object -Last 1) }
            return $null
        } $timeoutMs)
}
# 置前之后的第一下点击常被窗口激活吃掉（真机实测：第一发标定点击目标窗口零事件，
# 第二发才落）。先打一发**不参与标定**的热身点击，再采两个点；每点最多试 3 次。
Invoke-Adb @("shell", "input", "tap", "540", "1250") | Out-Null
Start-Sleep -Milliseconds 700
$calE1 = $null
$calE2 = $null
for ($attempt = 0; $attempt -lt 3 -and $null -eq $calE1; $attempt++) {
    $calE1 = Invoke-CalibrationTap $calP1.X $calP1.Y
}
for ($attempt = 0; $attempt -lt 3 -and $null -eq $calE2; $attempt++) {
    $calE2 = Invoke-CalibrationTap $calP2.X $calP2.Y
}
if ($null -eq $calE1 -or $null -eq $calE2) {
    $lastDown = @((@(Get-TargetEvents $targetLog) | Where-Object { $_.ev -eq "lbuttondown" }) | Select-Object -Last 3 |
        ForEach-Object { $_.t_us })
    Write-Output ("标定诊断：最后三条 lbuttondown 的 t_us = " + ($lastDown -join ","))
    # 点没落进父窗口时不许继续：这个状态下的「点击没打中按钮」是标定失败，不是被测缺陷。
    Write-Error ("坐标标定失败：标定点击没有在目标窗口父客户区留下 lbuttondown" +
        "（pad ({0},{1})/{2},{3}；若落点掉进了子控件（按钮 40,200+260x90 / EDIT 40,320+760x44），" +
        "父窗口收不到事件——见 {4}）" -f $calP1.X, $calP1.Y, $calP2.X, $calP2.Y, $targetLog)
    exit 1
}
if ($calP2.X -eq $calP1.X -or $calP2.Y -eq $calP1.Y) {
    Write-Error ("标定失败：两个标定点必须同时换 x 与 y（现在是 ({0},{1}) 与 ({2},{3})）" -f `
            $calP1.X, $calP1.Y, $calP2.X, $calP2.Y)
    exit 1
}
$mapAX = ([double]$calE2.x - [double]$calE1.x) / ($calP2.X - $calP1.X)
$mapBX = [double]$calE1.x - $mapAX * $calP1.X
$mapAY = ([double]$calE2.y - [double]$calE1.y) / ($calP2.Y - $calP1.Y)
$mapBY = [double]$calE1.y - $mapAY * $calP1.Y
# 判据写成「在区间内取反」而不是「小于 A 或大于 B」：NaN 会让后者恒假（静默放行）。
if (-not ([math]::Abs($mapAX) -ge 0.2 -and [math]::Abs($mapAX) -le 3.0) -or
    -not ([math]::Abs($mapAY) -ge 0.2 -and [math]::Abs($mapAY) -le 3.0)) {
    Write-Error ("坐标标定异常：斜率 ax={0:N3} ay={1:N3}（pad ({2},{3})→client ({4},{5})；pad ({6},{7})→client ({8},{9})）" -f `
            $mapAX, $mapAY, $calP1.X, $calP1.Y, $calE1.x, $calE1.y, $calP2.X, $calP2.Y, $calE2.x, $calE2.y)
    exit 1
}
Write-Output ("坐标标定  : pad→client  ax={0:N3} bx={1:N1} · ay={2:N3} by={3:N1}（标定点 ({4},{5})→({6},{7})、({8},{9})→({10},{11})）" -f `
        $mapAX, $mapBX, $mapAY, $mapBY, $calP1.X, $calP1.Y, $calE1.x, $calE1.y, $calP2.X, $calP2.Y, $calE2.x, $calE2.y)
# 斜率是被测端自己报出来的「pad 一个像素走多远」：它必须等于「主机屏幕 / 画面内容矩形」
# 的比值（1.0x、无裁剪时就是 1:1 的那条线）。斜率对了、只有截距偏，说明是黑边/标题栏
# 这类整体平移；斜率不对才是几何基准错了（拿帧当桌面、按控件全幅归一化…）。
$expectAX = ($screen.Width - 1) / $content.Width
$expectAY = ($screen.Height - 1) / $content.Height
if (-not ([math]::Abs($mapAX - $expectAX) -le 0.05 * $expectAX) -or
    -not ([math]::Abs($mapAY - $expectAY) -le 0.05 * $expectAY)) {
    Write-Error ("落点几何基准不对：实测 ax={0:N3}/ay={1:N3}，按「screen/content」应为 ax={2:N3}/ay={3:N3}" -f `
            $mapAX, $mapAY, $expectAX, $expectAY)
    exit 1
}
Write-Output ("落点几何  : 实测 ax/ay 与 screen÷content 期望值 ({0:N3}/{1:N3}) 一致（±5%）" -f $expectAX, $expectAY)

# 目标窗口**客户区**像素 → 手机上该点的 pad 像素（标定映射的逆）
function ConvertTo-PadFromClient([double]$clientX, [double]$clientY) {
    $x = ($clientX - $mapBX) / $mapAX
    $y = ($clientY - $mapBY) / $mapAY
    # 反解出界 / NaN 一律不许交给 adb：`input tap NaN NaN` 这类调用在设备侧不会有任何反馈，
    # 表现是脚本挂住而不是报错（标定坏了必须先红在标定上）。
    # 界取**采集板自己的盒子**：反解出来的是 pad 坐标（1080×2400），拿远端屏幕（1920×1080）
    # 当界会把合法的 pad 点判成越界（2026-12-03 实测：pad y=1212 > 1080 被误杀）。
    # 用 IsNaN/IsInfinity 而不是 .NET Core 的 [double]::IsFinite：本机是 Windows PowerShell 5.1，
    # 那个静态方法不存在（2026-12-03 实测：MethodNotFound 把整轮打成 exit 1）。
    if ([double]::IsNaN($x) -or [double]::IsInfinity($x) -or
        [double]::IsNaN($y) -or [double]::IsInfinity($y) -or
        $x -lt 0 -or $y -lt 0 -or
        $x -gt ($script:geometry.pad.Right - $script:geometry.pad.Left) -or
        $y -gt ($script:geometry.pad.Bottom - $script:geometry.pad.Top)) {
        Write-Error ("标定反解越界：client ({0},{1}) → pad ({2},{3})（映射 ax={4:N3} bx={5:N1} ay={6:N3} by={7:N1}）" -f `
                $clientX, $clientY, $x, $y, $mapAX, $mapBX, $mapAY, $mapBY)
        exit 1
    }
    return [pscustomobject]@{
        X = [int][math]::Round($x)
        Y = [int][math]::Round($y)
    }
}

$buttonX = 170; $buttonY = 245      # 目标窗口客户区里 BUTTON 的中心（win32_target.cpp: 40,200 + 260x90）

# ---- 用例 1：单击 ----
$before = Get-TargetState $targetState
# 目标窗口客户区里 BUTTON 的中心（win32_target.cpp: 40,200 + 260x90）
$padPoint = ConvertTo-PadFromClient 170 245
$clickCountBefore = @(Get-TargetEvents $targetLog | Where-Object { $_.ev -eq "click" }).Count
$tapStart = Now-Ms
Invoke-Adb @("shell", "input", "tap", "$($padPoint.X)", "$($padPoint.Y)") | Out-Null
$after = Wait-Until { $s = Get-TargetState $targetState; if ($s.clicks -gt $before.clicks) { $s } else { $null } } 4000
$tapEnd = Now-Ms
$events = Get-TargetEvents $targetLog
$downEvent = $events | Where-Object { $_.ev -eq "lbuttondown" } | Select-Object -Last 1
$rx = Get-InputRx $hostRun.Log
$rxButton = $rx | Where-Object { $_.Message.kind -eq "MouseButton" -and $_.Message.button -eq "Left" -and $_.Message.down } | Select-Object -Last 1
# 按钮是**子控件**：点到它时父窗口收不到 lbuttondown，只有 BN_CLICKED。所以这一发的时延
# 必须拿目标窗口自己记的 `click` 事件配对 —— 旧写法取「日志里最后一条 lbuttondown」，
# 对按钮这一发永远是标定那一下，算出来是负值，而 `< 50` 对负数成立（2026-12-03 实测 -198ms）。
$clickEvent = @(Get-TargetEvents $targetLog | Where-Object { $_.ev -eq "click" } |
    Select-Object -Skip $clickCountBefore | Select-Object -First 1)
if ($clickEvent) {
    $rxButton = $rx | Where-Object {
        $_.Message.kind -eq "MouseButton" -and $_.Message.button -eq "Left" -and
        $_.Message.down -and $_.At -le [int64]$clickEvent.t_us
    } | Select-Object -Last 1
}
Add-Check "click_changed_target" ($null -ne $after) ("clicks " + $before.clicks + " -> " + $(if ($after) { $after.clicks } else { "未变" }) + "，caption=" + $(if ($after) { $after.button } else { "?" }))
# 点中按钮的证据不是 lbuttondown：Windows 把子控件上的按钮消息直接发给子控件，
# 父窗口只会收到 BN_CLICKED。所以「caption 由 OFF 翻成 ON」就是落点正确的最强证据。
Add-Check "click_landed_on_button" ($null -ne $after -and $after.button -eq "ON") ("按钮标题 OFF -> " + $(if ($after) { $after.button } else { "?" }) + "（只有真的点在按钮上才会触发 BN_CLICKED）")
if ($null -ne $downEvent) { Write-Output ("目标窗口另收到一次父窗口 lbuttondown，客户区坐标 = {0},{1}" -f $downEvent.x, $downEvent.y) }
if ($rxButton -and $clickEvent) {
    $injectMs = ([int64]$clickEvent.t_us - [int64]$rxButton.At) / 1000.0
    # 必须落在 [0, 50) ms：负值只可能是配错了事件（事件早于发送）。
    Add-Check "click_latency_host_side" ($injectMs -ge 0 -and $injectMs -lt 50) ("host 解码 → 窗口收到 BN_CLICKED = {0:N2} ms（同一台机器的 system_clock，无需跨机校时）" -f $injectMs)
}
$tapCost = $tapEnd - $tapStart

# ---- 用例 2：滚轮（双指滑动，调试变体注入真实多点 MotionEvent）----
$beforeWheel = (Get-TargetState $targetState).wheel_notches
Invoke-Adb @("shell", "am", "broadcast", "-a", "com.nycdesk.app.DEBUG_GESTURE",
    "--es", "gesture", "scroll", "--ei", "dy", "400") | Out-Null
$afterWheel = Wait-Until { $s = Get-TargetState $targetState; if ($s.wheel_notches -ne $beforeWheel) { $s } else { $null } } 4000
$wheelEvent = (Get-TargetEvents $targetLog | Where-Object { $_.ev -eq "wheel" } | Select-Object -Last 1)
Add-Check "wheel_changed_target" ($null -ne $afterWheel) ("wheel_notches " + $beforeWheel + " -> " + $(if ($afterWheel) { $afterWheel.wheel_notches } else { "未变" }) + "，事件 delta=" + $(if ($wheelEvent) { $wheelEvent.delta } else { "无" }))

# ---- 时延用例：点在父窗口客户区（不是子控件）→ 父窗口直接收到 lbuttondown ----
# 为什么单独测一次：按钮是子控件，Windows 只把 BN_CLICKED 发给父窗口，父窗口看不到
# 那个 lbuttondown，拿不到「事件落地时刻」。要量时延就得让事件落在父窗口自己身上。
$latencyPad = ConvertTo-PadFromClient 700 531
$rxCountBefore = @(Get-InputRx $hostRun.Log).Count
# 只认这一下**新多出来的** lbuttondown：取「日志里最后一条」会拿到标定那一发，算出来是负时延，
# 而旧判据 `< 50` 对负数成立 —— 一条负的「时延」会静默变成 PASS（2026-12-03 实测 -203ms）。
$latencyDownsBefore = @(Get-LButtonDowns).Count
Invoke-Adb @("shell", "input", "tap", "$($latencyPad.X)", "$($latencyPad.Y)") | Out-Null
$latencyEvent = Wait-Until {
        $downs = @(Get-LButtonDowns)
        if ($downs.Count -gt $latencyDownsBefore) { return ($downs | Select-Object -Last 1) }
        return $null
    } 3000
$rxAfter = @(Get-InputRx $hostRun.Log)
$rxDown = $rxAfter | Where-Object { $_.Message.kind -eq "MouseButton" -and $_.Message.button -eq "Left" -and $_.Message.down } | Select-Object -Last 1
if ($latencyEvent -and $rxDown) {
    $injectMs = ($latencyEvent.t_us - $rxDown.At) / 1000.0
    # 时延必须落在 [0, 50) ms：负值等于「事件在发送之前就到了」，只可能是配错了事件。
    Add-Check "latency_click_host_side" ($injectMs -ge 0 -and $injectMs -lt 50) ("host 解码 → 目标窗口收到点击 = {0:N2} ms（同一台机器的 system_clock：at_us 与 t_us 同轴，无需跨机校时）" -f $injectMs)
} else {
    Add-Check "latency_click_host_side" $false "没拿到「父窗口 lbuttondown」或对应的 input_rx"
}

# ---- 用例 3：拖动（左键锁存 + 单指拖动 = 真实左键拖拽）----
$rectBefore = (Get-TargetState $targetState).rect
# 3a) 先把光标移到标题栏正中（单指拖动只移动光标，不按键）
$titleNorm = ConvertTo-NormFromScreen 960 91 $screen.Width $screen.Height
$from = ConvertTo-PadPixel $content 5000 5000
$to = ConvertTo-PadPixel $content $titleNorm.X $titleNorm.Y
Invoke-Adb @("shell", "input", "swipe", "$($from.X)", "$($from.Y)", "$($to.X)", "$($to.Y)", "200") | Out-Null
Start-Sleep -Milliseconds 300
# 3b) 按下「按住左键」（工具条 → 更多 → 按住左键 → 收起）
Invoke-LatchToggle $geometry
# 3c) 在采集板上拖动，窗口应跟着走
$dragFrom = ConvertTo-PadPixel $content $titleNorm.X $titleNorm.Y
$targetNorm = ConvertTo-NormFromScreen (960 + 120) (91 + 80) $screen.Width $screen.Height
$dragTo = ConvertTo-PadPixel $content $targetNorm.X $targetNorm.Y
$dragStart = Now-Ms
Invoke-Adb @("shell", "input", "swipe", "$($dragFrom.X)", "$($dragFrom.Y)", "$($dragTo.X)", "$($dragTo.Y)", "400") | Out-Null
Start-Sleep -Milliseconds 500
# 3d) 松开左键
Invoke-LatchToggle $geometry
$rectAfter = (Get-TargetState $targetState).rect
$dx = $rectAfter[0] - $rectBefore[0]
$dy = $rectAfter[1] - $rectBefore[1]
Add-Check "drag_moved_window" (($dx -ne 0) -or ($dy -ne 0)) ("窗口矩形 " + ($rectBefore -join ",") + " -> " + ($rectAfter -join ",") + "（位移 $dx,$dy，期望≈120,80）")

# 拖完把窗口铺回全屏，避免后面注入落到桌面上的其它窗口
Set-TargetForeground $hwnd
Start-Sleep -Milliseconds 500
Add-Check "target_refocused" ([bool](Get-TargetState $targetState).foreground) "拖动后重新置前"

# ---- 用例 4：键盘（软键盘输入框 → 扫描码/文本通道 → 目标窗口 EDIT）----
# 键盘：字符通过**调试注入通道**塞进软键盘输入框（只替换「手指/输入法」这一段）。
# 为什么不用 `adb shell input text`：这台 ROM 上它会随机丢字符（实测丢过 "esk"），
# 且搜狗输入法把整串字母留在组合态（app 对组合态刻意不发包）。两条都不是产品链路，
# 用它们测只会测到输入法。事件进入 EditText 之后走的仍然是产品链路：
# TextWatcher → SoftKeyboardBridge → TextDiffPlanner → session.input / session.text。
$typedText = "nycdesk42"
# 控制面板默认折叠，EditText 虽在树上但没有布局尺寸；先展开，让输入框真的可编辑
# （`type` 走的是 field.append()，折叠态下 View 不可见，TextWatcher 的时序会漂）。
Invoke-Tap $geometry.kbToggle "展开键盘面板"
Start-Sleep -Milliseconds 500
$rxBeforeType = @(Get-InputRx $hostRun.Log).Count
$typeBroadcastAt = Now-Ms
Invoke-Adb @("shell", "am", "broadcast", "-a", "com.nycdesk.app.DEBUG_GESTURE",
    "--es", "gesture", "type", "--es", "text", $typedText) | Out-Null
$typed = Wait-Until { $s = Get-TargetState $targetState; if ($s.edit -eq $typedText) { $s } else { $null } } 6000
$rxType = @(Get-InputRx $hostRun.Log)
if ($rxType.Count -gt $rxBeforeType) {
    $firstKey = $rxType[$rxBeforeType]
    $firstKeyEvent = (Get-TargetEvents $targetLog) | Where-Object { $_.ev -eq "edit_keydown" -and $_.t_us -ge $firstKey.At } | Select-Object -First 1
    if ($firstKeyEvent) {
        Add-Check "latency_key_host_side" ((($firstKeyEvent.t_us - $firstKey.At) / 1000.0) -lt 50) ("host 解码首个字 → 目标 EDIT 收到键 = {0:N2} ms（11 个字符分多条送达，这里量的是第一条）" -f (($firstKeyEvent.t_us - $firstKey.At) / 1000.0))
    }
}
$finalState = Get-TargetState $targetState
Add-Check "keyboard_typed_text" ($null -ne $typed) ("目标 EDIT 文本 = '" + $finalState.edit + "'（期望 $typedText）")

# 帧率判据要**画面真的在动**才成立：host 的「静止不发媒体」是产品行为（`video_static`），
# 静止窗口里 `video_live fps` 量的是「有没有变化」而不是吞吐；静止还会让自适应把目标码率压到
# 地板（`adaptive step=bitrate from=8000 to=400 reason=rate measured_kbps=25`），之后真动起来
# 也被码率饿住。2026-12-03 实测：只移动光标（dirty 区只有 608x112）会被静止跳过吃干净，量到
# 6~8 fps；拖窗口（整块位移、dirty 接近满屏）才拿得到 14.8。
#
# 但**短拖 + 抬手 + 复位**这条激励序列本身也是旧判据的一部分问题：每次拖 300ms，前后各有约 1s
# 的抬手/点按/复位，于是每个 video_live 窗口里都夹着静止跳过 —— 真机 host-measure.log 的
# 9 个窗口**没有一个干净**，稳态口径取不出样本，只有「取最大值」还能给出数字。
# 现在一次 `input swipe` 走满 -SteadyDragMs，期间不抬手、不复位：这段里的窗口都是连续运动。
function Invoke-SteadyMotion([int]$dragCount, [int]$dragMs, [int]$padPx) {
    for ($i = 0; $i -lt $dragCount; $i++) {
        $fromNorm = ConvertTo-NormFromScreen 960 91 $screen.Width $screen.Height
        $from = ConvertTo-PadPixel $content $fromNorm.X $fromNorm.Y
        # 位移在 pad 上给、在桌面上放大 1.78 倍：padPx=250 → 约 445 个桌面像素，够整窗平移。
        $to = [pscustomobject]@{ X = $from.X + $padPx; Y = $from.Y + [int]($padPx / 4) }
        Invoke-LatchToggle $geometry
        Invoke-Adb @("shell", "input", "swipe", "$($from.X)", "$($from.Y)", "$($to.X)", "$($to.Y)", "$dragMs") | Out-Null
        Start-Sleep -Milliseconds 120
        Invoke-LatchToggle $geometry
        # 复位到 0,0 并置前：下一次拖动必须从一个确定的位置起步（窗口挪走后标题栏已经不在原处）。
        Set-TargetForeground $hwnd
        Start-Sleep -Milliseconds 350
    }
}
Invoke-SteadyMotion -dragCount $SteadyDrags -dragMs $SteadyDragMs -padPx $SteadyDragPadPx

# ---- 端到端时延与帧率 ----
$rxAll = Get-InputRx $hostRun.Log
$buttonEvents = $rxAll | Where-Object { $_.Message.kind -eq "MouseButton" }
$endAtUs = [int64](Now-Ms) * 1000
$rxAll = @($rxAll)
Write-Output ""
Write-Output "== 时延与帧率 =="
Write-Output ("input_rx 总数 = " + $rxAll.Count + "（MouseButton=" + $buttonEvents.Count + "）")
Write-Output ("单次 adb input tap 命令耗时 = $tapCost ms（含 adb + 设备端 app_process 启动，是端到端上界的上界）")
if ($rxButton -and $clickEvent) {
    Write-Output ("host 解码→BN_CLICKED = {0:N2} ms" -f (([int64]$clickEvent.t_us - [int64]$rxButton.At) / 1000.0))
}

$sessionSeconds = ($endAtUs - ([int64]$connectAt * 1000)) / 1000000.0
Write-Output ("会话时长（测量轮，连接成功→现在） = {0:N1} s" -f $sessionSeconds)

# 断开：让 host 正常收尾并落盘 video_tx
Invoke-Adb @("shell", "am", "force-stop", "com.nycdesk.app") | Out-Null
Start-Sleep -Seconds 2
# 帧率判据（默认阶梯轮）。旧写法在这里取所有 `video_live` 采样里的**最大值**、下限 15：
# 一分钟里只要有一秒 29 就绿，而下限又恰好等于自适应阶梯的第二档（30→15→10），
# 「贴着地板过」与「真的卡在 15」在日志里长得一模一样。现在换成「稳态窗口中位数 + p95 帧间隔」，
# 判定逻辑在 tools/test/e2e/video_fps_stats.ps1（与离线重算共用同一份代码）。
Add-VideoRoundChecks -tag "measure" -label "默认阶梯（产品默认，未传 --capture）" -fpsCheckName "video_fps_steady_default"
# 「这一轮真的没钉死后端」是**脚本侧的事实**：日志里看不出来（capture_forced=0 与「WGC 初始化成功」
# 在 host_state 上都表现为 capture_degraded=0）。所以判据同时看 argv 与 host 自报的级别 ——
# 有人把 --capture gdi 加回默认轮，这条会立刻红。
$captureForcedInDefault = @($hostRun.Args) -contains "--capture"
$factsDefault = Get-CaptureFacts $hostRun.Log
# 降级必须**在判据行里说出来**：capture_degraded=1 时这一轮量到的是兜底后端，帧率数字不能
# 拿去代表产品默认的 WGC。本机实测（2026-12-03，agent 会话）：WGC 在 CreateForMonitor 拿
# 0x80070005（E_ACCESSDENIED）、DXGI 拿 0x887A0004，阶梯一路降到 gdi —— 旧脚本写死
# `--capture gdi` 时这条降级链在日志里完全看不见（capture_degraded=0）。
$ladderNote = if ($factsDefault.CaptureDegraded -eq 1) {
    "阶梯降级：这一轮量的是 {0}，不是首选 wgc —— 帧率只代表 {0}，不代表产品默认后端" -f $factsDefault.CaptureLevel
} else {
    "阶梯首选即生效（没有降级）"
}
Add-Check "capture_default_ladder" ((-not $captureForcedInDefault) -and ($factsDefault.CaptureLevel -in @("wgc", "dxgi", "wgc_window", "gdi"))) `
    ("argv 未传 --capture；host 自报 capture_level={0} capture_degraded={1}（产品阶梯 wgc>dxgi>wgc_window>gdi；{2}）" -f `
            $factsDefault.CaptureLevel, $factsDefault.CaptureDegraded, $ladderNote)

$statsLine = Select-String -Path $hostRun.Log -Pattern "input_stats applied=(\d+) dropped_stale=(\d+) merged_moves=(\d+) rejected=(\d+) release_all=(\d+)" | Select-Object -Last 1
if ($statsLine) {
    Write-Output ("input_stats: applied={0} dropped_stale={1} merged_moves={2} rejected={3} release_all={4}" -f `
        $statsLine.Matches[0].Groups[1].Value, $statsLine.Matches[0].Groups[2].Value,
        $statsLine.Matches[0].Groups[3].Value, $statsLine.Matches[0].Groups[4].Value,
        $statsLine.Matches[0].Groups[5].Value)
}

# ---------------------------------------------------------------------------
# 3) 显式 GDI 兜底轮：覆盖「WGC 不可用」时会走的那条路
#
# 为什么单独一轮而不是并进上一轮：产品默认是阶梯（首选 WGC），GDI 是兜底。两条后端的帧率
# 不是同一个量，取优或平均都等于没测。这一轮只判后端身份与稳态帧率，不重复注入用例。
# `--capture gdi` 会把 capture_forced 置真：只试这一级、失败不降级（host_runner.cpp:542），
# 所以这一轮同时也在验「兜底路径本身还起得来」—— 它是产品在 WGC 不可用时唯一的退路。
# ---------------------------------------------------------------------------
Write-Output ""
Write-Output "== 3) 显式 --capture gdi 兜底轮（fps=$Fps）=="
Stop-Host
$hostGdi = Start-Host -fps $Fps -tag "capture-gdi" -capture "gdi"
$script:activeHostLog = $hostGdi.Log
Start-AppSession -code $hostGdi.PairCode
if (-not (Wait-Session -hostPid $hostGdi.Process.Id -timeoutSec 25)) {
    Add-Check "video_fps_steady_gdi" $false ("GDI 轮会话没建立（host 日志 $($hostGdi.Log)）")
} else {
    # 会话建立后先静一下：首帧与编码器首次配置都落在这个窗口里，让它成为被剔除的 warmup。
    Start-Sleep -Seconds 2
    Set-TargetForeground $hwnd
    Start-Sleep -Milliseconds 500
    Invoke-SteadyMotion -dragCount $SteadyDrags -dragMs $SteadyDragMs -padPx $SteadyDragPadPx
    Invoke-Adb @("shell", "am", "force-stop", "com.nycdesk.app") | Out-Null
    Start-Sleep -Seconds 2
    Add-VideoRoundChecks -tag "capture-gdi" -label "显式 --capture gdi（capture_forced=1，强制兜底）" -fpsCheckName "video_fps_steady_gdi"
    $factsGdi = Get-CaptureFacts $hostGdi.Log
    Add-Check "capture_gdi_forced" (($factsGdi.CaptureLevel -eq "gdi") -and ($factsGdi.CaptureDegraded -eq 0)) `
        ("argv 显式 --capture gdi → capture_level={0} capture_degraded={1}（强制路径的语义是「只试这一级、失败不降级」）" -f `
                $factsGdi.CaptureLevel, $factsGdi.CaptureDegraded)
}

# 收尾：只关本脚本起的进程
if ($targetProc -and -not $targetProc.HasExited) { Stop-Process -Id $targetProc.Id -Force -ErrorAction SilentlyContinue }
Get-Process nycdesk_host -ErrorAction SilentlyContinue | Stop-Process -Force
if ($null -ne $signaling -and -not $signaling.HasExited) { Stop-Process -Id $signaling.Id -Force -ErrorAction SilentlyContinue }

# summary 除逐条判据外，把**每一轮**的后端身份、自适应档位与帧率统计单列一份：
# 判据行是一条结论，rounds 是这条结论的上下文（哪个后端、哪一档、多少个稳态窗口）。
$summary = [pscustomobject]@{
    checks   = $script:checks
    rounds   = @($script:rounds)
    criteria = [pscustomobject]@{
        fps_floor          = $FpsFloor
        fps_p95_cap_ms     = $(if ($FpsP95CapMs -gt 0) { $FpsP95CapMs } else { [math]::Round(1000.0 / $FpsFloor, 1) })
        min_steady_windows = $MinSteadyWindows
        steady_drags       = $SteadyDrags
        steady_drag_ms     = $SteadyDragMs
        steady_drag_pad_px = $SteadyDragPadPx
        capture_default    = "<未传 --capture：产品阶梯>"
        capture_gdi        = "--capture gdi"
    }
}
$summary | ConvertTo-Json -Depth 6 | Set-Content -Path (Join-Path $WorkDir "summary.json") -Encoding UTF8
Write-Output ""
Write-Output "== 汇总（$WorkDir/summary.json）=="
$failures = @($script:checks | Where-Object { -not $_.ok })
Write-Output ("通过 " + ($script:checks.Count - $failures.Count) + "/" + $script:checks.Count)
if ($failures.Count -gt 0) { $failures | Format-Table -AutoSize | Out-String | Write-Output; exit 1 }
exit 0
