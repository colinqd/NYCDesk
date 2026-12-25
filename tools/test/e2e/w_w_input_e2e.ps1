# NYCDesk W↔W（Windows 主控 → Windows 被控）真实注入落点验收
#
# ⚠ 这是**验收命令**，不是单元测试：它会真的移动本机鼠标、点击、滚轮、打字，
#   需要在交互式桌面上跑，所以**不进** tools/ci/runall.py（门禁必须能在没有桌面的机器上跑完）。
#   判据只用「受控目标窗口自己写出的状态」，不用 host 的 input_rx 回声——
#   回声只证明「host 解出了这条消息」，证明不了「落点在目标窗口上」。
#
# 为什么主控端选 native/client --input-script 而不是 apps/desktop_ui（Flutter）：
#   1) 真正被测的是**被控端消费路径**（host 解码 → InputPipeline → 注入后端 → 落点）。
#      两条主控路径在同一条 wire 上发同一种 session.input 消息，落点判据对它们等价。
#   2) --input-script 是确定性回放：无 UI 采样抖动、不依赖 Flutter 构建与 FFI/DLL 落位，
#      每条消息的 seq/坐标都由脚本钉死，红的时候能一眼看出「是注入落错还是脚本发错」。
#   3) Flutter 桌面壳的输入板在 GUI 里要靠坐标猜测去点（见 DOC/STATUS.md「桌面 app 输入板 UI」），
#      用它测落点会把「点中不中 UI 控件」混进「落点对不对」，判据就不再单一。
#
# 用法（一条命令）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/e2e/w_w_input_e2e.ps1 -AllowRealInjection
#
# 前提：
#   * 仓库已构建 host/client：build/win_media/nycdesk_host.exe、build/win_media/nycdesk_client.exe
#     （MSVC 命令见 tools/test/android-control-e2e.md §1；本脚本只读这两个产物，不替你构建）
#   * PATH 里有 MinGW g++（编译受控目标窗口 tools/test/e2e/win32_target.cpp）
#   * 桌面空闲：注入会落到前台/光标下的窗口，目标窗口铺满主屏并置顶，桌面被人用着时会误伤
#
# 输出：PASS/FAIL 表 + 证据目录（host-*.log / client-*.log / target-*-events.jsonl / target-*-state.json）
#       任一断言失败 → exit 1（不会被静默吞掉）；目标窗口拿不到前台 → exit 3 直接中止。
param(
    [switch]$AllowRealInjection,
    # 默认落在仓库内：目标窗口的状态文件由**子进程自己写**，沙箱不允许子进程写工作区之外。
    [string]$WorkDir = "",
    # host/client 所在目录；本机需指向工作区外（CNG 限制），见下方 $BinDir 注释。
    [string]$BinDir = "",
    [int]$CaseTimeoutMs = 6000
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$script:checks = New-Object System.Collections.ArrayList
$script:spawned = New-Object System.Collections.ArrayList

function Register-Spawned($proc) {
    if ($proc) { [void]$script:spawned.Add($proc) }
}

function Stop-Spawned {
    # 只停本脚本启动并记录过的 PID；不按镜像名清场，避免误伤其它线程的宿主/客户端。
    foreach ($proc in $script:spawned) {
        try {
            if ($proc -and -not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
        } catch { }
    }
    $script:spawned.Clear()
}

function Add-Check([string]$name, [bool]$ok, [string]$detail) {
    [void]$script:checks.Add([pscustomobject]@{ check = $name; ok = $ok; detail = $detail })
    $tag = if ($ok) { "PASS" } else { "FAIL" }
    # Write-Host 而不是 Write-Output：断言块由 & 调用、输出会被 Invoke-Case 收走，
    # 用 Write-Output 会把 PASS/FAIL 行静默吞掉（那样失败就只剩退出码）。
    Write-Host ("[{0}] {1} — {2}" -f $tag, $name, $detail)
}

if (-not $AllowRealInjection) {
    Write-Error "拒绝运行：本脚本会真实注入鼠标/滚轮/键盘到本机桌面。确认桌面空闲后再加 -AllowRealInjection。"
    exit 2
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "../../..")).Path
# 本机对**工作区路径**下的进程拒绝创建 CNG 密钥容器（`NCryptFinalizeKey 0x80090010`），
# 而会话 TLS 必须用 Schannel 持久容器。把同一份二进制复制到工作区外再跑即可
# （见 reports/evidence/w1-6b/20261124/README.md §4）。-BinDir 就是给这条绕法用的。
$BinDir = if ([string]::IsNullOrWhiteSpace($BinDir)) { Join-Path $RepoRoot "build/win_media" } else { $BinDir }
$HostExe = Join-Path $BinDir "nycdesk_host.exe"
$ClientExe = Join-Path $BinDir "nycdesk_client.exe"
$TargetExe = Join-Path $RepoRoot "build/win_media/.e2e/win32_target.exe"

foreach ($p in @($HostExe, $ClientExe)) {
    if (-not (Test-Path $p)) { Write-Error "缺少构建产物：$p（先按 tools/test/android-control-e2e.md §1 构建 host/client）"; exit 2 }
}
if ([string]::IsNullOrWhiteSpace($WorkDir)) { $WorkDir = Join-Path $RepoRoot "build/e2e/w-w" }
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
# 宿主按身份目录持单实例锁：用户机器上生产宿主常驻时，测试宿主必须走 test 档位 +
# 独立实例/身份目录，否则会被 lock=refused 挡掉（exit 3）。见 e2e_isolation.ps1。
. (Join-Path $PSScriptRoot "../e2e_isolation.ps1")
$isoArgs = Get-IsolatedHostArgs -Root $WorkDir
if (-not (Test-Path $TargetExe)) {
    $targetDir = Split-Path -Parent $TargetExe
    New-Item -ItemType Directory -Force -Path $targetDir | Out-Null
    Write-Host "构建受控目标窗口 → $TargetExe"
    # -limm32：win32_target 用 ImmAssociateContext/ImmDisableIME 关 IME，
    # 老版 MinGW 会经 user32 间接带进 imm32，这里显式给，别赌链接器的传递依赖。
    & g++ -O2 -o $TargetExe (Join-Path $PSScriptRoot "win32_target.cpp") -lgdi32 -luser32 -limm32 -static
    if (-not (Test-Path $TargetExe)) { Write-Error "目标窗口构建失败（需要 MinGW g++ 在 PATH）"; exit 2 }
}

Add-Type -Namespace E2E -Name Win -MemberDefinition @'
[DllImport("user32.dll")] public static extern System.IntPtr SendMessage(System.IntPtr h, uint m, System.IntPtr w, System.IntPtr l);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(System.IntPtr h);
[DllImport("user32.dll")] public static extern bool ClientToScreen(System.IntPtr h, ref POINT p);
[DllImport("user32.dll")] public static extern bool GetCursorPos(ref POINT p);
[DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
[StructLayout(LayoutKind.Sequential)] public struct POINT { public int X; public int Y; }
'@ -ErrorAction SilentlyContinue

$WM_APP_RESET = 0x8001   # win32_target.cpp 的 kMsgReset：复位全屏 + 置前 + 焦点回 EDIT

function Get-ScreenSize {
    return [pscustomobject]@{ Width = [E2E.Win]::GetSystemMetrics(0); Height = [E2E.Win]::GetSystemMetrics(1) }
}

# 光标实际位置：绝对移动有没有落对，这是最直接的一条旁证。判据仍然是目标窗口的状态，
# 这条只在报告里用来说明「红的时候光标到底去了哪」——实测 (0,0)，即根因的直接现场。
function Get-Cursor {
    $pt = New-Object E2E.Win+POINT
    [void][E2E.Win]::GetCursorPos([ref]$pt)
    return ("{0},{1}" -f $pt.X, $pt.Y)
}

function Get-TargetState([string]$path) {
    if (-not (Test-Path $path)) { return $null }
    try { return (Get-Content -Raw -Path $path | ConvertFrom-Json) } catch { return $null }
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

function Reset-Target([int64]$hwnd) {
    $h = [System.IntPtr]::new($hwnd)
    [void][E2E.Win]::SetForegroundWindow($h)
    # WM_APP+1 由目标窗口自己用 AttachThreadInput + SetForegroundWindow 抢回前台；
    # 后台进程直接调 SetForegroundWindow 会被系统静默忽略，所以这一跳不能省。
    [void][E2E.Win]::SendMessage($h, $WM_APP_RESET, [System.IntPtr]::Zero, [System.IntPtr]::Zero)
}

# 窗口客户区坐标 → 屏幕像素（不硬编码边框宽度：标题栏高度随 DPI/主题变）
function ConvertTo-ScreenPoint([int64]$hwnd, [int]$clientX, [int]$clientY) {
    $pt = New-Object E2E.Win+POINT
    $pt.X = $clientX; $pt.Y = $clientY
    [void][E2E.Win]::ClientToScreen([System.IntPtr]::new($hwnd), [ref]$pt)
    return [pscustomobject]@{ X = $pt.X; Y = $pt.Y }
}

# 屏幕像素 → 归一 0..10000（与 host 侧 DisplayMap::ToPhysical 的 (w-1) 口径互为逆）
function ConvertTo-Norm([int]$x, [int]$y, $screen) {
    return [pscustomobject]@{
        X = [int][math]::Round($x * 10000.0 / ($screen.Width - 1))
        Y = [int][math]::Round($y * 10000.0 / ($screen.Height - 1))
    }
}

# 这里用拼接而不是 `-f`：JSON 里的字面量花括号会被 `-f` 当成格式项解析（实测报 FormatError）。
function New-Move([int]$seq, $norm) {
    return '{"kind":"MouseMove","seq":' + $seq + ',"x_norm":' + $norm.X + ',"y_norm":' + $norm.Y + '}'
}
function New-Button([int]$seq, [bool]$down) {
    $d = if ($down) { "true" } else { "false" }
    return '{"kind":"MouseButton","seq":' + $seq + ',"button":"Left","down":' + $d + '}'
}
function New-Wheel([int]$seq, [int]$delta) {
    return '{"kind":"MouseWheel","seq":' + $seq + ',"wheel":' + $delta + '}'
}
function New-Key([int]$seq, [int]$scan, [bool]$down) {
    $d = if ($down) { "true" } else { "false" }
    return '{"kind":"Key","seq":' + $seq + ',"scan_code":' + $scan + ',"down":' + $d + '}'
}

function Start-Host([string]$tag) {
    $log = Join-Path $WorkDir "host-$tag.log"
    Remove-Item $log, "$log.err" -Force -ErrorAction SilentlyContinue
    # 注意：**没有** --echo-only。echo-only 不建注入后端，等于把被测对象短路掉。
    # -WindowStyle Hidden 是判据的一部分，不是顺手加的：host 是控制台程序，默认会弹出一个
    # 控制台窗口并**抢走前台**，于是注入的扫描码落到 host 自己的控制台上，目标窗口一个键都收不到
    # （实测：鼠标用例全过、键盘用例全空，正是这个原因）。鼠标用例不会被这个坑住
    # （SendInput 移动的是物理光标，点谁看坐标不看焦点），所以只测鼠标会得到假绿。
    # --allow-input：宿主注入授权默认拒绝（2026-12-01 起两个平台都只认这一个开关），
    # 不给的话日志会写 input_authorization=denied reason=no-allow-input，本次会话只传画面。
    $proc = Start-Process -FilePath $HostExe -PassThru -WindowStyle Hidden -RedirectStandardOutput $log -RedirectStandardError "$log.err" -ArgumentList (@(
        "--listen", "127.0.0.1:0", "--print-port", "--echo-input", "--allow-input", "--allow-unauthenticated") + $isoArgs)
    Register-Spawned $proc
    $port = $null
    $hostPin = $null
    for ($i = 0; $i -lt 100; $i++) {
        Start-Sleep -Milliseconds 100
        if (Test-Path $log) {
            $m = Select-String -Path $log -Pattern "^port=(\d+)" | Select-Object -First 1
            if ($m) { $port = [int]$m.Matches[0].Groups[1].Value }
            # 会话通道默认 TLS：host 紧接着打印本端证书 SPKI pin，客户端必须带同一条。
            $p = Select-String -Path $log -Pattern "^session_tls=on spki_pin=([0-9a-f]{64})" | Select-Object -First 1
            if ($p) { $hostPin = $p.Matches[0].Groups[1].Value }
            if ($port -and $hostPin) { break }
        }
    }
    if (-not $port) {
        if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
        throw "host 没打印 port=（见 $log / $log.err）"
    }
    if (-not $hostPin) {
        if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
        throw "host 没打印 session_tls=on spki_pin=（见 $log / $log.err）"
    }
    return [pscustomobject]@{ Process = $proc; Log = $log; Port = $port; Pin = $hostPin }
}

function Invoke-Client([int]$port, [string]$pin, [string]$scriptPath, [string]$tag) {
    $out = Join-Path $WorkDir "client-$tag.log"
    Remove-Item $out, "$out.err" -Force -ErrorAction SilentlyContinue
    # 客户端 --input-script 有环境闸门（NYCDESK_ALLOW_INJECT=1，2026-11-30 事故后加的）；
    # 只在本脚本起的客户端进程上生效，设完立刻还原，别污染其它子进程。
    $previousInject = [Environment]::GetEnvironmentVariable("NYCDESK_ALLOW_INJECT", "Process")
    [Environment]::SetEnvironmentVariable("NYCDESK_ALLOW_INJECT", "1", "Process")
    try {
        $proc = Start-Process -FilePath $ClientExe -PassThru -WindowStyle Hidden -Wait -RedirectStandardOutput $out -RedirectStandardError "$out.err" -ArgumentList @(
            "--host", "127.0.0.1", "--port", "$port", "--peer-tls-pin", $pin,
            "--input-script", $scriptPath, "--timeout-ms", "5000")
    } finally {
        [Environment]::SetEnvironmentVariable("NYCDESK_ALLOW_INJECT", $previousInject, "Process")
    }
    return [pscustomobject]@{ ExitCode = $proc.ExitCode; Out = $out }
}

function Get-InputRx([string]$logPath) {
    if (-not (Test-Path $logPath)) { return @() }
    $result = @()
    foreach ($line in (Select-String -Path $logPath -Pattern "^input_rx (\{.*\}) at_us=(\d+)")) {
        $result += [pscustomobject]@{
            At = [int64]$line.Matches[0].Groups[2].Value
            Message = ($line.Matches[0].Groups[1].Value | ConvertFrom-Json)
        }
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

# 一个用例 = 一个新目标窗口 + 一条新会话。
#
# 为什么每例都重起目标窗口：拖动走的是系统 Modal 移动循环（WM_NCLBUTTONDOWN → 系统接管鼠标），
# 循环结束前目标窗口的普通消息队列是被挡住的；共用同一个窗口时，上一例的 Modal 循环会把
# 下一例的点击/按键吃掉（实测：拖动之后键盘用例偶发一个字都没有、时延用例拿不到 lbuttondown，
# 三连跑里挂 2 次）。每例一个干净窗口把这个竞态整类删掉，顺带让断言可以写成绝对值。
#
# $buildLines 收到 $ctx（含 Hwnd/Screen/Before/各控件归一坐标），返回行数组；
# $verify 收到 $ctx，自己做断言（用 Add-Check）。
function Invoke-Case {
    param([string]$tag, [scriptblock]$buildLines, [scriptblock]$verify)
    $eventsPath = Join-Path $WorkDir "target-$tag-events.jsonl"
    $statePath = Join-Path $WorkDir "target-$tag-state.json"
    Remove-Item $eventsPath, $statePath -Force -ErrorAction SilentlyContinue

    $targetProc = Start-Process -FilePath $TargetExe -PassThru -ArgumentList @(
        "--log", $eventsPath, "--state", $statePath, "--place")
    Register-Spawned $targetProc
    $hostRun = $null
    try {
        $state = Wait-Until { Get-TargetState $statePath } 5000
        if ($null -eq $state) { throw "目标窗口没起来（tag=$tag）" }
        $hwnd = [int64]$state.hwnd
        Reset-Target $hwnd
        Start-Sleep -Milliseconds 400
        $state = Get-TargetState $statePath
        if (-not $state.foreground) {
            # 不是注入失败，是环境不安全：目标窗口不在前台时注入会落到别人的窗口上，宁可停。
            Write-Error "目标窗口没拿到前台（tag=$tag），为免误伤其它窗口，中止。"
            exit 3
        }

        $screen = Get-ScreenSize
        $buttonCenter = ConvertTo-ScreenPoint $hwnd 170 245   # BUTTON(1001) 40,200 260x90
        $editCenter = ConvertTo-ScreenPoint $hwnd 420 342     # EDIT(1002) 40,320 760x44
        $bodyPoint = ConvertTo-ScreenPoint $hwnd 700 600      # 父窗口客户区空白处
        $ctx = [pscustomobject]@{
            Tag = $tag; Hwnd = $hwnd; Screen = $screen
            StatePath = $statePath; EventsPath = $eventsPath
            Before = $state
            ButtonCenter = $buttonCenter; EditCenter = $editCenter
            NormButton = ConvertTo-Norm $buttonCenter.X $buttonCenter.Y $screen
            NormEdit = ConvertTo-Norm $editCenter.X $editCenter.Y $screen
            NormBody = ConvertTo-Norm $bodyPoint.X $bodyPoint.Y $screen
            NormCenter = ConvertTo-Norm ([int]($screen.Width / 2)) ([int]($screen.Height / 2)) $screen
        }

        $lines = & $buildLines $ctx
        $scriptPath = Join-Path $WorkDir "script-$tag.ndjson"
        $lines | Set-Content -Path $scriptPath -Encoding ASCII

        $hostRun = Start-Host $tag
        # host 起来之后再抢一次前台：起进程这件事本身就可能改变前台窗口。
        # 断言读的是**刚写出**的 state.json（Reset-Target 里 PlaceWindow 会 DumpState），
        # 不是上一轮留下的旧快照。
        Reset-Target $hwnd
        Start-Sleep -Milliseconds 300
        $fresh = Get-TargetState $statePath
        if (-not $fresh.foreground) {
            Write-Error "起 host 后目标窗口失去前台（tag=$tag），为免误伤其它窗口，中止。"
            exit 3
        }

        $client = Invoke-Client $hostRun.Port $hostRun.Pin $scriptPath $tag
        $rx = Get-InputRx $hostRun.Log
        Write-Host ("  client: exit={0} {1}" -f $client.ExitCode, ((Get-Content $client.Out -ErrorAction SilentlyContinue) -join " "))
        & $verify $ctx $rx $client.Out
    } finally {
        if ($hostRun -and -not $hostRun.Process.HasExited) { Stop-Process -Id $hostRun.Process.Id -Force -ErrorAction SilentlyContinue }
        if (-not $targetProc.HasExited) { Stop-Process -Id $targetProc.Id -Force -ErrorAction SilentlyContinue }
        Start-Sleep -Milliseconds 200
    }
}

Write-Output "== 环境 =="
Write-Output "repo     : $RepoRoot"
Write-Output "work dir : $WorkDir"
# 用户生产安装目录里的宿主/客户端不是测试进程：验收脚本必须能在生产宿主常驻时跑
# （本机生产宿主 28440 一直在跑），只把非生产安装路径的同名进程当作其它线程的测试进程拒绝。
$prodRoots = @(
    (Join-Path $env:LOCALAPPDATA "Programs\NYCDesk"),
    (Join-Path $env:ProgramFiles "NYCDesk")
)
if (${env:ProgramFiles(x86)}) { $prodRoots += (Join-Path ${env:ProgramFiles(x86)} "NYCDesk") }
$stale = @(Get-Process nycdesk_host, nycdesk_client, win32_target -ErrorAction SilentlyContinue | Where-Object {
    $path = $null
    try { $path = $_.Path } catch { }
    if (-not $path) { return $true }
    $isProd = $false
    foreach ($root in $prodRoots) {
        if ($root -and $path.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) { $isProd = $true; break }
    }
    -not $isProd
})
if ($stale.Count -gt 0) {
    $names = ($stale | ForEach-Object { "{0}({1})" -f $_.ProcessName, $_.Id }) -join ", "
    Write-Error "发现同名进程在运行：$names。本脚本不按镜像名杀进程（会误伤其它线程）；请确认归属后手动处理。" -ErrorAction Continue
    exit 2
}
Start-Sleep -Milliseconds 300
$screenInfo = Get-ScreenSize
Write-Output ("主机屏幕 : {0}x{1}" -f $screenInfo.Width, $screenInfo.Height)
if ($screenInfo.Width -lt 1280 -or $screenInfo.Height -lt 720) {
    Write-Error "屏幕太小（$($screenInfo.Width)x$($screenInfo.Height)），目标窗口的按钮/EDIT 布局（40,200 / 40,320）放不下"
    exit 2
}

try {
    # -----------------------------------------------------------------------
    # 用例 1：单击（绝对落点）
    # 判据：按钮标题 OFF→ON 且 clicks 0→1。按钮是子控件，Windows 只把 BN_CLICKED
    # 发给父窗口 —— 只有真的点在按钮上才会触发。
    # -----------------------------------------------------------------------
    Write-Output ""
    Write-Output "== 用例 1：单击 =="
    Invoke-Case "click" {
        param($ctx)
        @((New-Move 0 $ctx.NormButton), (New-Button 1 $true), (New-Button 2 $false))
    } {
        param($ctx, $rx, $clientOut)
        $after = Wait-Until { $s = Get-TargetState $ctx.StatePath; if ($s.clicks -gt 0) { $s } else { $null } } $CaseTimeoutMs
        $ev = Get-TargetEvents $ctx.EventsPath | Where-Object { $_.ev -eq "click" } | Select-Object -Last 1
        Add-Check "click_changed_target" ($null -ne $after) ("clicks 0 -> " + $(if ($after) { $after.clicks } else { "未变" }))
        Add-Check "click_landed_on_button" ($null -ne $after -and $after.button -eq "ON") ("按钮标题 OFF -> " + $(if ($after) { $after.button } else { "?" }) + "（BN_CLICKED 只在按钮真的被点时产生）")
        if ($ev) { Write-Host ("  目标窗口 click 事件：" + ($ev | ConvertTo-Json -Compress)) }
        $rxBtn = $rx | Where-Object { $_.Message.kind -eq "MouseButton" -and $_.Message.down } | Select-Object -Last 1
        if ($rxBtn) { Write-Host ("  host 解码回声（仅作对照，不作判据）：kind=MouseButton at_us=" + $rxBtn.At) }
        Write-Output ("  光标实际位置 = " + (Get-Cursor) + "（期望 按钮中心 " + $ctx.ButtonCenter.X + "," + $ctx.ButtonCenter.Y + "；落在 0,0 就是根因现场）")
    }

    # -----------------------------------------------------------------------
    # 用例 2：滚轮
    # 判据：目标窗口 wheel_notches > 0，且每个事件的 delta 都是 120 的倍数。
    # 注意这里**不**断言「恰好 3 格」：三条背靠背注入的滚轮事件在系统输入队列里会被合并/延迟，
    # 实测同一份脚本有时到 3 格、有时到 2 格（host 侧 applied 恒为 3）。这是注入节流的产物，
    # 不是链路问题，硬断言格数只会让判据随机变红。
    # -----------------------------------------------------------------------
    Write-Output ""
    Write-Output "== 用例 2：滚轮 =="
    Invoke-Case "wheel" {
        param($ctx)
        @((New-Move 0 $ctx.NormCenter), (New-Wheel 1 120), (New-Wheel 2 120), (New-Wheel 3 120))
    } {
        param($ctx, $rx, $clientOut)
        $after = Wait-Until { $s = Get-TargetState $ctx.StatePath; if ($s.wheel_notches -gt 0) { $s } else { $null } } $CaseTimeoutMs
        Start-Sleep -Milliseconds 300   # 等在途事件落地，再读最终值
        $final = Get-TargetState $ctx.StatePath
        $deltas = @(Get-TargetEvents $ctx.EventsPath | Where-Object { $_.ev -eq "wheel" } | ForEach-Object { $_.delta })
        $allMultiples = ($deltas.Count -gt 0) -and (@($deltas | Where-Object { ($_ % 120) -ne 0 }).Count -eq 0)
        Add-Check "wheel_changed_target" ($null -ne $after) ("wheel_notches 0 -> " + $final.wheel_notches)
        Add-Check "wheel_delta_is_notch_multiple" $allMultiples ("事件 delta = [" + ($deltas -join ",") + "]（都是 120 的倍数）")
        $rxWheel = @($rx | Where-Object { $_.Message.kind -eq "MouseWheel" })
        Write-Output ("  发送 3 条滚轮 / host 解出 {0} 条 / 目标窗口累加 {1} 格（输入队列合并导致偶尔少 1 格，非链路问题）" -f $rxWheel.Count, $final.wheel_notches)
    }

    # -----------------------------------------------------------------------
    # 用例 3：拖动（绝对移动 + 左键 + 系统标题栏位移）
    # 判据：窗口矩形位移 ≈ 注入位移。win32_target 把客户区顶部 120px 也当 HTCAPTION，
    # 所以走的是**真的**系统移动窗口（WM_NCLBUTTONDOWN → 系统 Modal 移动循环）。
    # -----------------------------------------------------------------------
    Write-Output ""
    Write-Output "== 用例 3：拖动 =="
    Invoke-Case "drag" {
        param($ctx)
        $startPt = ConvertTo-ScreenPoint $ctx.Hwnd 900 60
        $wantDx = 120; $wantDy = 80
        $lines = @((New-Move 0 (ConvertTo-Norm $startPt.X $startPt.Y $ctx.Screen)), (New-Button 1 $true))
        $seq = 2
        for ($step = 1; $step -le 6; $step++) {
            $p = ConvertTo-Norm ([int]($startPt.X + $wantDx * $step / 6)) ([int]($startPt.Y + $wantDy * $step / 6)) $ctx.Screen
            $lines += (New-Move $seq $p); $seq++
        }
        $lines += (New-Button $seq $false)
        $lines
    } {
        param($ctx, $rx, $clientOut)
        $after = Wait-Until {
            $s = Get-TargetState $ctx.StatePath
            if (($s.rect[0] -ne $ctx.Before.rect[0]) -or ($s.rect[1] -ne $ctx.Before.rect[1])) { $s } else { $null }
        } $CaseTimeoutMs
        $dx = $null; $dy = $null
        if ($null -ne $after) { $dx = $after.rect[0] - $ctx.Before.rect[0]; $dy = $after.rect[1] - $ctx.Before.rect[1] }
        Add-Check "drag_moved_window" ($null -ne $after) ("窗口矩形 " + ($ctx.Before.rect -join ",") + " -> " + $(if ($after) { $after.rect -join "," } else { "未变" }))
        $okDelta = ($null -ne $after -and [math]::Abs($dx - 120) -le 8 -and [math]::Abs($dy - 80) -le 8)
        Add-Check "drag_delta_matches_injection" $okDelta ("实测位移 {0},{1}（期望 120,80，容差 ±8 px 给系统的窗口约束/取整）" -f $dx, $dy)
    }

    # -----------------------------------------------------------------------
    # 用例 4：键盘（扫描码 → 目标 EDIT 文本）
    # 判据：EDIT 全文与发送串逐字符一致。流程 = 复位窗口 → 点 EDIT → 逐个扫描码按下/抬起。
    # scan_code 是 PC set-1 扫描码，与 native/win_media/input_win.cpp 的 KEYEVENTF_SCANCODE 一致。
    # -----------------------------------------------------------------------
    Write-Output ""
    Write-Output "== 用例 4：键盘 =="
    $typed = "nycdesk42"
    $scan = @{ 'n' = 0x31; 'y' = 0x15; 'c' = 0x2E; 'd' = 0x20; 'e' = 0x12; 's' = 0x1F; 'k' = 0x25; '4' = 0x05; '2' = 0x03 }
    Invoke-Case "keyboard" {
        param($ctx)
        # 先点一下 EDIT 再打字（真人「点输入框 → 打字」的可观测等价物）。
        # 焦点交给一次真实的点击，而不是「上一轮复位残留的焦点状态」——后者在起进程之后会丢。
        $lines = @((New-Move 0 $ctx.NormEdit), (New-Button 1 $true), (New-Button 2 $false))
        $seq = 3
        foreach ($ch in $typed.ToCharArray()) {
            $lines += (New-Key $seq ([int]$scan[[string]$ch]) $true); $seq++
            $lines += (New-Key $seq ([int]$scan[[string]$ch]) $false); $seq++
        }
        $lines
    } {
        param($ctx, $rx, $clientOut)
        $after = Wait-Until { $s = Get-TargetState $ctx.StatePath; if ($s.edit -eq $typed) { $s } else { $null } } $CaseTimeoutMs
        $final = Get-TargetState $ctx.StatePath
        Add-Check "keyboard_typed_text" ($null -ne $after) ("目标 EDIT 文本 = '" + $final.edit + "'（期望 '$typed'）")
        $rxKeys = @($rx | Where-Object { $_.Message.kind -eq "Key" })
        Write-Output ("  发送 18 条 Key / host 解出 {0} 条 / 目标 EDIT 实际收到 {1} 个字符" -f $rxKeys.Count, $final.edit.Length)
    }

    # -----------------------------------------------------------------------
    # 用例 5：注入时延（同机段）
    # 判据：目标窗口收到 lbuttondown 的 t_us − host 解码完成的 at_us。
    # 两个时间戳都是 system_clock 纪元微秒（win32_target.cpp 的 NowUs 注释写明了同轴），
    # 相减不需要跨进程校时。**这是同机段**：host 与目标窗口在同一台机器上；
    # 「主控 → host」这一跳在本脚本里是 loopback TCP，网络段时延不在这个数里。
    # 事件必须落在父窗口客户区（不是按钮子控件），父窗口才会收到 lbuttondown。
    # -----------------------------------------------------------------------
    Write-Output ""
    Write-Output "== 用例 5：注入时延（同机段）=="
    Invoke-Case "latency" {
        param($ctx)
        # 连发 5 次「移到父窗口空白处 → 左键按下 → 抬起」，取中位数。
        # 为什么不是一个样本：这条链路里有一次系统调度抖动就够让单样本变成 53 ms（实测见过），
        # 而单样本既不能证明慢也不能证明快。中位数对单次抢占不敏感，仍能反映真实路径。
        $lines = @()
        $seq = 0
        foreach ($i in 1..5) {
            $lines += (New-Move $seq $ctx.NormBody); $seq++
            $lines += (New-Button $seq $true); $seq++
            $lines += (New-Button $seq $false); $seq++
        }
        $lines
    } {
        param($ctx, $rx, $clientOut)
        $rxDowns = @($rx | Where-Object { $_.Message.kind -eq "MouseButton" -and $_.Message.down })
        # 5 次点击可能不是同时到齐，等到「落点数 ≥ 3」再算，避免读到半截
        $null = Wait-Until {
            $ev = @(Get-TargetEvents $ctx.EventsPath | Where-Object { $_.ev -eq "lbuttondown" })
            if ($ev.Count -ge 3) { $ev } else { $null }
        } $CaseTimeoutMs
        $landings = @(Get-TargetEvents $ctx.EventsPath | Where-Object { $_.ev -eq "lbuttondown" } | Sort-Object t_us)
        $samples = @()
        $used = 0
        foreach ($down in $rxDowns) {
            $hit = $landings | Where-Object { $_.t_us -ge $down.At } | Select-Object -First 1
            if ($hit) {
                $samples += (($hit.t_us - $down.At) / 1000.0)
                $landings = @($landings | Where-Object { $_.t_us -gt $hit.t_us })
            }
        }
        if ($samples.Count -ge 3) {
            $sorted = @($samples | Sort-Object)
            $median = $sorted[[int][math]::Floor($sorted.Count / 2)]
            Add-Check "latency_click_host_side" ($median -lt 50) ("host 解码 → 目标窗口收到点击 中位数 = {0:N2} ms（{1} 个样本：{2}；同机同轴相减，两个时间戳都是 system_clock 微秒）" -f $median, $samples.Count, (($samples | ForEach-Object { "{0:N2}" -f $_ }) -join " / "))
        } else {
            Add-Check "latency_click_host_side" $false ("只配到 {0} 个样本（期望 ≥3），拿不到可用的时延" -f $samples.Count)
        }
    }
} finally {
    Stop-Spawned
}

# host 的注入统计不是判据，但 rejected 不为 0 时能立刻区分「落错」和「根本没注入」。
foreach ($log in (Get-ChildItem $WorkDir -Filter "host-*.log" | Sort-Object Name)) {
    $stats = Select-String -Path $log.FullName -Pattern "input_stats applied=(\d+) dropped_stale=(\d+) merged_moves=(\d+) rejected=(\d+) release_all=(\d+)"
    foreach ($s in $stats) { Write-Output ("  " + $log.Name + ": " + $s.Line) }
}

$summary = [pscustomobject]@{ checks = $script:checks }
$summary | ConvertTo-Json -Depth 5 | Set-Content -Path (Join-Path $WorkDir "summary.json") -Encoding UTF8
Write-Output ""
Write-Output "== 汇总（$WorkDir/summary.json）=="
$failures = @($script:checks | Where-Object { -not $_.ok })
Write-Output ("通过 " + ($script:checks.Count - $failures.Count) + "/" + $script:checks.Count)
if ($failures.Count -gt 0) {
    $failures | Format-Table -AutoSize | Out-String | Write-Output
    exit 1
}
exit 0
