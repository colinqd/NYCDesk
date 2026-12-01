# 「谁在这台机器上注入输入」的只读枚举器。
#
# 为什么需要它：User 报的「远端打一个字，PC 上偶尔多出一个 a」在代码里查不到第四条路径 ——
# 被控端只有两条注入通道（扫描码 / session.text），而真机日志里 text_applied 恒为 0，说明
# 文本通道在用户的会话里根本没被用过。于是「多出来的那个字符」只能来自**本机另一个仍在
# 运行的程序**。这时候再改产品代码就是在猜，必须先把「谁在注入」变成可枚举的事实。
#
# 三条纪律（写进脚本，因为取证脚本本身最容易变成事故源）：
#   1. **绝不注入**：本脚本不调用 SendInput / keybd_event / mouse_event / SendKeys，
#      也不点击、不聚焦、不启动任何程序；只读进程表、注册表、计划任务与磁盘镜像。
#   2. **事实优先**：每一项都打出来源（pid / 注册表路径 / 文件路径），不替用户下结论。
#      「命中 SendInput 字符串」只是线索（导入表里会有这个名字，硬编码字符串也会有）。
#   3. **先报「跑的是哪一份二进制」**：用户的机器上同时躺着多棵 worktree 的构建物，
#      审 main 的代码而跑的是三天前的旧包，是这一轮绕了五圈的原因。
#
# 用法（只读，不需要管理员）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/diag/find_input_injectors.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/diag/find_input_injectors.ps1 -FixCommit 4c0d43da
#
# 怎么用它锁定来源：
#   A. 先看 §0。用户正在用的被控宿主如果不是 main 上的新构建（BuildTime 早于 FixCommit 的
#      提交时间、或根本没有 covered_key 字符串），那这一段症状与 main 上的修复无关 ——
#      先换二进制再谈复现。
#   B. 再让用户复现一次「多出一个 a」，同一分钟内在 §2 里比对：命中的进程里是否有
#      不该常驻的东西（别的 worktree 的测试二进制、bench、旧托盘脚本）。
#   C. §1 里出现的旧服务/旧计划任务/旧启动项，每一项都要单独确认：它的二进制在磁盘上是否
#      还在（§3），在的话它就是嫌疑。

param(
    # 上一轮修「幽灵输入」的合并提交。被控宿主的构建时间早于它，就说明修复从未跑过。
    [string]$FixCommit = '4c0d43da',
    # 扫描镜像里的 SendInput 字符串时，跳过超过这个大小的文件（MB）。
    [int]$MaxImageMb = 96
)

$ErrorActionPreference = 'Continue'
# 控制台/重定向统一走 UTF-8：这台机器的默认代码页是 936，中文条目重定向到文件后
# 会变成乱码，取证记录读不了就等于没有。
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$repoHint = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

function Section([string]$title) {
    Write-Output ''
    Write-Output ('=== ' + $title + ' ===')
}

function Try-Git([string]$dir, [string[]]$arguments) {
    try {
        $out = & git -C $dir @arguments 2>$null
        if ($LASTEXITCODE -eq 0) { return ($out | Out-String).Trim() }
    } catch {
    }
    return ''
}

