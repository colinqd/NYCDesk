# SYSTEM 侧升级应用器：由计划任务 NYCDeskUpgrade 每分钟以 SYSTEM 运行。
#
# 安全边界在目录 ACL（install-upgrade-channel.ps1 设置：只有 SYSTEM / Administrators 可写）。
# 这里再做一层纵深防御：目录属主必须是 SYSTEM/Administrators，暂存文件必须是普通文件
# （拒绝重解析点）且属主是 SYSTEM/Administrators。即使 ACL 被误改回宽松，普通用户放进去的
# exe 也不会被 SYSTEM 执行。
param(
    [string]$Dir = 'C:\ProgramData\NYCDesk\upgrade',
    [string]$TargetDir = 'C:\Program Files\NYCDesk\unlock'
)

$ErrorActionPreference = 'Continue'
$log = Join-Path $Dir 'apply.log'
$staged = Join-Path $Dir 'nycdesk_unlock_service.exe'
$stagedCtl = Join-Path $Dir 'nycdesk_unlock_ctl.exe'
$trustedOwnerSids = @('S-1-5-18', 'S-1-5-32-544')

function Log($m) {
    $line = "{0} {1}" -f (Get-Date -Format 'o'), $m
    Add-Content -Path $log -Value $line -ErrorAction SilentlyContinue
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

function Test-TrustedLeaf([string]$path) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
    if (Test-Reparse $path) { return $false }
    return ($trustedOwnerSids -contains (Get-OwnerSid $path))
}

if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { exit 0 }
if (Test-Reparse $Dir) {
    Log "rejected dir_reparse=1"
    exit 1
}
$dirOwner = Get-OwnerSid $Dir
if ($trustedOwnerSids -notcontains $dirOwner) {
    Log "rejected dir_owner=$dirOwner"
    exit 1
}
if ((Test-Path -LiteralPath $log) -and (Test-Reparse $log)) {
    exit 1
}

if (-not (Test-Path -LiteralPath $staged)) { exit 0 }

if (-not (Test-TrustedLeaf $staged)) {
    Log "rejected staged=nycdesk_unlock_service.exe owner=$(Get-OwnerSid $staged) reparse=$(Test-Reparse $staged)"
    exit 1
}
if (Test-Path -LiteralPath $stagedCtl) {
    if (-not (Test-TrustedLeaf $stagedCtl)) {
        Log "rejected staged=nycdesk_unlock_ctl.exe owner=$(Get-OwnerSid $stagedCtl) reparse=$(Test-Reparse $stagedCtl)"
        exit 1
    }
}

Log "=== upgrade begin"
$sha = (Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash
Log "staged_sha=$sha size=$((Get-Item -LiteralPath $staged).Length)"

& sc.exe stop NYCDeskInput | Out-Null
for ($i = 0; $i -lt 40; $i++) {
    if ((Get-Service -Name NYCDeskInput).Status -eq 'Stopped') { break }
    Start-Sleep -Milliseconds 500
}
Log "stop_final=$((Get-Service -Name NYCDeskInput).Status)"

$installExit = 1
Push-Location $Dir
try {
    $LASTEXITCODE = $null
    & $staged install 2>&1 | ForEach-Object { Log "install: $_" }
    if ($null -ne $LASTEXITCODE) { $installExit = $LASTEXITCODE }
} catch {
    Log "install_error: $($_.Exception.Message)"
} finally {
    Pop-Location
}
Log "install_exit=$installExit"

if (Test-Path -LiteralPath $stagedCtl) {
    Copy-Item -LiteralPath $stagedCtl -Destination (Join-Path $TargetDir 'nycdesk_unlock_ctl.exe') -Force
    Log "ctl_copied=1"
}

& sc.exe start NYCDeskInput | Out-Null
Start-Sleep -Seconds 2
$svc = Get-Service -Name NYCDeskInput
$installed = (Get-FileHash -LiteralPath (Join-Path $TargetDir 'nycdesk_unlock_service.exe') -Algorithm SHA256).Hash
Log "state=$($svc.Status) installed_sha=$installed match=$($installed -eq $sha)"
& (Join-Path $TargetDir 'nycdesk_unlock_ctl.exe') status --json 2>&1 | ForEach-Object { Log "ctl: $_" }

Remove-Item -LiteralPath $staged -Force -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath $stagedCtl) { Remove-Item -LiteralPath $stagedCtl -Force -ErrorAction SilentlyContinue }
Log "=== upgrade done"
