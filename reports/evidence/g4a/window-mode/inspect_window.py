"""Inspect the desktop runner window for NYCDESK_WINDOW_MODE verification.

Usage: python inspect_window.py <normal|hidden> <app_pid>
Enumerates the top-level window titled 'nycdesk_desktop_ui', records Win32
style/visibility state, and captures gdigrab screenshots at each step.
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import subprocess
import sys
import time

ROOT = r"D:\MyProg\NYCDesk"
SHOT = ROOT + r"\reports\evidence\g4a\window-mode"
FF = ("C:/Users/DHL/AppData/Local/Microsoft/WinGet/Packages/"
      "Gyan.FFmpeg_Microsoft.Winget.Source_8wekyb3d8bbwe/ffmpeg-8.1.1-full_build/bin/ffmpeg.exe")

GWL_STYLE = -16
GWL_EXSTYLE = -20
WS_EX_TOOLWINDOW = 0x00000080
WS_OVERLAPPEDWINDOW = 0x00CF0000
SW_MINIMIZE = 6
SW_RESTORE = 9
STILL_ACTIVE = 259
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000

u = ctypes.windll.user32
k = ctypes.windll.kernel32
u.GetWindowLongPtrW.restype = ctypes.c_ssize_t
u.GetWindowLongPtrW.argtypes = [wt.HWND, ctypes.c_int]
u.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]


def focus(hwnd):
    u.ShowWindow(hwnd, SW_RESTORE)
    u.BringWindowToTop(hwnd)
    u.SetForegroundWindow(hwnd)
    time.sleep(0.8)


def shot(name):
    subprocess.run(
        [FF, "-hide_banner", "-loglevel", "error", "-f", "gdigrab",
         "-i", "desktop", "-frames:v", "1", "-y", os.path.join(SHOT, name)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def find_window(title):
    found = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(hwnd, _lparam):
        buf = ctypes.create_unicode_buffer(256)
        u.GetWindowTextW(hwnd, buf, 256)
        if buf.value == title:
            found.append(hwnd)
        return True

    u.EnumWindows(WNDENUMPROC(cb), 0)
    return found


def props(hwnd):
    rect = wt.RECT()
    u.GetWindowRect(hwnd, ctypes.byref(rect))
    style = u.GetWindowLongPtrW(hwnd, GWL_STYLE) & 0xFFFFFFFF
    ex_style = u.GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & 0xFFFFFFFF
    return {
        "hwnd": int(hwnd),
        "visible": bool(u.IsWindowVisible(hwnd)),
        "iconic": bool(u.IsIconic(hwnd)),
        "style": hex(style),
        "ex_style": hex(ex_style),
        "toolwindow_bit": bool(ex_style & WS_EX_TOOLWINDOW),
        "overlapped_window": (style & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW,
        "rect": [rect.left, rect.top, rect.right, rect.bottom],
    }


def process_alive(pid):
    handle = k.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
    if not handle:
        return False
    code = wt.DWORD()
    k.GetExitCodeProcess(handle, ctypes.byref(code))
    k.CloseHandle(handle)
    return code.value == STILL_ACTIVE


def main():
    mode = sys.argv[1]
    pid = int(sys.argv[2])
    ctypes.windll.shcore.SetProcessDpiAwareness(2)

    hwnd = None
    for _ in range(60):
        windows = find_window("nycdesk_desktop_ui")
        if windows:
            hwnd = windows[-1]
            break
        time.sleep(0.5)

    result = {"mode": mode, "pid": pid}
    if hwnd is None:
        result["error"] = "window not found within 30s"
    else:
        result["initial"] = props(hwnd)
        result["process_alive_initial"] = process_alive(pid)
        if mode == "normal":
            focus(hwnd)
            shot("normal-visible.png")
            u.ShowWindow(hwnd, SW_MINIMIZE)
            time.sleep(1.5)
            result["minimized"] = props(hwnd)
            shot("normal-minimized.png")
            u.ShowWindow(hwnd, SW_RESTORE)
            time.sleep(1.5)
            result["restored"] = props(hwnd)
            focus(hwnd)
            shot("normal-restored.png")
            result["pass"] = (
                result["initial"]["visible"]
                and not result["initial"]["toolwindow_bit"]
                and result["initial"]["overlapped_window"]
                and result["minimized"]["iconic"]
                and not result["restored"]["iconic"]
                and result["restored"]["visible"]
            )
        else:
            shot("hidden-no-window.png")
            result["pass"] = (
                result["initial"]["toolwindow_bit"]
                and not result["initial"]["visible"]
                and result["process_alive_initial"]
            )

    out = os.path.join(SHOT, mode + "-result.json")
    with open(out, "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2, ensure_ascii=False)
    print(json.dumps(result, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
