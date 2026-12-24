# 登录自启（幂等）：注册计划任务 NYCDesk —— 登录时启动 + 崩溃自动重启。
#
# 为什么用计划任务而不是 Run 键：Run 键只能"登录起一次"，进程崩了不会回来。
# 这里的 FailuresToRestart 让 Windows 自己把崩掉的 GUI 拉起来（这是"重启自动启动"
# 里真正难的那一半）。App 里的「登录时自动启动」开关写的是 Run 键（不需要管理员），
# 两者互斥：任务存在时 App 会禁用那个开关并在托盘/设置里如实显示"由安装程序管理"。
#
# 用法（在安装包里执行一次；不需要常驻管理员）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File install-autostart.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File install-autostart.ps1 -Exe "C:\path\nycdesk_desktop_ui.exe"
#
# 幂等：重复跑只会把任务覆盖成同一个定义（/F），不会产生第二份自启入口。
#
# 安全口径（与安装说明一致）：**自启不等于授权**。任务只负责把进程叫起来，
# 进程起来后仍然是"未被控"，必须有本机用户亲手点一次「允许被控」。
param(
    [string]$Exe = "",
    [string]$TaskName = "NYCDesk",
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

if ([string]::IsNullOrWhiteSpace($Exe)) {
    # 默认：与本脚本同目录的桌面壳（安装包平铺布局）。
    $Exe = Join-Path $PSScriptRoot "nycdesk_desktop_ui.exe"
}
if (-not (Test-Path $Exe)) {
    Write-Error "找不到可执行文件：$Exe（用 -Exe 指定）"
    exit 2
}
$Exe = (Resolve-Path $Exe).Path
$User = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name

# 路径、域用户名、任务名都可能含 & < >（例如 C:\Program Files\A&B\... 或域账号），
# 直接拼进 XML 会生成非法文档，schtasks 报错还看不出是哪个字符。统一转义后再插值。
function Escape-Xml([string]$value) {
    return [System.Security.SecurityElement]::Escape($value)
}
$exeXml = Escape-Xml $Exe
$userXml = Escape-Xml $User
$taskXml = Escape-Xml $TaskName

# 任务定义：登录触发 + 失败自动重启（1 分钟间隔，最多 3 次）。
# ExecutionTimeLimit=PT0S = 不限时长（这是常驻 GUI，不是批处理）。
$xml = @"
<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo>
    <Description>NYCDesk 桌面端：登录时启动，崩溃后自动重启。自启不等于授权：每次启动都需要本机用户点一次「允许被控」。</Description>
    <URI>\$taskXml</URI>
  </RegistrationInfo>
  <Triggers>
    <LogonTrigger>
      <Enabled>true</Enabled>
      <UserId>$userXml</UserId>
    </LogonTrigger>
  </Triggers>
  <Principals>
    <Principal id="Author">
      <UserId>$userXml</UserId>
      <LogonType>InteractiveToken</LogonType>
      <RunLevel>LeastPrivilege</RunLevel>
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
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <Priority>7</Priority>
    <RestartOnFailure>
      <Interval>PT1M</Interval>
      <Count>3</Count>
    </RestartOnFailure>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>$exeXml</Command>
      <Arguments>--autostart</Arguments>
    </Exec>
  </Actions>
</Task>
"@
try {
    [void][xml]$xml
} catch {
    Write-Error "生成的任务 XML 非法：$($_.Exception.Message)"
    exit 2
}

$tmp = Join-Path $env:TEMP "nycdesk-autostart-$PID.xml"
# schtasks 要求 UTF-16（带 BOM）的 XML；WriteAllText 用 Unicode 即 UTF-16 LE + BOM。
[System.IO.File]::WriteAllText($tmp, $xml, [System.Text.Encoding]::Unicode)

if ($WhatIf) {
    Write-Host "[WhatIf] 将注册计划任务 $TaskName → $Exe --autostart（用户 $User）"
    Remove-Item $tmp -Force -ErrorAction SilentlyContinue
    exit 0
}

$create = & schtasks /Create /TN $TaskName /XML $tmp /F 2>&1
$code = $LASTEXITCODE
Remove-Item $tmp -Force -ErrorAction SilentlyContinue
if ($code -ne 0) {
    Write-Host ($create -join "`n")
    if ($code -eq 1) {
        Write-Error "注册计划任务失败（退出码 1）。若提示拒绝访问，请以管理员身份运行一次本脚本。"
        exit 1
    }
    Write-Error "注册计划任务失败（退出码 $code）"
    exit $code
}

$query = & schtasks /Query /TN $TaskName /FO LIST 2>&1
Write-Host ($query -join "`n")
Write-Host "已注册：$TaskName（登录自启 + 崩溃自动重启，最多 3 次）→ $Exe --autostart"
exit 0
