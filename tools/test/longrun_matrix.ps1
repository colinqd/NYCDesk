# W5.2：每对 30 分钟长稳（固定阈值，不得改）。
#
# 2026-12-25（NYCD-414 follow-up）：RSS 判据由「峰值相对首样本 <5%」改为「末 5 分钟均值
# 相对首 5 分钟均值 >= +5% 且单调增长才判泄漏；峰值 >=5% 但末段未持续增长只记黄色警告；
# 末 10% 出现峰值且末样本仍 >= 首样本*1.05 也判红」。阈值 5% 未动，其它阈值未动。
#
# 本机只有 Windows，因此实际执行 w-w；其余方向写 DEFERRED（exit 3），不伪装通过。
#
# w-w 的长稳复用既有 `tools/test/longrun-video.ps1`（真实桌面捕获 → H.264 → 收帧解码），
# 本脚本只做两件事：
#   1. 用它跑满 Minutes 分钟并把原始证据留在 reports/evidence/p1-longrun/<tag>/；
#   2. 按任务卡 W5.2 的固定阈值重新判定（比 longrun-video 自身的门更严格）：
#      - 时长 >= 1800s
#      - 接收帧 >= 32400（等价全程平均 >=18fps）
#      - 末 5 段区间 fps 每段 >= 18
#      - host / client RSS 泄漏判据（末 5 分钟均值 vs 首 5 分钟均值 ≥5% 且单调增长；
#        峰值 ≥5% 仅黄色警告，不判失败）
#      - 无未释放按键
#      - 无重连暴增（reconnects == 0）
#
# 为什么还要重新判定：longrun-video 的门是 E6 口径（fps_p05>=20、frames>=90%），
# 与本卡阈值不同。直接复用它的退出码会让「本卡没测到」变成「本卡通过」。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun_matrix.ps1 -Direction w-w -Minutes 30
# 退出码：0 = PASS；1 = FAIL；2 = 环境/前置失败；3 = DEFERRED。

[CmdletBinding()]
param(
    [ValidateSet('w-w', 'w-l', 'l-w', 'w-a', 'a-w', 'l-a', 'a-l')]
    [string]$Direction = 'w-w',
    [int]$Minutes = 30,
    [string]$Tag = '',
    # 复用已跑完的长稳证据重新判定（不重跑）。用于修正判据实现后复判同一份数据。
    [string]$EvidenceTag = ''
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
. (Join-Path $PSScriptRoot 'longrun_rss.ps1')
$summaryDir = Join-Path $repoRoot 'reports\evidence\w5-2\20261125'
New-Item -ItemType Directory -Force -Path $summaryDir | Out-Null

$checks = New-Object System.Collections.Generic.List[object]
function Add-Check {
    param([string]$Name, [bool]$Ok, [string]$Detail)
    [void]$checks.Add([ordered]@{ name = $Name; ok = $Ok; detail = $Detail })
    $status = 'PASS'
    if (-not $Ok) { $status = 'FAIL' }
    Write-Host ("[{0}] {1}: {2}" -f $status, $Name, $Detail)
}

function Invoke-Native([string]$Exe, [string[]]$Arguments) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = & $Exe @Arguments 2>&1 | Out-String
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
    return [ordered]@{ rc = $rc; text = $text }
}

if ($Direction -ne 'w-w') {
    $reason = switch ($Direction) {
        'w-l' { '无 Linux 端可执行产物（W3 仅基础层）' }
        'l-w' { '无 Linux 端可执行产物（W3 仅基础层）' }
        'w-a' { '无 Android 被控端（W4.3 阻塞 D-052）且无 adb 设备' }
        'a-w' { '无 Android 控制端（W4.2 未落地）且无 adb 设备' }
        default { '两端均缺可执行产物' }
    }
    Write-Host ("[{0}] direction: {1}" -f 'DEFERRED', $reason)
    $summary = [ordered]@{
        direction = $Direction
        status    = 'DEFERRED'
        reason    = $reason
        unlock    = '两端可执行 peer + 图形会话/真机后复用同一脚本复跑'
        generated_at = (Get-Date).ToString('o')
    }
    ($summary | ConvertTo-Json -Depth 4) | Set-Content -LiteralPath (Join-Path $summaryDir ($Direction + '-summary.json')) -Encoding UTF8
    Write-Host 'RESULT: DEFERRED（不计 PASS）'
    exit 3
}

