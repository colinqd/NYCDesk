# 「谁在这台机器上能注入输入」的只读枚举器。
#
# 为什么需要它：用户报的「远端打一个字，PC 上偶尔多出一个 a」在代码里查不到第四条路径 ——
# 被控端只有两条注入通道（扫描码 / session.text），而真机日志里 text_applied 恒为 0，说明文本
# 通道在用户的会话里根本没被用过。于是「多出来的那个字符」只能来自**本机另一个仍在运行的程序**。
# 这时候再改产品代码就是在猜，必须先把「谁能注入」变成可枚举的事实。
#
# 三条纪律（写进脚本，因为取证脚本本身最容易变成事故源）：
#   1. **绝不注入**：不调用 SendInput / keybd_event / mouse_event / SendKeys，不点击、不聚焦、
#      不启动任何程序；只读进程表、注册表、计划任务、磁盘镜像与它们自己的导入表。
#   2. **事实优先**：§2 只列**导入表里真的有 SendInput** 的进程（解析 PE 导入目录），不靠
#      字符串猜测；每一项都带 pid、镜像路径与「从哪个 DLL 导入」。
#   3. **先报「跑的是哪一份二进制」**：用户机器上同时躺着多棵 worktree 的构建物，审 main 的代码
#      而跑的是三天前的旧包 —— 这一轮绕了五圈就是因为没人先问这一句。
#
# 用法（只读，不需要管理员）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/diag/find_input_injectors.ps1
#   # 关掉某个嫌疑程序之前先存基线，再跑一次对比：
#   powershell ... -Save  C:\tmp\injectors-before.txt
#   ...关掉 CrossDesk / AweSun 等...
#   powershell ... -Compare C:\tmp\injectors-before.txt
#
# 本轮实跑（2026-12-01）抓到的常驻嫌疑：`D:\Tools\crossdesk\CrossDesk.exe` 与
# `crossdesk_session_helper.exe`（另一个远程桌面产品）、`AweSun.exe`（向日葵，开机自启）。
# 它们的注入同样落在**当前焦点窗口**——与用户「多出来的字符不限定窗口」的观察一致。

param(
    # 上一轮修「幽灵输入」的合并提交。被控宿主的构建时间早于它，就说明修复从未在用户机器上跑过。
    [string]$FixCommit = '4c0d43da',
    # 只读扫描镜像导入表时，跳过超过这个大小的文件（MB）。
    [int]$MaxImageMb = 64,
    # 把 §2 的清单存成基线，供关掉嫌疑程序之后对比。
    [string]$Save = '',
    # 与基线对比：打印新增/消失的注入者。
    [string]$Compare = ''
)

$ErrorActionPreference = 'Continue'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$repoHint = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

# 「本来就是注入方」的进程名：远程控制 / 宏 / 键盘映射 / 语音输入。命中的不是自动判违规，
# 而是告诉人「这些要单独确认它们在不在会话里」。
$knownInputTools = @(
    'crossdesk', 'anydesk', 'todesk', 'sunlogin', 'awesun', 'oray', 'rustdesk', 'teamviewer',
    'parsec', 'vnc', '向日葵', 'autohotkey', 'interception', 'keymapper', 'logi', 'razer',
    'doubao', '讯飞', 'iflytek', 'fnhotkeyutility'
)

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

function Read-AsciiZ($bytes, [int64]$offset) {
    # 只取一段再找结尾 0：对 `byte[]` 用 [Array]::IndexOf 会被 PowerShell 装箱，几 MB 的镜像
    # 上直接变成秒级（第一版就是这么慢的）。名字长度有界，取 256 字节足够（最长导入名 < 100）。
    if ($offset -lt 0 -or $offset -ge $bytes.Length) { return '' }
    $length = [Math]::Min(256, [int]($bytes.Length - $offset))
    $slice = [System.Text.Encoding]::ASCII.GetString($bytes, [int]$offset, $length)
    $zero = $slice.IndexOf([char]0)
    if ($zero -le 0) { return '' }
    return $slice.Substring(0, $zero)
}

