# 长稳 RSS 判据（NYCD-414 follow-up）。
#
# 旧判据 (peak - first) / first < 5% 量的是「峰值相对首样本的瞬时涨幅」，会把 Windows
# 工作集 trim / 编码器重配造成的单点尖峰判成泄漏。三次 30 分钟证据（2026-11-25、
# p2-b5-30min、2026-12-25 fix-30min）里 host 峰值 5.64% / 2.61% / 6.79%，但末段均值
# 相对首段均值是 -16.10% / -17.08% / -14.17%，斜率与 Spearman 均为负 —— 不是泄漏。
#
# 新判据（Captain 2026-12-25 采纳）：
#   泄漏（FAIL）：末 5 分钟均值相对首 5 分钟均值 >= +5%，且单调增长
#                 （Spearman >= 0.5，或斜率 > 0 且非降步 >= 70%）；
#                 或峰值出现在最后 10% 且末样本仍 >= 首样本 * 1.05（来不及恢复）。
#   瞬时尖峰（WARN，不 FAIL）：峰值相对首样本 >= +5%，但末段未持续增长且不单调。
#   PASS：其余。
# 旧峰值检查保留为黄色警告（peak_drift_pct），不参与失败判定。阈值 5% 不变；变的只是「量什么」。

function Get-RssAverageRanks {
  param([double[]]$Values)
  $n = $Values.Count
  $ranks = New-Object double[] $n
  if ($n -eq 0) { return $ranks }
  $order = @(0..($n - 1) | Sort-Object { $Values[$_] })
  $i = 0
  while ($i -lt $n) {
    $j = $i
    while (($j + 1 -lt $n) -and ($Values[$order[$j + 1]] -eq $Values[$order[$i]])) { $j++ }
    $avg = (($i + $j) / 2.0) + 1.0
    for ($k = $i; $k -le $j; $k++) { $ranks[$order[$k]] = $avg }
    $i = $j + 1
  }
  return $ranks
}

function Get-RssCriterion {
  param(
    [double[]]$Elapsed,
    [double[]]$Values
  )
  $empty = [pscustomobject]@{
    available = $false
    leak = $false
    warn = $false
    verdict = 'unknown'
    reason = 'insufficient_samples'
    peak_drift_pct = $null
    end_drift_pct = $null
    end_vs_start_pct = $null
    start_mean_mb = $null
    end_mean_mb = $null
    slope_mb_per_min = $null
    spearman = $null
    nondec_pct = $null
    peak_elapsed_s = $null
    steady_samples = 0
  }
  if (($null -eq $Elapsed) -or ($null -eq $Values)) { return $empty }
  $n = [math]::Min($Elapsed.Count, $Values.Count)
  $pairs = New-Object System.Collections.Generic.List[object]
  for ($i = 0; $i -lt $n; $i++) {
    $e = [double]$Elapsed[$i]
    $v = [double]$Values[$i]
    if ([double]::IsNaN($e) -or [double]::IsNaN($v) -or ($v -le 0) -or ($e -lt 0)) { continue }
    $pairs.Add([pscustomobject]@{ Elapsed = $e; Value = $v })
  }
  if ($pairs.Count -lt 2) { return $empty }
  $steady = @($pairs | Where-Object { $_.Elapsed -ge 60 })
  if ($steady.Count -lt 2) { $steady = @($pairs | Where-Object { $_.Elapsed -ge 30 }) }
  if ($steady.Count -lt 2) { $steady = @($pairs) }
  if ($steady.Count -lt 2) { return $empty }

  $first = [double]$steady[0].Value
  $last = [double]$steady[$steady.Count - 1].Value
  $peak = $first
  $peakElapsed = [double]$steady[0].Elapsed
  foreach ($s in $steady) {
    if ([double]$s.Value -gt $peak) {
      $peak = [double]$s.Value
      $peakElapsed = [double]$s.Elapsed
    }
  }
  if ($first -le 0) { return $empty }
  $peakDrift = [math]::Round((($peak - $first) / $first) * 100.0, 2)
  $endDrift = [math]::Round((($last - $first) / $first) * 100.0, 2)

  $firstElapsed = [double]$steady[0].Elapsed
  $lastElapsed = [double]$steady[$steady.Count - 1].Elapsed
  $startEnd = $firstElapsed + 300.0
  $endStart = $lastElapsed - 300.0
  $startValues = @($steady | Where-Object { [double]$_.Elapsed -le $startEnd } | ForEach-Object { [double]$_.Value })
  $endValues = @($steady | Where-Object { [double]$_.Elapsed -ge $endStart } | ForEach-Object { [double]$_.Value })
  if (($startValues.Count -eq 0) -or ($endValues.Count -eq 0)) { return $empty }
  $startMean = ($startValues | Measure-Object -Average).Average
  $endMean = ($endValues | Measure-Object -Average).Average
  if ($startMean -le 0) { return $empty }
  $endVsStart = [math]::Round((($endMean - $startMean) / $startMean) * 100.0, 2)

  $count = $steady.Count
  $sumX = 0.0
  $sumY = 0.0
  for ($i = 0; $i -lt $count; $i++) {
    $sumX += ([double]$steady[$i].Elapsed - $firstElapsed) / 60.0
    $sumY += [double]$steady[$i].Value
  }
  $mx = $sumX / $count
  $my = $sumY / $count
  $num = 0.0
  $den = 0.0
  for ($i = 0; $i -lt $count; $i++) {
    $x = (([double]$steady[$i].Elapsed - $firstElapsed) / 60.0) - $mx
    $y = [double]$steady[$i].Value - $my
    $num += $x * $y
    $den += $x * $x
  }
  $slope = 0.0
  if ($den -gt 0) { $slope = $num / $den }

  $times = New-Object double[] $count
  $vals = New-Object double[] $count
  for ($i = 0; $i -lt $count; $i++) {
    $times[$i] = [double]$steady[$i].Elapsed
    $vals[$i] = [double]$steady[$i].Value
  }
  $rt = Get-RssAverageRanks -Values $times
  $rv = Get-RssAverageRanks -Values $vals
  $mrt = 0.0
  $mrv = 0.0
  for ($i = 0; $i -lt $count; $i++) {
    $mrt += $rt[$i]
    $mrv += $rv[$i]
  }
  $mrt = $mrt / $count
  $mrv = $mrv / $count
  $snum = 0.0
  $sdenT = 0.0
  $sdenV = 0.0
  for ($i = 0; $i -lt $count; $i++) {
    $a = $rt[$i] - $mrt
    $b = $rv[$i] - $mrv
    $snum += $a * $b
    $sdenT += $a * $a
    $sdenV += $b * $b
  }
  $spearman = 0.0
  if (($sdenT -gt 0) -and ($sdenV -gt 0)) { $spearman = $snum / [math]::Sqrt($sdenT * $sdenV) }

  $nondec = 0
  for ($i = 1; $i -lt $count; $i++) {
    if ([double]$steady[$i].Value -ge [double]$steady[$i - 1].Value) { $nondec++ }
  }
  $nondecPct = [math]::Round(100.0 * $nondec / ($count - 1), 0)

  $duration = $lastElapsed - $firstElapsed
  $leak = $false
  $warn = $false
  $verdict = 'pass'
  $reason = 'stable'
  if ($duration -lt 600) {
    # 短跑（<10 分钟）的 5 分钟首/末段重叠，无法判「持续增长」；只保留峰值警告。
    if ($peakDrift -ge 5.0) {
      $warn = $true
      $verdict = 'warn'
      $reason = 'short_run_peak'
    } else {
      $reason = 'short_run'
    }
  } else {
    $monotonic = ($spearman -ge 0.5) -or (($slope -gt 0) -and ($nondecPct -ge 70))
    $lastTenStart = $lastElapsed - 0.10 * $duration
    $latePeak = ($peakElapsed -ge $lastTenStart) -and ($last -ge ($first * 1.05))
    $sustained = ($endVsStart -ge 5.0) -and $monotonic
    $leak = $sustained -or $latePeak
    $warn = (-not $leak) -and ($peakDrift -ge 5.0)
    if ($leak) {
      $verdict = 'fail'
      if ($sustained) { $reason = 'sustained_growth_monotonic' } else { $reason = 'late_peak' }
    } elseif ($warn) {
      $verdict = 'warn'
      $reason = 'transient_peak'
    }
  }

  return [pscustomobject]@{
    available = $true
    leak = $leak
    warn = $warn
    verdict = $verdict
    reason = $reason
    peak_drift_pct = $peakDrift
    end_drift_pct = $endDrift
    end_vs_start_pct = $endVsStart
    start_mean_mb = [math]::Round($startMean, 2)
    end_mean_mb = [math]::Round($endMean, 2)
    slope_mb_per_min = [math]::Round($slope, 3)
    spearman = [math]::Round($spearman, 3)
    nondec_pct = $nondecPct
    peak_elapsed_s = $peakElapsed
    steady_samples = $count
  }
}

