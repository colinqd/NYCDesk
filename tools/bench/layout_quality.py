#!/usr/bin/env python3
"""量「这一屏文字在这个码率下还读不读得出来」：三条互不依赖的证据。

为什么三条而不是一条：单看整幅 PSNR 会被大面积平涂区带偏（400 kbps 那档整幅还有
34.8 dB、SSIM 0.99，可字已经糊了）；单看任何一项都可能被同一种偏差骗过。所以：

  1. `psnr_text`  —— 只统计**文字行矩形**（真值来自 mkdesk.py，不是检测器猜的位置）里的 Y-PSNR；
  2. `ink_iou`    —— 把参考图与解码图在行矩形内各自二值化（|px - 行中位数| > 48），算墨迹集合的
                     IoU。笔画一融成一团，这个数就掉——PSNR 掉得没这么直观；
  3. `ocr_cer`    —— Windows OCR（zh-Hans-CN）逐行识别，与原文算**字符错误率**（Levenshtein / 真值长度）。
                     这是唯一一条真正回答"人能读出来吗"的证据，且与被测链路完全独立（不是同一份代码）。

OCR 自身的上限不是 0：干净源图上也有误识（12px 等宽行、深底浅字尤其差）。所以判据一律
**相对干净源图**：某档位可读 ⇔ 它的 CER 不比源图那档差出 `--cer-tolerance`（默认 0.05）。

用法（先跑 run_floor_sweep.sh，它会调这里）：
  python tools/bench/layout_quality.py --regions DIR/regions.json --src DIR \\
      --dec dump400 --work work400 [--ocr] [--dump-frames 0,16,32]
"""

import argparse
import glob
import json
import os
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image

INK_DELTA = 48.0  # 与 text_mask 的「墨色」判据同一量级：离开主导亮度 48 级才算笔画


def levenshtein(a, b):
    if len(a) < len(b):
        a, b = b, a
    previous = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        current = [i]
        for j, cb in enumerate(b, 1):
            current.append(min(previous[j] + 1, current[j - 1] + 1, previous[j - 1] + (ca != cb)))
        previous = current
    return previous[-1]


def normalize(text):
    """比较口径：小写、去空白、全角括号/减号按 ASCII 归一。只抹平排版差异，不抹平错字。"""
    table = {"（": "(", "）": ")", "，": ",", "。": ".", "：": ":", "—": "-", "–": "-",
             "／": "/", "’": "'", "“": '"', "”": '"'}
    return "".join(table.get(ch, ch) for ch in text.lower() if not ch.isspace())


def line_metrics(source, decoded, rect):
    x, y, w, h = rect
    x0, y0 = max(0, x), max(0, y)
    x1, y1 = min(source.width, x + w), min(source.height, y + h)
    if x1 <= x0 or y1 <= y0:
        return None
    ref = np.asarray(source.crop((x0, y0, x1, y1)), dtype=np.float64)
    dec = np.asarray(decoded.crop((x0, y0, x1, y1)), dtype=np.float64)
    mse = float(np.mean((ref - dec) ** 2))
    psnr = 100.0 if mse == 0.0 else 10.0 * np.log10(255.0 * 255.0 / mse)
    # 墨迹：偏离本行主导亮度（中位数）48 级以上。深底浅字与浅底深字都按同一规则取绝对值。
    ink_ref = np.abs(ref - np.median(ref)) > INK_DELTA
    ink_dec = np.abs(dec - np.median(ref)) > INK_DELTA
    union = np.logical_or(ink_ref, ink_dec).sum()
    inter = np.logical_and(ink_ref, ink_dec).sum()
    iou = 1.0 if union == 0 else float(inter) / float(union)
    return {"psnr": float(psnr), "ink_iou": iou, "ink_px": int(ink_ref.sum()),
            "pixels": int((x1 - x0) * (y1 - y0))}


