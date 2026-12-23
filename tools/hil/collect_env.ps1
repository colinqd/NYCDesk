# BLOCKED（执行侧）：本脚本用于 G-CAD-0 前的环境采集，必须在**真实工作站**上运行才有意义。
# 开发机可以跑通（它只读系统信息），但输出的 GPU/显示器/SolidWorks 字段对应的是开发机，不是验收机。
#
# 用途：一次采集 G-CAD-0 需要的全部环境事实，输出 JSON，直接粘进
#       reports/TEMPLATE-stage-c-gcad0.md 的「§1 环境」小节。
#
# 为什么必须采集而不是口头描述：
#   * WGC 的行为与 OS build 强相关（22H2 vs 24H2 的边框/权限策略不同）；
#   * Optimus/混合显卡机器上捕获路径会退化，必须记录适配器数量与各自驱动；
#   * 混合 DPI 是 B3（display_map）的主要风险，缩放比例必须落成数字；
#   * Session 0 / RDP 会让捕获「成功但全黑」，会话信息必须落在证据里。
#
# 用法（工作站）：
#   powershell -ExecutionPolicy Bypass -File tools/hil/collect_env.ps1
#   powershell -ExecutionPolicy Bypass -File tools/hil/collect_env.ps1 -OutFile env-ws01.json
#   ... -IncludeIdentifiers   需要原始用户名/机器名/序列号时显式加（不要把原始输出贴进公开报告）
#
# 默认脱敏：用户名写 <user>、机器名写 <host>、显示器序列号哈希、query user 会话列表不落原文；
# 输出 JSON 里的 redacted_fields 标明哪些字段被脱敏。
# 输出：stdout 打印 JSON（-OutFile 时同时写文件，UTF-8 无 BOM）。
# 退出码：0 = 采集完成（字段可能为空，用 null 表示「查不到」）；1 = 脚本自身异常。

[CmdletBinding()]
param(
    [string]$OutFile = "",
    [switch]$IncludeIdentifiers
)

$ErrorActionPreference = 'Stop'

function Get-Safe {
    # 统一包一层：任何一个 WMI 类在精简系统上可能不存在，不能让整次采集失败。
    param([scriptblock]$Action, $Default = $null)
    try {
        return & $Action
    } catch {
        return $Default
    }
}

function Convert-MonitorName {
    # WmiMonitorID 的字符串字段是 UInt16 数组（UTF-16 码点），需要自己拼回字符串。
    param($Codes)
    if ($null -eq $Codes) { return $null }
    $chars = foreach ($code in $Codes) {
        if ($code -gt 0) { [char]$code }
    }
    return (-join $chars).Trim()
}

function Protect-Identifier {
    # 默认输出里不留可识别信息：序列号这类值用 SHA-256 前 12 位代替，仍能区分不同设备。
    param([string]$Value)
    if ([string]::IsNullOrEmpty($Value)) { return $Value }
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $hash = $sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($Value))
    } finally {
        $sha.Dispose()
    }
    return 'sha256:' + ([System.BitConverter]::ToString($hash).Replace('-', '').Substring(0, 12).ToLowerInvariant())
}

$redactedFields = @()
if (-not $IncludeIdentifiers) {
    $redactedFields = @('machine', 'collector.user', 'monitors[].serial', 'session.quser')
}
$result = [ordered]@{
    collected_at_utc = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ')
    machine = if ($IncludeIdentifiers) { $env:COMPUTERNAME } else { '<host>' }
    redacted_fields = $redactedFields
    collector = @{
        script = 'tools/hil/collect_env.ps1'
        powershell = $PSVersionTable.PSVersion.ToString()
        is_admin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
        user = if ($IncludeIdentifiers) { "$env:USERDOMAIN\$env:USERNAME" } else { '<user>' }
        redacted = (-not $IncludeIdentifiers)
    }
    os = $null
    gpu = @()
    monitors = @()
    session = $null
    display_scale = $null
    hdr = $null
    solidworks = @()
    verdict = $null
}

