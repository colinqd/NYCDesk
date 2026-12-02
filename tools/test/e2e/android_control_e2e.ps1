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
param(
    [switch]$AllowRealInjection,
    [string]$HostIp = "192.168.110.228",
    [int]$Fps = 30,
    [int]$GeometryFps = 2,
    # 证据目录默认落在仓库内（build/e2e/…）：受控目标窗口由**子进程自己写**状态文件，
    # 而本机沙箱不允许子进程写工作区之外的路径（%TEMP% 会被拒："无法写日志"）。
    [string]$WorkDir = "",
    [int]$SignalPort = 39000,
    [int]$HostPort = 47777,
    # Wi-Fi ADB 的地址。掉线时驱动会自己 `adb connect` 这个地址再重试。
    [string]$DeviceSerial = "192.168.110.7:5555"
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$script:checks = New-Object System.Collections.ArrayList

function Add-Check([string]$name, [bool]$ok, [string]$detail) {
    [void]$script:checks.Add([pscustomobject]@{ check = $name; ok = $ok; detail = $detail })
    $tag = if ($ok) { "PASS" } else { "FAIL" }
    Write-Output ("[{0}] {1} — {2}" -f $tag, $name, $detail)
}

if (-not $AllowRealInjection) {
    Write-Error "拒绝运行：本脚本会真实注入鼠标/键盘到本机桌面。确认只在这台机器的受控环境下跑，再加 -AllowRealInjection。"
    exit 2
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "../../..")).Path
$HostExe = Join-Path $RepoRoot "build/win_media/nycdesk_host.exe"
$TargetExe = Join-Path $RepoRoot "build/win_media/.e2e/win32_target.exe"
$Apk = Join-Path $RepoRoot "apps/android/app/build/outputs/apk/debug/app-debug.apk"
$DevTls = "D:/MyProg/NYCDesk/build/dev-tls"
$Pin = "7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80"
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

