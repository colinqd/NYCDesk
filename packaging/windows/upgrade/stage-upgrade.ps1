# 把解锁服务新版本暂存到升级目录（需要管理员，会弹 UAC）。
#
# 收紧后的升级目录只允许 SYSTEM / Administrators 写，普通用户不能再直接拷贝。
# 非管理员 shell 里运行本脚本会自动用 Start-Process -Verb RunAs 重新拉起自己（UAC 点「是」），
# 复制两个 exe（先 ctl 后 service，service 作为触发文件最后落位），然后触发 SYSTEM 任务并等待 apply.log。
#
# 用法：
#   powershell -NoProfile -ExecutionPolicy Bypass -File stage-upgrade.ps1 `
#       -ServiceExe <path\nycdesk_unlock_service.exe> -CtlExe <path\nycdesk_unlock_ctl.exe>
#   ... -WhatIf    # 只打印计划，不提权不落盘
#   ... -NoWait    # 触发后不等待 apply.log
param(
    [Parameter(Mandatory=$true)][string]$ServiceExe,
    [Parameter(Mandatory=$true)][string]$CtlExe,
    [string]$Dir = 'C:\ProgramData\NYCDesk\upgrade',
    [string]$TargetDir = 'C:\Program Files\NYCDesk\unlock',
    [string]$TaskName = 'NYCDeskUpgrade',
    [switch]$NoWait,
    [switch]$WhatIf
)

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$trustedOwnerSids = @('S-1-5-18', 'S-1-5-32-544')
$writeBits = [int]([System.Security.AccessControl.FileSystemRights]::WriteData) -bor [int]([System.Security.AccessControl.FileSystemRights]::AppendData) -bor [int]([System.Security.AccessControl.FileSystemRights]::WriteExtendedAttributes) -bor [int]([System.Security.AccessControl.FileSystemRights]::WriteAttributes) -bor [int]([System.Security.AccessControl.FileSystemRights]::Delete) -bor [int]([System.Security.AccessControl.FileSystemRights]::DeleteSubdirectoriesAndFiles) -bor [int]([System.Security.AccessControl.FileSystemRights]::ChangePermissions) -bor [int]([System.Security.AccessControl.FileSystemRights]::TakeOwnership) -bor 0x10000000 -bor 0x40000000

function Quote-Arg([string]$value) {
    if ($value -match '[\s"]') {
        return '"' + ($value -replace '"', '\"') + '"'
    }
    return $value
}

function Get-OwnerSid([string]$path) {
    try {
        return (Get-Acl -LiteralPath $path).GetOwner([System.Security.Principal.SecurityIdentifier]).Value
    } catch {
        return ''
    }
}

function Test-Reparse([string]$path) {
    try {
        $item = Get-Item -LiteralPath $path -Force
        return (($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -ne 0)
    } catch {
        return $false
    }
}

function Get-UntrustedWriteRules([string]$path) {
    $acl = Get-Acl -LiteralPath $path
    $found = @()
    foreach ($rule in $acl.Access) {
        if ($rule.AccessControlType -ne 'Allow') { continue }
        try {
            $sid = $rule.IdentityReference.Translate([System.Security.Principal.SecurityIdentifier]).Value
        } catch {
            continue
        }
        if ($trustedOwnerSids -contains $sid) { continue }
        if (($rule.FileSystemRights -band $writeBits) -ne 0) {
            $found += ("{0}:{1}" -f $rule.IdentityReference, $rule.FileSystemRights)
        }
    }
    return $found
}

function Read-LogSince([string]$path, [long]$offset) {
    if (-not (Test-Path -LiteralPath $path)) { return '' }
    $fs = [System.IO.File]::Open($path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
    try {
        if ($offset -gt $fs.Length) { $offset = 0 }
        $fs.Seek($offset, [System.IO.SeekOrigin]::Begin) | Out-Null
        $sr = New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::Default, $true)
        return $sr.ReadToEnd()
    } finally {
        $fs.Dispose()
    }
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $isAdmin -and -not $WhatIf) {
    $scriptPath = $PSCommandPath
    if ([string]::IsNullOrWhiteSpace($scriptPath)) { $scriptPath = $MyInvocation.MyCommand.Path }
    $argList = @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Quote-Arg $scriptPath),
        '-ServiceExe', (Quote-Arg $ServiceExe),
        '-CtlExe', (Quote-Arg $CtlExe),
        '-Dir', (Quote-Arg $Dir),
        '-TargetDir', (Quote-Arg $TargetDir),
        '-TaskName', (Quote-Arg $TaskName)
    )
    if ($NoWait) { $argList += '-NoWait' }
    try {
        $child = Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList ($argList -join ' ') -Wait -PassThru
        exit $child.ExitCode
    } catch {
        Write-Error "提权失败（UAC 被取消或无法启动）：$($_.Exception.Message)"
        exit 1
    }
}

foreach ($p in @($ServiceExe, $CtlExe)) {
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) {
        Write-Error "找不到文件：$p"
        exit 2
    }
    if (Test-Reparse $p) {
        Write-Error "拒绝重解析点：$p"
        exit 2
    }
}
$ServiceExe = (Resolve-Path -LiteralPath $ServiceExe).Path
$CtlExe = (Resolve-Path -LiteralPath $CtlExe).Path
$svcSha = (Get-FileHash -LiteralPath $ServiceExe -Algorithm SHA256).Hash
$ctlSha = (Get-FileHash -LiteralPath $CtlExe -Algorithm SHA256).Hash
$svcDest = Join-Path $Dir 'nycdesk_unlock_service.exe'
$ctlDest = Join-Path $Dir 'nycdesk_unlock_ctl.exe'
$log = Join-Path $Dir 'apply.log'