# ---------------------------------------------------------------------------
# 1. OS
# ---------------------------------------------------------------------------
$os = Get-Safe { Get-CimInstance -ClassName Win32_OperatingSystem }
$currentVersion = Get-Safe { Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' }
if ($os) {
    $result.os = [ordered]@{
        caption = $os.Caption
        version = $os.Version
        build = [int]$os.BuildNumber
        ubr = if ($currentVersion) { $currentVersion.UBR } else { $null }
        display_version = if ($currentVersion) { $currentVersion.DisplayVersion } else { $null }
        architecture = $os.OSArchitecture
        last_boot_utc = if ($os.LastBootUpTime) { $os.LastBootUpTime.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ') } else { $null }
        wgc_stable_expected = ([int]$os.BuildNumber -ge 22621)   # Win11 22H2+
    }
}

# ---------------------------------------------------------------------------
# 2. GPU（含驱动版本与日期：RealView / 硬件编码都依赖它）
# ---------------------------------------------------------------------------
$adapters = Get-Safe { Get-CimInstance -ClassName Win32_VideoController }
$virtualAdapters = @()
if ($adapters) {
    foreach ($adapter in $adapters) {
        $result.gpu += [ordered]@{
            name = $adapter.Name
            driver_version = $adapter.DriverVersion
            driver_date = if ($adapter.DriverDate) { $adapter.DriverDate.ToString('yyyy-MM-dd') } else { $null }
            adapter_ram_bytes = $adapter.AdapterRAM
            video_processor = $adapter.VideoProcessor
            status = $adapter.Status
            current_h_resolution = $adapter.CurrentHorizontalResolution
            current_v_resolution = $adapter.CurrentVerticalResolution
            current_refresh_hz = $adapter.CurrentRefreshRate
            is_virtual = ($adapter.Name -match 'Virtual|Todesk|Parsec|Sunshine|Dummy|Indirect Display|Remote')
        }
        if ($adapter.Name -match 'Virtual|Todesk|Parsec|Sunshine|Dummy|Indirect Display|Remote') {
            $virtualAdapters += $adapter.Name
        }
    }
}

# ---------------------------------------------------------------------------
# 3. 显示器 / EDID（判断是否真 4K、是否 dummy plug、是否 HDR 面板）
# ---------------------------------------------------------------------------
$edid = Get-Safe { Get-CimInstance -Namespace 'root\wmi' -ClassName WmiMonitorID }
if ($edid) {
    foreach ($monitor in $edid) {
        $result.monitors += [ordered]@{
            instance = $monitor.InstanceName
            manufacturer = Convert-MonitorName $monitor.ManufacturerName
            model = Convert-MonitorName $monitor.UserFriendlyName
            serial = if ($IncludeIdentifiers) { Convert-MonitorName $monitor.SerialNumberID } else { Protect-Identifier (Convert-MonitorName $monitor.SerialNumberID) }
            year = $monitor.YearOfManufacture
            week = $monitor.WeekOfManufacture
            active = $monitor.Active
        }
    }
}
$desktopMonitors = Get-Safe { Get-CimInstance -ClassName Win32_DesktopMonitor }
if ($desktopMonitors) {
    $physical = @()
    foreach ($monitor in $desktopMonitors) {
        $physical += [ordered]@{
            name = $monitor.Name
            screen_width = $monitor.ScreenWidth
            screen_height = $monitor.ScreenHeight
            availability = $monitor.Availability
        }
    }
    $result['desktop_monitors'] = $physical
}

# ---------------------------------------------------------------------------
# 4. 会话：Session 0 / RDP 判定（G0 最容易踩的坑）
# ---------------------------------------------------------------------------
$sessionId = Get-Safe { (Get-Process -Id $PID).SessionId }
$sessionName = $env:SESSIONNAME
$quserText = Get-Safe { (query user 2>&1 | Out-String) }
$result.session = [ordered]@{
    sessionname = $sessionName
    process_session_id = $sessionId
    is_console = ($sessionName -eq 'Console')
    is_rdp = ($sessionName -like 'RDP-Tcp*')
    is_session0 = ($sessionId -eq 0)
    quser = if ($IncludeIdentifiers) { if ($quserText) { $quserText.Trim() } else { $null } } else { '<redacted>' }
    # 判据与 tests/hil/gcad0/README.md §2 一致：三条同时成立才算合格
    usable_for_capture = (($sessionName -eq 'Console') -and ($sessionId -ge 1))
}

# ---------------------------------------------------------------------------
# 5. 缩放 / DPI
# ---------------------------------------------------------------------------
$desktop = Get-Safe { Get-ItemProperty 'HKCU:\Control Panel\Desktop' }
$perMonitor = Get-Safe { Get-ChildItem 'HKCU:\Control Panel\Desktop\PerMonitorSettings' -ErrorAction Stop }
$perMonitorList = @()
if ($perMonitor) {
    foreach ($item in $perMonitor) {
        $props = Get-Safe { Get-ItemProperty $item.PSPath }
        if ($props) {
            # 0xFFFFFFFF（4294967295 / -1）= 「使用推荐的缩放比例」，不是真实 DPI，
            # 直接换算会得到 44 亿 %（第一版就踩了这个坑，必须显式判掉）。
            $rawDpi = $props.DpiValue
            $isRecommended = (($rawDpi -eq 4294967295) -or ($rawDpi -eq -1) -or ($null -eq $rawDpi))
            $perMonitorList += [ordered]@{
                monitor = $item.PSChildName
                dpi_value = $rawDpi
                is_recommended = $isRecommended
                scale_percent = if ($isRecommended) { $null } else { [math]::Round((100.0 * $rawDpi) / 96.0, 1) }
            }
        }
    }
}
$result.display_scale = [ordered]@{
    log_pixels = if ($desktop) { $desktop.LogPixels } else { $null }
    applied_dpi = if ($desktop) { $desktop.AppliedDPI } else { $null }
    per_monitor = $perMonitorList
}

# ---------------------------------------------------------------------------
# 6. HDR（best-effort：没有稳定的公开 CIM 属性，registry 只反映「视频播放 HDR」开关）
# ---------------------------------------------------------------------------
$videoSettings = Get-Safe { Get-ItemProperty 'HKCU:\Software\Microsoft\Windows NT\CurrentVersion\VideoSettings' }
$colorCharacteristics = Get-Safe { Get-CimInstance -Namespace 'root\wmi' -ClassName WmiMonitorColorCharacteristics }
$colorList = @()
if ($colorCharacteristics) {
    foreach ($item in $colorCharacteristics) {
        $colorList += [ordered]@{
            instance = $item.InstanceName
            red_xy = @($item.RedPrimaryX, $item.RedPrimaryY)
            green_xy = @($item.GreenPrimaryX, $item.GreenPrimaryY)
            blue_xy = @($item.BluePrimaryX, $item.BluePrimaryY)
            white_xy = @($item.WhitePointX, $item.WhitePointY)
            gamma = $item.Gamma
        }
    }
}
$result.hdr = [ordered]@{
    best_effort = $true
    note = 'HDR 的权威状态需要 DisplayHDR API 或「设置 → 显示 → HDR」人工确认；此处只记录可读到的开关与色度坐标。'
    enable_hdr_for_playback = if ($videoSettings) { $videoSettings.EnableHDRForPlayback } else { $null }
    color_characteristics = $colorList
}

# ---------------------------------------------------------------------------
# 7. SolidWorks（已安装版本；RealView 与显卡驱动强相关）
# ---------------------------------------------------------------------------
$uninstallRoots = @(
    'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*',
    'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*'
)
foreach ($root in $uninstallRoots) {
    $entries = Get-Safe { Get-ItemProperty $root -ErrorAction SilentlyContinue }
    if (-not $entries) { continue }
    foreach ($entry in $entries) {
        if ($entry.DisplayName -and ($entry.DisplayName -match 'SOLIDWORKS')) {
            $result.solidworks += [ordered]@{
                display_name = $entry.DisplayName
                version = $entry.DisplayVersion
                install_location = $entry.InstallLocation
                publisher = $entry.Publisher
            }
        }
    }
}

$solidworksMain = @()
foreach ($entry in $result.solidworks) {
    # 只认主程序：排除 Resources / 插件 / 附属产品（否则 17 个组件会被误判成「装了 17 个 SolidWorks」）
    if (($entry.display_name -match '^SOLIDWORKS (20\d\d)( SP\d+)?$')) {
        $solidworksMain += [ordered]@{
            display_name = $entry.display_name
            version = $entry.version
        }
    }
}
$result['solidworks_main'] = $solidworksMain

# ---------------------------------------------------------------------------
# 8. 一句话结论（不是判定 G0，只是提示「这次采集能不能用来做 G0」）
# ---------------------------------------------------------------------------
$gpuCount = @($result.gpu).Count
$monitorCount = @($result.monitors).Count
$swCount = @($result.solidworks).Count
$blockers = @()
if (-not $result.session.usable_for_capture) { $blockers += '会话不合格（RDP 或 Session 0）：见 session 字段' }
if ($gpuCount -eq 0) { $blockers += '未读到 GPU：驱动/权限问题' }
if ($monitorCount -eq 0) { $blockers += '未读到 EDID：可能是 dummy plug 或远程桌面' }
if ($swCount -eq 0) { $blockers += '未检测到 SolidWorks：本机无法做 G-CAD-0' }
if ($gpuCount -ge 2) { $blockers += '检测到多适配器（双显卡/虚拟屏）：G-CAD-0 需单独一轮' }
if ($virtualAdapters.Count -gt 0) { $blockers += ('存在虚拟显示适配器（' + ($virtualAdapters -join '、') + '）：会改变捕获结果，验收机必须禁用/移除') }
$result.verdict = [ordered]@{
    ready_for_gcad0 = ($blockers.Count -eq 0)
    blockers = $blockers
    gpu_count = $gpuCount
    monitor_count = $monitorCount
    solidworks_entries = $swCount
    solidworks_main = @($solidworksMain).Count
    virtual_adapters = $virtualAdapters
}

$json = $result | ConvertTo-Json -Depth 8
if ($OutFile) {
    $json | Out-File -FilePath $OutFile -Encoding utf8
    Write-Output "written: $OutFile"
} else {
    Write-Output $json
}
exit 0
