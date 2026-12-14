<#
.SYNOPSIS
  Flutter Windows 窗口「有没有内容」的可重复实验台（NYCD-262）。

.DESCRIPTION
  一次运行 = 一个拓扑 × 一组启动环境变量：
    1. 记录切换前的显示拓扑（与产品同一套判据）；
    2. 用给定环境变量起 app（stdout/stderr 落盘，引擎日志全留）；
    3. 等窗口出现，必要时从最小化恢复，并临时置顶（记录是否被恢复过）；
    4. settle 秒后按窗口像素判定一次（屏幕腿为主腿，可加 PrintWindow 腿），
       若判为空白再等一个 poll 周期判一次 —— 用来区分「首帧还没来」和「永远不来」；
    5. 记录窗口树（样式/子窗口/cloaked）、GPU 控制器；
    6. 停进程、确认已退出，再记录切换后的拓扑。

  为什么必须临时置顶：屏幕腿读的是「用户看到的那层」。bench 自己是被调起的进程，
  SetForegroundWindow 会被前台锁挡住（实测抓到的是排在它前面的 IDE 窗口），
  于是拿别人的像素当证据。置顶用 HWND_TOPMOST，探完立刻还原，不需要前台权限。

  它是「先红后绿」里那条红的来源：修复前，同一命令在本机（只有虚拟显示器）上
  verdict=blank_white；修复后同一条命令要跑出 verdict=content。

.EXAMPLE
  ./flutter_blank_bench.ps1 -Exe C:/work/flutter_min.exe -Label t1-default -SettleSeconds 4

.EXAMPLE
  ./flutter_blank_bench.ps1 -Exe C:/work/nycdesk_desktop_ui.exe -Label t2-swiftshader `
      -SetEnv 'ANGLE_DEFAULT_PLATFORM=swiftshader' -SettleSeconds 4

.EXAMPLE
  # 多个变量用分号连起来（数组参数会被位置绑定拆走，别写成 -SetEnv a b）：
  ./flutter_blank_bench.ps1 -Exe C:/work/flutter_min.exe -Label t3-software `
      -SetEnv 'FLUTTER_ENGINE_SWITCHES=1;FLUTTER_ENGINE_SWITCH_1=enable-software-rendering'
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)][string]$Exe,
  [string]$Label = 'run',
  [string]$Title = '',
  # 环境变量用分号分隔的一个字符串传：KEY=VALUE;KEY2=VALUE2。
  # 用 [string[]] 会被 PowerShell 的位置参数绑定拆开（第二个值被塞给下一个参数），实测踩过。
  [string]$SetEnv = '',
  [int]$SettleSeconds = 4,
  [int]$PollSeconds = 5,
  [int]$WindowTimeoutSeconds = 20,
  [string]$OutDir = "$env:USERPROFILE\.capy\work\NYCD-262\evidence",
  [switch]$PrintWindow,
  [switch]$RecoverResize,
  [switch]$NoTopmost,
  [switch]$NoTopology
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
. "$PSScriptRoot/win32interop.ps1"

$runDir = Join-Path $OutDir $Label
New-Item -ItemType Directory -Force -Path $runDir | Out-Null
$stepLog = Join-Path $runDir 'steps.log'
Remove-Item $stepLog -ErrorAction SilentlyContinue
function Trace([string]$message) {
  $line = ('[{0}] {1}' -f (Get-Date).ToString('HH:mm:ss.fff'), $message)
  Add-Content -Path $stepLog -Value $line -Encoding UTF8
  Write-Verbose $line
}

$exePath = (Resolve-Path $Exe).Path
$exeDir = Split-Path -Parent $exePath
$exeName = [System.IO.Path]::GetFileNameWithoutExtension($exePath)

function Snapshot-Topology([string]$path) {
  if ($NoTopology) { return $null }
  $topo = Get-DisplayTopology
  ($topo | ConvertTo-Json -Depth 8) | Set-Content -Path $path -Encoding UTF8
  return $topo
}

