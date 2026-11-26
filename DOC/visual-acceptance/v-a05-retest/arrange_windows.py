#!/usr/bin/env python3
"""摆好点击目标：铺满屏幕的记事本 + 一个占住前台的小控制台窗口。

判据是「注入的点击把前台切到记事本」，所以点击之前前台必须不是记事本。
启动记事本必然抢走前台；Win11 记事本的 WinUI 窗口不接受 SetWindowPos(HWND_TOP) 重排 z 序
（实测 SetWindowPos 返回 TRUE 但 WindowFromPoint 仍是别的窗口），所以不能靠「把记事本抬到最上」。

改用「锚窗口」：先启动记事本铺满屏幕（此时它在最上、也是前台），再启动一个小控制台窗口。
控制台是最后创建的，天然拿到前台、天然在记事本之上，但它只占右下角一小块，
所以屏幕中心的落点仍然落在记事本上。整个过程中**没有**对记事本调用 SetForegroundWindow ——
那才是被测手段。

用法: python arrange_windows.py
输出: target / anchor / foreground / click_point / window_under_click。
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time

u = ctypes.windll.user32
u.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int,
                           ctypes.c_int, ctypes.c_int, ctypes.c_uint]
u.SetWindowPos.restype = wt.BOOL
u.WindowFromPoint.restype = wt.HWND
u.WindowFromPoint.argtypes = [wt.POINT]
u.GetAncestor.restype = wt.HWND
u.GetAncestor.argtypes = [wt.HWND, ctypes.c_uint]
SWP_NOACTIVATE = 0x0010
SWP_SHOWWINDOW = 0x0040
HWND_TOP = 0
GA_ROOT = 2
ANCHOR_W = 460
ANCHOR_H = 220


def describe(hwnd):
    cls = ctypes.create_unicode_buffer(256)
    u.GetClassNameW(hwnd, cls, 256)
    n = u.GetWindowTextLengthW(hwnd)
    title = ctypes.create_unicode_buffer(n + 2)
    u.GetWindowTextW(hwnd, title, n + 2)
    pid = wt.DWORD()
    u.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    return "0x%X" % hwnd, cls.value, title.value, pid.value


def find_window(pid, want_class=None):
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        owner = wt.DWORD()
        u.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and u.IsWindowVisible(hwnd):
            if want_class is None:
                found.append(hwnd)
                return False
            cls = ctypes.create_unicode_buffer(256)
            u.GetClassNameW(hwnd, cls, 256)
            if cls.value == want_class:
                found.append(hwnd)
                return False
        return True

    u.EnumWindows(cb, 0)
    return found[0] if found else None


def find_by_class(want_class):
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        if u.IsWindowVisible(hwnd):
            cls = ctypes.create_unicode_buffer(256)
            u.GetClassNameW(hwnd, cls, 256)
            if cls.value == want_class:
                found.append(hwnd)
                return False
        return True

    u.EnumWindows(cb, 0)
    return found[0] if found else None


def main():
    u.SetProcessDPIAware()
    sw, sh = u.GetSystemMetrics(0), u.GetSystemMetrics(1)
    cx, cy = sw // 2, sh // 2

    # 1) 记事本铺满屏幕（最后创建 → 在最上、也是前台）。
    np_proc = subprocess.Popen(["notepad.exe"])
    notepad = None
    for _ in range(40):
        time.sleep(0.15)
        notepad = find_window(np_proc.pid)
        if notepad:
            break
    if notepad is None:
        # Win11 记事本单实例多标签：第二次启动会把请求交给已有进程，新 pid 立刻退出。
        for _ in range(40):
            time.sleep(0.15)
            notepad = find_by_class("Notepad")
            if notepad:
                break
    if notepad is None:
        raise SystemExit("notepad 没有出现（pid=%d）" % np_proc.pid)
    u.SetWindowPos(notepad, HWND_TOP, 0, 0, sw, sh, SWP_SHOWWINDOW)
    time.sleep(0.6)

    # 2) 锚窗口：一个只占右下角的小 tkinter 窗口。最后创建 → 抢到前台，但不遮住屏幕中心。
    #    cmd 控制台不行：从没有控制台的父进程用 CREATE_NEW_CONSOLE 起的控制台窗口是隐藏的
    #    （实测 ConsoleWindowClass 窗口 IsWindowVisible=0），拿不到前台。
    anchor_proc = subprocess.Popen(
        [sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "anchor_window.py"),
         str(ANCHOR_W), str(ANCHOR_H), str(sw - ANCHOR_W - 8), str(sh - ANCHOR_H - 68)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    anchor = None
    for _ in range(60):
        time.sleep(0.15)
        anchor = find_by_class("TkTopLevel")
        if anchor:
            break
    if anchor is None:
        raise SystemExit("锚窗口没有出现（pid=%d）" % anchor_proc.pid)
    time.sleep(0.6)

    t_hwnd, t_cls, t_title, t_pid = describe(notepad)
    a_hwnd, a_cls, a_title, a_pid = describe(anchor)
    fg = u.GetForegroundWindow()
    f_hwnd, f_cls, f_title, f_pid = describe(fg)
    pt = wt.POINT(cx, cy)
    under = u.WindowFromPoint(pt)
    under_root = u.GetAncestor(under, GA_ROOT) if under else 0
    u_hwnd, u_cls, u_title, u_pid = describe(under_root) if under_root else ("0x0", "", "", 0)

    print("screen=%dx%d" % (sw, sh))
    print("target hwnd=%s pid=%d class=%r title=%r" % (t_hwnd, t_pid, t_cls, t_title))
    print("anchor hwnd=%s pid=%d class=%r title=%r" % (a_hwnd, a_pid, a_cls, a_title))
    print("foreground hwnd=%s pid=%d class=%r title=%r" % (f_hwnd, f_pid, f_cls, f_title))
    print("click_point_px=%d,%d" % (cx, cy))
    print("click_point_norm=%d,%d" % (cx * 10000 // sw, cy * 10000 // sh))
    print("window_under_click hwnd=%s pid=%d class=%r title=%r" % (u_hwnd, u_pid, u_cls, u_title))
    print("target_is_foreground=%s" % (fg == notepad))
    print("click_lands_on_target=%s" % (under_root == notepad))
    print("anchor_pid=%d" % anchor_proc.pid)


if __name__ == "__main__":
    main()
