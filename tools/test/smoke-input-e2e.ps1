# P1-6 输入链路 E2E（loopback 真进程闭环）。
#
# 做法：起一个真宿主进程（--echo-only：只回声/只统计，**不注入**），再起一个真客户端进程
# 发确定性输入，然后对两边 stdout 逐条断言：
#   * client 退出码 0，且 `input_echo ok:true received=15 expected=15 mismatches=0`；
#   * host 收到 15 条 input_rx：9 组绝对坐标（x/y ∈ {0,5000,10000} 的 9 种组合）
#     + A/左方向/小键盘回车各 down/up；
#   * scan_code 与 contracts.md §4 一致：A=0x001E(30)、←=0x014B(331)、小键盘回车=0x011C(284)；
#   * input_stats 行：applied=16（15 条输入 + 1 次收尾 ReleaseAll）、dropped_stale=0、
#     merged_moves=0、rejected=0、release_all=1。
#
# 为什么必须 --echo-only：自动化测试绝不能劫持主控的鼠标键盘。真实注入只在报告里
# 给出手工命令（去掉 --echo-only），由人执行。
#
# 为什么不用 Start-Process -RedirectStandardOutput：PS 5.1 在该模式下拿不到 ExitCode，
# 所以这里直接用 System.Diagnostics.Process + 管道重定向（UseShellExecute=false）。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test\smoke-input-e2e.ps1
# 退出码：0 = PASS；1 = FAIL；2 = 环境错误（缺 exe）。

[CmdletBinding()]
param(
    [string]$BuildDir = "",
    [int]$ClientTimeoutSec = 20,
    [int]$HostTimeoutSec = 20
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $repoRoot 'build\win_media'
}
$hostExe = Join-Path $BuildDir 'nycdesk_host.exe'
$clientExe = Join-Path $BuildDir 'nycdesk_client.exe'

if (-not (Test-Path -LiteralPath $hostExe)) {
    Write-Output "FAIL: 找不到宿主编译产物 $hostExe（先 cmake --build build\win_media）"
    exit 2
}
if (-not (Test-Path -LiteralPath $clientExe)) {
    Write-Output "FAIL: 找不到客户端编译产物 $clientExe（先 cmake --build build\win_media）"
    exit 2
}

