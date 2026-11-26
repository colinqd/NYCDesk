#!/usr/bin/env python3
"""在 NYCDesk 桌面窗口内按客户区相对坐标点一下，用于切换 UI 档位（fit/fill/actual）。

为什么用真实鼠标事件而不是直接调 Dart 代码：视觉验收要证明「用户点得到、画面真的变」，
构造一个假的 mode 变量测得再准也不代表 UI 可用。所以走 SetCursorPos + mouse_event，
与被测程序收到的是同一条路径。

用法：
    python click_window.py --rel 760,35            # 点「铺满」按钮附近
    python click_window.py --rel 636,35 --shot-after img/V-D-05.png
"""
import argparse
import ctypes
import subprocess
import sys
import time

FF = (r"C:\Users\DHL\AppData\Local\Microsoft\WinGet\Packages"
      r"\Gyan.FFmpeg_Microsoft.Winget.Source_8wekyb3d8bbwe"
      r"\ffmpeg-8.1.1-full_build\bin\ffmpeg.exe")

try:
    ctypes.windll.shcore.SetProcessDpiAwareness(2)
except Exception:
    ctypes.windll.user32.SetProcessDPIAware()


class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]


class POINT(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--title", default="nycdesk_desktop_ui")
    ap.add_argument("--rel", required=True, help="客户区相对坐标 X,Y")
    ap.add_argument("--shot-after", default=None)
    a = ap.parse_args()

    u = ctypes.windll.user32
    hwnd = u.FindWindowW(None, a.title)
    if not hwnd:
        print("ERROR 找不到窗口", file=sys.stderr)
        return 2

    u.ShowWindow(hwnd, 9)
    u.SetForegroundWindow(hwnd)
    time.sleep(0.4)

    # 客户区左上角的屏幕坐标：ClientToScreen(0,0)
    cr = RECT()
    u.GetClientRect(hwnd, ctypes.byref(cr))
    origin = POINT(0, 0)
    u.ClientToScreen(hwnd, ctypes.byref(origin))

    rx, ry = (int(v) for v in a.rel.split(","))
    if not (0 <= rx < cr.right and 0 <= ry < cr.bottom):
        print(f"ERROR 相对坐标 {rx},{ry} 超出客户区 {cr.right}x{cr.bottom}", file=sys.stderr)
        return 2

    sx, sy = origin.x + rx, origin.y + ry
    u.SetCursorPos(sx, sy)
    time.sleep(0.15)
    # 左键按下/抬起：mouse_event 比 SendInput 兼容性更宽，这里只需单点
    u.mouse_event(0x0002, 0, 0, 0, 0)
    time.sleep(0.05)
    u.mouse_event(0x0004, 0, 0, 0, 0)
    print(f"clicked client({rx},{ry}) -> screen({sx},{sy})  client_area={cr.right}x{cr.bottom}")
    time.sleep(0.9)   # 等档位切换后重排重绘

    if a.shot_after:
        wr = RECT()
        u.GetWindowRect(hwnd, ctypes.byref(wr))
        x, y = wr.left, wr.top
        w, h = wr.right - wr.left, wr.bottom - wr.top
        subprocess.run([FF, "-hide_banner", "-loglevel", "error",
                        "-f", "gdigrab", "-draw_mouse", "0",
                        "-offset_x", str(x), "-offset_y", str(y),
                        "-video_size", f"{w}x{h}", "-i", "desktop",
                        "-frames:v", "1", "-y", a.shot_after], check=False)
        print(f"shot={a.shot_after} {w}x{h}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
