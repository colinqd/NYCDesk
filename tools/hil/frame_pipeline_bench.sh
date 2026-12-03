#!/usr/bin/env bash
# 四段管线基准（NYCD-113）：一帧的耗时拆成 抓屏 / 缩放 / 编码 / 发送，并对照真宿主进程。
#
# 两套口径，各自回答一个问题：
#   * probe   —— frame_pipeline_probe：分段计时，本机抓屏 + 回环假接收端，**不经过宿主**。
#                回答「这一段花多久」。不带 --paced 是背靠背跑（量每帧成本），带 --paced
#                是按宿主的节拍规则跑（量那套规则的产物）。
#   * session —— 真 nycdesk_host.exe + 真 nycdesk_client.exe 走回环，宿主开
#                NYCDESK_CAPTURE_TRACE=1。回答「整条链路实际出多少帧」，并给出宿主自己
#                记的 capture_frame(copy_us) —— 这是唯一能证明「宿主的抓屏与探针量的是同一件事」
#                的证据。
#
# 激励由 frame_pipeline_probe 的 --stimulus-only 子模式画（一个不抢焦点的置顶窗）：
#   full  = 铺满主屏、每 16ms 变一次 —— 「整屏都在动」；
#   local = 右下角 320×240 —— 「局部在动」。
# **不注入任何输入**（不调 SendInput/keybd_event/mouse_event）。跑 full 时屏幕会被盖住几秒。
#
# 用法（仓库根）：
#   bash tools/hil/frame_pipeline_bench.sh                # 全跑
#   bash tools/hil/frame_pipeline_bench.sh --probe-only
#   bash tools/hil/frame_pipeline_bench.sh --session-only
#   bash tools/hil/frame_pipeline_bench.sh --bitblt-only
# 产物：reports/evidence/frame-pipeline/<tag>/ 下的 *.out / *.err / summary.tsv
# 退出码：0 = 全部跑完（本脚本不判达标，数字看 summary.tsv）；2 = 环境缺产物。

set -u

REPO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD_DIR="${NYCDESK_WIN_MEDIA_BUILD_DIR:-$REPO_ROOT/build/win_media}"
PROBE="$BUILD_DIR/frame_pipeline_probe.exe"
HOST_EXE="$BUILD_DIR/nycdesk_host.exe"
CLIENT_EXE="$BUILD_DIR/nycdesk_client.exe"

MODE="${1:-all}"
TAG=$(date +%Y%m%d-%H%M%S)
OUT="$REPO_ROOT/reports/evidence/frame-pipeline/$TAG"
FRAMES="${NYCDESK_BENCH_FRAMES:-120}"
SESSION_SECONDS="${NYCDESK_BENCH_SESSION_SECONDS:-6}"

if [[ ! -f "$PROBE" ]]; then
  echo "FAIL: 缺 $PROBE（先 bash tools/build/build_win_media.sh）" >&2
  exit 2
fi
if [[ "$MODE" != "--probe-only" && "$MODE" != "--bitblt-only" ]]; then
  if [[ ! -f "$HOST_EXE" || ! -f "$CLIENT_EXE" ]]; then
    echo "FAIL: 缺 nycdesk_host.exe / nycdesk_client.exe" >&2
    exit 2
  fi
fi
mkdir -p "$OUT"
SUMMARY="$OUT/summary.tsv"
printf 'kind\tsettings\trows\n' > "$SUMMARY"

# 宿主与客户端都是前台跑完的短进程，但宿主无限帧，必须由脚本收工。
HOST_PID=""
STIMULUS_PID=""

stop_pid() {
  local pid="$1"
  [[ -z "$pid" ]] && return 0
  kill "$pid" 2>/dev/null || true
  sleep 0.2
  kill -9 "$pid" 2>/dev/null || true
}

cleanup() {
  stop_pid "$STIMULUS_PID"
  stop_pid "$HOST_PID"
}
trap cleanup EXIT INT TERM

# ---------------------------------------------------------------------------
# probe：分段计时
# ---------------------------------------------------------------------------
run_probe() {
  local level="$1" motion="$2"; shift 2
  local tag="probe-$level-$motion"
  for flag in "$@"; do tag="$tag-${flag#--}"; done
  "$PROBE" --level "$level" --motion "$motion" --frames "$FRAMES" "$@" \
      > "$OUT/$tag.out" 2> "$OUT/$tag.err"
  local rc=$?
  grep -E "^(frame_pipeline|stage_p50_ms|stage_p95_ms|period)" "$OUT/$tag.err" \
      | sed "s/^/[$tag] /" | tee -a "$SUMMARY"
  printf 'probe\t%s rc=%d\n' "$tag" "$rc" >> "$SUMMARY"
}