function Read-LongrunSamples {
  param([string]$Path)
  $elapsed = New-Object System.Collections.Generic.List[double]
  $hostMb = New-Object System.Collections.Generic.List[double]
  $clientMb = New-Object System.Collections.Generic.List[double]
  if (-not (Test-Path -LiteralPath $Path)) {
    return [pscustomobject]@{ Elapsed = [double[]]@(); HostMb = [double[]]@(); ClientMb = [double[]]@() }
  }
  foreach ($row in (Import-Csv -LiteralPath $Path)) {
    $e = 0.0
    $h = 0.0
    $c = 0.0
    if (-not [double]::TryParse([string]$row.elapsed_s, [ref]$e)) { continue }
    $elapsed.Add($e)
    if ([double]::TryParse([string]$row.host_ws_mb, [ref]$h)) { $hostMb.Add($h) } else { $hostMb.Add([double]::NaN) }
    if ([double]::TryParse([string]$row.client_ws_mb, [ref]$c)) { $clientMb.Add($c) } else { $clientMb.Add([double]::NaN) }
  }
  return [pscustomobject]@{ Elapsed = $elapsed.ToArray(); HostMb = $hostMb.ToArray(); ClientMb = $clientMb.ToArray() }
}

function Format-RssCriterion {
  param([string]$Name, $Criterion)
  if (-not $Criterion.available) {
    return ("{0}_rss verdict=unknown reason={1}" -f $Name, $Criterion.reason)
  }
  return ("{0}_rss peak={1}% end={2}% start_mean={3} end_mean={4} end_vs_start={5}% slope={6}MB/min spearman={7} nondec={8}% verdict={9} reason={10}" -f $Name, $Criterion.peak_drift_pct, $Criterion.end_drift_pct, $Criterion.start_mean_mb, $Criterion.end_mean_mb, $Criterion.end_vs_start_pct, $Criterion.slope_mb_per_min, $Criterion.spearman, $Criterion.nondec_pct, $Criterion.verdict, $Criterion.reason)
}
