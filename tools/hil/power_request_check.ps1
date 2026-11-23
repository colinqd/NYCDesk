# BLOCKED（执行侧）：本脚本要判定「被控端进程是否持有显示/系统唤醒请求」，必须在**真实被控端**上
# 以管理员身份运行；开发机不是验收机，结果不能代表产品行为。
#
# 用途：G-Screen-0 的「会话期间阻止显示器/系统睡眠」这条 checklist 的**客观证据**。
#
# 原理：Windows 允许进程用两种方式阻止睡眠/熄屏——
#   1. `SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED)`；
#   2. `PowerCreateRequest` + `PowerSetRequest(PowerRequestDisplayRequired / PowerRequestSystemRequired)`。
# 两者都会被 `powercfg /requests` 汇总到 DISPLAY / SYSTEM 段落里（这是系统自带的唯一可核对来源），
# 所以脚本不自己写 P/Invoke 去猜，而是解析系统输出 + 交叉核对进程名。
#
# 用法（工作站，**管理员** PowerShell）：
#   powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -ProcessName nycdesk
#   powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -ProcessName nycdesk -Json
#   powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -SelfTest   # 本机可跑
#
# 退出码：0 = PASS；1 = FAIL（进程没持有请求）；2 = 参数错误；3 = 无法判定（需要管理员）

[CmdletBinding()]
param(
    [string]$ProcessName = "",
    [switch]$Json,
    [switch]$SelfTest,
    [switch]$AnyProcess
)

$ErrorActionPreference = 'Stop'

# powercfg /requests 的段落名（大小写固定为系统输出格式）
$Sections = @('DISPLAY', 'SYSTEM', 'AWAYMODE', 'EXECUTION', 'PERFBOOST')

function Parse-PowerRequests {
    <#
    .SYNOPSIS
    把 `powercfg /requests` 的文本解析成 { DISPLAY = @(行...), SYSTEM = @(行...) }。
    .DESCRIPTION
    输出形如：
        DISPLAY:
        [PROCESS] \Device\HarddiskVolume3\...\nycdesk.exe
        An audio stream is currently in use.
        ...
        SYSTEM:
        ...
    每个段落从 "<NAME>:" 行开始，到下一个段落名或空行为止。
    #>
    param([string]$Text)

    $result = [ordered]@{}
    foreach ($name in $Sections) { $result[$name] = @() }
    $current = $null
    foreach ($rawLine in ($Text -split "`r?`n")) {
        $line = $rawLine.TrimEnd()
        $trimmed = $line.Trim()
        $matched = $null
        foreach ($name in $Sections) {
            if ($trimmed -eq "${name}:") { $matched = $name; break }
        }
        if ($matched) {
            $current = $matched
            continue
        }
        if ($null -eq $current) { continue }
        if ($trimmed -eq '') { continue }
        $result[$current] = @($result[$current]) + $trimmed
    }
    return $result
}

function Get-ProcessEntries {
    <#
    .SYNOPSIS
    从某段落的行里挑出「进程条目」（形如 [PROCESS] \Device\...\xxx.exe），返回进程名列表。
    #>
    param([string[]]$Lines)

    $names = @()
    foreach ($line in $Lines) {
        if ($line -match '^\[PROCESS\]\s+(.+)$') {
            $path = $Matches[1]
            $names += [System.IO.Path]::GetFileName($path)
        }
    }
    return $names
}

function Invoke-SelfTest {
    <#
    .SYNOPSIS
    用两段合成文本验证解析与判定逻辑（不需要管理员、不需要真实被控端）。
    #>
    $passText = @'
DISPLAY:
[PROCESS] \Device\HarddiskVolume3\Program Files\NYCDesk\nycdesk-host.exe
The display has been requested to remain on.

SYSTEM:
[PROCESS] \Device\HarddiskVolume3\Program Files\NYCDesk\nycdesk-host.exe
The system has been requested to remain on.
'@

    $failText = @'
DISPLAY:
[PROCESS] \Device\HarddiskVolume3\Windows\System32\svchost.exe
The display has been requested to remain on.

SYSTEM:
'@

    $checks = @()

    $parsed = Parse-PowerRequests -Text $passText
    $checks += [ordered]@{ name = 'parse_display_section'; ok = (@($parsed['DISPLAY']).Count -eq 2); detail = "DISPLAY 行数=$(@($parsed['DISPLAY']).Count)" }
    $displayNames = Get-ProcessEntries -Lines $parsed['DISPLAY']
    $systemNames = Get-ProcessEntries -Lines $parsed['SYSTEM']
    $checks += [ordered]@{ name = 'extract_process_name'; ok = ($displayNames -contains 'nycdesk-host.exe'); detail = "DISPLAY 进程=$(($displayNames -join ','))" }
    $checks += [ordered]@{ name = 'system_section_parsed'; ok = ($systemNames -contains 'nycdesk-host.exe'); detail = "SYSTEM 进程=$(($systemNames -join ','))" }

    $verdictPass = Test-Requests -Parsed $parsed -Target 'nycdesk-host.exe'
    $checks += [ordered]@{ name = 'pass_case_is_pass'; ok = $verdictPass.pass; detail = "reasons=$(($verdictPass.reasons) -join '; ')" }

    $parsedFail = Parse-PowerRequests -Text $failText
    $verdictFail = Test-Requests -Parsed $parsedFail -Target 'nycdesk-host.exe'
    $checks += [ordered]@{ name = 'fail_case_is_fail'; ok = (-not $verdictFail.pass); detail = "reasons=$(($verdictFail.reasons) -join '; ')" }
    $checks += [ordered]@{ name = 'fail_case_mentions_display'; ok = (($verdictFail.reasons) -join ' ') -match 'DISPLAY'; detail = (($verdictFail.reasons) -join ' | ') }

    # 注意：这里必须用 Write-Host 而不是 Write-Output。
    # 函数被 `$code = Invoke-SelfTest` 调用时，Write-Output 的内容会被并入返回值（变成数组），
    # 于是 `exit $code` 拿到的是「一堆字符串 + 0」——第一版就是这样导致「exit=0 但一个字都没打印」。
    $failures = @($checks | Where-Object { -not $_.ok })
    foreach ($check in $checks) {
        $status = if ($check.ok) { 'ok' } else { 'FAIL' }
        Write-Host "[$status] $($check.name): $($check.detail)"
    }
    Write-Host ""
    Write-Host ("power_request_check selftest: {0}/{1} 通过 -> {2}" -f ($checks.Count - $failures.Count), $checks.Count, $(if ($failures.Count -eq 0) { 'OK' } else { 'FAIL' }))
    return $(if ($failures.Count -eq 0) { 0 } else { 1 })
}

