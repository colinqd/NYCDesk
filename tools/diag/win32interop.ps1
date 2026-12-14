<#
.SYNOPSIS
  tools/diag 三个脚本共用的 Win32 / 像素 / DisplayConfig 互操作层（dot-source 使用）。

.DESCRIPTION
  `display_topology.ps1`、`window_pixel_probe.ps1`、`flutter_blank_bench.ps1` 都要：
  枚举窗口、取客户区、抓屏统计像素、查询显示拓扑。这三样本该只有一份实现，
  否则「实验台判据」和「实验台采样」会各漂一份（NYCD-262 报告里的判据必须可复现）。

  判据（与 runner 里的 C++ 同口径，见 tools/diag/README.md）：
    near_white  : 三通道均 >= 250
    near_black  : 三通道均 <= 5
    blank       : near_white_frac >= 0.995 或 near_black_frac >= 0.995
                  或 dominant_frac >= 0.999 且 unique_colors <= 2
  单色即空白。全白、全黑、整块深红（提示条盖满）都是「没有内容」。

  用法： . "$PSScriptRoot/win32interop.ps1"
#>

if (-not ('NycDesk.Win32' -as [type])) {
  Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Text;

namespace NycDesk {
  [StructLayout(LayoutKind.Sequential)]
  public struct RECT { public int left, top, right, bottom; }

  [StructLayout(LayoutKind.Sequential)]
  public struct POINT { public int x, y; }

  public struct WinInfo {
    public IntPtr hwnd;
    public IntPtr parent;
    public uint pid;
    public string className;
    public string title;
    public bool visible;
    public bool iconic;
    public int left, top, right, bottom;
    public int clientWidth, clientHeight;
    public uint style;
    public uint exStyle;
    public int area { get { return (right - left) * (bottom - top); } }
  }

  public struct Stats {
    public int width, height, sampled, step;
    public double mean, stddev, non_black;
    public int unique_colors;
    public uint dominant_argb;
    public double dominant_frac;
    public int near_white, near_black;
  }

  public static class PixelStats {
    // 判据阈值：与 native/common/include/nycdesk/common/window_region_verdict.hpp 逐字对应。
    // 两份值必须一样，否则「实验台说空白、产品说有内容」这种事只在现场才暴露。
    // 窗口首帧判据（render_fallback.hpp 的 JudgeWindowFrame）：整块没有纹理就是空白。
    // 不再过亮度门槛 —— 视频帧那道 250 的门槛会把 #FEF7FF（luma≈250）的空白窗判成有内容。
    public const double WindowUniformStddev = 1.5;
    public const double NoNonBlackRatio = 0.002;
    public const int NonBlackLumaThreshold = 16;   // luma <= 16 算黑（limited range 黑电平）

    /// 逐点采样：默认每 max(1, min(w,h)/256) 个像素取一点。
    public static int AutoStep(int w, int h) {
      int m = Math.Min(w, h);
      int s = m / 256;
      return s < 1 ? 1 : s;
    }

    // luma 权重与 native/common/src/media/luma.hpp 一致：Y = (77R + 150G + 29B) >> 8。
    public static int Luma(int b, int g, int r) {
      return (77 * r + 150 * g + 29 * b) >> 8;
    }

    public static Stats Measure(Bitmap bmp, int step) {
      Stats st = new Stats();
      st.width = bmp.Width; st.height = bmp.Height;
      if (step < 1) step = 1;
      st.step = step;
      Rectangle rect = new Rectangle(0, 0, bmp.Width, bmp.Height);
      BitmapData data = bmp.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
      try {
        int stride = data.Stride;
        byte[] row = new byte[Math.Abs(stride)];
        Dictionary<uint, int> hist = new Dictionary<uint, int>();
        long sum = 0, sum_sq = 0;
        int n = 0, nonBlack = 0, nearWhite = 0, nearBlack = 0;
        IntPtr baseAddr = data.Scan0;
        for (int y = 0; y < bmp.Height; y += step) {
          Marshal.Copy(new IntPtr(baseAddr.ToInt64() + (long)y * stride), row, 0, row.Length);
          for (int x = 0; x < bmp.Width; x += step) {
            int i = x * 4;
            int b = row[i], g = row[i + 1], r = row[i + 2];   // Format32bppArgb 小端：B,G,R,A
            int luma = Luma(b, g, r);
            sum += luma;
            sum_sq += (long)luma * luma;
            if (luma > NonBlackLumaThreshold) nonBlack++;
            int mn = Math.Min(r, Math.Min(g, b));
            int mx = Math.Max(r, Math.Max(g, b));
            if (mn >= 250) nearWhite++;
            if (mx <= 5) nearBlack++;
            uint key = ((uint)r << 16) | ((uint)g << 8) | (uint)b;
            int c;
            if (hist.TryGetValue(key, out c)) hist[key] = c + 1; else hist[key] = 1;
            n++;
          }
        }
        st.sampled = n;
        st.mean = n == 0 ? 0 : (double)sum / n;
        double variance = n == 0 ? 0 : (double)sum_sq / n - st.mean * st.mean;
        st.stddev = variance > 0 ? Math.Sqrt(variance) : 0;
        st.non_black = n == 0 ? 0 : (double)nonBlack / n;
        st.near_white = nearWhite;
        st.near_black = nearBlack;
        st.unique_colors = hist.Count;
        int best = 0; uint bestKey = 0;
        foreach (KeyValuePair<uint, int> kv in hist) { if (kv.Value > best) { best = kv.Value; bestKey = kv.Key; } }
        st.dominant_argb = 0xff000000u | bestKey;
        st.dominant_frac = n == 0 ? 1.0 : (double)best / n;
      } finally {
        bmp.UnlockBits(data);
      }
      return st;
    }

    /// 判据本体（ClassifyRegionSample 的移植）：返回 NoData / Blank / Content。
    public static string Verdict(Stats st) {
      if (st.sampled == 0) return "NoData";
      if (st.stddev < WindowUniformStddev) return "Blank";
      if (st.non_black <= NoNonBlackRatio) return "Blank";
      return "Content";
    }
  }

  public static class Win32 {
    public delegate bool EnumProc(IntPtr hwnd, IntPtr lparam);

    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr lparam);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, EnumProc cb, IntPtr lparam);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr hwnd, StringBuilder text, int max);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr hwnd, StringBuilder text, int max);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr hwnd, ref POINT pt);
    [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(POINT pt);
    [DllImport("user32.dll")] public static extern IntPtr GetAncestor(IntPtr hwnd, uint flags);
    [DllImport("user32.dll")] public static extern IntPtr GetParent(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern int GetWindowLongW(IntPtr hwnd, int index);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr hwnd, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern int ShowWindow(IntPtr hwnd, int cmd);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
    [DllImport("dwmapi.dll")] public static extern int DwmGetWindowAttribute(IntPtr hwnd, int attr, out int value, int size);
    [DllImport("dwmapi.dll")] public static extern int DwmFlush();

    public const int DWMWA_CLOAKED = 14;
    public const uint GA_ROOT = 2;
    public const int SW_SHOWNORMAL = 1;
    public const int SW_RESTORE = 9;

    static string TitleOf(IntPtr hwnd) {
      StringBuilder sb = new StringBuilder(512);
      GetWindowTextW(hwnd, sb, sb.Capacity);
      return sb.ToString();
    }

    static string ClassOf(IntPtr hwnd) {
      StringBuilder sb = new StringBuilder(256);
      GetClassNameW(hwnd, sb, sb.Capacity);
      return sb.ToString();
    }

    static WinInfo InfoOf(IntPtr hwnd, IntPtr parent) {
      WinInfo info = new WinInfo();
      info.hwnd = hwnd;
      info.parent = parent;
      info.className = ClassOf(hwnd);
      info.title = TitleOf(hwnd);
      info.visible = IsWindowVisible(hwnd);
      info.iconic = IsIconic(hwnd);
      RECT wr; GetWindowRect(hwnd, out wr);
      info.left = wr.left; info.top = wr.top; info.right = wr.right; info.bottom = wr.bottom;
      RECT cr; GetClientRect(hwnd, out cr);
      info.clientWidth = cr.right - cr.left; info.clientHeight = cr.bottom - cr.top;
      uint pid; GetWindowThreadProcessId(hwnd, out pid); info.pid = pid;
      info.style = (uint)GetWindowLongW(hwnd, -16);
      info.exStyle = (uint)GetWindowLongW(hwnd, -20);
      return info;
    }

    public static WinInfo[] TopLevelWindows() {
      List<WinInfo> list = new List<WinInfo>();
      EnumWindows(delegate(IntPtr hwnd, IntPtr lparam) {
        list.Add(InfoOf(hwnd, IntPtr.Zero));
        return true;
      }, IntPtr.Zero);
      return list.ToArray();
    }

    public static WinInfo[] ChildWindows(IntPtr parent) {
      List<WinInfo> list = new List<WinInfo>();
      EnumChildWindows(parent, delegate(IntPtr hwnd, IntPtr lparam) {
        list.Add(InfoOf(hwnd, parent));
        return true;
      }, IntPtr.Zero);
      return list.ToArray();
    }

    public static WinInfo[] WindowsOf(uint pid) {
      List<WinInfo> list = new List<WinInfo>();
      foreach (WinInfo info in TopLevelWindows()) {
        if (info.pid == pid) {
          list.Add(info);
          foreach (WinInfo child in ChildWindows(info.hwnd)) list.Add(child);
        }
      }
      return list.ToArray();
    }

    public static int Cloaked(IntPtr hwnd) {
      int v = 0;
      int hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, out v, sizeof(int));
      return hr == 0 ? v : -1;
    }
  }

  public static class DisplayConfig {
    [StructLayout(LayoutKind.Sequential)]
    public struct LUID { public uint LowPart; public int HighPart; }

    [StructLayout(LayoutKind.Sequential)]
    public struct RATIONAL { public uint Numerator; public uint Denominator; }

    [StructLayout(LayoutKind.Sequential)]
    public struct PATH_SOURCE_INFO { public LUID adapterId; public uint id; public uint modeInfoIdx; public uint statusFlags; }

    [StructLayout(LayoutKind.Sequential)]
    public struct PATH_TARGET_INFO {
      public LUID adapterId; public uint id; public uint modeInfoIdx;
      public uint outputTechnology; public uint rotation; public uint scaling;
      public RATIONAL refreshRate; public uint scanLineOrdering;
      public int targetAvailable; public uint statusFlags;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct PATH_INFO { public PATH_SOURCE_INFO sourceInfo; public PATH_TARGET_INFO targetInfo; public uint flags; }

    [StructLayout(LayoutKind.Sequential)]
    public struct REGION2D { public uint cx; public uint cy; }

    [StructLayout(LayoutKind.Sequential)]
    public struct SIGNAL_INFO {
      public ulong pixelRate; public RATIONAL hSync; public RATIONAL vSync;
      public REGION2D active; public REGION2D total; public uint videoStandard; public uint scanLineOrdering;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct TARGET_MODE { public SIGNAL_INFO info; }

    [StructLayout(LayoutKind.Sequential)]
    public struct SOURCE_MODE { public uint width; public uint height; public uint pixelFormat; public int x; public int y; }

    [StructLayout(LayoutKind.Explicit)]
    public struct MODE_UNION {
      [FieldOffset(0)] public TARGET_MODE target;
      [FieldOffset(0)] public SOURCE_MODE source;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct MODE_INFO { public uint infoType; public uint id; public LUID adapterId; public MODE_UNION mode; }

    [StructLayout(LayoutKind.Sequential)]
    public struct DEVICE_INFO_HEADER { public uint type; public uint size; public LUID adapterId; public uint id; }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct TARGET_DEVICE_NAME {
      public DEVICE_INFO_HEADER header;
      public uint flags;
      public uint outputTechnology;
      public ushort edidManufactureId;
      public ushort edidProductCodeId;
      public uint connectorInstance;
      [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string monitorFriendlyDeviceName;
      [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string monitorDevicePath;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct SOURCE_DEVICE_NAME {
      public DEVICE_INFO_HEADER header;
      [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string viewGdiDeviceName;
    }

    [DllImport("user32.dll")] public static extern int GetDisplayConfigBufferSizes(uint flags, out uint numPath, out uint numMode);
    [DllImport("user32.dll")] public static extern int QueryDisplayConfig(uint flags, ref uint numPath, [Out] PATH_INFO[] paths,
      ref uint numMode, [Out] MODE_INFO[] modes, IntPtr topologyId);
    [DllImport("user32.dll")] public static extern int DisplayConfigGetDeviceInfo(ref TARGET_DEVICE_NAME packet);
    [DllImport("user32.dll")] public static extern int DisplayConfigGetDeviceInfo(ref SOURCE_DEVICE_NAME packet);

    public const uint QDC_ALL_PATHS = 0x1;
    public const uint QDC_ONLY_ACTIVE_PATHS = 0x2;
    public const uint PATH_ACTIVE = 0x1;
    public const uint GET_TARGET_NAME = 2;
    public const uint GET_SOURCE_NAME = 1;

    public static string FriendlyName(LUID adapterId, uint targetId) {
      TARGET_DEVICE_NAME name = new TARGET_DEVICE_NAME();
      name.header.type = GET_TARGET_NAME;
      name.header.size = (uint)Marshal.SizeOf(typeof(TARGET_DEVICE_NAME));
      name.header.adapterId = adapterId;
      name.header.id = targetId;
      if (DisplayConfigGetDeviceInfo(ref name) != 0) return null;
      return name.monitorFriendlyDeviceName;
    }

    public static string SourceName(LUID adapterId, uint sourceId) {
      SOURCE_DEVICE_NAME name = new SOURCE_DEVICE_NAME();
      name.header.type = GET_SOURCE_NAME;
      name.header.size = (uint)Marshal.SizeOf(typeof(SOURCE_DEVICE_NAME));
      name.header.adapterId = adapterId;
      name.header.id = sourceId;
      if (DisplayConfigGetDeviceInfo(ref name) != 0) return null;
      return name.viewGdiDeviceName;
    }

    /// 查询路径；buffer 按 GetDisplayConfigBufferSizes 的结果加冗余，遇到
    /// ERROR_INSUFFICIENT_BUFFER(122) 重试 —— 取证与分配之间插拔显示器不该把一次取证
    /// 变成「枚举失败」。
    public static PATH_INFO[] Query(uint flags, out MODE_INFO[] modes, out uint pathCount, out int rc) {
      uint numPath = 0, numMode = 0;
      rc = GetDisplayConfigBufferSizes(flags, out numPath, out numMode);
      if (rc != 0) { modes = new MODE_INFO[0]; pathCount = 0; return new PATH_INFO[0]; }
      for (int attempt = 0; attempt < 3; ++attempt) {
        numPath = numPath + 8; numMode = numMode + 8;
        PATH_INFO[] paths = new PATH_INFO[numPath];
        modes = new MODE_INFO[numMode];
        uint p = numPath, m = numMode;
        rc = QueryDisplayConfig(flags, ref p, paths, ref m, modes, IntPtr.Zero);
        if (rc != 122) { pathCount = p; return paths; }
      }
      pathCount = 0; modes = new MODE_INFO[0];
      return new PATH_INFO[0];
    }
  }
}
'@ -ReferencedAssemblies System.Drawing, System.Windows.Forms
}

# ---- PowerShell 侧的薄封装（三个脚本共用，避免各写一份判定/抓屏） ----

function Get-ClientScreenRect {
  param([IntPtr]$Hwnd)
  $rc = New-Object NycDesk.RECT
  if (-not [NycDesk.Win32]::GetClientRect($Hwnd, [ref]$rc)) { throw "GetClientRect failed hwnd=$Hwnd" }
  $origin = New-Object NycDesk.POINT
  if (-not [NycDesk.Win32]::ClientToScreen($Hwnd, [ref]$origin)) { throw "ClientToScreen failed hwnd=$Hwnd" }
  return [pscustomobject]@{ x = $origin.x; y = $origin.y; width = $rc.right - $rc.left; height = $rc.bottom - $rc.top }
}

function Get-WindowFields {
  param([IntPtr]$Hwnd)
  $rect = Get-ClientScreenRect $Hwnd
  $center = New-Object NycDesk.POINT
  $center.x = $rect.x + [int]($rect.width / 2)
  $center.y = $rect.y + [int]($rect.height / 2)
  $atCenter = if ($rect.width -gt 0 -and $rect.height -gt 0) { [NycDesk.Win32]::WindowFromPoint($center) } else { [IntPtr]::Zero }
  $rootOurs = [NycDesk.Win32]::GetAncestor($Hwnd, [NycDesk.Win32]::GA_ROOT)
  $rootAt = if ($atCenter -ne [IntPtr]::Zero) { [NycDesk.Win32]::GetAncestor($atCenter, [NycDesk.Win32]::GA_ROOT) } else { [IntPtr]::Zero }
  return [pscustomobject]@{
    rect       = $rect
    visible    = [NycDesk.Win32]::IsWindowVisible($Hwnd)
    iconic     = [NycDesk.Win32]::IsIconic($Hwnd)
    cloaked    = [NycDesk.Win32]::Cloaked($Hwnd)
    foreground = ([NycDesk.Win32]::GetForegroundWindow()).ToInt64()
    at_center  = $atCenter.ToInt64()
    occluded   = (($atCenter -ne $Hwnd) -and ($rootAt -ne $rootOurs))
  }
}

<#
  抓一次窗口客户区并统计像素。返回 @{ leg; png; stats }。
  腿 1 = 屏幕（CopyFromScreen，用户眼睛看到的那一层，判据的主腿）；
  腿 2 = PrintWindow(PW_RENDERFULLCONTENT=2)：DWM 合成树里这块窗口有没有内容。
#>
function Measure-WindowPixels {
  param(
    [IntPtr]$Hwnd,
    [string]$OutDir,
    [string]$Tag = 'screen',
    [int]$Step = 0,
    [switch]$PrintWindow,
    [switch]$KeepBitmaps
  )
  $rect = Get-ClientScreenRect $Hwnd
  if ($rect.width -lt 8 -or $rect.height -lt 8) { throw "client area too small ($($rect.width)x$($rect.height)), cannot judge" }
  New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

  $results = New-Object System.Collections.ArrayList
  $size = New-Object System.Drawing.Size $rect.width, $rect.height

  $screenBmp = New-Object System.Drawing.Bitmap $rect.width, $rect.height
  $g = [System.Drawing.Graphics]::FromImage($screenBmp)
  try { $g.CopyFromScreen($rect.x, $rect.y, 0, 0, $size) } finally { $g.Dispose() }
  [void]$results.Add((Save-Measure -Bitmap $screenBmp -OutDir $OutDir -Tag ($Tag + '-screen') -Step $Step))
  $screenBmp.Dispose()

  if ($PrintWindow) {
    $pwBmp = New-Object System.Drawing.Bitmap $rect.width, $rect.height
    $pwGraphics = [System.Drawing.Graphics]::FromImage($pwBmp)
    $hdc = $pwGraphics.GetHdc()
    try { [void][NycDesk.Win32]::PrintWindow($Hwnd, $hdc, 2) } finally { $pwGraphics.ReleaseHdc($hdc); $pwGraphics.Dispose() }
    [void]$results.Add((Save-Measure -Bitmap $pwBmp -OutDir $OutDir -Tag ($Tag + '-printwindow_full') -Step $Step))
    $pwBmp.Dispose()
  }

  return $results
}

function Save-Measure {
  param(
    [System.Drawing.Bitmap]$Bitmap,
    [string]$OutDir,
    [string]$Tag,
    [int]$Step = 0
  )
  if ($Step -le 0) { $Step = [NycDesk.PixelStats]::AutoStep($Bitmap.Width, $Bitmap.Height) }
  $stats = [NycDesk.PixelStats]::Measure($Bitmap, $Step)
  $png = Join-Path $OutDir ($Tag + '.png')
  $Bitmap.Save($png, [System.Drawing.Imaging.ImageFormat]::Png)
  return [pscustomobject]@{
    leg    = $Tag
    png    = $png
    stats  = $stats
    verdict = [NycDesk.PixelStats]::Verdict($stats)
  }
}

<#
  枚举活动显示路径，按 native/common/include/nycdesk/common/display_topology.hpp 的同一套
  规则算 indirect_only。返回纯数据结构（可直接 ConvertTo-Json）。
#>
function Get-DisplayTopology {
  $modes = $null
  $count = [uint32]0
  $rc = 0
  $paths = [NycDesk.DisplayConfig]::Query([NycDesk.DisplayConfig]::QDC_ONLY_ACTIVE_PATHS, [ref]$modes, [ref]$count, [ref]$rc)

  $outputs = New-Object System.Collections.ArrayList
  for ($i = 0; $i -lt $count; $i++) {
    $path = $paths[$i]
    $tech = [long]$path.targetInfo.outputTechnology
    $friendly = [NycDesk.DisplayConfig]::FriendlyName($path.targetInfo.adapterId, $path.targetInfo.id)
    $source = [NycDesk.DisplayConfig]::SourceName($path.sourceInfo.adapterId, $path.sourceInfo.id)
    $idx = $path.sourceInfo.modeInfoIdx
    $w = 0; $h = 0; $x = 0; $y = 0
    if ($idx -lt $modes.Length -and ($modes[$idx].infoType -eq 1 -or $modes[$idx].infoType -eq 2)) {
      $w = $modes[$idx].mode.source.width
      $h = $modes[$idx].mode.source.height
      $x = $modes[$idx].mode.source.x
      $y = $modes[$idx].mode.source.y
    }
    $name = switch ($tech) {
      16 { 'indirect-wired' }
      17 { 'indirect-virtual' }
      2147483648 { 'internal' }
      0 { 'uninitialized' }
      4 { 'dvi' }
      5 { 'hdmi' }
      10 { 'displayport-external' }
      default { "other($tech)" }
    }
    [void]$outputs.Add([ordered]@{
        index           = $i
        active          = (($path.flags -band [NycDesk.DisplayConfig]::PATH_ACTIVE) -ne 0)
        friendly_name   = $(if ($friendly) { $friendly } else { 'unknown' })
        source_device   = $(if ($source) { $source } else { 'unknown' })
        technology      = $tech
        technology_name = $name
        indirect        = ($tech -eq 16 -or $tech -eq 17)
        width           = $w
        height          = $h
        x               = $x
        y               = $y
        refresh_hz      = $(if ($path.targetInfo.refreshRate.Denominator -ne 0) {
            [math]::Round($path.targetInfo.refreshRate.Numerator / $path.targetInfo.refreshRate.Denominator, 3)
          } else { 0 })
      })
  }

  $active = @($outputs | Where-Object { $_.active })
  $indirect = @($active | Where-Object { $_.indirect }).Count
  $direct = $active.Count - $indirect
  $dwm = @(Get-Process -Name dwm -ErrorAction SilentlyContinue)
  $screens = @([System.Windows.Forms.Screen]::AllScreens | ForEach-Object {
      [ordered]@{ device = $_.DeviceName; primary = $_.Primary; x = $_.Bounds.X; y = $_.Bounds.Y
        width = $_.Bounds.Width; height = $_.Bounds.Height }
    })

  return [ordered]@{
    schema        = 'nycdesk/display-topology@1'
    captured_at   = (Get-Date).ToString('o')
    query_rc      = $rc
    active_paths  = $active.Count
    indirect      = $indirect
    direct        = $direct
    indirect_only = ($active.Count -gt 0 -and $direct -eq 0)
    outputs       = @($outputs)
    session       = [ordered]@{
      session_id     = (Get-Process -Id $PID).SessionId
      remote_session = [System.Windows.Forms.SystemInformation]::TerminalServerSession
      dwm_running    = ($dwm.Count -gt 0)
      screens        = $screens
    }
    screen_size   = [ordered]@{
      width  = [NycDesk.Win32]::GetSystemMetrics(0)
      height = [NycDesk.Win32]::GetSystemMetrics(1)
    }
  }
}

<# 一行 ASCII 摘要（控制台是 CP936，中文只在 JSON 里）。 #>
function Format-TopologyLine {
  param($Topology)
  return ('[display_topology] indirect_only={0} active={1} indirect={2} direct={3} session={4} remote={5} dwm={6}' -f `
      ([int]$Topology.indirect_only), $Topology.active_paths, $Topology.indirect, $Topology.direct, `
      $Topology.session.session_id, ([int]$Topology.session.remote_session), $Topology.session.dwm_running)
}

<# 找某个进程的主窗口：优先「可见 + 面积最大」，否则退回面积最大的那个（隐藏窗口也要能取证）。 #>
function Find-AppWindow {
  param([int]$ProcessId, [string]$Title)
  $all = @([NycDesk.Win32]::WindowsOf([uint32]$ProcessId) | Where-Object { $_.parent -eq [IntPtr]::Zero })
  if ($all.Count -eq 0) { return $null }
  if ($Title) {
    $byTitle = @($all | Where-Object { $_.title -eq $Title -or $_.title -like $Title })
    if ($byTitle.Count -gt 0) { $all = $byTitle }
  }
  $visible = @($all | Where-Object { $_.visible })
  $pool = if ($visible.Count -gt 0) { $visible } else { $all }
  return ($pool | Sort-Object -Property area -Descending | Select-Object -First 1)
}
