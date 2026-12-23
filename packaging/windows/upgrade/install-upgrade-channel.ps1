# 安装/修复 Windows 解锁服务升级通道（需要管理员）：
#   1. 建 C:\ProgramData\NYCDesk\upgrade
#   2. 目录 DACL 收紧为「SYSTEM / Administrators 完全控制，BUILTIN\Users 只读+执行」，
#      受保护 DACL（不继承父目录的 BU 写权限，去掉 CREATOR OWNER）
#   3. 把 apply.ps1 复制进目录
#   4. 注册 SYSTEM 计划任务 NYCDeskUpgrade（每分钟运行 apply.ps1）
#
# 为什么需要管理员：写 ProgramData 目录 ACL、注册 SYSTEM 任务。
# 幂等：重复跑只会把目录 ACL / apply.ps1 / 任务覆盖成同一份定义。
#
# 用法：
#   powershell -NoProfile -ExecutionPolicy Bypass -File install-upgrade-channel.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File install-upgrade-channel.ps1 -WhatIf
#   powershell -NoProfile -ExecutionPolicy Bypass -File install-upgrade-channel.ps1 -Verify
param(
    [string]$Dir = 'C:\ProgramData\NYCDesk\upgrade',
    [string]$TaskName = 'NYCDeskUpgrade',
    [string]$ApplyScript = '',
    [switch]$WhatIf,
    [switch]$Verify
)

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

if ([string]::IsNullOrWhiteSpace($ApplyScript)) {
    $ApplyScript = Join-Path $PSScriptRoot 'apply.ps1'
}

$trustedOwnerSids = @('S-1-5-18', 'S-1-5-32-544')
$writeBits = [int]([System.Security.AccessControl.FileSystemRights]::WriteData) -bor [int]([System.Security.AccessControl.FileSystemRights]::AppendData) -bor [int]([System.Security.AccessControl.FileSystemRights]::WriteExtendedAttributes) -bor [int]([System.Security.AccessControl.FileSystemRights]::WriteAttributes) -bor [int]([System.Security.AccessControl.FileSystemRights]::Delete) -bor [int]([System.Security.AccessControl.FileSystemRights]::DeleteSubdirectoriesAndFiles) -bor [int]([System.Security.AccessControl.FileSystemRights]::ChangePermissions) -bor [int]([System.Security.AccessControl.FileSystemRights]::TakeOwnership) -bor 0x10000000 -bor 0x40000000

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

function Test-Channel {
    $ok = $true
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) {
        Write-Host "verify: FAIL dir_missing=$Dir"
        return $false
    }
    if (Test-Reparse $Dir) { Write-Host "verify: FAIL dir_reparse=1"; $ok = $false }
    $owner = Get-OwnerSid $Dir
    Write-Host "verify: dir_owner=$owner"
    if ($trustedOwnerSids -notcontains $owner) { Write-Host "verify: FAIL dir_owner_untrusted"; $ok = $false }
    $acl = Get-Acl -LiteralPath $Dir
    Write-Host ("verify: dir_protected={0}" -f $acl.AreAccessRulesProtected)
    if (-not $acl.AreAccessRulesProtected) { Write-Host "verify: FAIL dir_dacl_not_protected"; $ok = $false }
    $untrusted = @(Get-UntrustedWriteRules $Dir)
    if ($untrusted.Count -gt 0) {
        Write-Host ("verify: FAIL untrusted_write=" + ($untrusted -join ','))
        $ok = $false
    } else {
        Write-Host "verify: untrusted_write=none"
    }
    $applyPath = Join-Path $Dir 'apply.ps1'
    if (-not (Test-Path -LiteralPath $applyPath -PathType Leaf)) {
        Write-Host "verify: FAIL apply_missing=$applyPath"
        $ok = $false
    } else {
        if (Test-Reparse $applyPath) { Write-Host "verify: FAIL apply_reparse=1"; $ok = $false }
        $applyOwner = Get-OwnerSid $applyPath
        Write-Host "verify: apply_owner=$applyOwner"
        if ($trustedOwnerSids -notcontains $applyOwner) { Write-Host "verify: FAIL apply_owner_untrusted"; $ok = $false }
        $applyUntrusted = @(Get-UntrustedWriteRules $applyPath)
        if ($applyUntrusted.Count -gt 0) {
            Write-Host ("verify: FAIL apply_untrusted_write=" + ($applyUntrusted -join ','))
            $ok = $false
        }
    }
    try {
        $task = Get-ScheduledTask -TaskName $TaskName -ErrorAction Stop
        $userId = [string]$task.Principal.UserId
        $action = $task.Actions | Select-Object -First 1
        $trigger = $task.Triggers | Select-Object -First 1
        Write-Host ("verify: task_user={0} task_action={1} task_args={2}" -f $userId, $action.Execute, $action.Arguments)
        if ($userId -notmatch 'SYSTEM|S-1-5-18') { Write-Host "verify: FAIL task_not_system"; $ok = $false }
        if (([string]$action.Arguments) -notmatch [regex]::Escape($applyPath)) { Write-Host "verify: FAIL task_action_not_apply"; $ok = $false }
        if ($trigger.Repetition -eq $null -or $trigger.Repetition.Interval -ne 'PT1M') { Write-Host "verify: FAIL task_interval_not_1m"; $ok = $false }
    } catch {
        Write-Host ("verify: FAIL task_missing_or_unreadable=" + $_.Exception.Message)
        $ok = $false
    }
    if ($ok) { Write-Host "verify: PASS" } else { Write-Host "verify: FAIL" }
    return $ok
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