# 解析 PE 导入表，返回「这个镜像从哪些 DLL 导入了 SendInput」。
#
# 为什么不扫字符串：字符串命中只说明「镜像里出现了这个名字」，导入表才说明「它真的会调用」。
# 前者会把日志文本、调试符号、Go 的反射表都算进来。这里解析 32/64 位导入目录，每个镜像只读一遍。
function Get-SendInputProviders([string]$path) {
    try {
        $info = Get-Item -LiteralPath $path -ErrorAction Stop
        if ($info.Length -gt ($MaxImageMb * 1MB)) { return @('skipped-too-large') }
        $b = [System.IO.File]::ReadAllBytes($path)
    } catch {
        return @()
    }
    if ($b.Length -lt 0x40) { return @() }
    $pe = [BitConverter]::ToInt32($b, 0x3C)
    if ($pe -le 0 -or ($pe + 24) -ge $b.Length) { return @() }
    if ($b[$pe] -ne 0x50 -or $b[$pe + 1] -ne 0x45) { return @() }   # 'PE'
    $numSections = [BitConverter]::ToUInt16($b, $pe + 6)
    $optSize = [BitConverter]::ToUInt16($b, $pe + 20)
    $opt = $pe + 24
    $magic = [BitConverter]::ToUInt16($b, $opt)
    if ($magic -eq 0x20B) {
        # PE32+：可选头的 DataDirectory 从 +112 开始，[0] 是导出，[1]（导入）在 +120。
        $importRva = [BitConverter]::ToUInt32($b, $opt + 120)
        $thunkSize = 8
    } elseif ($magic -eq 0x10B) {
        $importRva = [BitConverter]::ToUInt32($b, $opt + 104)
        $thunkSize = 4
    } else {
        return @()
    }
    if ($importRva -eq 0) { return @() }

    $sectionTable = $opt + $optSize
    $sections = @()
    for ($i = 0; $i -lt $numSections; $i++) {
        $o = $sectionTable + $i * 40
        if (($o + 40) -ge $b.Length) { break }
        $sections += [pscustomobject]@{
            Va      = [int64][BitConverter]::ToUInt32($b, $o + 12)
            VSize   = [int64][BitConverter]::ToUInt32($b, $o + 8)
            RawSize = [int64][BitConverter]::ToUInt32($b, $o + 16)
            RawPtr  = [int64][BitConverter]::ToUInt32($b, $o + 20)
        }
    }

    $script:peBytes = $b
    $script:peSections = $sections
    function Convert-Rva([int64]$rva) {
        foreach ($s in $script:peSections) {
            $size = [Math]::Max($s.VSize, $s.RawSize)
            if ($rva -ge $s.Va -and $rva -lt ($s.Va + $size)) {
                return [int64]($s.RawPtr + ($rva - $s.Va))
            }
        }
        return [int64]-1
    }

    $providers = New-Object System.Collections.Generic.List[string]
    $cursor = Convert-Rva $importRva
    while ($cursor -ge 0 -and ($cursor + 20) -le $b.Length) {
        $nameRva = [BitConverter]::ToUInt32($b, $cursor + 12)
        $firstThunk = [BitConverter]::ToUInt32($b, $cursor + 16)
        if ($nameRva -eq 0 -and $firstThunk -eq 0) { break }
        $nameOffset = Convert-Rva $nameRva
        $dll = if ($nameOffset -ge 0) { Read-AsciiZ $b $nameOffset } else { '' }
        $thunk = Convert-Rva $firstThunk
        $guard = 0
        while ($thunk -ge 0 -and ($thunk + $thunkSize) -le $b.Length -and $guard -lt 8192) {
            $guard++
            if ($thunkSize -eq 8) {
                $value = [BitConverter]::ToUInt64($b, $thunk)
                $isOrdinal = (($value -band 0x8000000000000000) -ne 0)
            } else {
                $value = [BitConverter]::ToUInt32($b, $thunk)
                $isOrdinal = (($value -band 0x80000000) -ne 0)
            }
            if ($value -eq 0) { break }
            if (-not $isOrdinal) {
                # 名字前面 2 字节是 hint，跳过；offset 不合法时不猜（直接跳过这一项）。
                $nameOffset2 = Convert-Rva ([int64]($value -band 0x7FFFFFFF))
                if ($nameOffset2 -ge 0) {
                    $function = Read-AsciiZ $b ([int64]($nameOffset2 + 2))
                    if ($function -eq 'SendInput' -and $dll -ne '' -and -not $providers.Contains($dll)) {
                        [void]$providers.Add($dll)
                    }
                }
            }
            $thunk += $thunkSize
        }
        $cursor += 20
    }
    return $providers.ToArray()
}