$logDir = Join-Path $env:TEMP ('nycdesk-input-e2e-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $logDir | Out-Null

function Start-CapturedProcess([string]$FilePath, [string[]]$Arguments) {
    $startInfo = New-Object System.Diagnostics.ProcessStartInfo
    $startInfo.FileName = $FilePath
    $startInfo.Arguments = ($Arguments -join ' ')
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $startInfo
    [void]$process.Start()
    return $process
}

function Stop-IfRunning($Process) {
    if ($null -eq $Process) { return }
    try {
        $Process.Refresh()
        if (-not $Process.HasExited) {
            Stop-Process -Id $Process.Id -Force -ErrorAction SilentlyContinue
        }
    } catch {
        # 已退出/已清理：忽略
    }
}

$hostProcess = $null
$clientProcess = $null
$checks = New-Object System.Collections.ArrayList

function Add-Check([string]$Name, [bool]$Ok, [string]$Detail) {
    [void]$checks.Add([ordered]@{ name = $Name; ok = $Ok; detail = $Detail })
}

try {
    # 1) 宿主：只回声、不注入；端口 0 由内核分配，脚本从第一行 port= 读取。
    $hostProcess = Start-CapturedProcess $hostExe @(
        '--listen', '127.0.0.1:0', '--print-port', '--echo-input', '--echo-only',
        '--allow-unauthenticated'
    )

    # 先同步读到第一行（宿主打印后立即 fflush），再异步收剩余输出。
    $portLineTask = $hostProcess.StandardOutput.ReadLineAsync()
    if (-not $portLineTask.Wait(10000)) {
        Stop-IfRunning $hostProcess
        Write-Output 'FAIL: 10s 内没有读到 host 的 port= 行'
        exit 1
    }
    $portLine = $portLineTask.Result
    if ($null -eq $portLine) {
        Write-Output "FAIL: host 在第一行前就退出了（exit=$($hostProcess.ExitCode)）"
        Write-Output (($hostProcess.StandardError.ReadToEnd()).TrimEnd())
        exit 1
    }
    $portMatch = [regex]::Match($portLine, '^port=(\d+)')
    $port = 0
    if ($portMatch.Success) { $port = [int]$portMatch.Groups[1].Value }
    if ($port -le 0) {
        Stop-IfRunning $hostProcess
        Write-Output "FAIL: host 第一行不是 port=<N>：$portLine"
        exit 1
    }
    # 第二行是会话 TLS 的 banner（`session_tls=on spki_pin=<64 hex>`）：客户端必须拿它做
    # --peer-tls-pin，否则握手失败。写在同一路 stdout 上就是为了这一行能被这里读到。
    $tlsLineTask = $hostProcess.StandardOutput.ReadLineAsync()
    $pin = ''
    if ($tlsLineTask.Wait(5000)) {
        $tlsLine = $tlsLineTask.Result
        $pinMatch = [regex]::Match("$tlsLine", 'spki_pin=([0-9a-f]{64})')
        if ($pinMatch.Success) { $pin = $pinMatch.Groups[1].Value }
    }
    if ($pin -eq '') {
        Stop-IfRunning $hostProcess
        Write-Output "FAIL: host 没有打印会话 TLS pin（session_tls=on spki_pin=...）"
        exit 1
    }
    $hostOutTask = $hostProcess.StandardOutput.ReadToEndAsync()
    $hostErrTask = $hostProcess.StandardError.ReadToEndAsync()
    Write-Output "host: pid=$($hostProcess.Id) port=$port mode=echo-only pin=$($pin.Substring(0,8))..."

    # 2) 客户端：15 条确定性事件 + 等 500ms 回声 + Bye。
    $clientProcess = Start-CapturedProcess $clientExe @(
        '--host', '127.0.0.1', '--port', "$port", '--peer-tls-pin', $pin, '--input-selftest', '--input-echo-wait', '500'
    )
    $clientOutTask = $clientProcess.StandardOutput.ReadToEndAsync()
    $clientErrTask = $clientProcess.StandardError.ReadToEndAsync()

    # 3) 等两个进程自然结束（超时用 Wait-Process -Timeout，清理用 Stop-Process）。
    $clientTimedOut = $false
    try {
        Wait-Process -Id $clientProcess.Id -Timeout $ClientTimeoutSec -ErrorAction SilentlyContinue
    } catch {
    }
    $clientProcess.Refresh()
    if (-not $clientProcess.HasExited) {
        $clientTimedOut = $true
        Stop-Process -Id $clientProcess.Id -Force -ErrorAction SilentlyContinue
    }

    $hostTimedOut = $false
    try {
        Wait-Process -Id $hostProcess.Id -Timeout $HostTimeoutSec -ErrorAction SilentlyContinue
    } catch {
    }
    $hostProcess.Refresh()
    if (-not $hostProcess.HasExited) {
        $hostTimedOut = $true
        Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
    }

    $hostText = $portLine + "`n" + $hostOutTask.Result
    $hostErrText = $hostErrTask.Result
    $clientText = $clientOutTask.Result
    $clientErrText = $clientErrTask.Result

    # 落盘一份，失败时方便翻原始输出。
    try {
        Set-Content -LiteralPath (Join-Path $logDir 'host.out') -Value $hostText -NoNewline
        Set-Content -LiteralPath (Join-Path $logDir 'host.err') -Value $hostErrText -NoNewline
        Set-Content -LiteralPath (Join-Path $logDir 'client.out') -Value $clientText -NoNewline
        Set-Content -LiteralPath (Join-Path $logDir 'client.err') -Value $clientErrText -NoNewline
    } catch {
    }

    Write-Output ''
    Write-Output '--- 原始输出：client stdout ---'
    Write-Output $clientText.TrimEnd()
    if (-not [string]::IsNullOrWhiteSpace($clientErrText)) {
        Write-Output '--- 原始输出：client stderr ---'
        Write-Output $clientErrText.TrimEnd()
    }
    Write-Output ''
    Write-Output '--- 原始输出：host stdout ---'
    Write-Output $hostText.TrimEnd()
    if (-not [string]::IsNullOrWhiteSpace($hostErrText)) {
        Write-Output '--- 原始输出：host stderr ---'
        Write-Output $hostErrText.TrimEnd()
    }
    Write-Output ''

    # 4) 判据。
    $clientExit = -1
    if ($clientProcess.HasExited) { $clientExit = $clientProcess.ExitCode }
    if ($clientTimedOut) {
        Add-Check 'client_exited_in_time' $false "超过 ${ClientTimeoutSec}s 未退出（已 Stop-Process）"
    } else {
        Add-Check 'client_exited_in_time' $true "exit=$clientExit"
    }
    if ($hostTimedOut) {
        Add-Check 'host_exited_in_time' $false "超过 ${HostTimeoutSec}s 未退出（已 Stop-Process）"
    } else {
        Add-Check 'host_exited_in_time' $true "exit=$($hostProcess.ExitCode)"
    }
    Add-Check 'client_exit_code_0' ($clientExit -eq 0) "exit=$clientExit"

    $echoMatch = [regex]::Match($clientText,
        '(?m)^input_echo ok:(true|false) received=(\d+) expected=(\d+) mismatches=(\d+)\s*$')
    if ($echoMatch.Success) {
        $echoOk = $echoMatch.Groups[1].Value -eq 'true'
        $echoDetail = "ok=$($echoMatch.Groups[1].Value) received=$($echoMatch.Groups[2].Value) expected=$($echoMatch.Groups[3].Value) mismatches=$($echoMatch.Groups[4].Value)"
        Add-Check 'client_input_echo_ok' $echoOk $echoDetail
    } else {
        Add-Check 'client_input_echo_ok' $false '缺少 input_echo 行'
    }

    $rxLines = @($hostText -split "`r?`n" | Where-Object { $_ -like 'input_rx *' })
    Add-Check 'host_input_rx_count_15' ($rxLines.Count -eq 15) "input_rx 行数=$($rxLines.Count)"

    $moveLines = @($rxLines | Where-Object { $_ -match '"kind"\s*:\s*"MouseMove"' })
    $keyLines = @($rxLines | Where-Object { $_ -match '"kind"\s*:\s*"Key"' })
    Add-Check 'host_mouse_move_count_9' ($moveLines.Count -eq 9) "MouseMove 行数=$($moveLines.Count)"
    Add-Check 'host_key_event_count_6' ($keyLines.Count -eq 6) "Key 行数=$($keyLines.Count)"

    $points = @(0, 5000, 10000)
    $expectedSeen = @{}
    foreach ($x in $points) { foreach ($y in $points) { $expectedSeen["$x,$y"] = $false } }
    $badPoints = @()
    foreach ($line in $moveLines) {
        $xm = [regex]::Match($line, '"x"\s*:\s*(-?\d+)')
        $ym = [regex]::Match($line, '"y"\s*:\s*(-?\d+)')
        if (-not ($xm.Success -and $ym.Success)) { $badPoints += '缺少 x/y'; continue }
        $x = [int]$xm.Groups[1].Value
        $y = [int]$ym.Groups[1].Value
        $combo = "$x,$y"
        if ($expectedSeen.ContainsKey($combo)) {
            $expectedSeen[$combo] = $true
        } else {
            $badPoints += $combo
        }
    }
    $missing = @($expectedSeen.Keys | Where-Object { -not $expectedSeen[$_] } | Sort-Object)
    $pointsOk = ($badPoints.Count -eq 0) -and ($missing.Count -eq 0)
    Add-Check 'host_absolute_points_9_combos' $pointsOk `
        ("缺失=[{0}] 越界=[{1}]" -f ($missing -join ';'), ($badPoints -join ';'))

    # 逐条核对扫描码与按下/抬起顺序（contracts.md §4）。
    $keySequence = @()
    foreach ($line in $keyLines) {
        $scm = [regex]::Match($line, '"scan_code"\s*:\s*(\d+)')
        $dm = [regex]::Match($line, '"down"\s*:\s*(true|false)')
        if ($scm.Success -and $dm.Success) {
            $keySequence += ("{0},{1}" -f [int]$scm.Groups[1].Value, $dm.Groups[1].Value)
        } else {
            $keySequence += 'unparsed'
        }
    }
    $expectedKeys = @('30,true', '30,false', '331,true', '331,false', '284,true', '284,false')
    $keysOk = (($keySequence -join ';') -eq ($expectedKeys -join ';'))
    Add-Check 'host_scan_codes_match_contract' $keysOk `
        ("实际=[{0}] 期望=[{1}]" -f ($keySequence -join ';'), ($expectedKeys -join ';'))

    # A=0x001E=30、←=0x014B=331、小键盘回车=0x011C=284：逐组点名，失败时能一眼看出是哪条。
    Add-Check 'scan_code_A_0x001E' (@($keySequence | Where-Object { $_ -like '30,*' }).Count -eq 2) `
        (@($keySequence | Where-Object { $_ -like '30,*' }) -join ';')
    Add-Check 'scan_code_Left_0x014B' (@($keySequence | Where-Object { $_ -like '331,*' }).Count -eq 2) `
        (@($keySequence | Where-Object { $_ -like '331,*' }) -join ';')
    Add-Check 'scan_code_NumpadEnter_0x011C' (@($keySequence | Where-Object { $_ -like '284,*' }).Count -eq 2) `
        (@($keySequence | Where-Object { $_ -like '284,*' }) -join ';')

    $statsMatch = [regex]::Match($hostText,
        '(?m)^input_stats applied=(\d+) dropped_stale=(\d+) merged_moves=(\d+) rejected=(\d+) release_all=(\d+)\s*$')
    if ($statsMatch.Success) {
        $applied = [int]$statsMatch.Groups[1].Value
        $stale = [int]$statsMatch.Groups[2].Value
        $merged = [int]$statsMatch.Groups[3].Value
        $rejected = [int]$statsMatch.Groups[4].Value
        $releaseAll = [int]$statsMatch.Groups[5].Value
        Add-Check 'input_stats_applied_16' ($applied -eq 16) "applied=$applied"
        Add-Check 'input_stats_no_stale_or_rejected' (($stale -eq 0) -and ($rejected -eq 0)) `
            "dropped_stale=$stale rejected=$rejected"
        Add-Check 'input_stats_no_merged_moves' ($merged -eq 0) "merged_moves=$merged"
        Add-Check 'input_stats_release_all_1' ($releaseAll -eq 1) "release_all=$releaseAll"
    } else {
        Add-Check 'input_stats_present' $false '缺少 input_stats 行'
    }
}
finally {
    Stop-IfRunning $clientProcess
    Stop-IfRunning $hostProcess
}

$failures = @($checks | Where-Object { -not $_.ok })
Write-Output '--- 判据 ---'
foreach ($check in $checks) {
    $status = if ($check.ok) { 'PASS' } else { 'FAIL' }
    Write-Output ("[{0}] {1}: {2}" -f $status, $check.name, $check.detail)
}
Write-Output ''
Write-Output ("日志目录: {0}" -f $logDir)
if ($failures.Count -eq 0) {
    Write-Output ("smoke-input-e2e: PASS ({0}/{0})" -f $checks.Count)
    exit 0
}
Write-Output ("smoke-input-e2e: FAIL ({0}/{1} 通过, {2} 失败)" -f ($checks.Count - $failures.Count), $checks.Count, $failures.Count)
exit 1
