#!/usr/bin/env python3
"""同一块、同一行范围的对照表：截图 vs 解码帧 vs 覆盖层模型。

输出可直接贴进报告的 ASCII 表；行号是手机截图的绝对行号。
"""
import numpy as np
from PIL import Image

SHOT = '../results-20261126-1113/img/V-A-02-43.png'
DEC = '4x3-dump-decoded.bmp'
SX = (0.458393, 99.83)
SY = (0.457921, 803.63)
LABEL = (684, 803, 992, 869)      # adb uiautomator 量到 [684,803][992,870)，下沿开区间
C = (1, 4, 9)
A = 0xAA / 255.0

shot = np.asarray(Image.open(SHOT).convert('RGB')).astype(float)
dec = np.asarray(Image.open(DEC).convert('RGB')).astype(float)
h, w, _ = shot.shape
iy = np.clip(((np.arange(h) - SY[1]) / SY[0]).astype(int), 0, dec.shape[0] - 1)
ix = np.clip(((np.arange(w) - SX[1]) / SX[0]).astype(int), 0, dec.shape[1] - 1)
base = dec[np.ix_(iy, ix)]
model = base.copy()
ox0, oy0, ox1, oy1 = LABEL
model[oy0:oy1 + 1, ox0:ox1 + 1] = A * np.array(C, float) + (1 - A) * model[oy0:oy1 + 1, ox0:ox1 + 1]

print(' row | video_row | shot(x=860)  | decoded(same) | model        | max|err| x786..932')
for y in range(851, 874):
    vr = (y - SY[1]) / SY[0]
    seg = np.abs(shot[y, 786:933] - model[y, 786:933]).max()
    print(f'{y:4d} | {vr:9.1f} | {tuple(int(v) for v in shot[y,860])!s:12s} |'
          f' {tuple(int(v) for v in base[y,860])!s:13s} | '
          f'{tuple(int(v) for v in model[y,860])!s:12s} | {seg:.0f}')

for name, (r0, r1) in {'854..869 interiors': (854, 870), '803..852 (black bg)': (803, 853)}.items():
    e = np.abs(shot[r0:r1, 786:933] - model[r0:r1, 786:933]).max(axis=2)
    print(f'{name}: mean={e.mean():.2f} max={e.max():.0f}')
