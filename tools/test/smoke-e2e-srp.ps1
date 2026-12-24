# E2 SRP-6a 配对 E2E（loopback 真进程闭环）。
#
# 两条场景，都用真 host/client 进程：
#   1) 正确配对码：host --require-code 123456，client --code 123456 --count 5。
#      断言两边都打印 srp_ok、client 的 5 条探针全收到回包、host 侧确实处理了 5 条
#      （探针是 UNLOCK_SERVICE_GET，不是 Input：2026-11-30 起探针不许产生注入）。
#   2) 错误配对码：client --code 654321。断言 client/host 都打印 srp_failed code=AUTH_FAILED，
#      两边非 0 退出，且 host 一条探针回包都没有 —— 认证失败必须挡在业务路径之前。
#
# 反重放（同 nonce 重放被拒）是状态机级行为，由 tests/native/srp_handshake_test.cpp 覆盖；
# 本脚本只验跨进程线序与命令行接线。
#
# 进程清理一律用 PID（Stop-Process -Id），不按镜像名杀 —— 后者会误伤同名的其他实例。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test\smoke-e2e-srp.ps1
#   powershell ... -File tools\test\smoke-e2e-srp.ps1 -EvidenceDir reports\evidence\p1-e2-srp\<ts>
# 退出码：0 = PASS；1 = FAIL；2 = 环境错误（缺 exe）。

[CmdletBinding()]
param(
    [string]$BuildDir = "",
    [string]$EvidenceDir = "",
    [int]$TimeoutSec = 20,
    [string]$GoodCode = "123456",
    [string]$BadCode = "654321"
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $repoRoot 'build\win_media'
}
$hostExe = Join-Path $BuildDir 'nycdesk_host.exe'
$clientExe = Join-Path $BuildDir 'nycdesk_client.exe'

if (-not (Test-Path -LiteralPath $hostExe)) {
    Write-Output "FAIL: 找不到宿主编译产物 $hostExe（先 bash tools/build/build_win_media.sh）"
    exit 2
}
if (-not (Test-Path -LiteralPath $clientExe)) {
    Write-Output "FAIL: 找不到客户端编译产物 $clientExe（先 bash tools/build/build_win_media.sh）"
    exit 2
}

$logDir = if ([string]::IsNullOrWhiteSpace($EvidenceDir)) {
    Join-Path $env:TEMP ('nycdesk-srp-e2e-' + [guid]::NewGuid().ToString('N'))
} else {
    $EvidenceDir
}
New-Item -ItemType Directory -Path $logDir -Force | Out-Null
. (Join-Path $PSScriptRoot 'e2e_isolation.ps1')
$isoArgs = Get-IsolatedHostArgs -Root $logDir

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

$checks = New-Object System.Collections.ArrayList

function Add-Check([string]$Name, [bool]$Ok, [string]$Detail) {
    [void]$checks.Add([ordered]@{ name = $Name; ok = $Ok; detail = $Detail })
}

