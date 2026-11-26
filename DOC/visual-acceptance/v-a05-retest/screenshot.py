#!/usr/bin/env python3
"""把整块虚拟桌面截成 PNG（被控端取证用）。

为什么不复用 capture_window.py：那个脚本截的是**某个窗口**的客户区，而 V-A-05 要证明的是
「注入的文本真的出现在被控端桌面上」，必须连窗口边框、任务栏一起拍，才能看出前台是谁。

用法: python screenshot.py <输出.png>
"""
import sys

from PIL import ImageGrab


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "desktop.png"
    img = ImageGrab.grab(all_screens=True)
    img.save(out)
    print("screenshot %s %dx%d" % (out, img.size[0], img.size[1]))


if __name__ == "__main__":
    main()
