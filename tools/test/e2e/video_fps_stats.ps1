# 视频帧率的「稳态」判据与解析器 —— e2e 与离线重算共用同一份实现
#
# 为什么要独立成文件（三件事逼出来的）：
#   1. 旧判据取所有 `video_live` 秒里的**最大值**（`android_control_e2e.ps1` 旧 :967），
#      一分钟里只要有一秒 29 就绿；下限 15 又恰好等于自适应阶梯的第二档（30→15→10），
#      于是「贴着地板过」与「真的卡在 15」在日志里长得一模一样。判据改成
#      「稳态窗口的中位帧间隔 + p95 帧间隔」两条，见 Get-VideoFpsVerdict。
#   2. 判据必须能被**离线重算**：同一份真机日志、同一条命令，结论必须和在线那一轮逐字一致，
#      否则「脚本改了」与「产品变了」永远分不开。所以解析与判定只写在这里：e2e dot-source 它，
#      人也可以直接 `powershell -NoProfile -File tools/test/e2e/video_fps_stats.ps1 -Log <host-measure.log>`。
#   3. 每条判据都必须能证明自己会红：`-Samples` / `-IntervalsMs` 就是把合成序列喂进来的入口
#      （见文件末尾的用法），红要能一条命令复现，不能只写在评审意见里。
#
# 口径的边界（写清楚，免得后来人以为这里量的是逐帧抖动）：
#   host 目前只打**每秒一行** `video_live fps=…`（`native/common/src/session/host_runner.cpp:1118`），
#   没有逐帧 pts。所以这里的一"帧间隔"是**该 video_live 窗口的平均帧间隔**（1000/fps），
#   p95 因此是窗口级抖动的上界估计：1 秒内的细微抖动会被平均掉。要逐帧数字得让 host 打 pts，
#   那是 native/ 的改动，不在本次验收口径的范围里；一旦有了逐帧样本，`-IntervalsMs` 这条路
#   可以直接吃进去，判定逻辑不用改。

# 自适应阶梯：`native/common/src/media/adaptive_rate.cpp:8` 的 `kFpsLadder`。
# 这里抄一份是为了**报出「这一轮结束在哪个档」**：15 fps 不是产品的抓屏能力，
# 是自适应自己在掉帧后把节拍改成了 66.7 ms/帧（真机 `host-measure.log:191`
# `adaptive step=fps from=30 to=15 reason=loss`）。判据行里不写这一格，
# 下一次又会有人把「只有 15」当成抓屏上限，再去修一个不存在的问题。
$script:AdaptiveFpsLadder = @(30, 15, 10)

function Get-AdaptiveFpsLevel {
    # 返回 0 基的档位下标；不在阶梯上（几何轮 fps=2、或自适应没起来）返回 $null。
    param([int]$FpsTarget)
    $ladder = $script:AdaptiveFpsLadder
    for ($i = 0; $i -lt $ladder.Count; $i++) {
        if ($ladder[$i] -eq $FpsTarget) { return $i }
    }
    return $null
}

function Format-AdaptiveFpsLevel {
    param([int]$FpsTarget)
    $level = Get-AdaptiveFpsLevel -FpsTarget $FpsTarget
    if ($null -eq $level) { return ("n/a（{0} 不在自适应阶梯 {1} 上）" -f $FpsTarget, ($script:AdaptiveFpsLadder -join '>')) }
    return ("第{0}/{1}档（{2}）" -f ($level + 1), $script:AdaptiveFpsLadder.Count, $FpsTarget)
}

