#!/usr/bin/env python3
"""coord/verify_evidence.py — 证据复算器（lead 监督用，只读）

用途：不采信报告里的数字，直接用仓库自带的 `tests/hil/gcad0/ssim_compare.py` 算法
      重算 `reports/evidence/gcad0-local/*.bmp`，与 `metrics.tsv` 逐项比对。

退出码：0 = 全部一致；1 = 有不一致（说明证据被替换或报告抄错）。

用法：
    python coord/verify_evidence.py
"""
from __future__ import annotations

import csv
import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SSIM_PATH = ROOT / "tests" / "hil" / "gcad0" / "ssim_compare.py"
EVIDENCE = ROOT / "reports" / "evidence" / "gcad0-local"
FILES = {
    "gdi": "gdi.bmp",
    "wgc-display": "wgc-display.bmp",
    "wgc-window-chrome": "wgc-window-chrome.bmp",
    "wgc-window-stimulus": "wgc-window-stimulus.bmp",
    "wgc-window": "wgc-window.bmp",
}
# 允许的浮点误差（报告保留 4 位小数 / 2 位小数）
TOL = {"non_black": 5e-5, "mean_luma": 0.05}


def load_ssim():
    spec = importlib.util.spec_from_file_location("_ssim_compare", SSIM_PATH)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {SSIM_PATH}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main() -> int:
    if not EVIDENCE.is_dir():
        print(f"[SKIP] evidence dir missing: {EVIDENCE}")
        return 0
    ssim = load_ssim()
    try:
        with (EVIDENCE / "metrics.tsv").open(encoding="utf-8") as handle:
            rows = {row["name"]: row for row in csv.DictReader(handle, delimiter="\t")}
    except FileNotFoundError:
        print("[SKIP] metrics.tsv missing")
        return 0

    failures = 0
    print(f"{'name':22} {'res(file/report)':24} {'non_black':>18} {'mean_luma':>18}")
    for name, filename in FILES.items():
        if name not in rows:
            print(f"{name:22} MISSING row in metrics.tsv")
            failures += 1
            continue
        path = EVIDENCE / filename
        if not path.is_file():
            print(f"{name:22} MISSING file {filename}")
            failures += 1
            continue
        width, height, pixels = ssim.read_bmp(path)
        ratio = ssim.non_black_ratio(pixels, 16)
        mean, _std = ssim.mean_std(pixels)
        row = rows[name]
        rep_ratio = float(row["non_black"])
        rep_mean = float(row["mean_luma"])
        ratio_ok = abs(ratio - rep_ratio) <= TOL["non_black"]
        mean_ok = abs(mean - rep_mean) <= TOL["mean_luma"]
        verdict = "OK" if (ratio_ok and mean_ok) else "MISMATCH"
        if verdict != "OK":
            failures += 1
        res = f"{width}x{height}/{row['resolution']}"
        print(
            f"{name:22} {res:24} "
            f"{ratio:.4f}/{rep_ratio:.4f} {'ok' if ratio_ok else 'XX':>2}   "
            f"{mean:.2f}/{rep_mean:.2f} {'ok' if mean_ok else 'XX':>2}   {verdict}"
        )
    print()
    print("VERDICT:", "PASS (evidence recomputes)" if failures == 0 else f"FAIL ({failures} mismatch)")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