if ($Verify) {
    if (-not $isAdmin) {
        Write-Error "需要管理员权限才能查询 SYSTEM 计划任务 $TaskName。"
        exit 1
    }
    if (Test-Channel) { exit 0 } else { exit 1 }
}

if (-not $isAdmin -and -not $WhatIf) {
    Write-Error "需要管理员权限（要改 $Dir 的 ACL 并注册 SYSTEM 计划任务 $TaskName）。请以管理员身份重跑，或先用 -WhatIf 看计划。"
    exit 1
}

$applyDest = Join-Path $Dir 'apply.ps1'

if ($WhatIf) {
    Write-Host "[WhatIf] 目录：$Dir"
    Write-Host "[WhatIf] ACL：受保护 DACL，SYSTEM/Administrators 完全控制，BUILTIN\Users 只读+执行（无写权限、无 CREATOR OWNER）"
    Write-Host "[WhatIf] 复制：$ApplyScript → $applyDest"
    Write-Host "[WhatIf] 计划任务：$TaskName（SYSTEM，每分钟）→ powershell.exe -File $applyDest"
    if (Test-Path -LiteralPath $Dir -PathType Container) {
        $untrusted = @(Get-UntrustedWriteRules $Dir)
        Write-Host ("[WhatIf] 当前目录非 SY/BA 写规则数：{0}" -f $untrusted.Count)
    }
    exit 0
}

if (-not (Test-Path -LiteralPath $ApplyScript -PathType Leaf)) {
    Write-Error "找不到 apply.ps1：$ApplyScript"
    exit 2
}
if (Test-Reparse $ApplyScript) {
    Write-Error "apply.ps1 是重解析点，拒绝使用：$ApplyScript"
    exit 2
}
$ApplyScript = (Resolve-Path -LiteralPath $ApplyScript).Path

if (Test-Path -LiteralPath $Dir) {
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) {
        Write-Error "升级路径存在但不是目录：$Dir"
        exit 2
    }
    if (Test-Reparse $Dir) {
        Write-Error "升级目录是重解析点，拒绝修改：$Dir"
        exit 2
    }
} else {
    New-Item -ItemType Directory -Force -Path $Dir | Out-Null
}

$children = @(Get-ChildItem -LiteralPath $Dir -Force)
foreach ($child in $children) {
    if (Test-Reparse $child.FullName) {
        Write-Error "升级目录里发现重解析点，拒绝继续：$($child.FullName)"
        exit 2
    }
    if ($child.PSIsContainer) {
        Write-Error "升级目录里发现意外子目录，请先人工检查：$($child.FullName)"
        exit 2
    }
    $name = $child.Name.ToLowerInvariant()
    if ($name -eq 'nycdesk_unlock_service.exe' -or $name -eq 'nycdesk_unlock_ctl.exe' -or $name -eq 'apply.log') {
        $childOwner = Get-OwnerSid $child.FullName
        if ($trustedOwnerSids -notcontains $childOwner) {
            Write-Host "removing untrusted file: $($child.FullName) owner=$childOwner"
            Remove-Item -LiteralPath $child.FullName -Force
        }
    }
}

if (-not [string]::Equals($ApplyScript, $applyDest, [System.StringComparison]::OrdinalIgnoreCase)) {
    $tmp = $applyDest + '.tmp'
    if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Force }
    Copy-Item -LiteralPath $ApplyScript -Destination $tmp -Force
    Move-Item -LiteralPath $tmp -Destination $applyDest -Force
    Write-Host "installed apply.ps1: $applyDest"
} else {
    Write-Host "apply.ps1 already in place: $applyDest"
}

