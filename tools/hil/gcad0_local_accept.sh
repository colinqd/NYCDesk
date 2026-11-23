#!/usr/bin/env bash
# G-CAD-0 本机验收一条命令跑完（**解锁控制台后**使用）。
#
# 为什么要有这个脚本：验收项有 4 条路径 × (30 帧 / fps≥20 / 非黑比阈值) + 自检，
# 手敲命令容易漏参数（尤其 `--wake`：显示器休眠时三条路径都会「全黑」，漏了它就会得出错误结论）。
# 这个脚本什么都不改，只按固定顺序跑探针、把原始 JSON 追加到证据日志、最后给一张判定表。
#
# 前置：
#   1. bash tools/build/build_win_media.sh      # 产出 build/win_media/win_capture_probe.exe
#   2. 解锁控制台，打开记事本（最好再开个浏览器/资源管理器让画面有变化）
#
# 用法： bash tools/hil/gcad0_local_accept.sh
# 退出码：0 = 全部达标；1 = 有未达标项（原始 JSON 已落在 reports/evidence/gcad0-local/accept.log）

set -u
set -o pipefail

REPO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
PROBE="$REPO_ROOT/build/win_media/win_capture_probe.exe"
OUT_DIR="$REPO_ROOT/reports/evidence/gcad0-local"
LOG="$OUT_DIR/accept.log"

if [[ ! -x "$PROBE" ]]; then
  echo "找不到探针：$PROBE" >&2
  echo "先执行： bash tools/build/build_win_media.sh" >&2
  exit 2
fi
mkdir -p "$OUT_DIR"
: > "$LOG"
# 先删掉上一轮的 BMP：否则某一路这次没出帧时，第 3 步会拿旧图算指标，
# 看起来像「这次也成功了」——那是最坏的假证据。
rm -f "$OUT_DIR/wgc-display.bmp" "$OUT_DIR/dxgi.bmp" "$OUT_DIR/gdi.bmp" "$OUT_DIR/wgc-window.bmp"

FAILED=()

# 跑一条，判退出码（探针自己已按 frames/fps/非黑比三项判定，达标才 exit 0）
run() {
  local desc="$1"
  shift
  echo "---- $desc ----" >> "$LOG"
  if "$PROBE" "$@" >> "$LOG" 2>&1; then
    echo "PASS  $desc"
  else
    echo "FAIL  $desc"
    echo "      $(grep -a '"level"' "$LOG" | tail -n 1)"
    FAILED+=("$desc")
  fi
}

echo "== 0) 会话/桌面自检（锁屏时这里会出现 desktop_is_input=true 但画面仍是锁屏，需看 BMP 确认）=="
"$PROBE" --diagnose | tee -a "$LOG"
echo

echo "== 1) 四路径 30 帧 =="
run "wgc-display" --level wgc-display --frames 30 --wake --out "$OUT_DIR"
run "dxgi" --level dxgi --frames 30 --wake --out "$OUT_DIR"
run "gdi" --level gdi --frames 30 --wake --out "$OUT_DIR"
# 窗口腿默认用探针自带的激励窗（任何会话都存在）；要测真实应用窗口时设 WINDOW_TITLE，
# 例如 WINDOW_TITLE="记事本" 或某个 Chrome 窗口标题。静止窗口的 WGC 帧率天然偏低（内容驱动），
# 这类窗口只判「可见性」（非黑比），不要拿它当帧率证据。
WINDOW_TITLE="${WINDOW_TITLE:-nycdesk-stimulus}"
run "wgc-window($WINDOW_TITLE)" --level wgc-window --frames 30 --title "$WINDOW_TITLE" --out "$OUT_DIR"
echo

echo "== 2) 切级链 + 输入归一化自检 =="
run "selftest" --selftest --wake
echo

echo "== 3) BMP 全画面指标（独立口径，交叉核对非黑比）=="
for name in wgc-display dxgi gdi wgc-window; do
  bmp="$OUT_DIR/$name.bmp"
  if [[ -f "$bmp" ]]; then
    echo -n "  $name: "
    python "$REPO_ROOT/tests/hil/gcad0/ssim_compare.py" --ref "$bmp" --shot "$bmp" 2>&1 | sed -n '2p'
  else
    echo "  $name: 无 BMP（该路径没取到帧 —— 不要用别的路径的图冒充）"
  fi
done
echo

# 派生指标统一由脚本现算（不手抄，避免「重抓 BMP 后数字漂」）
"$BASH" "$REPO_ROOT/tools/hil/gcad0_metrics.sh" "$OUT_DIR" > /dev/null 2>&1 || true
echo

if [[ ${#FAILED[@]} -eq 0 ]]; then
  echo "PASS：全部达标（原始 JSON：$(cygpath -w "$LOG" 2>/dev/null || echo "$LOG")）"
  exit 0
fi

echo "FAIL：${#FAILED[@]} 项未达标 -> ${FAILED[*]}"
echo "原始 JSON：$(cygpath -w "$LOG" 2>/dev/null || echo "$LOG")"
echo "注意：非黑比是 black_frame 采样口径，纵向粒度 ≤ min_non_black_ratio/2（现默认 sample_budget 32768 + 不变量）；"
echo "      可靠检测下界是 3%（2% 是判据阈值而非保证），详见 black_frame.hpp「已知边界」与 reports/stage-c-qa-budget.md。"
exit 1
