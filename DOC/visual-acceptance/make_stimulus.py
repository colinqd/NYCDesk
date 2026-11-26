#!/usr/bin/env python3
"""生成任意画幅的测试图（黑底 + 四角纯色块 + 正中洋红方块）。

用法：
    python make_stimulus.py --ar 16:10 --out stimulus-16x10.png
    python make_stimulus.py --size 2560x1080 --out stimulus-21x9.png

为什么要这张图：纯色块是像素测量唯一可靠的锚点。黑底的开销是让信箱边（letterbox）
本身可以被测出来 —— 如果画面被拉伸，色块的位置比会变；如果画面被裁切，色块会跑出边界。
"""
import argparse
from PIL import Image
from stimulus_geometry import CORNER_BLOCKS, CENTER_BLOCK, COLORS

MIN_SIDE = 480


def build(w: int, h: int) -> Image.Image:
    img = Image.new("RGB", (w, h), (0, 0, 0))
    px = img.load()
    for name, (x0, y0, x1, y1) in CORNER_BLOCKS.items():
        c = COLORS[name]
        for y in range(int(y0 * h), int(y1 * h)):
            for x in range(int(x0 * w), int(x1 * w)):
                px[x, y] = c
    side = max(4, int(CENTER_BLOCK * w))
    cx, cy = w // 2, h // 2
    c = COLORS["magenta"]
    for y in range(cy - side // 2, cy - side // 2 + side):
        for x in range(cx - side // 2, cx - side // 2 + side):
            if 0 <= x < w and 0 <= y < h:
                px[x, y] = c
    return img


def main() -> None:
    ap = argparse.ArgumentParser()
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--ar", help="画幅比例，如 16:10 / 4:3 / 21:9")
    g.add_argument("--size", help="显式尺寸，如 1920x1080")
    ap.add_argument("--long-side", type=int, default=1920, help="按画幅推导时使用的长边像素（默认 1920）")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()

    if a.size:
        w, h = (int(v) for v in a.size.lower().split("x"))
    else:
        n, d = (int(v) for v in a.ar.split(":"))
        if n >= d:
            w, h = a.long_side, round(a.long_side * d / n)
        else:
            h, w = a.long_side, round(a.long_side * n / d)
    if min(w, h) < MIN_SIDE // 3:
        raise SystemExit(f"尺寸太小，没法测：{w}x{h}")

    img = build(w, h)
    # BMP 是无损的，避免 JPEG 压缩把纯色块边缘糊成渐变，影响边缘检测
    if a.out.lower().endswith(".bmp"):
        img.save(a.out)
    else:
        img.save(a.out)
    print(f"wrote {a.out}  {w}x{h}  ratio={w/h:.4f}")


if __name__ == "__main__":
    main()
