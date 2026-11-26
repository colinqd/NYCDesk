#!/usr/bin/env python3
"""在 Android 截图中定位「键盘输入」EditText 的中心点。

为什么需要它：主控页面是一个竖向滚动的 LinearLayout，连接成功前/后顶部区域高度
不同（连接后多出「画面 WxH · 缩放」等几行），输入框的屏幕纵坐标每次都在变。
固定坐标点十次有八次落在把手上，软键盘根本不弹。这里用 EditText 独有的背景色
（MainActivity.kt:406 `setBackgroundColor("#161B22")`）做特征，取**最靠下的那条
宽带**——页面里既用 #161B22 做卡片底色，也用它做输入框底，输入框永远是最后一处。

用法：
    python find_ime_field.py shot.png [--page-bottom 2331]
输出：
    {"x": 540, "y": 1820, "band": [1740, 1907], "candidates": [...]}
找不到时输出 {"error": "..."} 并以 1 退出。
"""
import argparse
import json
import sys

from PIL import Image

CARD = (22, 27, 34)   # #161B22


def row_bands(px, w, h, tol=4, ratio=0.55, step=4):
    """返回满足「该行有 ratio 以上像素是卡片色」的连续行区间。"""
    hits = []
    need = int((w / step) * ratio)
    for y in range(h):
        cnt = 0
        for x in range(0, w, step):
            c = px[x, y]
            if abs(c[0] - CARD[0]) <= tol and abs(c[1] - CARD[1]) <= tol and abs(c[2] - CARD[2]) <= tol:
                cnt += 1
        if cnt >= need:
            hits.append(y)
    if not hits:
        return []
    bands, start, prev = [], hits[0], hits[0]
    for y in hits[1:]:
        if y - prev > 3:
            bands.append((start, prev))
            start = y
        prev = y
    bands.append((start, prev))
    return bands


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("shot")
    ap.add_argument("--page-bottom", type=int, default=None,
                    help="只在该 y 以下找（页面底部区域），避免命中上方卡片")
    ap.add_argument("--min-height", type=int, default=40,
                    help="输入框高度下限，过滤掉细分割线")
    ap.add_argument("--from-end", type=int, default=1,
                    help="取倒数第几条区带。默认 1（第二条）。原因：整页滚到底后，输入框下方还有"
                         "「Esc/Tab/方向键」按钮行和卡片底部留白，它们同样是 #161B22 且连成一片，"
                         "最末那条区带是留白而不是输入框；输入框恒在它上面一条。")
    ap.add_argument("--bias", type=float, default=0.85,
                    help="在区带内的相对落点（0=顶 1=底）。为什么要偏下：EditText 与卡片同为 "
                         "#161B22，两者在截图里连成一条 1597..1907 的区带；该带顶部是"
                         "「键盘输入（点此唤起软键盘）」这行**不可聚焦的 TextView**，"
                         "点它不会弹键盘（实测 mServedView 为空）。真正的 EditText 在带子下沿。")
    a = ap.parse_args()

    img = Image.open(a.shot).convert("RGB")
    w, h = img.size
    px = img.load()

    bands = row_bands(px, w, h)
    if a.page_bottom:
        bands = [b for b in bands if b[0] > a.page_bottom * 0.55]
    bands = [b for b in bands if b[1] - b[0] + 1 >= a.min_height]

    if not bands:
        print(json.dumps({"error": "未找到卡片色宽带，页面可能未加载或输入框被键盘遮挡"}, ensure_ascii=False))
        return 1

    # 输入框是最后一条够高的宽带
    index = max(0, len(bands) - 1 - a.from_end)
    y0, y1 = bands[index]
    y = int(y0 + (y1 - y0) * max(0.0, min(1.0, a.bias)))
    out = {"x": w // 2, "y": y, "band": [y0, y1],
           "candidates": [[b[0], b[1]] for b in bands]}
    print(json.dumps(out, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