function Get-VideoLiveWindows {
    <#
      把 host 日志解析成「video_live 窗口」序列（每个窗口 ≥1 s，由 host 自己按 1 s 阈值打点）。每个窗口带三类标记：
        Warmup          第一个窗口 —— 里面是建链、首帧、编码器首次配置，不是稳态。
        StaticSinceLast 这一窗口里出现过静止跳过（`video_static enter/leave`）——
                        它量的是「有没有在动」，不是吞吐，必须剔除。
        FpsTarget       这一窗口里自适应的目标帧率（15 就是被我们自己按住的上限）。
    #>
    param([Parameter(Mandatory = $true)][string]$LogPath)

    $windows = New-Object System.Collections.ArrayList
    if (-not (Test-Path $LogPath)) { return @() }

    # 静止跳过的计数器是**累计值**，只出现在 `video_static leave skipped=N` 上。
    # 旧脚本按 `video_static skipped=N` 这个前缀解析 —— 这个前缀在 2026-12-03 的真机日志里
    # 根本不存在（真机 `host-measure.log` 里实际是 skipped=291），于是它永远打印
    # 「静止跳过 0 帧」：一条永远绿、也永远不说明问题的读数。合法的「节拍不动」与
    # 「什么都没解析到」在那种判据下无法区分，这正是要删掉它的理由。
    $staticActive = $false
    $skipped = -1
    $lastSkipped = -2
    $index = 0
    foreach ($line in [System.IO.File]::ReadLines($LogPath)) {
        if ($line -match '^video_static enter') { $staticActive = $true; continue }
        if ($line -match '^video_static leave skipped=(\d+)') {
            $staticActive = $false
            $skipped = [int]$Matches[1]
            continue
        }
        if ($line -notmatch '^video_live fps=([\d.]+) kbps=[\d.]+ target_kbps=(\d+) fps_target=(\d+) width_target=(\d+)') { continue }
        $fps = [double]$Matches[1]
        if ($fps -le 0) { continue }
        $index++
        # [void]：ArrayList.Add 返回本次的下标，不吞掉它就会顺着输出流混进窗口列表
        # （第一版就是这样：18 个"窗口"里有 9 个是整数 0..8）。
        [void]$windows.Add([pscustomobject]@{
                Index           = $index
                Fps             = $fps
                IntervalMs      = 1000.0 / $fps
                TargetKbps      = [int]$Matches[2]
                FpsTarget       = [int]$Matches[3]
                WidthTarget     = [int]$Matches[4]
                Warmup          = ($index -eq 1)
                StaticSinceLast = ($lastSkipped -ne -2) -and (($skipped -ne $lastSkipped) -or $staticActive)
            })
        $lastSkipped = $skipped
    }
    return $windows.ToArray()
}

function Get-IntervalStats {
    # 分位数一律用**最近秩**（nearest-rank），不做插值：样本量只有个位到几十时，插值会给出
    # 一个日志里不存在的数，读的人没法回日志核对；最近秩给出的值一定能在某一行找到。
    param([double[]]$IntervalMs = @())

    $values = @($IntervalMs | Where-Object { -not [double]::IsNaN($_) } | Sort-Object)
    $n = $values.Count
    if ($n -eq 0) {
        return [pscustomobject]@{
            Count = 0; MedianMs = [double]::NaN; P95Ms = [double]::NaN
            MedianFps = [double]::NaN; MinMs = [double]::NaN; MaxMs = [double]::NaN
        }
    }
    $median = if ($n % 2 -eq 1) { $values[[int](($n - 1) / 2)] } else { ($values[$n / 2 - 1] + $values[$n / 2]) / 2.0 }
    $rank = [int][math]::Ceiling(0.95 * $n)
    if ($rank -lt 1) { $rank = 1 }
    if ($rank -gt $n) { $rank = $n }
    return [pscustomobject]@{
        Count     = $n
        MedianMs  = $median
        P95Ms     = $values[$rank - 1]
        MedianFps = 1000.0 / $median
        MinMs     = $values[0]
        MaxMs     = $values[$n - 1]
    }
}

