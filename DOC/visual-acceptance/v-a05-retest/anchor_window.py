#!/usr/bin/env python3
"""一个只占角落的小窗口，用来占住前台。

为什么需要它：V-A-05 的判据是「注入的点击把前台切到记事本」，所以点击前前台必须不是记事本。
记事本启动时必然抢前台，而 Win11 记事本的 WinUI 窗口不吃 SetWindowPos(HWND_TOP) 的重排
（也不吃 SetForegroundWindow 把它顶下去），所以要有一个「最后创建、天然在前台、但只占一小块」
的窗口挡在前面。这个窗口就是它。

用法: python anchor_window.py <w> <h> <x> <y> [title]
被 arrange_windows.py 以子进程方式拉起，测完由调用方 kill。
"""
import sys
import tkinter as tk


def main():
    w, h, x, y = (int(v) for v in sys.argv[1:5])
    title = sys.argv[5] if len(sys.argv) > 5 else "V-A05-ANCHOR"
    root = tk.Tk()
    root.title(title)
    root.geometry("%dx%d+%d+%d" % (w, h, x, y))
    root.resizable(False, False)
    label = tk.Label(root, text="V-A-05 anchor\n(占前台，别点它)", font=("Segoe UI", 10))
    label.pack(expand=True, fill="both")
    root.after(900_000, root.destroy)
    root.mainloop()


if __name__ == "__main__":
    main()
