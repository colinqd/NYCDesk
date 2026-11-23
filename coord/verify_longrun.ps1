<#
.SYNOPSIS
  coord/verify_longrun.ps1 - verifies a longrun-video evidence directory against
  coord/e6-protocol.md (D-017 waiver conditions included).

.DESCRIPTION
  Read-only. Parses samples.csv / client.out / host.out in the evidence dir and
  prints PASS/FAIL per condition. Exit 0 only when every condition passes.

  Conditions (E6 protocol):
    1 evidence files exist
    2 observed elapsed >= -MinElapsed (default 300 s for P1; 1800 for P2)
    3 received frames >= -MinFrames (default 8100 for P1; pass 48600 for P2)
    4 last 5 announced interval_fps >= -MinFps (default 20)
    5 host.out contains "video_tx frames=" (host left the session naturally)
    6 host RSS samples present in >= -MinRssCoverage of rows (default 0.95)
    7 optional -RunLog must contain "RESULT: ALL PASS"

.EXAMPLE
  powershell -NoProfile -File coord/verify_longrun.ps1 -Dir reports/evidence/p1-longrun/loopback-30min-b

.EXAMPLE
  powershell -NoProfile -File coord/verify_longrun.ps1 -Dir reports/evidence/p1-longrun/lan-30min -RunLog reports/evidence/p1-longrun/lan-30min/run.log
#>
param(
  [Parameter(Mandatory = $true)][string]$Dir,
  [string]$RunLog = '',
  [int]$MinElapsed = 300,
  [int]$MinFrames = 8100,
  [double]$MinFps = 20,
  [double]$MinRssCoverage = 0.95,
  [double]$MaxDrift = 5.0,
  [int]$MinTailSamples = 4
)

$ErrorActionPreference = 'Stop'
$script:failures = 0

function Check-Condition {
  param([string]$Name, [bool]$Ok, [string]$Detail)
  if ($Ok) {
    Write-Output ("PASS  {0,-22} {1}" -f $Name, $Detail)
  } else {
    Write-Output ("FAIL  {0,-22} {1}" -f $Name, $Detail)
    $script:failures++
  }
}

function Get-LastGroups {
  param([string[]]$Lines, [string]$Pattern, [int]$Take)
  $values = @()
  foreach ($line in $Lines) {
    $m = [regex]::Match($line, $Pattern)
    if ($m.Success) { $values += [double]::Parse($m.Groups[1].Value, [System.Globalization.CultureInfo]::InvariantCulture) }
  }
  if ($Take -gt 0 -and $values.Count -gt $Take) {
    $start = $values.Count - $Take
    return @($values[$start..($values.Count - 1)])
  }
  return @($values)
}

function Get-RssDrift {
  param([double[]]$Values)
  $clean = @($Values | Where-Object { $null -ne $_ -and $_ -gt 0 })
  if ($clean.Count -lt 2) { return $null }
  $first = $clean[0]
  $peak = ($clean | Measure-Object -Maximum).Maximum
  if ($first -le 0) { return $null }
  return [math]::Round((($peak - $first) / $first) * 100.0, 2)
}

$root = Split-Path -Parent $PSScriptRoot
if ([System.IO.Path]::IsPathRooted($Dir)) { $evidence = $Dir } else { $evidence = Join-Path $root $Dir }

