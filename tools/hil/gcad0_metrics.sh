#!/usr/bin/env bash
# 由**现存的 BMP** 现算派生指标，写 reports/evidence/gcad0-local/metrics.tsv。
#
# 为什么要有这个脚本：README/报告里的「非黑比 / 均值」是派生数字，手抄必然漂 ——
# 重抓一次 BMP 之后手抄的数字就变成「同一行里描述与数字互相矛盾」（QA 连续抓到两次这类问题）。
# 所以：BMP 是唯一事实源，数字由本脚本现场算，任何需要引用数字的地方都指向 metrics.tsv。
#
# 输出列：name <TAB> width x height <TAB> non_black <TAB> mean_luma <TAB> stddev <TAB> bytes <TAB> sha256(前 16)
#
# 用法： bash tools/hil/gcad0_metrics.sh [证据目录]

set -u
set -o pipefail

REPO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
OUT_DIR="${1:-$REPO_ROOT/reports/evidence/gcad0-local}"
TSV="$OUT_DIR/metrics.tsv"

if [[ ! -d "$OUT_DIR" ]]; then
  echo "证据目录不存在：$OUT_DIR" >&2
  exit 2
fi

{
  printf 'name\tresolution\tnon_black\tmean_luma\tstddev\tbytes\tsha256_16\n'
  for bmp in "$OUT_DIR"/*.bmp; do
    [[ -f "$bmp" ]] || continue
    name=$(basename "$bmp" .bmp)
    # ssim_compare.py 自比：第 1 行是尺寸，第 2 行是非黑比/均值/标准差。
    line=$("$BASH" -c "python '$REPO_ROOT/tests/hil/gcad0/ssim_compare.py' --ref '$bmp' --shot '$bmp'" 2>/dev/null | sed -n '2p')
    resolution=$(python - "$bmp" <<'PY'
import struct, sys
with open(sys.argv[1], 'rb') as handle:
    data = handle.read(54)
width, height = struct.unpack_from('<ii', data, 18)
print(f"{width}x{abs(height)}")
PY
)
    non_black=$(printf '%s' "$line" | sed -n 's/.*非黑比 \([0-9.]*\).*/\1/p')
    mean=$(printf '%s' "$line" | sed -n 's/.*均值 \([0-9.]*\).*/\1/p')
    stddev=$(printf '%s' "$line" | sed -n 's/.*标准差 \([0-9.]*\).*/\1/p')
    bytes=$(wc -c < "$bmp" | tr -d ' ')
    digest=$(sha256sum "$bmp" | cut -c1-16)
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$resolution" "${non_black:--}" "${mean:--}" "${stddev:--}" "$bytes" "$digest"
  done
} > "$TSV"

echo "已生成 $(cygpath -w "$TSV" 2>/dev/null || echo "$TSV")"
cat "$TSV"

# 漂移探测器：文档里不允许再出现**手抄的 BMP 派生数字**（已经漂过两次：accept.log 一次、README 一次）。
# 有就红，逼着人删掉那列而不是「下次记得改」。
#
# 正则刻意要求「小数点后 ≥3 位」：派生指标由 ssim_compare.py 输出 4 位小数（如 0.4675），
# 而散文里的「非黑比 0」「门槛 0.5」「≈0.47」不会被误伤 —— 一个天天喊狼来了的守卫，
# 最后一定会被人加 `|| true` 绕过，那还不如没有。
DRIFT_RE='(非黑比|均值) [0-9]+\.[0-9]{3,}'
DRIFT_HITS=0
for doc in "$OUT_DIR/README.md" "$REPO_ROOT/reports/stage-c-gcad0-local.md"; do
  [[ -f "$doc" ]] || continue
  if grep -nE "$DRIFT_RE" "$doc" > /dev/null 2>&1; then
    echo "" >&2
    echo "⚠ $(basename "$doc") 里出现了手抄的 BMP 派生指标（派生值只能引 metrics.tsv）：" >&2
    grep -nE "$DRIFT_RE" "$doc" >&2
    DRIFT_HITS=1
  fi
done
if [[ "$DRIFT_HITS" != "0" ]]; then
  exit 1
fi