Trace "start exe=$exePath label=$Label"
$topologyBefore = Snapshot-Topology (Join-Path $runDir 'topology-before.json')
Trace 'topology before recorded'

$setEnvList = @($SetEnv -split ';' | Where-Object { $_.Trim() -ne '' } | ForEach-Object { $_.Trim() })
$envSaved = @{}
foreach ($pair in $setEnvList) {
  $idx = $pair.IndexOf('=')
  if ($idx -lt 1) { throw "SetEnv expects KEY=VALUE, got '$pair'" }
  $key = $pair.Substring(0, $idx)
  $envSaved[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
  [Environment]::SetEnvironmentVariable($key, $pair.Substring($idx + 1), 'Process')
}

$outLog = Join-Path $runDir 'app-out.log'
$errLog = Join-Path $runDir 'app-err.log'

$startedAt = Get-Date
$proc = Start-Process -FilePath $exePath -WorkingDirectory $exeDir -PassThru `
  -RedirectStandardOutput $outLog -RedirectStandardError $errLog
Trace "started pid=$($proc.Id)"

$win = $null
$windowSeenAfterMs = -1
$restoredFromMinimized = $false
$probes = New-Object System.Collections.ArrayList
$probeError = $null
$alive = $false
$workingSetMb = 0

try {
  # Flutter 的窗口在首帧回调里才 Show()，所以「窗口一直不出现」本身就是结论，要记下来。
  $deadline = (Get-Date).AddSeconds($WindowTimeoutSeconds)
  while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 300
    $win = Find-AppWindow -ProcessId $proc.Id -Title $Title
    if ($null -ne $win) { break }
  }
  if ($win) { $windowSeenAfterMs = [int]((Get-Date) - $startedAt).TotalMilliseconds }
  Trace "window_seen_after_ms=$windowSeenAfterMs hwnd=$(if ($win) { $win.hwnd.ToInt64() } else { 0 })"

  if ($win) {
    if ($win.iconic) {
      [void][NycDesk.Win32]::ShowWindow($win.hwnd, [NycDesk.Win32]::SW_RESTORE)
      Start-Sleep -Milliseconds 500
      $restoredFromMinimized = $true
      Trace 'restored from minimized'
    }
    if (-not $NoTopmost) {
      # HWND_TOPMOST(-1) + NOMOVE/NOSIZE/NOACTIVATE，探完还原：屏幕腿必须先真的看到这块窗口。
      [void][NycDesk.Win32]::SetWindowPos($win.hwnd, [IntPtr](-1), 0, 0, 0, 0, 0x1 -bor 0x2 -bor 0x10)
      Trace 'window set topmost'
    }
    [void][NycDesk.Win32]::DwmFlush()

    Start-Sleep -Seconds $SettleSeconds
    [void][NycDesk.Win32]::DwmFlush()
    $probeDir = Join-Path $runDir 'probe'
    New-Item -ItemType Directory -Force -Path $probeDir | Out-Null
    try {
      $legs = @(Measure-WindowPixels -Hwnd $win.hwnd -OutDir $probeDir -Tag 'first' -PrintWindow:$PrintWindow)
      $primary = $legs[0]
      [void]$probes.Add([pscustomobject]@{
          round = 'first'; at_seconds = $SettleSeconds; verdict = $primary.verdict; legs = $legs
        })
      Trace ("probe first verdict={0} mean={1} stddev={2} non_black={3}" -f $primary.verdict, `
          [math]::Round($primary.stats.mean, 2), [math]::Round($primary.stats.stddev, 2), $primary.stats.non_black)

      # 反证「换了表面就好」：空白时把窗口改大 64px，view 会销毁并重建 EGL 表面/交换链。
      # 若这一步出画，修法就是「重建表面」，不需要换渲染后端 —— 这条实验决定修法方向。
      if ($primary.verdict -ne 'content' -and $RecoverResize) {
        $size = Get-ClientScreenRect $win.hwnd
        [void][NycDesk.Win32]::SetWindowPos($win.hwnd, [IntPtr](-1), 0, 0, $size.width + 64, $size.height + 64, 0x2 -bor 0x10)
        Start-Sleep -Milliseconds 1500
        [void][NycDesk.Win32]::DwmFlush()
        $legs3 = @(Measure-WindowPixels -Hwnd $win.hwnd -OutDir $probeDir -Tag 'resized' -PrintWindow:$PrintWindow)
        [void]$probes.Add([pscustomobject]@{
            round = 'resized'; at_seconds = ($SettleSeconds + 2); verdict = $legs3[0].verdict; legs = $legs3
          })
        Trace "probe resized verdict=$($legs3[0].verdict)"
      }

      if ($primary.verdict -ne 'content' -and $PollSeconds -gt 0) {
        Start-Sleep -Seconds $PollSeconds
        $legs2 = @(Measure-WindowPixels -Hwnd $win.hwnd -OutDir $probeDir -Tag 'later' -PrintWindow:$PrintWindow)
        [void]$probes.Add([pscustomobject]@{
            round = 'later'; at_seconds = ($SettleSeconds + $PollSeconds); verdict = $legs2[0].verdict; legs = $legs2
          })
        Trace "probe later verdict=$($legs2[0].verdict)"
      }
    } catch {
      $probeError = $_.Exception.Message
      Trace "probe failed: $probeError"
    }

    $tree = @([NycDesk.Win32]::WindowsOf([uint32]$proc.Id) | ForEach-Object {
        [ordered]@{
          hwnd = $_.hwnd.ToInt64(); parent = $_.parent.ToInt64(); class = $_.className
          title = $_.title; visible = $_.visible; iconic = $_.iconic
          rect = [ordered]@{ left = $_.left; top = $_.top; right = $_.right; bottom = $_.bottom }
          client = [ordered]@{ width = $_.clientWidth; height = $_.clientHeight }
          style = ('0x{0:X8}' -f $_.style); ex_style = ('0x{0:X8}' -f $_.exStyle)
          cloaked = [NycDesk.Win32]::Cloaked($_.hwnd)
        }
      })
    ($tree | ConvertTo-Json -Depth 6) | Set-Content -Path (Join-Path $runDir 'window-tree.json') -Encoding UTF8
    Trace "window tree recorded entries=$($tree.Count)"

    if (-not $NoTopmost -and $null -ne (Get-Process -Id $proc.Id -ErrorAction SilentlyContinue)) {
      [void][NycDesk.Win32]::SetWindowPos($win.hwnd, [IntPtr](-2), 0, 0, 0, 0, 0x1 -bor 0x2 -bor 0x10)
      Trace 'window topmost cleared'
    }
  } else {
    '[]' | Set-Content -Path (Join-Path $runDir 'window-tree.json') -Encoding UTF8
  }

  $appProc = Get-Process -Id $proc.Id -ErrorAction SilentlyContinue
  $alive = $null -ne $appProc
  if ($alive) { $workingSetMb = [int]($appProc.WorkingSet64 / 1MB) }
  Trace "alive=$alive working_set_mb=$workingSetMb"
} finally {
  if ($null -ne (Get-Process -Id $proc.Id -ErrorAction SilentlyContinue)) {
    Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
  }
  foreach ($key in $envSaved.Keys) { [Environment]::SetEnvironmentVariable($key, $envSaved[$key], 'Process') }
}