function Test-Requests {
    <#
    .SYNOPSIS
    判定：目标进程是否同时持有 DISPLAY 与 SYSTEM 请求。
    #>
    param($Parsed, [string]$Target)

    $reasons = @()
    $displayNames = Get-ProcessEntries -Lines $Parsed['DISPLAY']
    $systemNames = Get-ProcessEntries -Lines $Parsed['SYSTEM']

    if ($Target) {
        $displayHit = @($displayNames | Where-Object { $_ -like "*$Target*" }).Count -gt 0
        $systemHit = @($systemNames | Where-Object { $_ -like "*$Target*" }).Count -gt 0
    } else {
        # 未指定进程名：只要有任何进程持有就算命中（用于「有没有人阻止睡眠」的粗查）
        $displayHit = $displayNames.Count -gt 0
        $systemHit = $systemNames.Count -gt 0
    }

    if (-not $displayHit) {
        $reasons += "DISPLAY 段没有目标进程（当前持有者：$(if ($displayNames.Count) { $displayNames -join ',' } else { '无' })）"
    }
    if (-not $systemHit) {
        $reasons += "SYSTEM 段没有目标进程（当前持有者：$(if ($systemNames.Count) { $systemNames -join ',' } else { '无' })）"
    }
    return [ordered]@{
        pass = ($reasons.Count -eq 0)
        reasons = $reasons
        display_holders = $displayNames
        system_holders = $systemNames
    }
}

if ($SelfTest) {
    $selfTestCode = Invoke-SelfTest
    exit $selfTestCode
}

# ---------------------------------------------------------------------------
# 真实检查：需要管理员（powercfg /requests 在非提升进程里会直接拒绝）
# ---------------------------------------------------------------------------
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    $payload = [ordered]@{
        status = 'BLOCKED_NEEDS_ADMIN'
        process_name = $ProcessName
        reason = 'powercfg /requests 需要管理员权限；非提升进程只能读到空结果，无法判定'
        how_to_fix = '以管理员身份重开 PowerShell：Start-Process powershell -Verb RunAs'
        evidence = 'scripts/tools/hil/power_request_check.ps1 检测到 is_admin=false'
    }
    if ($Json) { Write-Output ($payload | ConvertTo-Json -Depth 4) } else {
        Write-Output "BLOCKED_NEEDS_ADMIN：powercfg /requests 需要管理员权限（当前 is_admin=false）"
        Write-Output "请用管理员 PowerShell 重跑：powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -ProcessName <被控端进程名>"
    }
    exit 3
}

$rawText = & powercfg /requests 2>&1 | Out-String
$parsed = Parse-PowerRequests -Text $rawText
$verdict = Test-Requests -Parsed $parsed -Target $ProcessName

$payload = [ordered]@{
    status = $(if ($verdict.pass) { 'PASS' } else { 'FAIL' })
    process_name = if ($ProcessName) { $ProcessName } else { '(any)' }
    is_admin = $isAdmin
    display_holders = $verdict.display_holders
    system_holders = $verdict.system_holders
    reasons = $verdict.reasons
    raw = $rawText.Trim()
    checked_at_utc = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ')
}
if ($Json) {
    Write-Output ($payload | ConvertTo-Json -Depth 5)
} else {
    Write-Output ("power_request_check: {0}" -f $payload.status)
    Write-Output ("目标进程：{0}" -f $payload.process_name)
    Write-Output ("DISPLAY 持有者：{0}" -f $(if ($verdict.display_holders.Count) { $verdict.display_holders -join ', ' } else { '无' }))
    Write-Output ("SYSTEM  持有者：{0}" -f $(if ($verdict.system_holders.Count) { $verdict.system_holders -join ', ' } else { '无' }))
    foreach ($reason in $verdict.reasons) { Write-Output ("  - {0}" -f $reason) }
    Write-Output ""
    Write-Output "--- powercfg /requests 原始输出 ---"
    Write-Output $rawText.Trim()
}
exit $(if ($verdict.pass) { 0 } else { 1 })
