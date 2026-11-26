#!/usr/bin/env python3
"""对同一块、同一行范围做「编码前 / 解码后」对照。

输入三类：
  * 原始 BGRA（编码器入参，encoder_mf.cpp 落盘）：--bgra path WxH
  * 原始 NV12（MFT 入参）：--nv12 path WxH
  * BMP（激励图 / 客户端解码帧）：--bmp path
输出：绿块列范围内的逐行采样 + 该块的亮度/色度统计。
"""
import argparse
import numpy as np
from PIL import Image


def load(path, kind, size):
    if kind == 'bmp':
        a = np.asarray(Image.open(path).convert('RGB')).astype(int)
        return a[:, :, 2], a[:, :, 1], a[:, :, 0]  # r,g,b
    w, h = size
    if kind == 'bgra':
        raw = np.fromfile(path, dtype=np.uint8).reshape(h, w, 4)
        return raw[:, :, 2].astype(int), raw[:, :, 1].astype(int), raw[:, :, 0].astype(int)
    if kind == 'nv12':
        raw = np.fromfile(path, dtype=np.uint8)
        y = raw[:w * h].reshape(h, w).astype(int)
        uv = raw[w * h:].reshape(h // 2, w // 2, 2).astype(int)
        u = np.repeat(np.repeat(uv[:, :, 0], 2, axis=0), 2, axis=1)
        v = np.repeat(np.repeat(uv[:, :, 1], 2, axis=0), 2, axis=1)
        return y, u, v
    raise SystemExit('unknown kind')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--bgra'); ap.add_argument('--nv12'); ap.add_argument('--bmp')
    ap.add_argument('--size', default='1920x1440')
    ap.add_argument('--x', type=int, nargs=2, default=[1500, 1810], help='绿块内取样列范围')
    ap.add_argument('--rows', type=int, nargs=2, default=[100, 165])
    args = ap.parse_args()
    w, h = (int(v) for v in args.size.split('x'))
    kind, path = ('bgra', args.bgra) if args.bgra else (
        ('nv12', args.nv12) if args.nv12 else ('bmp', args.bmp))
    c0, c1, c2 = load(path, kind, (w, h))
    print(f'== {kind}: {path} ({w}x{h})  取样列 {args.x[0]}..{args.x[1]}')
    cx = (args.x[0] + args.x[1]) // 2
    print('  row | ' + ' | '.join(f'x={x}' for x in (args.x[0], cx, args.x[1])))
    for y in range(args.rows[0], args.rows[1]):
        vals = ' | '.join(f'({c0[y, x]},{c1[y, x]},{c2[y, x]})' for x in
                          (args.x[0], cx, args.x[1]))
        print(f'  {y:4d} | {vals}')
    # 块的中间若干行统计：绿块 y 从 109 起，412 行
    interior = slice(200, 480)
    band = slice(112, 145)
    for name, sl in (('块顶 112..144', band), ('块中 200..479', interior)):
        seg = c1[sl, args.x[0]:args.x[1]]
        print(f'  {name}: G min={seg.min()} max={seg.max()} mean={seg.mean():.1f}')


if __name__ == '__main__':
    main()
