#!/usr/bin/env python3
"""一次会话内驱动 fit → 铺满 → 1:1 → 适应窗口，每档截一张。

为什么要在一个进程里跑完四张：桌面壳的常驻会话有 **15 秒接收预算**
（`FfiPairingGateway.timeout` 默认 15s → `nycdesk_ffi.cpp` 里 `receive_sec = timeout/1000`，
到点打「client: 到达接收时长上限」并退回连接页）。四次独立调用光解释器和截图进程
的启动就吃掉大半预算，V-D-06 上一次就是这么没采集成的。这里 4 张图 + 3 次点击
控制在 7 秒内。

为什么点真鼠标：要证明「用户点得到、画面真的跟着变」，直接改 mode 变量测不出 UI 可用性。
按钮位置从**当前截图**里现找（工具条是右对齐 Wrap，切档会变宽变窄），不写死坐标。

用法（由 collect_switch.sh 调用，窗口与 host 已就绪）：
    python drive_switch.py --label V-D-06 --outdir img --client 1240x940
"""
import argparse
import ctypes
import subprocess
import sys
import time

from PIL import Image

import capture_window as cw
import measure_frame as mf

FF = cw.FF

try:
    ctypes.windll.shcore.SetProcessDpiAwareness(2)
except Exception:
    ctypes.windll.user32.SetProcessDPIAware()

# 工具条三个档位按钮的顺序 = SessionZoomMode.values（session_shell_page.dart:629）
MODE_INDEX = {"fit": 0, "actual": 1, "fill": 2}
STEPS = [("fit", "1-fit"), ("fill", "2-fill"), ("actual", "3-actual"), ("fit", "4-fit-again")]


def grab(hwnd, out):
    u = ctypes.windll.user32
    wr = cw.RECT()
    u.GetWindowRect(hwnd, ctypes.byref(wr))
    w, h = wr.right - wr.left, wr.bottom - wr.top
    subprocess.run([FF, "-hide_banner", "-loglevel", "error",
                    "-f", "gdigrab", "-draw_mouse", "0",
                    "-offset_x", str(wr.left), "-offset_y", str(wr.top),
                    "-video_size", f"{w}x{h}", "-i", "desktop",
                    "-frames:v", "1", "-y", out], check=False)
    return (wr.left, wr.top, w, h)


class POINT(ctypes.Structure):
    """capture_window 里只定义了 RECT，ClientToScreen 要一个 POINT。"""
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


def text_clusters(img, band):
    """工具条上的亮字列簇：CJK 字内空隙 ≤2px，按钮之间 ≥20px，gap 取 6 正好分块。"""
    x0, y0, x1, y1 = band
    px = img.load()
    hit = []
    for x in range(x0, x1 + 1):
        n = 0
        for y in range(y0, y1 + 1):
            r, g, b = px[x, y]
            if r > 140 and g > 140 and b > 140:
                n += 1
        hit.append((x, n))
    clusters = []
    start = last = None
    for x, n in hit:
        if n > 0:
            if start is None:
                start = x
            last = x
        elif start is not None and x - last > 6:
            clusters.append((start, last))
            start = last = None
    if start is not None:
        clusters.append((start, last))
    return [c for c in clusters if c[1] - c[0] >= 3]


def toolbar_clusters(clusters):
    """从最右往左链相邻（间隔 ≤30px）的块：背板左上角的纹理徽标同样是白字，
    但它与工具条隔了几百像素，这条链正好把它挡在外面。"""
    if not clusters:
        return []
    chain = [clusters[-1]]
    for c in reversed(clusters[:-1]):
        if chain[0][0] - c[1] <= 30:
            chain.insert(0, c)
        else:
            break
    return chain


