#!/usr/bin/env bash
# 地板依据：在 1080×608@30 上扫码率，三条指标（文字区 PSNR / 墨迹 IoU / OCR 字符错误率）
# 与「源图自身」那一档对照，找文字还读得出来的最小码率。
#
# 两种场景都要量：
#   desk1080    —— 1:1 取可视区（1920 宽的桌面里截 1080），字是原生 13px。**判据用这一档。**
#   desk-scaled —— 「适应窗口」：桌面 1920×1080 缩到 1080×608，字只剩 7.3px。这一档的结论是
#                  「任何码率都读不出来」——糊的原因是缩放，不是码率，用来证明地板管不到它。
#
# 用法：bash tools/bench/run_floor_sweep.sh [工作目录] [码率列表...]
#   激励由 mkdesk.py 生成（本脚本不重生成，避免"量的时候换了一张图"）：
#     python tools/bench/mkdesk.py --out <work>/desk1080    --frames 48 --motion scroll
#     python tools/bench/mkdesk.py --out <work>/desk-scaled --frames 48 --motion scroll --downscale 1920x1080
#
# 产物：<work>/sweep.jsonl（每条一行）+ stdout 表格。
set -u
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
# 默认工作目录不再写死某个线程的旧目录（NYCD-356 F-19）；可用 NYCDESK_FLOOR_SWEEP_WORK 覆盖。
WORK="${1:-${NYCDESK_FLOOR_SWEEP_WORK:-${TMPDIR:-/tmp}/nycdesk-floor-sweep}}"
shift || true
RATES=("$@")
if [ ${#RATES[@]} -eq 0 ]; then
  RATES=(200 300 400 700 1000 1400 1800 2400)
fi
PROBE="$REPO/build/win_media/seq_roundtrip_probe.exe"
# 原生 exe 与 python.exe 都不认 /c/... 形态（会被当成 C:\c\...），一律转 Windows 形态再递进去。
ANALYZER=$(cygpath -w "$REPO/tools/bench/layout_quality.py")
WIN_WORK=$(cygpath -w "$WORK")
RESULTS="$WORK/sweep.jsonl"
: > "$RESULTS"

# 量哪些场景：默认两种 1080，量档位阶梯时用 SCENES="w1920 w1280 w960 w540"。
SCENES="${SCENES:-desk1080 desk-scaled}"
[ -x "$PROBE" ] || { echo "先跑 tools/build/build_win_media.sh（缺 $PROBE）"; exit 1; }
for scene in $SCENES; do
  [ -d "$WORK/$scene" ] || { echo "缺激励 $WORK/$scene"; exit 1; }
done

# 把探针与分析的 JSON 落成文件再合并：命令行的 JSON 里带 Windows 反斜杠，
# 直接拼进 python 字面量会变成非法转义（踩过一次）。
record() {
  local scene="$1" rate="$2" probe_json="$3" metrics_json="$4"
  PYTHONIOENCODING=utf-8 python - "$(cygpath -w "$RESULTS")" "$scene" "$rate" \
    "$probe_json" "$metrics_json" <<'PY'
import json, sys
results, scene, rate, probe_path, metrics_path = sys.argv[1:6]
probe = json.load(open(probe_path, encoding="utf-8")) if probe_path else {}
metrics = json.load(open(metrics_path, encoding="utf-8"))["summary"]
row = {"scene": scene, "rate": rate if rate == "src" else int(rate),
       "kbps": probe.get("kbps"), "peak": probe.get("peak_kbps"),
       "psnr_worst": probe.get("psnr_worst_db"), "psnr_text": metrics["psnr_text"],
       "ink_iou": metrics["ink_iou"], "ocr_cer": metrics.get("ocr_cer"),
       "iou_body": metrics.get("iou_body"), "cer_body": metrics.get("cer_body"),
       "psnr_body": metrics.get("psnr_body"), "frames": probe.get("frames"),
       "ok": probe.get("ok")}
with open(results, "a", encoding="utf-8") as handle:
    handle.write(json.dumps(row, ensure_ascii=False) + "\n")
PY
}

for scene in $SCENES; do
  seq="$WORK/$scene"
  # 源图基线：不做编解码，三条指标的「上限」（OCR 在源图上也有错误，必须拿它当参照）。
  src_dump="$WORK/src-$scene"
  rm -rf "$src_dump"; mkdir -p "$src_dump"
  # 帧数与探针一致：取 3 帧（首帧关键帧、中间、靠后），源图基线用同一组帧。
  total=$(ls "$seq"/*.bmp | wc -l)
  step=$(( total / 3 )); [ "$step" -lt 1 ] && step=1
  for frame in $(seq 0 "$step" $(( step * 2 ))); do
    cp "$(printf '%s/%03d.bmp' "$seq" "$frame")" "$(printf '%s/dec_%03d.bmp' "$src_dump" "$frame")"
  done
  PYTHONIOENCODING=utf-8 python "$ANALYZER" \
    --regions "$WIN_WORK\\$scene\\regions.json" --src "$WIN_WORK\\$scene" \
    --dec "$(cygpath -w "$src_dump")" --work "$(cygpath -w "$WORK/lq-src-$scene")" --ocr \
    > /dev/null
  record "$scene" src "" "$(cygpath -w "$WORK/lq-src-$scene/metrics.json")"

  for rate in "${RATES[@]}"; do
    dump="$WORK/dump-$scene-$rate"
    rm -rf "$dump"; mkdir -p "$dump"
    "$PROBE" --seq "$(cygpath -w "$seq")" --frames 48 --bitrate "$rate" \
      --dump "$(cygpath -w "$dump")" --dump-every 16 2>/dev/null | grep '^{' | tail -1 \
      > "$WORK/probe-$scene-$rate.json"
    PYTHONIOENCODING=utf-8 python "$ANALYZER" \
      --regions "$WIN_WORK\\$scene\\regions.json" --src "$WIN_WORK\\$scene" \
      --dec "$(cygpath -w "$dump")" --work "$(cygpath -w "$WORK/lq-$scene-$rate")" --ocr \
      > /dev/null
    record "$scene" "$rate" "$(cygpath -w "$WORK/probe-$scene-$rate.json")" \
      "$(cygpath -w "$WORK/lq-$scene-$rate/metrics.json")"
  done
done

PYTHONIOENCODING=utf-8 python - "$(cygpath -w "$RESULTS")" <<'PY'
import json, sys
rows = [json.loads(line) for line in open(sys.argv[1], encoding="utf-8") if line.strip()]
print("%-12s %6s %9s %8s %9s %7s %8s %8s" %
      ("scene", "kbps", "actual", "psnr@P", "psnr_text", "ink_iou", "iou_body", "cer_body"))
for row in rows:
    def fmt(value, digits=2):
        return "-" if value is None else (("%." + str(digits) + "f") % value)
    print("%-12s %6s %9s %8s %9s %7s %8s %8s" %
          (row["scene"], row["rate"], fmt(row["kbps"], 1), fmt(row["psnr_worst"]),
           fmt(row["psnr_text"]), fmt(row["ink_iou"], 3), fmt(row["iou_body"], 3),
           fmt(row["cer_body"], 3)))
PY
