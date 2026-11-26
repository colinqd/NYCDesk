#!/usr/bin/env python3
"""打印当前前台窗口与光标位置（只读，不改任何状态）。

为什么单独写一个：V-A-05 的判据是「点击后前台是否变成记事本」，这条断言必须来自
独立进程的观测，不能只信 host 自己的日志（日志里的前台是注入那一刻的快照）。
"""
import ctypes
import ctypes.wintypes as wt

u = ctypes.windll.user32
u.GetForegroundWindow.restype = wt.HWND


def describe(hwnd):
    if not hwnd:
        return {"hwnd": "0x0", "class": "", "title": "", "pid": 0}
    cls = ctypes.create_unicode_buffer(256)
    u.GetClassNameW(hwnd, cls, 256)
    n = u.GetWindowTextLengthW(hwnd)
    title = ctypes.create_unicode_buffer(n + 2)
    u.GetWindowTextW(hwnd, title, n + 2)
    pid = wt.DWORD()
    u.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    return {"hwnd": "0x%X" % hwnd, "class": cls.value, "title": title.value, "pid": pid.value}


def main():
    fg = describe(u.GetForegroundWindow())
    pt = wt.POINT()
    u.GetCursorPos(ctypes.byref(pt))
    print("foreground hwnd=%s class=%r title=%r pid=%d cursor=(%d,%d)"
          % (fg["hwnd"], fg["class"], fg["title"], fg["pid"], pt.x, pt.y))


if __name__ == "__main__":
    main()