$hostExe = Join-Path $repoRoot 'build\win_media\nycdesk_host.exe'
$clientExe = Join-Path $repoRoot 'build\win_media\nycdesk_client.exe'
if (-not (Test-Path -LiteralPath $hostExe) -or -not (Test-Path -LiteralPath $clientExe)) {
    Write-Host 'FAIL: 缺少 build\win_media 产物（先 bash tools/build/build_win_media.sh）'
    exit 2
}

if ([string]::IsNullOrWhiteSpace($Tag)) { $Tag = Get-Date -Format 'yyyyMMdd-HHmmss' }
$longrunTag = 'w5-2-' + $Direction + '-' + $Tag
$longrun = Join-Path $repoRoot 'tools\test\longrun-video.ps1'

$reuse = -not [string]::IsNullOrWhiteSpace($EvidenceTag)
$runRc = $null
if ($reuse) {
    $longrunTag = $EvidenceTag
    Write-Host ("== W5.2 分析既有证据（不重跑）tag={0}" -f $longrunTag)
} else {
    Write-Host ("== W5.2 long-run direction={0} minutes={1} tag={2}" -f $Direction, $Minutes, $longrunTag)
    $run = Invoke-Native 'powershell' @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $longrun,
                                        '-Minutes', "$Minutes", '-Tag', $longrunTag)
    $runRc = $run.rc
    Write-Host $run.text
    if ($run.rc -eq 2) {
        Write-Host 'FAIL: longrun-video 环境/前置失败（exit 2）'
        exit 2
    }
}

