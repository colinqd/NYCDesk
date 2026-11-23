#!/usr/bin/env python3
"""复算 black_frame 的「白带高度 vs 判定」表（文档数字必须可由本脚本再生）。

口径与 native/common/src/black_frame.cpp 的采样公式一致：
  per_row        = ceil(width / min(step, step_alt))
  row_step_limit = max(1, floor(height * min_non_black_ratio / 2))
  min_rows       = ceil(height / row_step_limit)
  sample_budget  = clamp(max(base_budget, min_rows * per_row), .., 1<<20)
  rows_budget    = max(1, sample_budget // per_row)
  row_step       = ceil(height / rows_budget)
行内：偶行 x_step=step、奇行 x_step=step_alt，phase=(row*phase_stride)%x_step。

用法：python tools/hil/black_frame_sweep.py [--h-min 200] [--h-max 2400] [--base 32768]
输出：每种几何占比的判黑档数、最低读数及出现高度。不修改任何文件。
"""
import argparse
import math


def sample_points(width: int, height: int, band_rows: int, base: int,
                  step: int, step_alt: int, phase_stride: int, ratio_limit: float):
    per_row = math.ceil(width / min(step, step_alt))
    row_step_limit = max(1, math.floor(height * ratio_limit / 2))
    min_rows = math.ceil(height / row_step_limit)
    budget = min(1 << 20, max(base, min_rows * per_row))
    rows_budget = max(1, budget // per_row)
    row_step = math.ceil(height / rows_budget)

    y0 = height - band_rows
    white = total = 0
    row = 0
    while row < height:
        x_step = step if row % 2 == 0 else step_alt
        phase = (row * phase_stride) % x_step
        count = 0 if phase >= width else (width - 1 - phase) // x_step + 1
        total += count
        if row >= y0:
            white += count
        row += row_step  # 关键：纵向推进是 row_step，不是 x_step
    return (white / total if total else 0.0), row_step


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--h-min", type=int, default=200)
    ap.add_argument("--h-max", type=int, default=2400)
    ap.add_argument("--base", type=int, default=32768)
    ap.add_argument("--threshold", type=float, default=0.02)
    ap.add_argument("--step", type=int, default=7)
    ap.add_argument("--step-alt", type=int, default=11)
    ap.add_argument("--phase-stride", type=int, default=5)
    args = ap.parse_args()

    print(f"横扫 h={args.h_min}..{args.h_max}（16:9），base_budget={args.base}，"
          f"threshold={args.threshold}，step={args.step}/{args.step_alt}")
    print("占比    判黑档数/总数   最低读数   出现高度")
    for pct in (2.0, 2.2, 2.5, 3.0, 3.5, 4.0):
        black = 0
        lowest = (1.0, 0)
        total = 0
        for h in range(args.h_min, args.h_max + 1):
            total += 1
            w = round(h * 16 / 9)
            band = round(h * pct / 100)
            ratio, _ = sample_points(w, h, band, args.base, args.step,
                                     args.step_alt, args.phase_stride, args.threshold)
            if ratio < args.threshold:
                black += 1
            if ratio < lowest[0]:
                lowest = (ratio, h)
        print(f"{pct:4.1f}%   {black:5d}/{total:<5d}   {lowest[0]:.4f}    {lowest[1]}p")


if __name__ == "__main__":
    main()
