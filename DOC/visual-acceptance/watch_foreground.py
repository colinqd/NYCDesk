#!/usr/bin/env python3
"""在指定秒数内轮询"当前前台窗口"，把每次变化打出来。

用途：V-A-05 里 host 的中文注入是**全局** SendInput，打到"注入那一刻"的前台窗口。
脚本能保证"点候选之前一刻"前台是记事本，但注入实际发生在候选上屏后几十到几百毫秒，
中间可能被别的窗口抢走。没有这个探针，"text_rx 有、记事本 0 字"就只能靠猜。

用法: python watch_foreground.py --seconds 6 [--interval 0.05]
输出: 每次前台变化一行 `+12.34s 0x2906AA class='Notepad' title='...'`
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import time

u = ctypes.WinDLL("user32")
u.GetForegroundWindow.restype = wt.HWND


def describe(hwnd):
    cls = ctypes.create_unicode_buffer(256)
    u.GetClassNameW(hwnd, cls, 256)
    n = u.GetWindowTextLengthW(hwnd)
    title = ""
    if n:
        buf = ctypes.create_unicode_buffer(n + 1)
        u.GetWindowTextW(hwnd, buf, n + 1)
        title = buf.value
    return f"0x{hwnd:X} class={cls.value!r} title={title!r}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=6.0)
    ap.add_argument("--interval", type=float, default=0.05)
    a = ap.parse_args()

    start = time.time()
    last = None
    while time.time() - start < a.seconds:
        hwnd = u.GetForegroundWindow()
        desc = describe(hwnd)
        # 同时看**标题变化**：记事本收到文字后标题会变成 `*内容 - Notepad`，
        # 而 hwnd 不变。只比较 hwnd 会漏掉这个最关键的一帧。
        if desc != last:
            print(f"+{time.time() - start:6.2f}s {desc}", flush=True)
            last = desc
        time.sleep(a.interval)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