if ($WhatIf) {
    Write-Host "[WhatIf] 暂存目录：$Dir"
    Write-Host "[WhatIf] service：$ServiceExe (sha256=$svcSha) → $svcDest"
    Write-Host "[WhatIf] ctl：$CtlExe (sha256=$ctlSha) → $ctlDest"
    Write-Host "[WhatIf] 触发计划任务：$TaskName（SYSTEM，每分钟）"
    if (Test-Path -LiteralPath $Dir -PathType Container) {
        $untrusted = @(Get-UntrustedWriteRules $Dir)
        Write-Host ("[WhatIf] 当前目录非 SY/BA 写规则数：{0}" -f $untrusted.Count)
    } else {
        Write-Host "[WhatIf] 升级目录不存在（需先运行 install-upgrade-channel.ps1）"
    }
    exit 0
}

if (-not (Test-Path -LiteralPath $Dir -PathType Container)) {
    Write-Error "升级目录不存在：$Dir。请先以管理员运行 install-upgrade-channel.ps1。"
    exit 2
}
if (Test-Reparse $Dir) {
    Write-Error "升级目录是重解析点，拒绝写入：$Dir"
    exit 2
}
$dirOwner = Get-OwnerSid $Dir
if ($trustedOwnerSids -notcontains $dirOwner) {
    Write-Error "升级目录属主不是 SYSTEM/Administrators：$dirOwner"
    exit 2
}
$untrusted = @(Get-UntrustedWriteRules $Dir)
if ($untrusted.Count -gt 0) {
    Write-Error ("升级目录仍对非管理员可写（" + ($untrusted -join ',') + "），请先运行 install-upgrade-channel.ps1 收紧 ACL。")
    exit 2
}

function Copy-Atomic([string]$src, [string]$dest) {
    if (Test-Path -LiteralPath $dest) {
        if (Test-Reparse $dest) { throw "拒绝覆盖重解析点：$dest" }
        $item = Get-Item -LiteralPath $dest -Force
        if ($item.PSIsContainer) { throw "目标路径是目录：$dest" }
    }
    $tmp = $dest + '.tmp'
    if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Force }
    Copy-Item -LiteralPath $src -Destination $tmp -Force
    if (Test-Path -LiteralPath $dest) { Remove-Item -LiteralPath $dest -Force }
    Move-Item -LiteralPath $tmp -Destination $dest -Force
}

if (Test-Path -LiteralPath $svcDest) {
    if (Test-Reparse $svcDest) { throw "拒绝覆盖重解析点：$svcDest" }
    $existing = Get-Item -LiteralPath $svcDest -Force
    if ($existing.PSIsContainer) { throw "目标路径是目录：$svcDest" }
    Remove-Item -LiteralPath $svcDest -Force
}
Copy-Atomic $CtlExe $ctlDest
Copy-Atomic $ServiceExe $svcDest

$svcDestSha = (Get-FileHash -LiteralPath $svcDest -Algorithm SHA256).Hash
$ctlDestSha = (Get-FileHash -LiteralPath $ctlDest -Algorithm SHA256).Hash
if ($svcDestSha -ne $svcSha -or $ctlDestSha -ne $ctlSha) {
    Write-Error "暂存后哈希不一致：service=$svcDestSha ctl=$ctlDestSha"
    exit 1
}
Write-Host "staged service=$svcDest sha256=$svcSha"
Write-Host "staged ctl=$ctlDest sha256=$ctlSha"

$offset = 0
if (Test-Path -LiteralPath $log) { $offset = (Get-Item -LiteralPath $log).Length }

$runOut = & schtasks.exe /Run /TN $TaskName 2>&1
$runExit = $LASTEXITCODE
if ($runExit -ne 0) {
    Write-Host ("warning: schtasks /Run 失败（exit={0}）：{1}；等待每分钟自动触发" -f $runExit, ($runOut -join ' '))
} else {
    Write-Host "triggered task: $TaskName"
}

if ($NoWait) {
    Write-Host "not waiting for apply.log (-NoWait)"
    exit 0
}

$deadline = (Get-Date).AddSeconds(120)
$done = $false
while ((Get-Date) -lt $deadline) {
    $newLog = Read-LogSince $log $offset
    if ($newLog -match 'rejected ') {
        Write-Host $newLog
        Write-Error "apply.ps1 拒绝了暂存文件（见上方日志）"
        exit 1
    }
    if (($newLog -match [regex]::Escape("staged_sha=$svcSha")) -and ($newLog -match '=== upgrade done')) {
        if ($newLog -notmatch 'match=True') {
            Write-Host $newLog
            Write-Error "apply 完成但 installed_sha 不匹配"
            exit 1
        }
        $installedSvc = (Get-FileHash -LiteralPath (Join-Path $TargetDir 'nycdesk_unlock_service.exe') -Algorithm SHA256).Hash
        $installedCtl = (Get-FileHash -LiteralPath (Join-Path $TargetDir 'nycdesk_unlock_ctl.exe') -Algorithm SHA256).Hash
        if ($installedSvc -ne $svcSha -or $installedCtl -ne $ctlSha) {
            Write-Error "安装目录哈希不匹配：service=$installedSvc ctl=$installedCtl"
            exit 1
        }
        Write-Host $newLog
        Write-Host "upgrade applied: installed_sha=$installedSvc"
        $done = $true
        break
    }
    Start-Sleep -Seconds 2
}
if (-not $done) {
    Write-Host (Read-LogSince $log $offset)
    Write-Error "等待 apply.log 超时（120s）"
    exit 1
}
exit 0