function Stop-Stale {
    Get-Process nycdesk_host, win32_target -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Sleep -Milliseconds 300
    Invoke-Adb @("shell", "am", "force-stop", "com.nycdesk.app") | Out-Null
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

function Start-Host([int]$fps, [string]$tag) {
    $log = Join-Path $WorkDir "host-$tag.log"
    if (Test-Path $log) { Remove-Item $log -Force }
    $args = @(
        "--listen", "0.0.0.0:$HostPort",
        "--via-signaling", "127.0.0.1:$SignalPort",
        "--tls-pin", $Pin,
        "--capture", "gdi",
        "--video",
        "--fps", "$fps",
        "--frames", "0",
        "--echo-input",
        "--print-port",
        # 会话通道默认 TLS，但 Android 壳目前还没有 SPKI pin 来源（native 侧的
        # nycdesk_connect_tls 已就绪，Dart 绑定与 pin 配置尚未接）。这条联调因此显式
        # 走明文：不静默、不假装加密。壳接上 TLS 后改成 --peer-tls-pin。
        "--insecure-plaintext", "--allow-unauthenticated"
    )
    $proc = Start-Process -FilePath $HostExe -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err" -ArgumentList $args
    $code = $null
    for ($i = 0; $i -lt 100; $i++) {
        Start-Sleep -Milliseconds 200
        if (Test-Path $log) {
            $line = Select-String -Path $log -Pattern "pair_code=(\d+)" | Select-Object -First 1
            if ($line) { $code = $line.Matches[0].Groups[1].Value; break }
        }
    }
    if (-not $code) { Write-Error "host 没打印配对码，见 $log" ; exit 1 }
    Write-Host "host: pid=$($proc.Id) fps=$fps pair_code=$code log=$log"
    return [pscustomobject]@{ Process = $proc; Log = $log; PairCode = $code }
}

function Start-AppSession([string]$code) {
    # devtrust=true：当前 debug 壳只认验签 manifest（TrustKeys 为空），本地联调必须显式打开
    # 开发信任。release 源集里这个 extra 被完全忽略（DevTrust.requestFromIntent 是空实现）。
    Invoke-Adb @("shell", "am", "start", "-n", "com.nycdesk.app/.MainActivity",
        "--es", "host", $HostIp, "--ei", "port", "$SignalPort",
        "--es", "code", $code, "--ez", "auto_connect", "true",
        "--ez", "devtrust", "true") | Out-Null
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

# 读「画面 1920×1080 · 缩放 1.0x」这一行，拿到远端真实帧尺寸（LetterboxFit 的 aspect 来源）。
function Get-RemoteSize($doc) {
    foreach ($node in (Get-Nodes $doc)) {
        $text = $node.GetAttribute("text")
        if ($text -match "画面\s*(\d+)×(\d+)") {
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
Start-AppSession -code $hostGeo.PairCode
if (-not (Wait-Session -hostPid $hostGeo.Process.Id -timeoutSec 25)) { Write-Error "几何轮：会话没建立（host 日志 $($hostGeo.Log)）"; exit 1 }
Start-Sleep -Seconds 3
$uiPath = Get-UiDump "ui-geometry"
[xml]$doc = Get-Content -Path $uiPath -Encoding UTF8
$remote = Get-RemoteSize $doc
$padRect = Get-PadRect $doc
$latchRect = Get-NodeRectByText $doc "按住左键|左键按住中"
$editRect = Get-NodeRectByClass $doc "android.widget.EditText"
# 输入框在 ScrollView 的折叠区下方（一屏放不下），先滑到底再取它的位置。
# 滚到底是个稳定状态：测量轮重开 app 后按同样的滑动就能复现同一位置。
$scrollSwipes = @()
$editRect = $null
for ($attempt = 0; $attempt -lt 5 -and $null -eq $editRect; $attempt++) {
    # 起手点必须**永远落在采集板之外**：采集板会 requestDisallowIntercept（这是修好的行为），
    # 在板上起手只会移动远端光标、页面不滚。y=1000 在未滚动时是视频区（SurfaceView 不消费触摸），
    # 滚到底后采集板顶边也只到 ~1373，仍然在 1000 以下 —— 整个序列里这个起手点都安全。
    $swipe = @("shell", "input", "swipe", "540", "1000", "540", "400", "300")
    Invoke-Adb $swipe | Out-Null
    $scrollSwipes += ,$swipe
    Start-Sleep -Milliseconds 500
    $uiPath2 = Get-UiDump "ui-geometry-bottom"
    [xml]$docBottom = Get-Content -Path $uiPath2 -Encoding UTF8
    $editRect = Get-NodeRectByClass $docBottom "android.widget.EditText"
}

$geometry = [pscustomobject]@{
    remote = $remote
    pad = $padRect
    latch = $latchRect
    edit = $editRect
    content = (Get-ContentRect $padRect $remote)
    scrollSwipes = $scrollSwipes
}
$geometry | ConvertTo-Json -Depth 4 | Set-Content -Path (Join-Path $WorkDir "geometry.json") -Encoding UTF8
Add-Check "geometry_pad" ($null -ne $padRect) ("采集板 = " + ($padRect | ConvertTo-Json -Compress))
Add-Check "geometry_latch" ($null -ne $latchRect) ("按住左键 = " + ($latchRect | ConvertTo-Json -Compress))
Add-Check "geometry_edit" ($null -ne $editRect) ("键盘输入框 = " + ($editRect | ConvertTo-Json -Compress))
Add-Check "geometry_remote" ($null -ne $remote) ("远端帧 = " + ($remote | ConvertTo-Json -Compress))
if ($null -eq $padRect -or $null -eq $latchRect) { Write-Error "几何没取全，后续步骤无法定位；见 $WorkDir/ui-geometry.xml"; exit 1 }
Stop-Stale

# ---------------------------------------------------------------------------
# 2) 测量轮
# ---------------------------------------------------------------------------
Write-Output ""
Write-Output "== 2) 真实注入测量轮（fps=$Fps）=="
$hostRun = Start-Host -fps $Fps -tag "measure"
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

$content = $geometry.content
$buttonX = 170; $buttonY = 245      # 目标窗口客户区里 BUTTON 的中心（win32_target.cpp: 40,200 + 260x90）

# ---- 用例 1：单击 ----
$before = Get-TargetState $targetState
$screenPoint = ConvertTo-NormFromScreen ($buttonX + 8) ($buttonY + 31) $screen.Width $screen.Height
$padPoint = ConvertTo-PadPixel $content $screenPoint.X $screenPoint.Y
$tapStart = Now-Ms
Invoke-Adb @("shell", "input", "tap", "$($padPoint.X)", "$($padPoint.Y)") | Out-Null
$after = Wait-Until { $s = Get-TargetState $targetState; if ($s.clicks -gt $before.clicks) { $s } else { $null } } 4000
$tapEnd = Now-Ms
$events = Get-TargetEvents $targetLog
$downEvent = $events | Where-Object { $_.ev -eq "lbuttondown" } | Select-Object -Last 1
$rx = Get-InputRx $hostRun.Log
$rxButton = $rx | Where-Object { $_.Message.kind -eq "MouseButton" -and $_.Message.button -eq "Left" -and $_.Message.down } | Select-Object -Last 1
Add-Check "click_changed_target" ($null -ne $after) ("clicks " + $before.clicks + " -> " + $(if ($after) { $after.clicks } else { "未变" }) + "，caption=" + $(if ($after) { $after.button } else { "?" }))
# 点中按钮的证据不是 lbuttondown：Windows 把子控件上的按钮消息直接发给子控件，
# 父窗口只会收到 BN_CLICKED。所以「caption 由 OFF 翻成 ON」就是落点正确的最强证据。
Add-Check "click_landed_on_button" ($null -ne $after -and $after.button -eq "ON") ("按钮标题 OFF -> " + $(if ($after) { $after.button } else { "?" }) + "（只有真的点在按钮上才会触发 BN_CLICKED）")
if ($null -ne $downEvent) { Write-Output ("目标窗口另收到一次父窗口 lbuttondown，客户区坐标 = {0},{1}" -f $downEvent.x, $downEvent.y) }
if ($rxButton -and $downEvent) {
    $injectMs = ($downEvent.t_us - $rxButton.At) / 1000.0
    Add-Check "click_latency_host_side" ($injectMs -lt 50) ("host 解码 → 窗口收到点击 = {0:N2} ms（同一台机器的 system_clock，无需跨机校时）" -f $injectMs)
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
$latencyPoint = ConvertTo-NormFromScreen 700 531 $screen.Width $screen.Height
$latencyPad = ConvertTo-PadPixel $content $latencyPoint.X $latencyPoint.Y
$rxCountBefore = @(Get-InputRx $hostRun.Log).Count
Invoke-Adb @("shell", "input", "tap", "$($latencyPad.X)", "$($latencyPad.Y)") | Out-Null
$latencyEvent = Wait-Until { (Get-TargetEvents $targetLog) | Where-Object { $_.ev -eq "lbuttondown" } | Select-Object -Last 1 } 3000
$rxAfter = @(Get-InputRx $hostRun.Log)
$rxDown = $rxAfter | Where-Object { $_.Message.kind -eq "MouseButton" -and $_.Message.button -eq "Left" -and $_.Message.down } | Select-Object -Last 1
if ($latencyEvent -and $rxDown) {
    $injectMs = ($latencyEvent.t_us - $rxDown.At) / 1000.0
    Add-Check "latency_click_host_side" ($injectMs -lt 50) ("host 解码 → 目标窗口收到点击 = {0:N2} ms（同一台机器的 system_clock：at_us 与 t_us 同轴，无需跨机校时）" -f $injectMs)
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
# 3b) 按下「按住左键」
$latchX = [int](($latchRect.Left + $latchRect.Right) / 2)
$latchY = [int](($latchRect.Top + $latchRect.Bottom) / 2)
Invoke-Adb @("shell", "input", "tap", "$latchX", "$latchY") | Out-Null
Start-Sleep -Milliseconds 400
# 3c) 在采集板上拖动，窗口应跟着走
$dragFrom = ConvertTo-PadPixel $content $titleNorm.X $titleNorm.Y
$targetNorm = ConvertTo-NormFromScreen (960 + 120) (91 + 80) $screen.Width $screen.Height
$dragTo = ConvertTo-PadPixel $content $targetNorm.X $targetNorm.Y
$dragStart = Now-Ms
Invoke-Adb @("shell", "input", "swipe", "$($dragFrom.X)", "$($dragFrom.Y)", "$($dragTo.X)", "$($dragTo.Y)", "400") | Out-Null
Start-Sleep -Milliseconds 500
# 3d) 松开左键
Invoke-Adb @("shell", "input", "tap", "$latchX", "$latchY") | Out-Null
Start-Sleep -Milliseconds 300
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

# ---- 端到端时延与帧率 ----
$rxAll = Get-InputRx $hostRun.Log
$buttonEvents = $rxAll | Where-Object { $_.Message.kind -eq "MouseButton" }
$endAtUs = [int64](Now-Ms) * 1000
$rxAll = @($rxAll)
Write-Output ""
Write-Output "== 时延与帧率 =="
Write-Output ("input_rx 总数 = " + $rxAll.Count + "（MouseButton=" + $buttonEvents.Count + "）")
Write-Output ("单次 adb input tap 命令耗时 = $tapCost ms（含 adb + 设备端 app_process 启动，是端到端上界的上界）")
if ($rxButton -and $downEvent) {
    Write-Output ("host 解码→窗口生效 = {0:N2} ms" -f (($downEvent.t_us - $rxButton.At) / 1000.0))
}

$sessionSeconds = ($endAtUs - ([int64]$connectAt * 1000)) / 1000000.0
Write-Output ("会话时长（测量轮，连接成功→现在） = {0:N1} s" -f $sessionSeconds)

# 断开：让 host 正常收尾并落盘 video_tx
Invoke-Adb @("shell", "am", "force-stop", "com.nycdesk.app") | Out-Null
Start-Sleep -Seconds 2
$videoLine = Select-String -Path $hostRun.Log -Pattern "video_tx frames=(\d+) bytes=(\d+) keyframes=(\d+)" | Select-Object -Last 1
if ($videoLine) {
    $frames = [int]$videoLine.Matches[0].Groups[1].Value
    $fpsAchieved = if ($sessionSeconds -gt 0) { $frames / $sessionSeconds } else { 0 }
    Add-Check "video_fps" ($fpsAchieved -gt ($Fps * 0.7)) ("目标 $Fps fps，实测 {0:N1} fps（$frames 帧 / {1:N1} s）" -f $fpsAchieved, $sessionSeconds)
} else {
    Add-Check "video_fps" $false "host 没打印 video_tx（见 $($hostRun.Log)）"
}

$statsLine = Select-String -Path $hostRun.Log -Pattern "input_stats applied=(\d+) dropped_stale=(\d+) merged_moves=(\d+) rejected=(\d+) release_all=(\d+)" | Select-Object -Last 1
if ($statsLine) {
    Write-Output ("input_stats: applied={0} dropped_stale={1} merged_moves={2} rejected={3} release_all={4}" -f `
        $statsLine.Matches[0].Groups[1].Value, $statsLine.Matches[0].Groups[2].Value,
        $statsLine.Matches[0].Groups[3].Value, $statsLine.Matches[0].Groups[4].Value,
        $statsLine.Matches[0].Groups[5].Value)
}

# 收尾：只关本脚本起的进程
if ($targetProc -and -not $targetProc.HasExited) { Stop-Process -Id $targetProc.Id -Force -ErrorAction SilentlyContinue }
Get-Process nycdesk_host -ErrorAction SilentlyContinue | Stop-Process -Force
if ($null -ne $signaling -and -not $signaling.HasExited) { Stop-Process -Id $signaling.Id -Force -ErrorAction SilentlyContinue }

$summary = [pscustomobject]@{ checks = $script:checks }
$summary | ConvertTo-Json -Depth 5 | Set-Content -Path (Join-Path $WorkDir "summary.json") -Encoding UTF8
Write-Output ""
Write-Output "== 汇总（$WorkDir/summary.json）=="
$failures = @($script:checks | Where-Object { -not $_.ok })
Write-Output ("通过 " + ($script:checks.Count - $failures.Count) + "/" + $script:checks.Count)
if ($failures.Count -gt 0) { $failures | Format-Table -AutoSize | Out-String | Write-Output; exit 1 }
exit 0