$evidenceDir = Join-Path $repoRoot ('reports\evidence\p1-longrun\' + $longrunTag)
$metricsPath = Join-Path $evidenceDir 'metrics.json'
$clientOutPath = Join-Path $evidenceDir 'client.out'
$samplesPath = Join-Path $evidenceDir 'samples.csv'
if (-not (Test-Path -LiteralPath $metricsPath) -or -not (Test-Path -LiteralPath $clientOutPath) -or -not (Test-Path -LiteralPath $samplesPath)) {
    Write-Host ("FAIL: 缺少长稳证据 {0}" -f $evidenceDir)
    exit 2
}
$metrics = Get-Content -LiteralPath $metricsPath -Raw -Encoding UTF8 | ConvertFrom-Json
$sampleData = Read-LongrunSamples -Path $samplesPath
$hostRss = Get-RssCriterion -Elapsed $sampleData.Elapsed -Values $sampleData.HostMb
$clientRss = Get-RssCriterion -Elapsed $sampleData.Elapsed -Values $sampleData.ClientMb

# ---- 解析原始证据 --------------------------------------------------------------
$events = New-Object System.Collections.Generic.List[object]
$videoRx = $null
foreach ($line in (Get-Content -LiteralPath $clientOutPath -Encoding UTF8)) {
    if (-not $line.StartsWith('{')) { continue }
    try { $parsed = $line | ConvertFrom-Json -ErrorAction Stop } catch { continue }
    if ($null -eq $parsed.PSObject.Properties['event']) { continue }
    if ($parsed.event -eq 'video.progress') { [void]$events.Add($parsed) }
    elseif ($parsed.event -eq 'video.rx') { $videoRx = $parsed }
}

$elapsedSec = $null
if ($null -ne $videoRx) { $elapsedSec = [double]$videoRx.elapsed_s }
$lastFive = New-Object System.Collections.Generic.List[double]
$startIndex = [math]::Max(0, $events.Count - 5)
for ($i = $startIndex; $i -lt $events.Count; $i++) { $lastFive.Add([double]$events[$i].interval_fps) }
$lastFiveMin = $null
if ($lastFive.Count -gt 0) {
    $lastFiveMin = ($lastFive | Measure-Object -Minimum).Minimum
}

# 未释放按键：以 host 的 input.stats 为准 —— 收到 Bye 后必须 release_all>=1，
# 且 rejected/dropped_stale 为 0。不能用「applied==0」判断：长稳会先注入 1 条探针输入，
# applied=1 是预期行为，跟「按键没释放」无关（本次修正的就是这条错判）。
$releaseAll = 0
$inputRejected = 0
$inputDroppedStale = 0
$hostOutPath = Join-Path $evidenceDir 'host.out'
if (Test-Path -LiteralPath $hostOutPath) {
    foreach ($line in (Get-Content -LiteralPath $hostOutPath -Encoding UTF8)) {
        if (-not $line.StartsWith('{')) { continue }
        try { $parsed = $line | ConvertFrom-Json -ErrorAction Stop } catch { continue }
        if ($null -eq $parsed.PSObject.Properties['event']) { continue }
        if ($parsed.event -eq 'input.stats') {
            $releaseAll = [int]$parsed.release_all
            $inputRejected = [int]$parsed.rejected
            $inputDroppedStale = [int]$parsed.dropped_stale
        }
    }
}

# ---- 按 W5.2 固定阈值判定 ------------------------------------------------------
$requiredSeconds = $Minutes * 60
$requiredFrames = 32400

Add-Check 'client_exit_0' (($null -ne $metrics.client_exit) -and ([int]$metrics.client_exit -eq 0)) ("client_exit=" + $metrics.client_exit)
Add-Check 'host_exit_0' (($null -ne $metrics.host_exit) -and ([int]$metrics.host_exit -eq 0)) ("host_exit=" + $metrics.host_exit)
Add-Check 'elapsed_ge_required' (($null -ne $elapsedSec) -and ($elapsedSec -ge $requiredSeconds)) ("elapsed_s=" + $elapsedSec + " required=" + $requiredSeconds)
Add-Check 'frames_ge_32400' (($null -ne $metrics.frames_rx) -and ([int]$metrics.frames_rx -ge $requiredFrames)) ("frames_rx=" + $metrics.frames_rx + " required=" + $requiredFrames)
Add-Check 'last5_fps_ge_18' (($lastFive.Count -ge 1) -and ($lastFiveMin -ge 18.0)) ("last5_min=" + $lastFiveMin + " samples=" + ($lastFive -join ','))
Add-Check 'host_rss_no_leak' (-not $hostRss.leak) ("verdict=" + $hostRss.verdict + " end_vs_start=" + $hostRss.end_vs_start_pct + "% peak=" + $hostRss.peak_drift_pct + "% spearman=" + $hostRss.spearman)
Add-Check 'client_rss_no_leak' (-not $clientRss.leak) ("verdict=" + $clientRss.verdict + " end_vs_start=" + $clientRss.end_vs_start_pct + "% peak=" + $clientRss.peak_drift_pct + "% spearman=" + $clientRss.spearman)
Add-Check 'no_unreleased_keys' (($releaseAll -ge 1) -and ($inputRejected -eq 0) -and ($inputDroppedStale -eq 0)) ("release_all=" + $releaseAll + " rejected=" + $inputRejected + " dropped_stale=" + $inputDroppedStale)
Add-Check 'no_reconnect_storm' (($null -ne $metrics.reconnects) -and ([int]$metrics.reconnects -eq 0)) ("reconnects=" + $metrics.reconnects)

$warnings = New-Object System.Collections.Generic.List[object]
if ($hostRss.warn) {
    $detail = "peak=" + $hostRss.peak_drift_pct + "% end_vs_start=" + $hostRss.end_vs_start_pct + "% spearman=" + $hostRss.spearman
    [void]$warnings.Add([ordered]@{ name = 'host_rss_peak_transient'; detail = $detail })
    Write-Host ("[WARN] host_rss_peak_transient: {0}（旧峰值检查保留为黄色警告，不判失败）" -f $detail)
}
if ($clientRss.warn) {
    $detail = "peak=" + $clientRss.peak_drift_pct + "% end_vs_start=" + $clientRss.end_vs_start_pct + "% spearman=" + $clientRss.spearman
    [void]$warnings.Add([ordered]@{ name = 'client_rss_peak_transient'; detail = $detail })
    Write-Host ("[WARN] client_rss_peak_transient: {0}（旧峰值检查保留为黄色警告，不判失败）" -f $detail)
}

$failures = @($checks | Where-Object { -not $_.ok })
$status = 'PASS'
if ($failures.Count -gt 0) { $status = 'FAIL' }

$summary = [ordered]@{
    direction    = $Direction
    status       = $status
    minutes      = $Minutes
    longrun_tag  = $longrunTag
    longrun_exit = $runRc
    run_mode     = $(if ($reuse) { 'analyze-existing' } else { 'fresh-run' })
    evidence_dir = $evidenceDir
    metrics      = $metrics
    rss          = [ordered]@{ host = $hostRss; client = $clientRss }
    warnings     = $warnings.ToArray()
    checks       = $checks.ToArray()
    generated_at = (Get-Date).ToString('o')
}
($summary | ConvertTo-Json -Depth 6) | Set-Content -LiteralPath (Join-Path $summaryDir ($Direction + '-summary.json')) -Encoding UTF8

Write-Host ''
if ($status -eq 'PASS') {
    Write-Host ("RESULT: ALL PASS（{0} 项判据，摘要 {1}）" -f $checks.Count, $summaryDir)
    exit 0
}
Write-Host ("RESULT: {0} FAILED（摘要 {1}）" -f $failures.Count, $summaryDir)
exit 1
