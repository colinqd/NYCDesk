#!/usr/bin/env python3
"""把目标窗口激活到前台并聚焦（V-A-05 用）。

为什么必须单独做：host 的中文注入走 SendInput/KEYEVENTF_UNICODE，它是**全局**注入——
打到当前前台窗口，而不是"发给某个窗口"。若记事本没在前台，中文会落到别的窗口
（实测：text_rx len=6 已到 host，记事本却仍是「0 个字符」，字打进了浏览器）。

为什么不用 FindWindowW 精确标题：记事本标题会随内容变（未保存时前缀 `*`，
首行内容也会进标题）。用精确标题匹配会在写入过一次之后永久失配，而且**失配时是静默的**
（`|| true` 吞掉），于是"聚焦没做成"被误读成"注入没成功"。
这里改用 EnumWindows + 类名/标题子串匹配。

用法:
    python focus_window.py --class-name Notepad
    python focus_window.py --title-substr Notepad
退出码 0 = 已成为前台；1 = 没找到，或抢前台失败（调用方必须当失败处理）。
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import time

u = ctypes.WinDLL("user32", use_last_error=True)
k = ctypes.WinDLL("kernel32", use_last_error=True)

u.IsWindowVisible.argtypes = [wt.HWND]
u.IsIconic.argtypes = [wt.HWND]
u.GetWindowTextLengthW.argtypes = [wt.HWND]
u.GetForegroundWindow.restype = wt.HWND
u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.c_void_p]
u.GetWindowThreadProcessId.restype = wt.DWORD
u.AttachThreadInput.argtypes = [wt.DWORD, wt.DWORD, wt.BOOL]
u.SetFocus.argtypes = [wt.HWND]
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                           ctypes.c_int, ctypes.c_int, ctypes.c_uint]

SW_RESTORE = 9
HWND_TOPMOST = wt.HWND(-1)
HWND_NOTOPMOST = wt.HWND(-2)
SWP_NOSIZE = 0x0001
SWP_NOMOVE = 0x0002

EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)


def list_windows():
    out = []

    def _cb(hwnd, _):
        if u.IsWindowVisible(hwnd):
            n = u.GetWindowTextLengthW(hwnd)
            title = ""
            if n:
                buf = ctypes.create_unicode_buffer(n + 1)
                u.GetWindowTextW(hwnd, buf, n + 1)
                title = buf.value
            cls = ctypes.create_unicode_buffer(256)
            u.GetClassNameW(hwnd, cls, 256)
            out.append((hwnd, cls.value, title))
        return True

    u.EnumWindows(EnumProc(_cb), 0)
    return out


def focus(hwnd):
    """把 hwnd 抢到前台。

    单纯 SetForegroundWindow 经常返回 False：Windows 有「前台锁」——只有当前前台
    线程才被允许改前台窗口。标准解法是把自己附加到当前前台线程的输入队列。
    """
    fg = u.GetForegroundWindow()
    if fg == hwnd:
        return True

    cur_tid = k.GetCurrentThreadId()
    fg_tid = u.GetWindowThreadProcessId(fg, None) if fg else 0
    attached = False
    if fg_tid and fg_tid != cur_tid:
        attached = bool(u.AttachThreadInput(cur_tid, fg_tid, True))

    u.SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE)
    u.SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE)
    u.BringWindowToTop(hwnd)
    ok = u.SetForegroundWindow(hwnd)
    u.SetFocus(hwnd)

    if attached:
        u.AttachThreadInput(cur_tid, fg_tid, False)
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--title", default=None)
    ap.add_argument("--title-substr", default=None)
    ap.add_argument("--class-name", default=None)
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()

    wins = list_windows()
    if a.list:
        for hwnd, cls, title in wins:
            print(f"0x{hwnd:X} class={cls!r} title={title!r}")
        return 0

    def match(hwnd, cls, title):
        if a.class_name and cls != a.class_name:
            return False
        if a.title and title != a.title:
            return False
        if a.title_substr and a.title_substr not in title:
            return False
        return True

    hits = [(h, c, t) for h, c, t in wins if match(h, c, t)]
    if not hits:
        print(f"not-found class={a.class_name!r} title={a.title!r} substr={a.title_substr!r}")
        return 1

    hwnd, cls, title = hits[0]
    if u.IsIconic(hwnd):
        u.ShowWindow(hwnd, SW_RESTORE)
    elif not u.IsWindowVisible(hwnd):
        u.ShowWindow(hwnd, SW_RESTORE)

    ok = focus(hwnd)
    time.sleep(0.4)
    fg = u.GetForegroundWindow()
    print(f"focused hwnd=0x{hwnd:X} setForeground={bool(ok)} foreground=0x{fg:X} "
          f"match={fg == hwnd} class={cls!r} title={title!r}")
    return 0 if fg == hwnd else 1


if __name__ == "__main__":
    raise SystemExit(main())