# ---------------------------------------------------------------------------
# session：真宿主 + 真客户端 + 抓屏计时
# ---------------------------------------------------------------------------
run_session() {
  local capture="$1" motion="$2"
  # 宿主 CLI 的名字是 wgc|dxgi|gdi（ParseCapture），探针用的是档位名 wgc-display。
  local host_capture="$capture"
  [[ "$capture" == "wgc-display" ]] && host_capture="wgc"
  local tag="session-$capture-$motion"
  local host_out="$OUT/$tag.host.out"
  local host_err="$OUT/$tag.host.err"

  "$PROBE" --stimulus-only --motion "$motion" --frames $((SESSION_SECONDS + 25)) > /dev/null 2>&1 &
  STIMULUS_PID=$!
  sleep 0.8

  NYCDESK_CAPTURE_TRACE=1 "$HOST_EXE" --listen 127.0.0.1:0 --print-port --video \
      --fps 30 --bitrate 8000 --frames 0 --allow-unauthenticated --capture "$host_capture" \
      > "$host_out" 2> "$host_err" &
  HOST_PID=$!

  local port="" pin="" i
  for i in $(seq 1 100); do
    port=$(grep -m1 '^port=' "$host_out" 2>/dev/null | cut -d= -f2)
    pin=$(grep -m1 'spki_pin=' "$host_out" 2>/dev/null | sed 's/.*spki_pin=//')
    [[ -n "$port" && -n "$pin" ]] && break
    sleep 0.1
  done
  if [[ -z "$port" || -z "$pin" ]]; then
    echo "[$tag] FAIL: 宿主没打印 port/spki_pin（见 $host_out）" | tee -a "$SUMMARY"
    stop_pid "$HOST_PID"; HOST_PID=""
    stop_pid "$STIMULUS_PID"; STIMULUS_PID=""
    return 1
  fi

  "$CLIENT_EXE" --host 127.0.0.1 --port "$port" --peer-tls-pin "$pin" \
      --receive-sec "$SESSION_SECONDS" --stats-interval 1 \
      > "$OUT/$tag.client.out" 2> "$OUT/$tag.client.err"

  stop_pid "$HOST_PID"; HOST_PID=""
  stop_pid "$STIMULUS_PID"; STIMULUS_PID=""
  sleep 0.3

  # 宿主的抓屏计时（NYCDESK_CAPTURE_TRACE=1 的 capture_frame 行）与实时帧率。
  local frames copy_p50 copy_p95 live
  frames=$(grep -c 'capture_frame' "$host_err" 2>/dev/null || echo 0)
  copy_p50=$(grep -o 'copy_us=[0-9]*' "$host_err" 2>/dev/null | cut -d= -f2 | sort -n \
      | awk '{a[NR]=$1} END {if (NR) print a[int((NR+1)/2)]; else print 0}')
  copy_p95=$(grep -o 'copy_us=[0-9]*' "$host_err" 2>/dev/null | cut -d= -f2 | sort -n \
      | awk '{a[NR]=$1} END {if (NR) print a[int(NR*0.95)]; else print 0}')
  {
    printf '[%s] capture_frames=%s copy_p50_us=%s copy_p95_us=%s\n' "$tag" "$frames" "$copy_p50" "$copy_p95"
    grep -E '^video_live' "$host_out" | sed "s/^/[$tag] /"
    grep -E 'capture_diag backend=.* stage=ready' "$host_err" | sed "s/^/[$tag] /"
  } | tee -a "$SUMMARY"
  printf 'session\t%s\n' "$tag" >> "$SUMMARY"
}

# ---------------------------------------------------------------------------
# bitblt：同一个屏幕、同一时刻，CAPTUREBLT 与不带它的差价
# ---------------------------------------------------------------------------
run_bitblt() {
  local motion="${1:-full}"
  local tag="bitblt-$motion"
  "$PROBE" --stimulus-only --motion "$motion" --frames 30 > /dev/null 2>&1 &
  local stim=$!
  sleep 0.8
  "$PROBE" --bitblt-split --frames "$FRAMES" > "$OUT/$tag.out" 2> "$OUT/$tag.err"
  kill "$stim" 2>/dev/null || true
  grep -E '^gdi_bitblt' "$OUT/$tag.err" | sed "s/^/[$tag] /" | tee -a "$SUMMARY"
}

# 缩放微基准：HALFTONE vs COLORONCOLOR、DIB 源 vs 堆源（不需要激励窗，纯 CPU）。
run_scale_split() {
  local tag="scale-split"
  "$PROBE" --scale-split --frames "$FRAMES" > "$OUT/$tag.out" 2> "$OUT/$tag.err"
  grep -E '^gdi_scale' "$OUT/$tag.err" | sed "s/^/[$tag] /" | tee -a "$SUMMARY"
}

case "$MODE" in
  --probe-only)
    for level in gdi wgc-display; do
      for motion in drag local; do
        run_probe "$level" "$motion" --like-host --text-protect
        run_probe "$level" "$motion" --like-host --text-protect --paced
      done
    done
    ;;
  --session-only)
    for capture in gdi wgc-display; do
      for motion in drag local; do run_session "$capture" "$motion"; done
    done
    ;;
  --bitblt-only)
    run_bitblt drag
    run_scale_split
    ;;
  *)
    run_bitblt drag
    run_scale_split
    for level in gdi wgc-display; do
      for motion in drag local; do
        run_probe "$level" "$motion" --like-host --text-protect
        run_probe "$level" "$motion" --like-host --text-protect --paced
      done
    done
    for capture in gdi wgc-display; do
      for motion in drag local; do run_session "$capture" "$motion"; done
    done
    ;;
esac

echo "== 证据目录：$OUT"
