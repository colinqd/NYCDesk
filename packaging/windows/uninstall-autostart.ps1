# 卸载登录自启（幂等）：删除计划任务 NYCDesk，并清掉 App 自己写的 Run 键。
#
# 两个入口都清：用户可能先用过设置页里的「登录时自动启动」（HKCU Run 键），
# 后来才装了这个计划任务。只删一个会留下另一条自启，卸载看起来"没生效"。
#
# 用法：
#   powershell -NoProfile -ExecutionPolicy Bypass -File uninstall-autostart.ps1
param(
    [string]$TaskName = "NYCDesk",
    [string]$RunValueName = "NYCDesk",
    [switch]$WhatIf
)

$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$removed = @()

if ($WhatIf) {
    Write-Host "[WhatIf] 将删除计划任务 $TaskName（若存在）与 Run 键 $RunValueName（若存在）"
    exit 0
}

& schtasks /Query /TN $TaskName 2>&1 | Out-Null
if ($LASTEXITCODE -eq 0) {
    $out = & schtasks /Delete /TN $TaskName /F 2>&1
    if ($LASTEXITCODE -eq 0) {
        $removed += "计划任务 $TaskName"
    } else {
        Write-Host ($out -join "`n")
        Write-Error "删除计划任务 $TaskName 失败（退出码 $LASTEXITCODE）"
        exit $LASTEXITCODE
    }
}

$runKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
if (Get-ItemProperty -Path $runKey -Name $RunValueName -ErrorAction SilentlyContinue) {
    Remove-ItemProperty -Path $runKey -Name $RunValueName -ErrorAction SilentlyContinue
    if (Get-ItemProperty -Path $runKey -Name $RunValueName -ErrorAction SilentlyContinue) {
        Write-Error "删除 Run 键 $RunValueName 失败"
        exit 1
    }
    $removed += "Run 键 $RunValueName"
}

if ($removed.Count -eq 0) {
    Write-Host "没有找到自启入口（已经清理过）。"
} else {
    Write-Host ("已删除：" + ($removed -join "、"))
}
exit 0