$acl = New-Object System.Security.AccessControl.DirectorySecurity
$acl.SetAccessRuleProtection($true, $false)
$inherit = [System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit
$prop = [System.Security.AccessControl.PropagationFlags]::None
$allow = [System.Security.AccessControl.AccessControlType]::Allow
$acl.AddAccessRule((New-Object System.Security.AccessControl.FileSystemAccessRule([System.Security.Principal.SecurityIdentifier]'S-1-5-18', [System.Security.AccessControl.FileSystemRights]::FullControl, $inherit, $prop, $allow)))
$acl.AddAccessRule((New-Object System.Security.AccessControl.FileSystemAccessRule([System.Security.Principal.SecurityIdentifier]'S-1-5-32-544', [System.Security.AccessControl.FileSystemRights]::FullControl, $inherit, $prop, $allow)))
$acl.AddAccessRule((New-Object System.Security.AccessControl.FileSystemAccessRule([System.Security.Principal.SecurityIdentifier]'S-1-5-32-545', [System.Security.AccessControl.FileSystemRights]::ReadAndExecute, $inherit, $prop, $allow)))
Set-Acl -LiteralPath $Dir -AclObject $acl

$owner = Get-OwnerSid $Dir
if ($trustedOwnerSids -notcontains $owner) {
    & icacls.exe $Dir /setowner '*S-1-5-32-544' | Out-Null
    if ($LASTEXITCODE -ne 0) {
        Write-Error "设置目录属主失败（icacls exit=$LASTEXITCODE）"
        exit 1
    }
    $owner = Get-OwnerSid $Dir
    if ($trustedOwnerSids -notcontains $owner) {
        Write-Error "设置目录属主后仍不可信：$owner"
        exit 1
    }
}

foreach ($child in @(Get-ChildItem -LiteralPath $Dir -Force)) {
    & icacls.exe $child.FullName /reset | Out-Null
    if ($LASTEXITCODE -ne 0) {
        Write-Error "重置子项 ACL 失败：$($child.FullName)"
        exit 1
    }
}

$untrusted = @(Get-UntrustedWriteRules $Dir)
if ($untrusted.Count -gt 0) {
    Write-Error ("目录仍有非 SY/BA 写规则：" + ($untrusted -join ','))
    exit 1
}
Write-Host "acl_ok dir=$Dir owner=$owner untrusted_write=0"

$escapedApply = [System.Security.SecurityElement]::Escape($applyDest)
$escapedTask = [System.Security.SecurityElement]::Escape($TaskName)
# SYSTEM 任务不写 <LogonType>：本机 Task Scheduler XML 对 ServiceAccount 报
# "incorrectly formatted or out of range"；旧任务（Export-ScheduledTask）同样省略该元素。
$xml = @"
<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo>
    <Description>NYCDesk 解锁服务升级通道：每分钟以 SYSTEM 检查 $escapedApply 的暂存包并应用。目录仅 SYSTEM/Administrators 可写。</Description>
    <URI>\$escapedTask</URI>
  </RegistrationInfo>
  <Triggers>
    <TimeTrigger>
      <Repetition>
        <Interval>PT1M</Interval>
        <StopAtDurationEnd>false</StopAtDurationEnd>
      </Repetition>
      <StartBoundary>2026-01-01T00:00:00</StartBoundary>
      <Enabled>true</Enabled>
    </TimeTrigger>
  </Triggers>
  <Principals>
    <Principal id="Author">
      <UserId>S-1-5-18</UserId>
      <RunLevel>HighestAvailable</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <AllowHardTerminate>true</AllowHardTerminate>
    <StartWhenAvailable>true</StartWhenAvailable>
    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>
    <IdleSettings>
      <StopOnIdleEnd>false</StopOnIdleEnd>
      <RestartOnIdle>false</RestartOnIdle>
    </IdleSettings>
    <AllowStartOnDemand>true</AllowStartOnDemand>
    <Enabled>true</Enabled>
    <Hidden>false</Hidden>
    <RunOnlyIfIdle>false</RunOnlyIfIdle>
    <WakeToRun>false</WakeToRun>
    <ExecutionTimeLimit>PT5M</ExecutionTimeLimit>
    <Priority>7</Priority>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>powershell.exe</Command>
      <Arguments>-NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File "$escapedApply"</Arguments>
    </Exec>
  </Actions>
</Task>
"@

$tmpXml = Join-Path $env:TEMP "nycdesk-upgrade-task-$PID.xml"
[System.IO.File]::WriteAllText($tmpXml, $xml, [System.Text.Encoding]::Unicode)
try {
    $createOut = & schtasks.exe /Create /TN $TaskName /XML $tmpXml /F 2>&1
    $createExit = $LASTEXITCODE
} finally {
    Remove-Item -LiteralPath $tmpXml -Force -ErrorAction SilentlyContinue
}
if ($createExit -ne 0) {
    Write-Host ($createOut -join "`n")
    Write-Error "注册计划任务失败（schtasks exit=$createExit）"
    exit 1
}
Write-Host "registered task: $TaskName (SYSTEM, every 1 minute) -> $applyDest"

if (-not (Test-Channel)) { exit 1 }
Write-Host "upgrade channel installed: $Dir"
exit 0