function Get-ToolNote([string]$path) {
    $lower = $path.ToLowerInvariant()
    foreach ($name in $knownInputTools) {
        if ($lower.Contains($name)) { return '远程控制/输入工具' }
    }
    return ''
}

Section '§0 正在跑的 NYCDesk 进程（先确认跑的是哪一份二进制）'
$fixTime = Try-Git $repoHint @('log', '-1', '--format=%cI', $FixCommit)
Write-Output ("修复提交 {0} 的时间：{1}" -f $FixCommit, ($(if ($fixTime) { $fixTime } else { '<未知：本机没有这个提交>' })))

$nycdesk = Get-CimInstance Win32_Process |
    Where-Object { $_.Name -like 'nycdesk*' -or $_.ExecutablePath -like '*\NYCDesk\*' } |
    Sort-Object ProcessId
if (-not $nycdesk) { Write-Output '没有任何 nycdesk 进程在跑（用户当下没有开着被控/主控）。' }
foreach ($proc in $nycdesk) {
    Write-Output ''
    Write-Output ("PID {0} {1}" -f $proc.ProcessId, $proc.Name)
    Write-Output ("  镜像   : {0}" -f $proc.ExecutablePath)
    if ($proc.ExecutablePath -and (Test-Path -LiteralPath $proc.ExecutablePath)) {
        $file = Get-Item -LiteralPath $proc.ExecutablePath
        Write-Output ("  构建于 : {0}" -f $file.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))
        $inject = @(Get-SendInputProviders $proc.ExecutablePath)
        $verdict = if ($inject -contains 'skipped-too-large') { '未判定（镜像过大）' }
                   elseif ($inject.Count -gt 0) { '是（导入 ' + ($inject -join ',') + '）' }
                   else { '否' }
        Write-Output ("  可注入 : {0}" -f $verdict)
    }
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

$tasks = @(Get-ScheduledTask -TaskName '*nycdesk*' -ErrorAction SilentlyContinue)
if ($tasks.Count -gt 0) {
    foreach ($task in $tasks) {
        $action = ($task.Actions | ForEach-Object { $_.Execute + ' ' + $_.Arguments }) -join '; '
        Write-Output ("计划任务 {0} [{1}] -> {2}" -f ($task.TaskPath + $task.TaskName), $task.State, $action)
    }
} else {
    Write-Output '没有名字里带 nycdesk 的计划任务。'
}

foreach ($hive in @('HKCU:\Software\Microsoft\Windows\CurrentVersion\Run',
                    'HKLM:\Software\Microsoft\Windows\CurrentVersion\Run',
                    'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Run')) {
    $item = Get-ItemProperty -Path $hive -ErrorAction SilentlyContinue
    if (-not $item) { continue }
    foreach ($prop in $item.PSObject.Properties) {
        if ($prop.Name -like 'PS*') { continue }
        if ($prop.Value -notmatch 'nycdesk') { continue }
        Write-Output ("启动项 {0}\{1} = {2}" -f $hive, $prop.Name, $prop.Value)
        if ($prop.Value -match '^"([^"]+)"') {
            # 启动项指向的文件不在了，就等于一条指向空气的入口 —— 这一项本身要报出来。
            Write-Output ("  指向的文件存在: {0}" -f (Test-Path -LiteralPath $matches[1]))
        }
    }
}