def run_ocr(work_dir, crops):
    """一次 PowerShell 进程批量 OCR：逐行起进程要 0.5s，19 行 × 6 档就变成几分钟。"""
    manifest = os.path.join(work_dir, "manifest.tsv")
    out_dir = os.path.join(work_dir, "ocr")
    os.makedirs(out_dir, exist_ok=True)
    with open(manifest, "w", encoding="utf-8") as handle:
        for name, path in crops:
            handle.write(os.path.normpath(path) + "\t" + name + "\n")
    script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "win_ocr.ps1")
    result = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                             script, os.path.normpath(manifest), os.path.normpath(out_dir)],
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit("OCR 失败：" + result.stdout[-800:] + result.stderr[-800:])
    texts = {}
    for name, _ in crops:
        with open(os.path.join(out_dir, name + ".txt"), encoding="utf-8") as handle:
            texts[name] = handle.read()
    return texts


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--regions", required=True)
    parser.add_argument("--src", required=True)
    parser.add_argument("--dec", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--ocr", action="store_true")
    parser.add_argument("--ocr-scale", type=int, default=1)
    parser.add_argument("--kinds", default="body,code,status")
    args = parser.parse_args()

    design = json.load(open(args.regions, encoding="utf-8"))
    kinds = set(args.kinds.split(","))
    frames = {entry["index"]: entry for entry in design["frames"]}
    decoded_files = sorted(glob.glob(os.path.join(args.dec, "dec_*.bmp")))
    if not decoded_files:
        raise SystemExit("没有解码帧：" + args.dec)

    if os.path.isdir(args.work):
        shutil.rmtree(args.work)
    os.makedirs(args.work)

    rows = []
    crops = []
    for path in decoded_files:
        index = int(os.path.basename(path)[4:-4])
        entry = frames.get(index)
        if entry is None:
            continue
        source = Image.open(os.path.join(args.src, entry["file"])).convert("L")
        decoded = Image.open(path).convert("L")
        per_line = []
        for line_index, line in enumerate(entry["lines"]):
            if line["kind"] not in kinds:
                continue
            metric = line_metrics(source, decoded, line["rect"])
            if metric is None:
                continue
            record = dict(metric, rect=line["rect"], text=line["text"], kind=line["kind"])
            if args.ocr:
                x, y, w, h = line["rect"]
                crop = decoded.crop((max(0, x), max(0, y), x + w, y + h))
                if args.ocr_scale != 1:
                    crop = crop.resize((crop.width * args.ocr_scale, crop.height * args.ocr_scale),
                                       Image.LANCZOS)
                # 两条都是实测出来的坑，少一条 OCR 就整批返回空串（连报错都没有）：
                #   * 必须留白边：贴着字形裁的图，Windows OCR 一个字都不认（同图 +20px 白边后
                #     一行 56 字的英文只剩两处标点差异）；
                #   * 必须是 RGB：灰度 PNG 解出来是 Gray8，OCR 对灰度输入返回空。
                pad = 20
                canvas = Image.new("RGB", (crop.width + pad * 2, crop.height + pad * 2),
                                   (255, 255, 255))
                canvas.paste(crop.convert("RGB"), (pad, pad))
                crop = canvas
                name = "f%03d_l%02d" % (index, line_index)
                crop_path = os.path.join(args.work, name + ".png")
                crop.save(crop_path)
                crops.append((name, crop_path))
            per_line.append(record)
        if per_line:
            weights = np.array([line["pixels"] for line in per_line], dtype=np.float64)
            rows.append({"frame": index,
                         "psnr_text": float(np.average([line["psnr"] for line in per_line],
                                                       weights=weights)),
                         "ink_iou": float(np.average([line["ink_iou"] for line in per_line],
                                                     weights=weights)),
                         "lines": per_line})

    texts = run_ocr(args.work, crops) if args.ocr else {}
    if args.ocr:
        # row["lines"] 是按 kinds 过滤后的行，顺序与这里再过滤一遍完全一致。
        for row in rows:
            for record, line_index in zip(row["lines"],
                                          [index for index, line in
                                           enumerate(frames[row["frame"]]["lines"])
                                           if line["kind"] in kinds]):
                name = "f%03d_l%02d" % (row["frame"], line_index)
                truth = normalize(frames[row["frame"]]["lines"][line_index]["text"])
                heard = normalize(texts.get(name, ""))
                record["ocr_cer"] = levenshtein(heard, truth) / float(max(1, len(truth)))
            row["ocr_cer"] = float(np.mean([record["ocr_cer"] for record in row["lines"]]))

    summary = {
        "dec": args.dec,
        "frames": len(rows),
        "psnr_text": round(float(np.mean([row["psnr_text"] for row in rows])), 2) if rows else 0.0,
        "ink_iou": round(float(np.mean([row["ink_iou"] for row in rows])), 3) if rows else 0.0,
    }
    if args.ocr:
        summary["ocr_cer"] = round(float(np.mean([row.get("ocr_cer", 0.0) for row in rows])), 3)
    # 分类型：正文（13px 深底浅字）与代码面板（12px 浅底深字）在 OCR 上的难度差一个数量级，
    # 混在一起的平均值会把「哪一类先糊」抹平。判据只看 body，其余两类是旁证。
    for kind in sorted(kinds):
        records = [record for row in rows for record in row["lines"] if record["kind"] == kind]
        if not records:
            continue
        summary["psnr_" + kind] = round(float(np.mean([r["psnr"] for r in records])), 2)
        summary["iou_" + kind] = round(float(np.mean([r["ink_iou"] for r in records])), 3)
        if args.ocr:
            summary["cer_" + kind] = round(float(np.mean([r.get("ocr_cer", 0.0) for r in records])), 3)
    with open(os.path.join(args.work, "metrics.json"), "w", encoding="utf-8") as handle:
        json.dump({"summary": summary, "frames": rows}, handle, ensure_ascii=False, indent=1)
    print(json.dumps(summary, ensure_ascii=False))


if __name__ == "__main__":
    main()
