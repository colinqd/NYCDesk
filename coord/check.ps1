<#
.SYNOPSIS
  coord/check.ps1 - lead supervision snapshot (read-only except build/ test logs)

.DESCRIPTION
  Run at each checkpoint. Prints:
    1) protocol codegen drift (gen.py --check)
    2) files changed in the last N hours (excluding build/, __pycache__, .git)
    3) CTest suite list
    4) evidence dir freshness and size
    5) optional: BMP evidence recompute (-Evidence)

.EXAMPLE
  powershell -NoProfile -File coord/check.ps1 -Hours 2 -Evidence
#>
param(
  [int]$Hours = 2,
  [switch]$Evidence
)

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

Write-Output "# supervisor snapshot $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')  (window: last $Hours h)"

Write-Output "`n## 1 codegen drift"
$genOut = & python protocol/codegen/gen.py --check 2>&1
$genRc = $LASTEXITCODE
$genOut | ForEach-Object { "  $_" }
Write-Output "  gen_check_exit=$genRc"

Write-Output "`n## 2 changed files"
$since = (Get-Date).AddHours(-$Hours)
$files = @(
  Get-ChildItem -Recurse -File -Force -ErrorAction SilentlyContinue |
    Where-Object {
      $_.LastWriteTime -gt $since -and
      $_.FullName -notmatch '\\build\\' -and
      $_.FullName -notmatch '\\__pycache__\\' -and
      $_.FullName -notmatch '\\.git\\'
    } |
    Sort-Object LastWriteTime -Descending
)
foreach ($f in $files) {
  $rel = $f.FullName.Substring($root.Length).TrimStart('\')
  $area = ($rel -split '\\')[0]
  "{0:HH:mm:ss}  {1,-12} {2}" -f $f.LastWriteTime, $area, $rel
}
Write-Output "  total=$($files.Count)"

Write-Output "`n## 3 ctest suites"
if (Test-Path (Join-Path $root 'build/native/CTestTestfile.cmake')) {
  $ctestOut = & ctest --test-dir build/native -N 2>&1
  ($ctestOut | Select-String 'Total Tests') | ForEach-Object { "  " + $_.Line.Trim() }
} else {
  Write-Output '  build/native not configured'
}

Write-Output "`n## 4 evidence freshness"
Get-ChildItem reports/evidence -Directory -ErrorAction SilentlyContinue | ForEach-Object {
  $all = @(Get-ChildItem $_.FullName -Recurse -File -ErrorAction SilentlyContinue)
  if ($all.Count -gt 0) {
    $newest = $all | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    $sum = ($all | Measure-Object Length -Sum).Sum
    "  {0,-14} files={1,-3} size={2,7:N1}MB newest={3:yyyy-MM-dd HH:mm}" -f $_.Name, $all.Count, ($sum / 1MB), $newest.LastWriteTime
  }
}

if ($Evidence) {
  Write-Output "`n## 5 evidence recompute"
  & python coord/verify_evidence.py
  Write-Output "  verify_exit=$LASTEXITCODE"
}

Write-Output "`n# end of snapshot"