function Get-VideoFpsVerdict {
    <#
      稳态判据两条，缺一不可：
        中位帧间隔 ≥ 下限      —— 中位窗口（不是最好的那一秒）必须真的到 15 fps；
        p95 帧间隔 ≤ 上限      —— 95% 的稳态窗口不许掉到下限以下；上限默认就是
                                  「下限对应的帧间隔」（1000/15 = 66.7 ms），不另造一个魔法数。
      两条不是冗余：p95 恒 ≥ 中位，所以「中位红」必然连带「p95 红」；反过来 p95 红时
      中位可以是绿的，那正是「整体看着还行、但每隔几秒卡一下」—— 旧的最大值判据对它会报绿。
    #>
    param(
        [object[]]$Windows = @(),
        [double]$FloorFps = 15,
        [double]$P95CapMs = 0,
        [int]$MinWindows = 6,
        [string]$Label = ""
    )

    if ($P95CapMs -le 0) { $P95CapMs = 1000.0 / $FloorFps }

    $all = @($Windows)
    $warmupOut = @($all | Where-Object { $_.Warmup })
    $staticOut = @($all | Where-Object { (-not $_.Warmup) -and $_.StaticSinceLast })
    $steady = @($all | Where-Object { (-not $_.Warmup) -and (-not $_.StaticSinceLast) })
    $stats = Get-IntervalStats -IntervalMs @($steady | ForEach-Object { $_.IntervalMs })

    $countOk = ($stats.Count -ge $MinWindows)
    $medianOk = ($stats.Count -gt 0) -and ($stats.MedianFps -ge $FloorFps)
    $p95Ok = ($stats.Count -gt 0) -and ($stats.P95Ms -le $P95CapMs)
    $ok = $countOk -and $medianOk -and $p95Ok

    $reasons = New-Object System.Collections.ArrayList
    if (-not $countOk) {
        [void]$reasons.Add(("稳态窗口 {0}/{1}：连续运动没有覆盖满一个 video_live 窗口，或静止跳过把它们吃掉了 —— 这一轮不足以判帧率" -f $stats.Count, $MinWindows))
    }
    if (($stats.Count -gt 0) -and (-not $medianOk)) {
        [void]$reasons.Add(("中位帧间隔 {0:N1} ms = {1:N1} fps < 下限 {2:N1} fps" -f $stats.MedianMs, $stats.MedianFps, $FloorFps))
    }
    if (($stats.Count -gt 0) -and (-not $p95Ok)) {
        [void]$reasons.Add(("p95 帧间隔 {0:N1} ms > 上限 {1:N1} ms：稳态里有接近停滞的窗口" -f $stats.P95Ms, $P95CapMs))
    }

    $numbers = if ($stats.Count -gt 0) {
        ("稳态窗口 {0}（首帧剔除 {1} / 静止跳过剔除 {2} / 日志共 {3} 个 video_live 窗口）· 中位帧间隔 {4:N1} ms = {5:N1} fps（下限 {6:N1}）· p95 帧间隔 {7:N1} ms（上限 {8:N1}）· 稳态实测 {9:N1}~{10:N1} fps" -f `
                $stats.Count, $warmupOut.Count, $staticOut.Count, $all.Count,
            $stats.MedianMs, $stats.MedianFps, $FloorFps, $stats.P95Ms, $P95CapMs,
            (1000.0 / $stats.MaxMs), (1000.0 / $stats.MinMs))
    } else {
        ("稳态窗口 0（首帧剔除 {0} / 静止跳过剔除 {1} / 日志共 {2} 个 video_live 窗口）· 没有可判的样本" -f `
                $warmupOut.Count, $staticOut.Count, $all.Count)
    }
    $detail = if ($ok) { $numbers } else { "红因：" + ($reasons -join "；") + " —— " + $numbers }

    return [pscustomobject]@{
        Label        = $Label
        Ok           = $ok
        Detail       = $detail
        Reasons      = @($reasons)
        WindowsTotal = $all.Count
        WarmupOut    = $warmupOut.Count
        StaticOut    = $staticOut.Count
        SteadyCount  = $stats.Count
        Stats        = $stats
        FloorFps     = $FloorFps
        P95CapMs     = $P95CapMs
        MinWindows   = $MinWindows
        MedianOk     = $medianOk
        P95Ok        = $p95Ok
        CountOk      = $countOk
    }
}

function ConvertTo-ReportNumber {
    # ConvertTo-Json 会把 NaN 写成裸 `NaN`（不是合法 JSON），读的人/脚本都会在那一格上翻车。
    # 没有样本时给 null 更诚实：null 说的是「没测到」，NaN 说的是「算出来是个数但不是数」。
    param($Value, [int]$Digits = 2)
    if ($null -eq $Value) { return $null }
    $number = [double]$Value
    if ([double]::IsNaN($number) -or [double]::IsInfinity($number)) { return $null }
    return [math]::Round($number, $Digits)
}

function New-SyntheticWindow([double]$Fps) {
    return [pscustomobject]@{
        Index = 0; Fps = $Fps; IntervalMs = 1000.0 / $Fps; TargetKbps = 0; FpsTarget = 0
        WidthTarget = 0; Warmup = $false; StaticSinceLast = $false
    }
}