def backdrop_of(path):
    with Image.open(path) as im:
        img = im.convert("RGB")
    w, h = img.size
    classes = [("black", (0, 0, 0), mf.BLACK_TOL)]
    classes += [(n, rgb, mf.COLOR_TOL) for n, rgb in mf.COLORS.items()]
    comps = mf.components(img.tobytes(), w, (0, 0, w - 1, h - 1), classes)
    return img, mf.detect_backdrop(comps, w, h, 0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--label", required=True)
    ap.add_argument("--outdir", default="img")
    ap.add_argument("--client", default="1240x940")
    ap.add_argument("--title", default="nycdesk_desktop_ui")
    a = ap.parse_args()

    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass

    u = ctypes.windll.user32
    hwnd = cw.find_window(a.title, timeout_s=8.0)
    if not hwnd:
        print(f"ERROR 找不到窗口 {a.title!r}", file=sys.stderr)
        return 2

    # 客户区定尺寸：只做一次，后面四张必须同一窗口状态，否则「位置一致」没法比
    tw, th = (int(v) for v in a.client.lower().split("x"))
    wr, cr = cw.RECT(), cw.RECT()
    u.GetWindowRect(hwnd, ctypes.byref(wr))
    u.GetClientRect(hwnd, ctypes.byref(cr))
    dx = (wr.right - wr.left) - cr.right
    dy = (wr.bottom - wr.top) - cr.bottom
    u.ShowWindow(hwnd, 9)
    u.SetForegroundWindow(hwnd)
    u.MoveWindow(hwnd, max(0, wr.left), max(0, wr.top), tw + dx, th + dy, True)
    time.sleep(0.9)

    results = []
    prev = None
    for i, (mode, tag) in enumerate(STEPS):
        shot = f"{a.outdir}/{a.label}-{tag}.png"
        if i > 0:
            # 用上一张截图定位按钮：那张图就是点击前的现场，和点击同一份证据
            img, bd = prev
            if not bd:
                print("ERROR 上一张截图里找不到黑背板", file=sys.stderr)
                return 2
            band = (bd["x0"], bd["y0"] + 8, bd["x1"], bd["y0"] + 40)
            clusters = toolbar_clusters(text_clusters(img, band))
            if len(clusters) < 3:
                print(f"ERROR 工具条只找到 {len(clusters)} 块：{clusters}", file=sys.stderr)
                return 3
            k = MODE_INDEX[mode]
            cx = (clusters[k][0] + clusters[k][1]) // 2
            cy = (band[1] + band[3]) // 2
            wr = cw.RECT()
            u.GetWindowRect(hwnd, ctypes.byref(wr))
            origin = POINT()
            u.ClientToScreen(hwnd, ctypes.byref(origin))
            cr = cw.RECT()
            u.GetClientRect(hwnd, ctypes.byref(cr))
            rel = (cx - (origin.x - wr.left), cy - (origin.y - wr.top))
            if not (0 <= rel[0] < cr.right and 0 <= rel[1] < cr.bottom):
                print(f"ERROR 点击点 {rel} 超出客户区 {cr.right}x{cr.bottom}", file=sys.stderr)
                return 2
            u.SetCursorPos(origin.x + rel[0], origin.y + rel[1])
            time.sleep(0.12)
            u.mouse_event(0x0002, 0, 0, 0, 0)
            time.sleep(0.04)
            u.mouse_event(0x0004, 0, 0, 0, 0)
            results.append(f"click {mode}: client{rel} shot({cx},{cy}) "
                           f"toolbar={[(c[0], c[1]) for c in clusters]}")
            # 光标立刻挪到标题栏角落：留在按钮上 0.5s 会弹 tooltip（Tooltip 有悬停延时），
            # 那张 tooltip 会盖住下一张截图里的色块。
            u.SetCursorPos(wr.left + 4, wr.top + 4)
            time.sleep(0.9)
        left, top, w, h = grab(hwnd, shot)
        img, bd = backdrop_of(shot)
        results.append(f"shot {shot} window={left},{top} {w}x{h} "
                       f"backdrop={'%dx%d@%d,%d' % (bd['w'], bd['h'], bd['x0'], bd['y0']) if bd else 'NONE'}")
        prev = (img, bd)
    print("\n".join(results))
    return 0


if __name__ == "__main__":
    sys.exit(main())