Start-Sleep -Milliseconds 400
$exited = $null -eq (Get-Process -Id $proc.Id -ErrorAction SilentlyContinue)
Trace "exited_after_stop=$exited"
$topologyAfter = Snapshot-Topology (Join-Path $runDir 'topology-after.json')

# 用 .NET 显式共享模式读：Start-Process 重定向出去的句柄在子进程死后仍可能被本进程持有，
# Get-Content -Tail 在这种文件上会空转不返回（实测把 bench 卡死两次）。
function Read-Tail([string]$path, [int]$lines = 40) {
  try {
    if (-not (Test-Path $path)) { return @() }
    $stream = [System.IO.File]::Open($path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
    try {
      $reader = New-Object System.IO.StreamReader($stream)
      $text = $reader.ReadToEnd()
      $reader.Dispose()
    } finally {
      $stream.Dispose()
    }
    $all = @($text -split "`r?`n")
    if ($all.Count -le $lines) { return $all }
    return @($all[($all.Count - $lines)..($all.Count - 1)])
  } catch {
    return @("<tail unavailable: $($_.Exception.Message)>")
  }
}

$result = [ordered]@{
  schema                  = 'nycdesk/flutter-blank-bench@1'
  label                   = $Label
  captured_at             = (Get-Date).ToString('o')
  exe                     = $exePath
  set_env                 = @($setEnvList)
  settle_seconds          = $SettleSeconds
  window_seen_after_ms    = $windowSeenAfterMs
  window_title            = if ($win) { $win.title } else { $null }
  window_hwnd             = if ($win) { $win.hwnd.ToInt64() } else { 0 }
  restored_from_minimized = $restoredFromMinimized
  probe_error             = $probeError
  probes                  = @($probes | ForEach-Object {
      [ordered]@{
        round = $_.round; at_seconds = $_.at_seconds; verdict = $_.verdict
        legs = @($_.legs | ForEach-Object {
            [ordered]@{
              leg = $_.leg; png = $_.png; verdict = $_.verdict
              mean = [math]::Round($_.stats.mean, 3)
              stddev = [math]::Round($_.stats.stddev, 3)
              non_black = [math]::Round($_.stats.non_black, 6)
              unique_colors = $_.stats.unique_colors
              dominant_argb = ('0x{0:X8}' -f $_.stats.dominant_argb)
              dominant_frac = [math]::Round($_.stats.dominant_frac, 6)
              near_white      = $_.stats.near_white
              near_black      = $_.stats.near_black
            }
          })
      }
    })
  alive_before_stop       = $alive
  working_set_mb          = $workingSetMb
  exited_after_stop       = $exited
  topology_before         = $topologyBefore
  topology_after          = $topologyAfter
}

($result | ConvertTo-Json -Depth 10) | Set-Content -Path (Join-Path $runDir 'bench-result.json') -Encoding UTF8
Trace 'bench-result written'

$result.app_stdout_tail = Read-Tail $outLog 60
Trace 'stdout tail read'
$result.app_stderr_tail = Read-Tail $errLog 60
Trace 'stderr tail read'
($result | ConvertTo-Json -Depth 10) | Set-Content -Path (Join-Path $runDir 'bench-result.json') -Encoding UTF8
Trace 'bench-result rewritten with tails'

$firstVerdict = if ($probes.Count -gt 0) { $probes[0].verdict } else { 'no_window' }
$finalVerdict = if ($probes.Count -gt 0) { $probes[$probes.Count - 1].verdict } else { 'no_window' }
$topoLine = if ($topologyBefore) { Format-TopologyLine $topologyBefore } else { '[display_topology] skipped' }
Write-Output ("[bench] label={0} exe={1} env={2}" -f $Label, $exeName, $(if ($setEnvList.Count -gt 0) { $setEnvList -join ' ' } else { '(default)' }))
Write-Output ("[bench] {0}" -f $topoLine)
Write-Output ("[bench] window_seen_after_ms={0} restored_from_minimized={1}" -f $windowSeenAfterMs, $restoredFromMinimized)
foreach ($p in $result.probes) {
  $leg = $p.legs[0]
  Write-Output ("[bench] probe round={0} t={1}s verdict={2} mean={3} stddev={4} non_black={5}" -f `
      $p.round, $p.at_seconds, $p.verdict, $leg.mean, $leg.stddev, $leg.non_black)
}
if ($probeError) { Write-Output ("[bench] probe_error={0}" -f $probeError) }
Write-Output ("[bench] result first={0} final={1} dir={2}" -f $firstVerdict, $finalVerdict, $runDir)
