<#
.SYNOPSIS
  记录当前显示拓扑与会话类型（NYCD-262 实验台的「切换前后」快照）。

.DESCRIPTION
  枚举 QDC_ONLY_ACTIVE_PATHS 的每一路输出：friendly name、outputTechnology、源分辨率、刷新率，
  并按 native/common/include/nycdesk/common/display_topology.hpp 的同一套规则算
  active/indirect/direct/indirect_only（16/17 算间接；indirect_only 还要求「有活动输出」）。
  同时记录 SessionId、是否 RDP（SM_REMOTESESSION）、dwm 是否在跑、Screen.AllScreens 的坐标 ——
  归因「窗口空白」时先把环境钉死，再谈我们的代码。

  互操作在 win32interop.ps1（判据只有一份）。

.EXAMPLE
  ./display_topology.ps1
  ./display_topology.ps1 -OutFile C:/Users/DHL/.capy/work/NYCD-262/evidence/topology-before.json
#>
[CmdletBinding()]
param(
  [string]$OutFile,
  [switch]$JsonOnly
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/win32interop.ps1"

$topology = Get-DisplayTopology

if ($OutFile) {
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutFile) | Out-Null
  ($topology | ConvertTo-Json -Depth 8) | Set-Content -Path $OutFile -Encoding UTF8
}

if ($JsonOnly) {
  $topology | ConvertTo-Json -Depth 8
  return
}

Write-Output (Format-TopologyLine $topology)
foreach ($o in $topology.outputs) {
  if (-not $o.active) { continue }
  Write-Output ("  [{0}] {1} {2}({3}) src={4} {5}x{6} at ({7},{8}) {9}Hz" -f `
      $o.index, $o.friendly_name, $o.technology_name, $o.technology, $o.source_device, `
      $o.width, $o.height, $o.x, $o.y, $o.refresh_hz)
}
foreach ($s in $topology.session.screens) {
  Write-Output ("  screen {0} primary={1} {2}x{3} at ({4},{5})" -f
      $s.device, $s.primary, $s.width, $s.height, $s.x, $s.y)
}
if ($OutFile) { Write-Output ("  json={0}" -f $OutFile) }
