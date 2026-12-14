<#
.SYNOPSIS
  按「窗口像素」判定一个窗口到底有没有内容（NYCD-262）。

.DESCRIPTION
  判据是像素，不是「进程在」：从屏幕 DC 用 CopyFromScreen 抓窗口客户区，统计 mean / stddev / non_black /
  唯一色数 / 主色占比 / 近白近黑占比，输出 JSON + PNG。

  为什么必须从屏幕抓：Flutter Windows 的内容经 ANGLE→D3D11→DWM 呈现。内容没进 DWM 时，
  窗口自己的 DC 和 PrintWindow 都读不到东西，而屏幕上有（或同样空白）才是用户看到的那层。
  NYCD-243 实测同一块白窗上 PrintWindow(0) 黑、PrintWindow(2) 白、窗口 DC BitBlt 白、
  屏幕 BitBlt 白；这四条腿的差别本身就是归因材料，所以 -PrintWindow 会把第二条腿一起记下。

  判定阈值与 runner 的 C++ 判据同口径（win32interop.ps1 里只有一份实现，见 tools/diag/README.md）。

.EXAMPLE
  ./window_pixel_probe.ps1 -Title 'flutter_min' -OutDir ~/.capy/work/NYCD-262/probe

.EXAMPLE
  ./window_pixel_probe.ps1 -Hwnd 123456 -PrintWindow -JsonOnly
#>
[CmdletBinding()]
param(
  [string]$Title,
  [string]$ProcessName,
  [int]$Hwnd = 0,
  [string]$OutDir = "$env:USERPROFILE\.capy\work\window-probe",
  [int]$Step = 0,
  [switch]$PrintWindow,
  [switch]$JsonOnly
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
. "$PSScriptRoot/win32interop.ps1"

$owner = $null
$winInfo = $null
if ($Hwnd -ne 0) {
  $handle = [IntPtr]$Hwnd
  $winPid = [uint32]0
  [void][NycDesk.Win32]::GetWindowThreadProcessId($handle, [ref]$winPid)
  $owner = Get-Process -Id $winPid -ErrorAction SilentlyContinue
  $winInfo = [NycDesk.Win32]::WindowsOf($winPid) | Where-Object { $_.hwnd -eq $handle } | Select-Object -First 1
} else {
  $candidates = if ($ProcessName) { @(Get-Process -Name $ProcessName -ErrorAction SilentlyContinue) } else { @(Get-Process) }
  foreach ($proc in $candidates) {
    $win = Find-AppWindow -ProcessId $proc.Id -Title $Title
    if ($null -ne $win) { $owner = $proc; $winInfo = $win; $handle = $win.hwnd; break }
  }
  if ($null -eq $owner) { throw "window not found: Title='$Title' ProcessName='$ProcessName'" }
}

$fields = Get-WindowFields $handle
if ($fields.rect.width -lt 8 -or $fields.rect.height -lt 8) {
  throw "client area too small ($($fields.rect.width)x$($fields.rect.height)), cannot judge"
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$legs = @(Measure-WindowPixels -Hwnd $handle -OutDir $OutDir -Tag 'probe' -Step $Step -PrintWindow:$PrintWindow)
$primary = $legs[0]
$kind = $primary.verdict

$result = [ordered]@{
  schema      = 'nycdesk/window-pixel-probe@1'
  captured_at = (Get-Date).ToString('o')
  title       = if ($winInfo) { $winInfo.title } else { $null }
  process     = if ($owner) { $owner.ProcessName } else { $null }
  pid         = if ($owner) { $owner.Id } else { $null }
  hwnd        = $handle.ToInt64()
  client_rect = [ordered]@{ x = $fields.rect.x; y = $fields.rect.y; width = $fields.rect.width; height = $fields.rect.height }
  visible     = $fields.visible
  iconic      = $fields.iconic
  dwm_cloaked = $fields.cloaked
  foreground  = $fields.foreground
  at_center   = $fields.at_center
  occluded    = $fields.occluded
  verdict     = $kind
  blank       = ($kind -ne 'content')
  legs        = @($legs | ForEach-Object {
      [ordered]@{
        leg             = $_.leg
        png             = $_.png
        step            = $_.stats.step
        sampled         = $_.stats.sampled
        mean            = [math]::Round($_.stats.mean, 3)
        stddev          = [math]::Round($_.stats.stddev, 3)
        non_black       = [math]::Round($_.stats.non_black, 6)
        unique_colors   = $_.stats.unique_colors
        dominant_argb   = ('0x{0:X8}' -f $_.stats.dominant_argb)
        dominant_frac   = [math]::Round($_.stats.dominant_frac, 6)
        near_white      = $_.stats.near_white
        near_black      = $_.stats.near_black
        verdict         = $_.verdict
      }
    })
}

$jsonPath = Join-Path $OutDir 'window_pixel_probe.json'
($result | ConvertTo-Json -Depth 8) | Set-Content -Path $jsonPath -Encoding UTF8

if ($JsonOnly) {
  $result | ConvertTo-Json -Depth 8
  return
}

Write-Output ("window_pixel_probe hwnd={0} rect={1}x{2} verdict={3} blank={4} occluded={5} visible={6} iconic={7} cloaked={8}" -f `
    $handle.ToInt64(), $fields.rect.width, $fields.rect.height, $kind, $result.blank, $fields.occluded, `
    $fields.visible, $fields.iconic, $fields.cloaked)
foreach ($leg in $result.legs) {
  Write-Output ("  [{0}] verdict={1} mean={2} stddev={3} non_black={4} unique={5} dominant={6}@{7} png={8}" -f `
      $leg.leg, $leg.verdict, $leg.mean, $leg.stddev, $leg.non_black, $leg.unique_colors, $leg.dominant_argb, `
      $leg.dominant_frac, $leg.png)
}
Write-Output ("  json={0}" -f $jsonPath)