Write-Output "== verify_longrun =="
Write-Output ("evidence_dir = {0}" -f $evidence)
Write-Output ("time         = {0}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
Write-Output ''

$samplesPath = Join-Path $evidence 'samples.csv'
$clientPath = Join-Path $evidence 'client.out'
$hostPath = Join-Path $evidence 'host.out'
$missing = @()
foreach ($p in @($samplesPath, $clientPath, $hostPath)) {
  if (-not (Test-Path $p)) { $missing += (Split-Path -Leaf $p) }
}
Check-Condition 'evidence_files' ($missing.Count -eq 0) ("missing=" + ($(if ($missing.Count) { $missing -join ',' } else { 'none' })))
if ($missing.Count -gt 0) {
  Write-Output ''
  Write-Output 'VERDICT: INVALID (missing evidence files)'
  exit 1
}

$clientLines = @(Get-Content -LiteralPath $clientPath -Encoding UTF8)
$hostLines = @(Get-Content -LiteralPath $hostPath -Encoding UTF8)
$samples = @(Import-Csv -LiteralPath $samplesPath)

# 2. elapsed
$elapsed = 0
if ($samples.Count -gt 0) {
  $elapsed = [int]([double]$samples[$samples.Count - 1].elapsed_s)
}
Check-Condition 'elapsed_s' ($elapsed -ge $MinElapsed) ("{0}s (min {1}s)" -f $elapsed, $MinElapsed)

# 3. frames
$frames = $null
$rx = Get-LastGroups -Lines $clientLines -Pattern 'video_rx frames=(\d+)' -Take 1
if ($rx.Count -gt 0) {
  $frames = [int]$rx[0]
} elseif ($samples.Count -gt 0) {
  $totals = @($samples | ForEach-Object { $_.frames_total } | Where-Object { $_ -ne '' -and $null -ne $_ } | ForEach-Object { [double]$_ })
  if ($totals.Count -gt 0) { $frames = [int](($totals | Measure-Object -Maximum).Maximum) }
}
Check-Condition 'frames_received' (($null -ne $frames) -and ($frames -ge $MinFrames)) ("{0} (min {1})" -f $(if ($null -ne $frames) { $frames } else { 'n/a' }), $MinFrames)

# 4. last 5 interval fps
$fps = Get-LastGroups -Lines $clientLines -Pattern 'interval_fps=([0-9.]+)' -Take 5
$fpsMin = $null
if ($fps.Count -gt 0) { $fpsMin = ($fps | Measure-Object -Minimum).Minimum }
Check-Condition 'tail_fps_ge' (($fps.Count -ge $MinTailSamples) -and ($fpsMin -ge $MinFps)) ("last5=" + ($fps -join ',') + " min=" + $(if ($null -ne $fpsMin) { $fpsMin } else { 'n/a' }))

# 5. host natural exit
$tx = ($hostLines -join "`n") -match 'video_tx frames='
Check-Condition 'host_video_tx' $tx 'host.out contains video_tx (natural exit)'

# 6. RSS coverage
$coverage = 0.0
if ($samples.Count -gt 0) {
  $withHost = @($samples | Where-Object { $_.host_ws_mb -ne '' -and $null -ne $_.host_ws_mb }).Count
  $coverage = [math]::Round($withHost / $samples.Count, 3)
}
Check-Condition 'host_rss_coverage' ($coverage -ge $MinRssCoverage) ("{0} (min {1})" -f $coverage, $MinRssCoverage)

# 7. RSS drift (< -MaxDrift percent), same formula as longrun-video.ps1: steady = elapsed >= 60
$steady = @($samples | Where-Object { [double]$_.elapsed_s -ge 60 })
$hostDrift = $null
$clientDrift = $null
if ($steady.Count -ge 2) {
  $hostDrift = Get-RssDrift -Values @($steady | ForEach-Object { if ($_.host_ws_mb -ne '' -and $null -ne $_.host_ws_mb) { [double]$_.host_ws_mb } })
  $clientDrift = Get-RssDrift -Values @($steady | ForEach-Object { if ($_.client_ws_mb -ne '' -and $null -ne $_.client_ws_mb) { [double]$_.client_ws_mb } })
}
Check-Condition 'host_rss_drift' (($null -ne $hostDrift) -and ($hostDrift -lt $MaxDrift)) ("{0}% (max {1}%)" -f $(if ($null -ne $hostDrift) { $hostDrift } else { 'n/a' }), $MaxDrift)
Check-Condition 'client_rss_drift' (($null -ne $clientDrift) -and ($clientDrift -lt $MaxDrift)) ("{0}% (max {1}%)" -f $(if ($null -ne $clientDrift) { $clientDrift } else { 'n/a' }), $MaxDrift)

# informational: capture failures reported by host stderr
$captureFailures = @($hostLines | Where-Object { $_ -match 'IoError|capture.*fail' }).Count
Write-Output ("INFO  capture_failures     {0} line(s) in host stderr (does not by itself fail E6; report it)" -f $captureFailures)

# 8. optional run.log
if ($RunLog -ne '') {
  $logPath = if ([System.IO.Path]::IsPathRooted($RunLog)) { $RunLog } else { Join-Path $root $RunLog }
  $ok = $false
  $detail = "missing: $logPath"
  if (Test-Path $logPath) {
    $text = Get-Content -LiteralPath $logPath -Raw -Encoding UTF8
    $passCount = ([regex]::Matches($text, '(?m)^PASS\s')).Count
    $ok = ($text -match 'RESULT:\s*ALL PASS') -and ($passCount -ge 12)
    $detail = "PASS lines=$passCount, RESULT ALL PASS=$($text -match 'RESULT:\s*ALL PASS')"
  }
  Check-Condition 'run_log' $ok $detail
}

# summary numbers for the report
$dropped = Get-LastGroups -Lines $clientLines -Pattern 'video_rx .*dropped=(\d+)' -Take 1
$reconnects = Get-LastGroups -Lines $clientLines -Pattern 'video_rx .*reconnects=(\d+)' -Take 1
Write-Output ''
Write-Output ("observed: elapsed={0}s frames={1} tail_fps_min={2} dropped={3} reconnects={4} host_rss_coverage={5}" -f `
  $elapsed, $(if ($null -ne $frames) { $frames } else { 'n/a' }), $(if ($null -ne $fpsMin) { $fpsMin } else { 'n/a' }), `
  $(if ($dropped.Count -gt 0) { $dropped[0] } else { 'n/a' }), $(if ($reconnects.Count -gt 0) { $reconnects[0] } else { 'n/a' }), $coverage)

Write-Output ''
if ($script:failures -eq 0) {
  Write-Output 'VERDICT: PASS (E6 conditions met)'
  exit 0
}
Write-Output ("VERDICT: FAIL ({0} condition(s) failed) - run is INVALID for E6" -f $script:failures)
exit 1