# 一棵 worktree 的根：`<home>\.capy\worktrees\<jam>\<checkout>`。
# 末段不是固定的 `repo`（实测有 `rebase`、`transfer-wiring` 等），所以取 jam 之后的第一段。
function Get-WorktreeRoot([string]$path) {
    $marker = '\.capy\worktrees\'
    $index = $path.IndexOf($marker)
    if ($index -lt 0) { return '' }
    $rest = $path.Substring($index + $marker.Length)
    $parts = $rest -split '\\'
    if ($parts.Length -lt 2) { return '' }
    return (Join-Path $env:USERPROFILE ('.capy\worktrees\' + $parts[0] + '\' + $parts[1]))
}

# 镜像里是否出现 SendInput 这个名字。
#
# 为什么用字符串而不是解析 PE 导入表：导入表里存的正是这个 ASCII 名字（user32!SendInput
# 没有 A/W 变体），而完整解析 32/64 位导入目录在 PowerShell 里要写一百多行、还会因为
# 转发导出/延迟导入漏判。字符串命中是**线索**：源码注释里的名字不会出现在发布镜像里，
# 但硬编码的日志文本会 —— 所以自己得再看一眼它为什么提到这个 API。
function Test-ImageMentionsSendInput([string]$path) {
    try {
        $info = Get-Item -LiteralPath $path -ErrorAction Stop
        if ($info.Length -gt ($MaxImageMb * 1MB)) { return 'skipped-too-large' }
        $bytes = [System.IO.File]::ReadAllBytes($path)
        $needle = [System.Text.Encoding]::ASCII.GetBytes('SendInput')
        $limit = $bytes.Length - $needle.Length
        for ($i = 0; $i -le $limit; $i++) {
            if ($bytes[$i] -ne $needle[0]) { continue }
            $match = $true
            for ($j = 1; $j -lt $needle.Length; $j++) {
                if ($bytes[$i + $j] -ne $needle[$j]) { $match = $false; break }
            }
            if ($match) { return 'mentions' }
        }
        return 'clean'
    } catch {
        return ('error: ' + $_.Exception.Message)
    }
}

Section '§0 正在跑的 NYCDesk 进程（先确认跑的是哪一份二进制）'
$fixTime = Try-Git $repoHint @('log', '-1', '--format=%cI', $FixCommit)
Write-Output ("修复提交 {0} 的时间：{1}" -f $FixCommit, ($(if ($fixTime) { $fixTime } else { '<未知：本机没有这个提交>' })))

$nycdesk = Get-CimInstance Win32_Process |
    Where-Object { $_.Name -like 'nycdesk*' -or $_.ExecutablePath -like '*\NYCDesk\*' } |
    Sort-Object ProcessId

if (-not $nycdesk) {
    Write-Output '没有任何 nycdesk 进程在跑（用户当下没有开着被控/主控）。'
}
foreach ($proc in $nycdesk) {
    Write-Output ''
    Write-Output ("PID {0} {1}" -f $proc.ProcessId, $proc.Name)
    Write-Output ("  镜像   : {0}" -f $proc.ExecutablePath)
    if ($proc.ExecutablePath -and (Test-Path -LiteralPath $proc.ExecutablePath)) {
        $file = Get-Item -LiteralPath $proc.ExecutablePath
        Write-Output ("  构建于 : {0}" -f $file.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))
        $inject = Test-ImageMentionsSendInput $proc.ExecutablePath
        Write-Output ("  SendInput 字符串: {0}" -f $inject)
    }
    # CIM 的 CreationDate 有时是 DateTime、有时是 DMTF 字符串、有时为空：三种都要能过。
    $started = '<未知>'
    try {
        if ($proc.CreationDate -is [datetime]) { $started = $proc.CreationDate.ToString('yyyy-MM-dd HH:mm:ss') }
        elseif ($proc.CreationDate) { $started = ([Management.ManagementDateTimeConverter]::ToDateTime($proc.CreationDate)).ToString('yyyy-MM-dd HH:mm:ss') }
    } catch { }
    Write-Output ("  启动于 : {0}" -f $started)
    Write-Output ("  命令行 : {0}" -f $proc.CommandLine)
    $root = Get-WorktreeRoot $proc.ExecutablePath
    if ($root) {
        Write-Output ("  worktree: {0}" -f $root)
        Write-Output ("  HEAD    : {0}" -f (Try-Git $root @('log', '-1', '--format=%h %cI %s')))
        Write-Output ("  分支    : {0}" -f (Try-Git $root @('rev-parse', '--abbrev-ref', 'HEAD')))
    }
}

Section '§1 常驻入口（服务 / 计划任务 / 启动项）'
$svc = Get-Service | Where-Object { $_.Name -like '*nycdesk*' -or $_.DisplayName -like '*NYCDesk*' }
if ($svc) { $svc | Format-Table Name, Status, StartType -AutoSize | Out-String | Write-Output }
else { Write-Output '没有 NYCDesk 服务。' }

$tasks = @()
foreach ($name in @('NYCDesk', 'nycdesk')) {
    $found = Get-ScheduledTask -TaskName ('*' + $name + '*') -ErrorAction SilentlyContinue
    if ($found) { $tasks += $found }
}
if ($tasks) {
    foreach ($task in $tasks) {
        $action = ($task.Actions | ForEach-Object { $_.Execute + ' ' + $_.Arguments }) -join '; '
        Write-Output ("计划任务 {0} [{1}] -> {2}" -f $task.TaskPath + $task.TaskName, $task.State, $action)
    }
}
else { Write-Output '没有名字里带 nycdesk 的计划任务。' }

foreach ($hive in @('HKCU:\Software\Microsoft\Windows\CurrentVersion\Run',
                    'HKLM:\Software\Microsoft\Windows\CurrentVersion\Run',
                    'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Run')) {
    $item = Get-ItemProperty -Path $hive -ErrorAction SilentlyContinue
    if (-not $item) { continue }
    foreach ($prop in $item.PSObject.Properties) {
        if ($prop.Name -like 'PS*') { continue }
        if ($prop.Value -match 'nycdesk') {
            Write-Output ("启动项 {0}\{1} = {2}" -f $hive, $prop.Name, $prop.Value)
            # 启动项指向的文件不在了，就等于一条指向空气的入口 —— 这一项本身要报出来。
            if ($prop.Value -match '^"([^"]+)"') {
                $exe = $matches[1]
                Write-Output ("  指向的文件存在: {0}" -f (Test-Path -LiteralPath $exe))
            }
        }
    }
}

Section '§2 正在跑、且镜像里提到 SendInput 的进程（线索，不是结论）'
$seen = @{}
foreach ($proc in (Get-Process -ErrorAction SilentlyContinue | Sort-Object Id)) {
    $path = $null
    try { $path = $proc.Path } catch { }
    if (-not $path -or $seen.ContainsKey($path)) { continue }
    $seen[$path] = $true
    $verdict = Test-ImageMentionsSendInput $path
    if ($verdict -eq 'mentions') {
        Write-Output ("PID {0} {1}" -f $proc.Id, $path)
    }
}
Write-Output ''
Write-Output '（语音输入/输入法/宏工具/远程控制软件命中是正常的；重点看多出来的测试二进制与旧构建。）'

Section '§3 磁盘上仍可启动、且提到 SendInput 的 nycdesk 构建物'
$roots = @()
if ($env:USERPROFILE) { $roots += (Join-Path $env:USERPROFILE '.capy\worktrees') }
if (Test-Path -LiteralPath 'D:\MyProg\NYCDesk') { $roots += 'D:\MyProg\NYCDesk' }
foreach ($root in $roots) {
    if (-not (Test-Path -LiteralPath $root)) { continue }
    # 只找构建产物里的 exe（源码目录不同名，误伤概率低）。
    Get-ChildItem -LiteralPath $root -Recurse -Filter 'nycdesk_*.exe' -File -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '\\build.*\\' } |
        Sort-Object LastWriteTime -Descending |
        ForEach-Object {
            $verdict = Test-ImageMentionsSendInput $_.FullName
            Write-Output ("{0}  {1}  {2}" -f $_.LastWriteTime.ToString('yyyy-MM-dd HH:mm'), $verdict, $_.FullName)
        }
}

Write-Output ''
Write-Output '完成：以上全部为只读枚举，本脚本没有注入任何输入。'
