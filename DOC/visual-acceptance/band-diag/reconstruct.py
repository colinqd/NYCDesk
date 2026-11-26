#!/usr/bin/env python3
"""把手机截图重建为「缩放后的解码帧 + 已知 UI 覆盖层」，用残差检验解释是否穷尽。

为什么要重建：证明暗条不是「还有第四个未知环节」，而是被一个已知的 UI 控件（#AA010409 的
TextView）按 alpha 合出来的。模型对得上（残差≈缩放/量化噪声），解释就是完整的。

锚点只用可靠边：绿块顶边在 4:3 截图里被覆盖层压暗，不能用它的 y 当锚点（那正是待解释的现象）。
x 用红/绿/蓝块的左边，y 用红/蓝块的顶边——它们都没被覆盖层碰到。
"""
import argparse
import numpy as np
from PIL import Image

OVERLAY_RGBA = (0x01, 0x04, 0x09, 0xAA)   # MainActivity.kt:310 setBackgroundColor("#AA010409")
LABEL_W = 992 - 684                        # 4:3 截图里 uiautomator 量到的宽度 308px


def bbox(a, rgb, tol):
    d = np.abs(a.astype(int) - np.array(rgb, dtype=int)).max(axis=2)
    ys, xs = np.nonzero(d <= tol)
    return xs.min(), ys.min(), xs.max(), ys.max()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--shot', required=True)
    ap.add_argument('--decoded', required=True)
    ap.add_argument('--out', default='')
    args = ap.parse_args()

    shot = np.asarray(Image.open(args.shot).convert('RGB')).astype(float)
    dec = np.asarray(Image.open(args.decoded).convert('RGB')).astype(float)
    C = {'red': (255, 0, 0), 'green': (0, 255, 0), 'blue': (0, 0, 255)}
    bd = {k: bbox(dec, v, 30) for k, v in C.items()}
    bs = {k: bbox(shot, v, 30) for k, v in C.items()}
    for k in C:
        print(f'{k:6s} 解码帧 x{bd[k][0]}..{bd[k][2]} y{bd[k][1]}..{bd[k][3]}'
              f' | 截图 x{bs[k][0]}..{bs[k][2]} y{bs[k][1]}..{bs[k][3]}')

    xs = [(bd['red'][0], bs['red'][0]), (bd['green'][0], bs['green'][0]), (bd['blue'][0], bs['blue'][0])]
    ys = [(bd['red'][1], bs['red'][1]), (bd['blue'][1], bs['blue'][1])]
    sx = np.polyfit([p[0] for p in xs], [p[1] for p in xs], 1)
    sy = np.polyfit([p[0] for p in ys], [p[1] for p in ys], 1)
    cx0, cx1 = sx[1], sx[1] + sx[0] * dec.shape[1]
    cy0, cy1 = sy[1], sy[1] + sy[0] * dec.shape[0]
    print(f'拟合 x: scale={sx[0]:.6f} offset={sx[1]:.2f}   y: scale={sy[0]:.6f} offset={sy[1]:.2f}')
    print(f'内容矩形: x {cx0:.0f}..{cx1:.0f}  y {cy0:.0f}..{cy1:.0f}')

    # videoBox 的上下边 = 底色 #010409 的垂直范围；label 贴在 box 的 TOP|END，
    # 所以 4:3（内容填满 box 高度）才会被压到内容上，16:10/21:9 的 label 落在黑边上。
    box = np.all(shot == np.array([1, 4, 9], dtype=float), axis=2)
    rows = np.nonzero(box.any(axis=1))[0]
    box_top, box_bottom = int(rows.min()), int(rows.max())
    label_rect = (992 - LABEL_W, box_top, 992, box_top + 66)  # 67 行高，下沿含
    print(f'videoBox: y {box_top}..{box_bottom}；内容顶边 y={cy0:.1f}；'
          f'覆盖层（估算）y {label_rect[1]}..{label_rect[3]}')

    h, w, _ = shot.shape
    iy = np.clip(((np.arange(h) - sy[1]) / sy[0]).astype(int), 0, dec.shape[0] - 1)
    ix = np.clip(((np.arange(w) - sx[1]) / sx[0]).astype(int), 0, dec.shape[1] - 1)
    base = dec[np.ix_(iy, ix)]

    def compose(box_y, label_bottom):
        m = base.copy()
        alpha = OVERLAY_RGBA[3] / 255.0
        m[box_y:label_bottom + 1, 992 - LABEL_W:993] = (
            alpha * np.array(OVERLAY_RGBA[:3], dtype=float) +
            (1 - alpha) * m[box_y:label_bottom + 1, 992 - LABEL_W:993])
        return m

    model = compose(label_rect[1], label_rect[3])
    err = np.abs(shot - model).max(axis=2)
    inner = err[int(cy0) + 6:int(cy1) - 6, int(cx0) + 6:int(cx1) - 6]
    print(f'内容矩形内残差: mean={inner.mean():.3f} p99={np.percentile(inner, 99):.1f} '
          f'>8 占比={(inner > 8).mean() * 100:.2f}%   （块边缘的最近邻采样误差）')
    g = bd['green']
    gx0, gx1 = int(sx[1] + g[0] * sx[0]), int(sx[1] + g[2] * sx[0])
    gy0, gy1 = int(sy[1] + g[1] * sy[0]), int(sy[1] + g[3] * sy[0])
    lab_bottom = label_rect[3]
    print(f'绿块在截图里的位置: x {gx0}..{gx1} y {gy0}..{gy1}；覆盖层底边 y={lab_bottom}'
          f' → 被压暗的行数 = {max(0, lab_bottom - gy0)}')
    band = err[gy0:min(lab_bottom + 1, gy1), gx0:gx1]
    if band.size:
        print(f'绿块被覆盖层压住的那段（y {gy0}..{min(lab_bottom, gy1 - 1)}）残差: '
              f'mean={band.mean():.2f} max={band.max():.0f}')
    if args.out:
        Image.fromarray(model.astype(np.uint8)).save(args.out)
        print(f'已写出 {args.out}')


if __name__ == '__main__':
    main()
