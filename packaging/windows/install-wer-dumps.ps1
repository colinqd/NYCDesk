# 崩溃转储（WER LocalDumps）：nycdesk_desktop_ui.exe 与 nycdesk_host.exe 崩溃时
# 由 Windows Error Reporting 在 C:\ProgramData\NYCDesk\dumps 写 minidump。
#
# 为什么需要：壳（nycdesk_desktop_ui.exe）没有自己的崩溃处理器，2026-12-22 18:47
# 壳消失时既没有转储也没有事件日志；宿主自己的 crash_handler 只在它能接住的异常上生效。
# WER LocalDumps 是系统级兜底：进程被未处理异常带走时由 WerFault 落盘。
#
# 用法（管理员）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/install-wer-dumps.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/install-wer-dumps.ps1 -WhatIf
#
# 安全口径（NYCD-356 F-20）：转储目录是共享目录，`BUILTIN\Users` 有修改权限——WER 以崩溃进程的
# 用户身份写盘，并按 DumpCount 轮转旧文件。这意味着同机普通用户可读/删转储；minidump 可能包含
# 内存里的配对码、TLS 会话材料等敏感数据。当前定位是开发/单用户机；多用户机器应收紧 ACL 或改用
# 每用户 `%LOCALAPPDATA%` 目录（见 docs/release.md 的「崩溃转储」一节）。
#
# 幂等：重复跑只会把同一组值写回去。
param(
    [string]$DumpFolder = "C:\ProgramData\NYCDesk\dumps",
    [ValidateSet(1, 2)]
    [int]$DumpType = 1,
    [ValidateRange(1, 100)]
    [int]$DumpCount = 10,
    [string[]]$Executables = @("nycdesk_desktop_ui.exe", "nycdesk_host.exe"),
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin -and -not $WhatIf) {
    Write-Error "需要管理员权限（要写 HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps）。请以管理员身份重跑，或先用 -WhatIf 看计划。"
    exit 1
}

$baseKey = "HKLM:\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps"

if ($WhatIf) {
    Write-Host "[WhatIf] 将创建转储目录：$DumpFolder（BUILTIN\Users 修改权限；转储可能含配对码/TLS 会话材料，见 docs/release.md）"
    foreach ($exe in $Executables) {
        Write-Host "[WhatIf] 将写 $baseKey\$exe：DumpFolder=$DumpFolder DumpType=$DumpType DumpCount=$DumpCount"
    }
    exit 0
}

# 转储目录：WER 以崩溃进程的用户身份写盘，所以除了管理员/SYSTEM 之外还要给 Users 修改权限。
if (-not (Test-Path -LiteralPath $DumpFolder)) {
    New-Item -ItemType Directory -Force -Path $DumpFolder | Out-Null
}
$usersSid = New-Object System.Security.Principal.SecurityIdentifier("S-1-5-32-545")
$rule = New-Object System.Security.AccessControl.FileSystemAccessRule(
    $usersSid,
    [System.Security.AccessControl.FileSystemRights]::Modify,
    ([System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit),
    [System.Security.AccessControl.PropagationFlags]::None,
    [System.Security.AccessControl.AccessControlType]::Allow)
$acl = Get-Acl -LiteralPath $DumpFolder
$acl.SetAccessRule($rule)
Set-Acl -LiteralPath $DumpFolder -AclObject $acl

if (-not (Test-Path -LiteralPath $baseKey)) {
    New-Item -Path $baseKey -Force | Out-Null
}

foreach ($exe in $Executables) {
    $key = Join-Path $baseKey $exe
    if (-not (Test-Path -LiteralPath $key)) {
        New-Item -Path $key -Force | Out-Null
    }
    New-ItemProperty -LiteralPath $key -Name "DumpFolder" -PropertyType ExpandString -Value $DumpFolder -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name "DumpType" -PropertyType DWord -Value $DumpType -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name "DumpCount" -PropertyType DWord -Value $DumpCount -Force | Out-Null

    $read = Get-ItemProperty -LiteralPath $key
    if ($read.DumpFolder -ne $DumpFolder -or [int]$read.DumpType -ne $DumpType -or [int]$read.DumpCount -ne $DumpCount) {
        Write-Error "写入后回读不一致：$key（DumpFolder=$($read.DumpFolder) DumpType=$($read.DumpType) DumpCount=$($read.DumpCount)）"
        exit 1
    }
    Write-Host "wer_dump exe=$exe folder=$($read.DumpFolder) type=$($read.DumpType) count=$($read.DumpCount)"
}

Write-Host "已配置 WER LocalDumps：$($Executables -join ', ') → $DumpFolder（DumpType=$DumpType，DumpCount=$DumpCount）"
exit 0
