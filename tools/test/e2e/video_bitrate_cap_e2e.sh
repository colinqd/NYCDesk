#!/usr/bin/env bash
# 码率硬上限的端到端验证：宿主 --bitrate N 发满屏不可压内容，客户端诚实地收，
# 断言宿主自己日志里的 `video_live kbps=` **每一秒**都不超过 N × 1.15。
#
# 为什么必须在宿主上量、而不是在探针里量：探针直接调编码器，绕过了发送侧的预算闸门
# （BitrateBudget）—— 而那道闸门正是这次要证明的东西。`video_live kbps` 是宿主
# 每秒实际写进通道的字节数，是最贴近"链路上真的发了多少"的口径。
#
# 用法：bash tools/test/e2e/video_bitrate_cap_e2e.sh [--bitrate 8000] [--sec 16] [--scene DIR]
# 退出码 0 = 每一秒都 ≤ 1.15×；1 = 有窗口超标（会打印超标的行）。
set -u
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
WORK="${NYCD_CAP_WORK:-$REPO/build/e2e/video-bitrate-cap}"
BITRATE=8000
SEC=16
SCENE="${NYCD_CAP_SCENE:-$REPO/build/e2e/scenes/noise1080}"
HOST_BIN="$REPO/build/win_media/nycdesk_host.exe"
CLIENT_BIN="$REPO/build/win_media/nycdesk_client.exe"

while [ $# -gt 0 ]; do
  case "$1" in
    --bitrate) BITRATE="$2"; shift 2 ;;
    --sec) SEC="$2"; shift 2 ;;
    --scene) SCENE="$2"; shift 2 ;;
    *) echo "未知参数：$1" >&2; exit 2 ;;
  esac
done

[ -x "$HOST_BIN" ] || { echo "缺 $HOST_BIN（先跑 tools/build/build_win_media.sh）"; exit 1; }
[ -d "$SCENE" ] || { echo "缺激励目录 $SCENE（生成：python tools/bench/mkdesk.py --out \"$SCENE\" --scene noise --frames 48）"; exit 1; }
rm -rf "$WORK"; mkdir -p "$WORK/iso/host" "$WORK/iso/client" "$WORK/iso/inst"

"$HOST_BIN" \
  --profile test \
  --identity-dir "$(cygpath -w "$WORK/iso/host")" \
  --instance-dir "$(cygpath -w "$WORK/iso/inst")" \
  --settings-file "$(cygpath -w "$WORK/iso/host-settings.json")" \
  --require-code ABCD12 \
  --listen 127.0.0.1:0 --print-port \
  --video --bitrate "$BITRATE" --fps 30 --print-state --echo-only \
  --stimulus-seq "$(cygpath -w "$SCENE")" \
  > "$WORK/host.log" 2>&1 &
HOST_PID=$!
trap 'kill $HOST_PID 2>/dev/null' EXIT

PORT=""
for _ in $(seq 1 200); do
  PORT=$(grep -m1 '^port=' "$WORK/host.log" 2>/dev/null | cut -d= -f2)
  [ -n "$PORT" ] && break
  sleep 0.1
done
[ -n "$PORT" ] || { echo "宿主没起来："; tail -20 "$WORK/host.log"; exit 1; }
PIN=$(grep -m1 '^session_tls=on spki_pin=' "$WORK/host.log" | sed 's/.*spki_pin=//')

"$CLIENT_BIN" --host 127.0.0.1 --port "$PORT" --code ABCD12 --peer-tls-pin "$PIN" \
  --identity-dir "$(cygpath -w "$WORK/iso/client")" \
  --receive-sec "$SEC" --stats-interval 4 > "$WORK/client.log" 2>&1
CLIENT_EXIT=$?
kill $HOST_PID 2>/dev/null
wait $HOST_PID 2>/dev/null
trap - EXIT

CAP_KBPS=$(( BITRATE * 115 / 100 ))
echo "bitrate=$BITRATE cap=$CAP_KBPS client_exit=$CLIENT_EXIT"
echo "每秒实际（video_live）："
grep '^video_live ' "$WORK/host.log" | sed 's/^video_live //'
OVER=$(grep '^video_live ' "$WORK/host.log" | sed 's/.* kbps=\([0-9.]*\).*/\1/' \
  | awk -v cap="$CAP_KBPS" '$1 + 0 > cap { print $1; }')
REFUSED=$(grep -c '^video_budget refused=' "$WORK/host.log" || true)
if [ -n "$OVER" ]; then
  echo "FAIL 有窗口超过 1.15×：$(echo "$OVER" | tr '\n' ' ')"
  echo "RESULT: FAIL"
  exit 1
fi
WINDOWS=$(grep -c '^video_live ' "$WORK/host.log" || true)
if [ "${WINDOWS:-0}" -lt 3 ]; then
  echo "FAIL 只有 ${WINDOWS} 个 1 秒窗口，样本不够判"
  echo "RESULT: FAIL"
  exit 1
fi
echo "PASS ${WINDOWS} 个窗口全部 ≤ ${CAP_KBPS} kbps（拒发日志 ${REFUSED} 行）"
echo "RESULT: PASS"
echo "日志：$WORK/{host,client}.log"