function Invoke-VideoFpsStatsCli {
    <#
      离线重算入口。刻意**不用 param() 块**：这个文件会被 e2e dot-source，
      文件级 param() 会把 $Log/$Samples/… 注入调用方的作用域（PowerShell 变量名大小写不敏感，
      调用方正好有个 $log 局部变量），那类串味比手工解析参数麻烦得多。
    #>
    # [object[]] 而不是 [string[]]：提示符里 `-Samples 30,29` 传进来的是 int[]，
    # 声明成 [string[]] 会被整段拼成 "30 29"，后面怎么解析都对不上。
    param([object[]]$ArgList = @())

    $logPath = ""
    $samplesCsv = ""
    $intervalsCsv = ""
    $floorFps = 15.0
    $p95CapMs = 0.0
    $minWindows = 6
    $asJson = $false
    $quiet = $false

    for ($i = 0; $i -lt $ArgList.Count; $i++) {
        $key = $ArgList[$i]
        switch -Regex ($key) {
            '^-Log$' { $logPath = $ArgList[++$i]; continue }
            '^-Samples$' { $samplesCsv = $ArgList[++$i]; continue }
            '^-IntervalsMs$' { $intervalsCsv = $ArgList[++$i]; continue }
            '^-Floor$' { $floorFps = [double]$ArgList[++$i]; continue }
            '^-P95CapMs$' { $p95CapMs = [double]$ArgList[++$i]; continue }
            '^-MinWindows$' { $minWindows = [int]$ArgList[++$i]; continue }
            '^-Json$' { $asJson = $true; continue }
            '^-Quiet$' { $quiet = $true; continue }
            default {
                [Console]::Error.WriteLine("未知参数：$key")
                return 2
            }
        }
    }

    # 在 PowerShell 提示符里 `-Samples 30,29` 会被当成**数组**、在 cmd/bash 里是**字符串**，
    # 两种写法都得吃：红证明是给人手敲的，不能因为调用壳不同就报「参数不认识」。
    $intervalItems = if ($intervalsCsv -is [array]) { $intervalsCsv } elseif ($intervalsCsv) { $intervalsCsv.Split(',') } else { @() }
    $sampleItems = if ($samplesCsv -is [array]) { $samplesCsv } elseif ($samplesCsv) { $samplesCsv.Split(',') } else { @() }

    if (-not [string]::IsNullOrWhiteSpace($logPath)) {
        $windows = @(Get-VideoLiveWindows -LogPath $logPath)
    } elseif ($intervalItems.Count -gt 0) {
        # 逐帧样本（ms）：给「每三帧抖一次」这类序列用。
        $windows = @($intervalItems | Where-Object { "$_".Trim() -ne '' } |
            ForEach-Object { New-SyntheticWindow ([double](1000.0 / [double]"$_".Trim())) })
    } elseif ($sampleItems.Count -gt 0) {
        # 每个样本 = 一个稳态 video_live 窗口的 fps。合成序列走这条。
        $windows = @($sampleItems | Where-Object { "$_".Trim() -ne '' } |
            ForEach-Object { New-SyntheticWindow ([double]"$_".Trim()) })
    } else {
        [Console]::Error.WriteLine("用法：video_fps_stats.ps1 -Log <host 日志> | -Samples <fps,fps,...> | -IntervalsMs <ms,ms,...> [-Floor 15] [-P95CapMs 66.7] [-MinWindows 6] [-Json] [-Quiet]")
        return 2
    }

    $verdict = Get-VideoFpsVerdict -Windows $windows -FloorFps $floorFps -P95CapMs $p95CapMs -MinWindows $minWindows

    # 输出一律走 [Console]::Out：函数如果把正文写进输出流，调用处 `exit (Invoke-…)` 会把
    # 正文一起吞进括号里（第一版就是这样：退出码对了，但屏幕上什么都没有）。
    # 走进程 stdout 还能让 `powershell -File … > 文件` 真的落盘，证据要能存。
    if ($asJson) {
        [Console]::Out.WriteLine(($verdict | ConvertTo-Json -Depth 5))
    } elseif (-not $quiet) {
        if ((-not [string]::IsNullOrWhiteSpace($logPath)) -and $windows.Count -gt 0) {
            foreach ($w in $windows) {
                [Console]::Out.WriteLine(("  窗口 {0,2}  fps={1,6:N1}  帧间隔={2,7:N1} ms  fps_target={3}  首帧={4}  静止跳过={5}" -f `
                            $w.Index, $w.Fps, $w.IntervalMs, $w.FpsTarget, $w.Warmup, $w.StaticSinceLast))
            }
        }
        $tag = if ($verdict.Ok) { "[PASS]" } else { "[FAIL]" }
        [Console]::Out.WriteLine(("{0} video_fps_steady — {1}" -f $tag, $verdict.Detail))
    }
    if ($verdict.Ok) { return 0 }
    return 1
}

if ($MyInvocation.InvocationName -ne '.') {
    exit (Invoke-VideoFpsStatsCli -ArgList $args)
}
