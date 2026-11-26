#!/usr/bin/env python3
"""把 NYCDesk 桌面窗口定到指定客户区尺寸，并只截这个窗口（含标题栏）。

为什么不整屏截：测量脚本要在图里找纯色块，整屏截图会混进浏览器/编辑器的白色区域，
把「white 角块」测成别的窗口；而且方案要求记录客户区尺寸，整屏图上量不出来。

为什么用 -draw_mouse 0：gdigrab 默认把鼠标画进画面。光标是一个白色小方块，
会污染 white 角块检测（实测截图里就有一个游离白点）。

用法：
    python capture_window.py --out img/V-D-01.png [--client 1240x940] [--title nycdesk_desktop_ui]
"""
import argparse
import ctypes
import ctypes.wintypes
import subprocess
import sys
import time

FF = (r"C:\Users\DHL\AppData\Local\Microsoft\WinGet\Packages"
      r"\Gyan.FFmpeg_Microsoft.Winget.Source_8wekyb3d8bbwe"
      r"\ffmpeg-8.1.1-full_build\bin\ffmpeg.exe")

# 必须先声明 DPI 感知，否则 125%/150% 缩放下 GetWindowRect 报的是逻辑坐标，
# 截出来的区域会偏小、错位（本机 96 DPI，但换个机器就会踩到）。
try:
    ctypes.windll.shcore.SetProcessDpiAwareness(2)
except Exception:
    ctypes.windll.user32.SetProcessDPIAware()


class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]


def find_window(title: str = None, class_name: str = None, timeout_s: float = 20.0):
    """按标题或类名找顶层窗口。

    为什么要有类名这路：记事本的标题会随内容变（未保存时带 `*` 前缀，首行内容也进
    标题）。用精确标题匹配，窗口写过一次字之后就永久失配——V-A-05 里正是这样：
    text_rx len=6 明明到了 host，截图却抓不到记事本，一度被误判成"中文没注入"。
    """
    u = ctypes.windll.user32
    deadline = time.time() + timeout_s
    EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.wintypes.HWND, ctypes.wintypes.LPARAM)
    while time.time() < deadline:
        if class_name:
            hit = []

            def _cb(hwnd, _):
                if not u.IsWindowVisible(hwnd):
                    return True
                buf = ctypes.create_unicode_buffer(256)
                u.GetClassNameW(hwnd, buf, 256)
                if buf.value == class_name:
                    hit.append(hwnd)
                    return False
                return True

            u.EnumWindows(EnumProc(_cb), 0)
            if hit:
                return hit[0]
        else:
            hwnd = u.FindWindowW(None, title)
            if hwnd:
                return hwnd
        time.sleep(0.3)
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--title", default="nycdesk_desktop_ui")
    ap.add_argument("--class-name", default=None,
                    help="按窗口类名找（如 Notepad）。与 --title 二选一，优先类名")
    ap.add_argument("--client", default="1240x940", help="目标客户区尺寸 WxH；给 0x0 表示不改")
    a = ap.parse_args()

    u = ctypes.windll.user32
    hwnd = find_window(a.title, a.class_name)
    if not hwnd:
        print(f"ERROR 找不到窗口 title={a.title!r} class={a.class_name!r}", file=sys.stderr)
        return 2

    u.ShowWindow(hwnd, 9)          # SW_RESTORE：最小化状态直接截图会得到空白
    u.SetForegroundWindow(hwnd)
    time.sleep(0.5)

    tw, th = (int(v) for v in a.client.lower().split("x"))
    if tw > 0 and th > 0:
        wr, cr = RECT(), RECT()
        u.GetWindowRect(hwnd, ctypes.byref(wr))
        u.GetClientRect(hwnd, ctypes.byref(cr))
        # 非客户区（标题栏 + 边框）的厚度：外框尺寸 - 客户区尺寸
        dx = (wr.right - wr.left) - cr.right
        dy = (wr.bottom - wr.top) - cr.bottom
        x, y = max(0, wr.left), max(0, wr.top)
        u.MoveWindow(hwnd, x, y, tw + dx, th + dy, True)
        time.sleep(1.2)            # 等 Flutter 重排 + 纹理重新适配

    wr = RECT()
    u.GetWindowRect(hwnd, ctypes.byref(wr))
    cr = RECT()
    u.GetClientRect(hwnd, ctypes.byref(cr))
    x, y = wr.left, wr.top
    w, h = wr.right - wr.left, wr.bottom - wr.top

    cmd = [FF, "-hide_banner", "-loglevel", "error",
           "-f", "gdigrab", "-draw_mouse", "0",
           "-offset_x", str(x), "-offset_y", str(y),
           "-video_size", f"{w}x{h}", "-i", "desktop",
           "-frames:v", "1", "-y", a.out]
    subprocess.run(cmd, check=False)
    print(f"window_rect={x},{y} {w}x{h}  client={cr.right}x{cr.bottom}  out={a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
