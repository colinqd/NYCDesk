# 长稳 RSS 判据自测（NYCD-414 follow-up）。
#
# 用法：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun_rss_selftest.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun_rss_selftest.ps1 -EvidenceDir <dir>
#
# 合成用例钉住「泄漏 vs 瞬时尖峰」的边界；真实证据钉住三次 30 分钟运行（2026-11-25、
# p2-b5-30min、2026-12-25 fix-30min）的判定。退出码 0 = 全过；1 = 有断言失败。

param(
  [string]$EvidenceDir = ''
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'longrun_rss.ps1')

$script:failures = 0
function Assert-Rss {
  param([string]$Name, [bool]$Ok, [string]$Detail)
  if ($Ok) {
    Write-Host ("PASS  {0}  {1}" -f $Name, $Detail)
  } else {
    Write-Host ("FAIL  {0}  {1}" -f $Name, $Detail)
    $script:failures++
  }
}

function New-SyntheticSamples {
  param([scriptblock]$ValueAt)
  $elapsed = New-Object System.Collections.Generic.List[double]
  $values = New-Object System.Collections.Generic.List[double]
  for ($t = 0; $t -le 1800; $t += 30) {
    $elapsed.Add([double]$t)
    $values.Add([double](& $ValueAt $t))
  }
  return [pscustomobject]@{ Elapsed = $elapsed.ToArray(); Values = $values.ToArray() }
}

function Test-Synthetic {
  param([string]$Name, [scriptblock]$ValueAt, [string]$WantVerdict, [string]$WantReason)
  $s = New-SyntheticSamples -ValueAt $ValueAt
  $r = Get-RssCriterion -Elapsed $s.Elapsed -Values $s.Values
  $ok = ($r.verdict -eq $WantVerdict) -and ($r.reason -eq $WantReason)
  Assert-Rss $Name $ok (Format-RssCriterion -Name 'synthetic' -Criterion $r)
}

Test-Synthetic 'flat_is_pass' { param($t) 100.0 } 'pass' 'stable'
Test-Synthetic 'transient_peak_is_warn' { param($t) if ($t -eq 450) { 110.0 } else { 100.0 } } 'warn' 'transient_peak'
Test-Synthetic 'linear_growth_is_leak' { param($t) 100.0 + 20.0 * $t / 1800.0 } 'fail' 'sustained_growth_monotonic'
Test-Synthetic 'late_peak_is_leak' { param($t) if ($t -le 1620) { 100.0 } else { 100.0 + 10.0 * ($t - 1620) / 180.0 } } 'fail' 'late_peak'
Test-Synthetic 'step_growth_is_leak' { param($t) if ($t -lt 900) { 100.0 } else { 110.0 } } 'fail' 'sustained_growth_monotonic'
Test-Synthetic 'bounded_plateau_drop_is_warn' { param($t) if ($t -lt 300) { 100.0 } elseif ($t -lt 1680) { 106.0 } else { 98.0 } } 'warn' 'transient_peak'

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$tracked = @(
  @{ name = '2026-11-25'; dir = 'reports\evidence\p1-longrun\w5-2-w-w-20261125'; host = 'warn'; client = 'pass' },
  @{ name = 'p2-b5-30min'; dir = 'reports\evidence\p1-longrun\p2-b5-30min'; host = 'pass'; client = 'pass' }
)
foreach ($case in $tracked) {
  $path = Join-Path $repoRoot (Join-Path $case.dir 'samples.csv')
  $data = Read-LongrunSamples -Path $path
  $hostRss = Get-RssCriterion -Elapsed $data.Elapsed -Values $data.HostMb
  $clientRss = Get-RssCriterion -Elapsed $data.Elapsed -Values $data.ClientMb
  Assert-Rss ("{0}_host" -f $case.name) (($hostRss.verdict -eq $case.host) -and (-not $hostRss.leak)) (Format-RssCriterion -Name 'host' -Criterion $hostRss)
  Assert-Rss ("{0}_client" -f $case.name) (($clientRss.verdict -eq $case.client) -and (-not $clientRss.leak)) (Format-RssCriterion -Name 'client' -Criterion $clientRss)
}

if (-not [string]::IsNullOrWhiteSpace($EvidenceDir)) {
  $path = Join-Path $EvidenceDir 'samples.csv'
  $data = Read-LongrunSamples -Path $path
  $hostRss = Get-RssCriterion -Elapsed $data.Elapsed -Values $data.HostMb
  $clientRss = Get-RssCriterion -Elapsed $data.Elapsed -Values $data.ClientMb
  Assert-Rss 'evidence_host_no_leak' (-not $hostRss.leak) (Format-RssCriterion -Name 'host' -Criterion $hostRss)
  Assert-Rss 'evidence_client_no_leak' (-not $clientRss.leak) (Format-RssCriterion -Name 'client' -Criterion $clientRss)
}

Write-Host ''
if ($script:failures -eq 0) {
  Write-Host 'SELFTEST: ALL PASS'
  exit 0
}
Write-Host ("SELFTEST: {0} FAILED" -f $script:failures)
exit 1