Section '§2 正在跑、且**导入**了 SendInput 的进程（这张表就是「谁还能注入」）'
$rows = New-Object System.Collections.Generic.List[object]
$tooLarge = New-Object System.Collections.Generic.List[string]
$byPath = @{}
foreach ($proc in (Get-Process -ErrorAction SilentlyContinue | Sort-Object Id)) {
    $path = $null
    try { $path = $proc.Path } catch { }
    if (-not $path) { continue }
    if (-not $byPath.ContainsKey($path)) {
        $byPath[$path] = @(Get-SendInputProviders $path)
    }
    $providers = $byPath[$path]
    if ($providers.Count -eq 0) { continue }
    # `skipped-too-large` 是「没判定」，不是「导入」：单独计数，绝不混进这张表
    # （否则一个 100 MB 的 Electron 进程会被报成「能调 SendInput」，表格立刻失去意义）。
    if ($providers -contains 'skipped-too-large') {
        [void]$tooLarge.Add($path)
        continue
    }
    $rows.Add([pscustomobject]@{
        Process = $proc.ProcessName
        Pid     = $proc.Id
        Imports = ($providers -join ',')
        Note    = (Get-ToolNote $path)
        Path    = $path
    })
}
Write-Output ('{0,-26} {1,-7} {2,-14} {3,-16} {4}' -f '进程', 'PID', '导入自', '备注', '镜像')
foreach ($row in ($rows | Sort-Object Process)) {
    Write-Output ('{0,-26} {1,-7} {2,-14} {3,-16} {4}' -f $row.Process, $row.Pid, $row.Imports, $row.Note, $row.Path)
}
Write-Output ''
if ($tooLarge.Count -gt 0) {
    Write-Output ("另有 {0} 个镜像超过 {1} MB 未扫描（不判定）：{2}" -f `
        $tooLarge.Count, $MaxImageMb, (($tooLarge | Sort-Object -Unique) -join ', '))
}
$names = @($rows | ForEach-Object { $_.Process } | Sort-Object -Unique)
Write-Output ("合计 {0} 个进程可以调用 SendInput：{1}" -f $names.Count, ($names -join ', '))
$tools = @($rows | Where-Object { $_.Note -ne '' } | ForEach-Object { $_.Process } | Sort-Object -Unique)
if ($tools.Count -gt 0) {
    Write-Output ("其中「远程控制/输入工具」类：{0}" -f ($tools -join ', '))
    Write-Output '实验做法：把这些工具退出（不是最小化到托盘），再跑一次本脚本对比；'
    Write-Output '两次都在的话说明它还活着，两次都不在而症状消失，就锁定了来源。'
}

if ($Save -ne '') {
    ($names -join "`n") | Set-Content -LiteralPath $Save -Encoding UTF8
    Write-Output ("基线已存：{0}" -f $Save)
}
if ($Compare -ne '' -and (Test-Path -LiteralPath $Compare)) {
    $before = @(Get-Content -LiteralPath $Compare | Where-Object { $_ -ne '' })
    $added = @($names | Where-Object { $before -notcontains $_ })
    $removed = @($before | Where-Object { $names -notcontains $_ })
    Write-Output ''
    Write-Output ("与基线对比：新增 {0} 个（{1}），消失 {2} 个（{3}）" -f `
        $added.Count, ($added -join ','), $removed.Count, ($removed -join ','))
}

Section '§3 磁盘上仍可启动、且导入了 SendInput 的 nycdesk 构建物'
$roots = @()
if ($env:USERPROFILE) { $roots += (Join-Path $env:USERPROFILE '.capy\worktrees') }
if (Test-Path -LiteralPath 'D:\MyProg\NYCDesk') { $roots += 'D:\MyProg\NYCDesk' }
foreach ($root in $roots) {
    if (-not (Test-Path -LiteralPath $root)) { continue }
    Get-ChildItem -LiteralPath $root -Recurse -Filter 'nycdesk_*.exe' -File -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '\\build.*\\' } |
        Sort-Object LastWriteTime -Descending |
        ForEach-Object {
            $visited = @(Get-SendInputProviders $_.FullName)
            $verdict = if ($visited -contains 'skipped-too-large') { '未判定' }
                       elseif ($visited.Count -gt 0) { $visited -join ',' }
                       else { '不导入' }
            Write-Output ("{0}  {1,-14}  {2}" -f $_.LastWriteTime.ToString('yyyy-MM-dd HH:mm'), $verdict,
                $_.FullName)
        }
}

Write-Output ''
Write-Output '完成：以上全部为只读枚举，本脚本没有注入任何输入。'