# 起 host（端口 0 由内核分配）→ 读 port= 行 → 起 client → 等双方自然退出。
# 返回 @{ host; client; hostText; hostErr; clientText; clientErr; hostTimedOut; clientTimedOut }。
function Invoke-Scenario([string[]]$HostArgs, [string[]]$ClientArgs, [string]$Tag) {
    $result = [ordered]@{
        host = $null; client = $null
        hostText = ''; hostErr = ''; clientText = ''; clientErr = ''
        hostTimedOut = $false; clientTimedOut = $false
    }
    $hostProcess = $null
    $clientProcess = $null
    try {
        $hostProcess = Start-CapturedProcess $hostExe (@(
            '--listen', '127.0.0.1:0', '--print-port', '--echo-input', '--echo-only'
        ) + $isoArgs + $HostArgs)
        $result.host = $hostProcess

        # 宿主启动横幅在 port= 之前还有 host_instance / session_identity 等行（2026-12-01 起），
        # 所以不能假定第一行就是 port=：逐行读到 port= 为止，其余行原样收进日志。
        $prefixLines = New-Object System.Collections.Generic.List[string]
        $port = $null
        $portLine = $null
        $readTask = $hostProcess.StandardOutput.ReadLineAsync()
        $deadline = (Get-Date).AddSeconds(10)
        while ((Get-Date) -lt $deadline) {
            if (-not $readTask.Wait(100)) { continue }
            $line = $readTask.Result
            if ($null -eq $line) { break }
            $prefixLines.Add($line)
            $match = [regex]::Match($line, '^port=(\d+)')
            if ($match.Success) {
                $port = [int]$match.Groups[1].Value
                $portLine = $line
                break
            }
            $readTask = $hostProcess.StandardOutput.ReadLineAsync()
        }
        if ($null -eq $port) {
            throw "10s 内没有读到 host 的 port= 行（$Tag）：$($prefixLines -join ' | ')"
        }

        # 会话通道自 2026-11-26 起默认 TLS：host 紧跟着打印本端证书 SPKI pin，
        # 客户端必须拿它做 --peer-tls-pin（没有 TOFU —— 自签证书每次进程都换）。
        $hostPin = $null
        for ($i = 0; $i -lt 50 -and $null -eq $hostPin; $i++) {
            $pinTask = $hostProcess.StandardOutput.ReadLineAsync()
            if (-not $pinTask.Wait(5000)) { break }
            $pinLine = $pinTask.Result
            if ($null -eq $pinLine) { break }
            $pinMatch = [regex]::Match($pinLine, '^session_tls=on spki_pin=([0-9a-f]{64})$')
            if ($pinMatch.Success) { $hostPin = $pinMatch.Groups[1].Value }
        }
        if ($null -eq $hostPin) {
            throw "host 没有打印会话 TLS pin（$Tag）"
        }
        $hostOutTask = $hostProcess.StandardOutput.ReadToEndAsync()
        $hostErrTask = $hostProcess.StandardError.ReadToEndAsync()
        Write-Output "[$Tag] host pid=$($hostProcess.Id) port=$port tls=on"

        $clientProcess = Start-CapturedProcess $clientExe (@(
            '--host', '127.0.0.1', '--port', "$port", '--peer-tls-pin', $hostPin
        ) + $ClientArgs)
        $result.client = $clientProcess
        $clientOutTask = $clientProcess.StandardOutput.ReadToEndAsync()
        $clientErrTask = $clientProcess.StandardError.ReadToEndAsync()

        try { Wait-Process -Id $clientProcess.Id -Timeout $TimeoutSec -ErrorAction SilentlyContinue } catch {}
        $clientProcess.Refresh()
        if (-not $clientProcess.HasExited) {
            $result.clientTimedOut = $true
            Stop-Process -Id $clientProcess.Id -Force -ErrorAction SilentlyContinue
        }
        try { Wait-Process -Id $hostProcess.Id -Timeout $TimeoutSec -ErrorAction SilentlyContinue } catch {}
        $hostProcess.Refresh()
        if (-not $hostProcess.HasExited) {
            $result.hostTimedOut = $true
            Stop-Process -Id $hostProcess.Id -Force -ErrorAction SilentlyContinue
        }

        $result.hostText = (($prefixLines -join "`n") + "`n" + $hostOutTask.Result)
        $result.hostErr = $hostErrTask.Result
        $result.clientText = $clientOutTask.Result
        $result.clientErr = $clientErrTask.Result

        Set-Content -LiteralPath (Join-Path $logDir "$Tag-host.out") -Value $result.hostText -NoNewline
        Set-Content -LiteralPath (Join-Path $logDir "$Tag-host.err") -Value $result.hostErr -NoNewline
        Set-Content -LiteralPath (Join-Path $logDir "$Tag-client.out") -Value $result.clientText -NoNewline
        Set-Content -LiteralPath (Join-Path $logDir "$Tag-client.err") -Value $result.clientErr -NoNewline
    }
    finally {
        Stop-IfRunning $clientProcess
        Stop-IfRunning $hostProcess
    }
    return $result
}

function Get-ExitCode($Process) {
    if ($null -eq $Process) { return -1 }
    $Process.Refresh()
    if ($Process.HasExited) { return $Process.ExitCode }
    return -1
}

# ---- 场景 1：正确配对码 ----
$good = Invoke-Scenario @('--require-code', $GoodCode, '--max-messages', '5') @(
    '--code', $GoodCode, '--count', '5', '--timeout-ms', '10000'
) 'good'

    Write-Output ''
    Write-Output '--- 原始输出：good / client stdout ---'
    Write-Output $good.clientText.TrimEnd()
    Write-Output '--- 原始输出：good / host stdout ---'
    Write-Output $good.hostText.TrimEnd()
    Write-Output ''

    $goodClientExit = Get-ExitCode $good.client
    $goodHostExit = Get-ExitCode $good.host
    Add-Check 'good_client_exit_0' (($goodClientExit -eq 0) -and (-not $good.clientTimedOut)) "exit=$goodClientExit timeout=$($good.clientTimedOut)"
    Add-Check 'good_host_exit_0' (($goodHostExit -eq 0) -and (-not $good.hostTimedOut)) "exit=$goodHostExit timeout=$($good.hostTimedOut)"
    Add-Check 'good_client_srp_ok' ($good.clientText -match '(?m)^srp_ok method=srp6a group=rfc5054-2048 role=client\s*$') 'client stdout 需含 srp_ok role=client'
    Add-Check 'good_host_srp_ok' ($good.hostText -match '(?m)^srp_ok method=srp6a group=rfc5054-2048 role=host ') 'host stdout 需含 srp_ok role=host'
    Add-Check 'good_client_all_echoed' ($good.clientText -match '"received":5[^}]*"ordered":true') 'client 需 received=5 且 ordered=true'
    $goodRx = @($good.hostText -split "`r?`n" | Where-Object { $_ -like 'session_unlock_service set=0 *' })
    Add-Check 'good_host_probe_replies_5' ($goodRx.Count -eq 5) "探针回包行数=$($goodRx.Count)"
    Add-Check 'good_no_auth_failed' (-not ($good.clientText -match 'AUTH_FAILED')) '成功场景不应出现 AUTH_FAILED'

    # ---- 场景 2：错误配对码 ----
    $bad = Invoke-Scenario @('--require-code', $GoodCode, '--max-messages', '5') @(
        '--code', $BadCode, '--count', '5', '--timeout-ms', '10000'
    ) 'bad'

    Write-Output ''
    Write-Output '--- 原始输出：bad / client stdout ---'
    Write-Output $bad.clientText.TrimEnd()
    Write-Output '--- 原始输出：bad / host stdout ---'
    Write-Output $bad.hostText.TrimEnd()
    Write-Output ''

    $badClientExit = Get-ExitCode $bad.client
    $badHostExit = Get-ExitCode $bad.host
    Add-Check 'bad_client_srp_failed' ($bad.clientText -match '(?m)^srp_failed code=AUTH_FAILED ') 'client stdout 需含 srp_failed code=AUTH_FAILED'
    Add-Check 'bad_host_srp_failed' ($bad.hostText -match '(?m)^srp_failed code=AUTH_FAILED ') 'host stdout 需含 srp_failed code=AUTH_FAILED'
    Add-Check 'bad_client_exit_nonzero' (($badClientExit -ne 0) -and (-not $bad.clientTimedOut)) "exit=$badClientExit timeout=$($bad.clientTimedOut)"
    Add-Check 'bad_host_exit_nonzero' (($badHostExit -ne 0) -and (-not $bad.hostTimedOut)) "exit=$badHostExit timeout=$($bad.hostTimedOut)"
    $badRx = @($bad.hostText -split "`r?`n" | Where-Object { $_ -like 'session_unlock_service set=0 *' })
    Add-Check 'bad_no_business_messages' ($badRx.Count -eq 0) "探针回包行数=$($badRx.Count)"
    Add-Check 'bad_no_srp_ok' (-not ($bad.clientText -match '(?m)^srp_ok ')) '失败场景不应打印 srp_ok'

$failures = @($checks | Where-Object { -not $_.ok })
Write-Output '--- 判据 ---'
foreach ($check in $checks) {
    $status = if ($check.ok) { 'PASS' } else { 'FAIL' }
    Write-Output ("[{0}] {1}: {2}" -f $status, $check.name, $check.detail)
}
Write-Output ''
Write-Output ("日志目录: {0}" -f $logDir)
if ($failures.Count -eq 0) {
    Write-Output ("smoke-e2e-srp: PASS ({0}/{0})" -f $checks.Count)
    exit 0
}
Write-Output ("smoke-e2e-srp: FAIL ({0}/{1} 通过, {2} 失败)" -f ($checks.Count - $failures.Count), $checks.Count, $failures.Count)
exit 1
