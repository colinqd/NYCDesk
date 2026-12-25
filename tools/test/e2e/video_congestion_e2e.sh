#!/usr/bin/env bash
# 真拥塞的端到端复现：宿主 --(限速 TCP 代理)-- 客户端。
#
# 为什么需要它：NYCD-125 证明不了「真拥塞仍会降档」——`--max-recv-kbps` 实测不咬（预算 2 Mbps、
# 实收 3.8 Mbps），`--drop-video-rate` 是发送前丢帧（tx==rx、客户端 lost=0）。两者都绕过了
# "链路写不出去"这件事本身。这里在宿主与客户端之间插一层**真的按字节限速**的转发
# （tools/test/e2e/throttle_proxy.py），让链路容量成为唯一瓶颈。
#
# 断言只覆盖**实测能成立**的部分（2026-12-04 三次实测后重写）：
#   A1 拥塞真的压住了发送：限速窗口内宿主 `video_live` 的均值 fps ≤ 12（实测量级：
#      30 fps/8000 kbps → 0.8–10.8 fps），且**客户端实收**均值 ≤ 1.6×限速值。
#      为什么 A1b 换成客户端实收（2026-12-04）：宿主 `video_live kbps` 是编码器这一秒产出的
#      量，链路被压住时它照样 1.4 Mbps（实测限速 400 → video_live 1365–1662，客户端实收
#      263–397），拿它断言"链路压住了"断的是编码器，不是链路。窗口也从限速生效那一刻起算，
#      不再把启动 burst（8000 kbps）算进来 —— 那一版实测 2484 kbps 假红。
#   A2 放开后恢复（2026-12-04 NYCD-132 改口径）：连续 3 行 `video_live` 的
#      **target_kbps ≥ 6400 且 target_fps = 30 且宽度回到满档**；A2b 要求这个恢复发生在
#      放开后 RECOVERY_BUDGET(=10) 秒内。
#      为什么从"实测 kbps"改成"target_kbps"：实测那一版的通过与否取决于编码器的码控噪声 ——
#      同一个二进制两次跑，一次 28 s 过、一次 31 s 过，而它的稳态实发只有 3.9–6.8 Mbps 在
#      6400 上下抖（reports/NYCD-132.md §5.1 有逐行数据）。target 是**产品自己决定**的数，
#      不受编码器状态影响；实发速率另行如实报告，不作为恢复判据。
#   A2c 放抖：放开后 30 秒内，降档**簇**（3 秒内的连续降档算一次）≤ 2。
#   A3 拿到整帧：客户端落了最后一帧 BMP，尺寸等于目标宽度且不是全黑。
#
#   A4 真拥塞下自适应**真的降档**：限速窗口内至少一条 `adaptive step= reason=loss`，
#      降档顺序是 码率 → 帧率 → 分辨率，放开后升回满档。NYCD-128 曾把这条记为"不可证"
#      （reports/NYCD-128.md §3.4）—— 当时的真因不是判定规则错，而是宿主把整帧同步写进
#      socket，会话循环被堵到 ~0.8 Hz、"发送队列积压"永远采到 0，三条降档证据结构性为 0。
#      NYCD-129 把视频接进分级队列、把"在途积压折成链路毫秒"接成证据之后它变成可观测的，
#      所以这里必须有断言：没有断言的缺陷等于没人守着。
#   A4 还钉住一条硬指标：限速窗口内宿主收到的反馈样本率 >= 0.5 个/秒（NYCD-128 报的是
#      0.05 个/秒，而那个数字其实是把去重后的日志行数当成了样本数）。
#
#   A5（NYCD-132）会话循环不再被写 socket 堵住：限速窗口内 `host_tick` 的
#      `tick_p90_us` 的最大值 ≤ 50 ms、`tick_max_us` 的最大值 ≤ 200 ms。
#      改前实测一拍堵 1.25 s（16 条 ≥100 ms 的 host_slow_tick，累计 18.7 s/100 s）。
#      A5c 是归因：窗口内的慢拍只许来自写 socket 以外的原因 —— `host_slow_tick` 现在带
#      `blocked_us`（这一拍花在 SendSome 上的时间），要求为 0 条 ≥50 ms。
#      为什么需要它：实测有一次 7 秒的慢拍，`blocked_us` 全程为 0、同窗口 `video_stall
#      level=wgc silent_ms=9050` —— 那是采集层停了整个进程，不是发送路径。没有这条归因，
#      两种慢拍在日志里长得一模一样。
#   A6（NYCD-132）反馈样本端到端时延：限速窗口内 p90 ≤ 100 ms（改前 p90 652 ms / max 1163 ms）。
#
# 用法：
#   bash tools/test/e2e/video_congestion_e2e.sh                      # 限速 400 kbps，20s 后放开
#   bash tools/test/e2e/video_congestion_e2e.sh --rate-kbps 0 --expect clean  # 反证：不限速不该变差
#   bash tools/test/e2e/video_congestion_e2e.sh --release-at 9999 --receive-sec 20  # 反证：不放开就不恢复
set -u
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
WORK="${NYCD_E2E_WORK:-$REPO/build/e2e/video-congestion}"
RATE_KBPS=400
BITRATE=8000
RELEASE_AT=20
RECEIVE_SEC=100
RECOVERY_BUDGET=10
EXPECT=congestion
SCENE="${NYCD_E2E_SCENE:-$REPO/build/e2e/scenes/desk-scaled}"
HOST_BIN="$REPO/build/win_media/nycdesk_host.exe"
CLIENT_BIN="$REPO/build/win_media/nycdesk_client.exe"

while [ $# -gt 0 ]; do
  case "$1" in
    --rate-kbps) RATE_KBPS="$2"; shift 2 ;;
    --bitrate) BITRATE="$2"; shift 2 ;;
    --release-at) RELEASE_AT="$2"; shift 2 ;;
    --receive-sec) RECEIVE_SEC="$2"; shift 2 ;;
    --scene) SCENE="$2"; shift 2 ;;
    --work) WORK="$2"; shift 2 ;;
    --expect) EXPECT="$2"; shift 2 ;;
    *) echo "未知参数：$1" >&2; exit 2 ;;
  esac
done

[ -x "$HOST_BIN" ] || { echo "缺 $HOST_BIN（先跑 tools/build/build_win_media.sh）"; exit 1; }
[ -d "$SCENE" ] || { echo "缺激励目录 $SCENE（生成：python tools/bench/mkdesk.py --out \"$SCENE\" --frames 48 --motion scroll --downscale 1920x1080）"; exit 1; }
rm -rf "$WORK"; mkdir -p "$WORK/iso/host" "$WORK/iso/client" "$WORK/iso/inst"
RATE_FILE="$WORK/iso/rate.txt"

echo "scene=$SCENE rate_kbps=$RATE_KBPS release_at=${RELEASE_AT}s receive_sec=${RECEIVE_SEC}s expect=$EXPECT"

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

PORT=""
for _ in $(seq 1 200); do
  PORT=$(grep -m1 '^port=' "$WORK/host.log" 2>/dev/null | cut -d= -f2)
  [ -n "$PORT" ] && break
  sleep 0.1
done
[ -n "$PORT" ] || { echo "宿主没起来："; tail -20 "$WORK/host.log"; kill $HOST_PID 2>/dev/null; exit 1; }
PIN=$(grep -m1 '^session_tls=on spki_pin=' "$WORK/host.log" | sed 's/.*spki_pin=//')
echo "host port=$PORT pin=${PIN:0:16}…"

python "$(cygpath -w "$REPO/tools/test/e2e/throttle_proxy.py")" \
  --listen-port 0 --target "127.0.0.1:$PORT" --rate-kbps "$RATE_KBPS" \
  --rate-file "$(cygpath -w "$RATE_FILE")" > "$WORK/proxy.log" 2>&1 &
PROXY_PID=$!
PROXY_PORT=""
for _ in $(seq 1 100); do
  PROXY_PORT=$(grep -m1 '^throttle listen=' "$WORK/proxy.log" 2>/dev/null | sed 's/.*listen=[^:]*://; s/ .*//')
  [ -n "$PROXY_PORT" ] && break
  sleep 0.1
done
[ -n "$PROXY_PORT" ] || { echo "代理没起来："; cat "$WORK/proxy.log"; kill $HOST_PID $PROXY_PID 2>/dev/null; exit 1; }
echo "proxy port=$PROXY_PORT -> host:$PORT"

start_epoch=$(date +%s)
"$CLIENT_BIN" \
  --host 127.0.0.1 --port "$PROXY_PORT" --code ABCD12 --peer-tls-pin "$PIN" \
  --identity-dir "$(cygpath -w "$WORK/iso/client")" \
  --receive-sec "$RECEIVE_SEC" --stats-interval 2 \
  --save-frame "$(cygpath -w "$WORK/last-frame.bmp")" --save-frame-last \
  > "$WORK/client.log" 2>&1 &
CLIENT_PID=$!

# 停手：把限速改成 0（不限）。不重启进程、不断连接——否则恢复路径根本测不到。
sleep "$RELEASE_AT"
# 放开前一刻的三个计数：反馈样本数、已经发生的降档步数、以及 video_live 行数。
# 必须在改速率**之前**取：改动之后到达的样本已经属于"链路变好"的那一段。
FB_AT_RELEASE=$(grep -c '^fb_rx ' "$WORK/host.log" 2>/dev/null || true)
DEGRADE_AT_RELEASE=$(grep -c '^adaptive step=.* reason=loss' "$WORK/host.log" 2>/dev/null || true)
echo 0 > "$RATE_FILE"
LIVE_AT_RELEASE=$(grep -c '^video_live ' "$WORK/host.log" 2>/dev/null || true)
echo "released at +${RELEASE_AT}s（宿主已打 ${LIVE_AT_RELEASE} 行 video_live，1 行/秒）"

wait $CLIENT_PID; CLIENT_EXIT=$?
sleep 1
# 停进程要走 Windows 的 taskkill：MSYS 的 `kill` 对原生 exe 只是发信号，实测经常收不掉
# （残留的宿主会一直持有 `Local\` 单实例互斥量，下一次跑就报 `held_without_metadata`）。
# MSYS2_ARG_CONV_EXCL 是必须的：否则 `-F`/`-PID` 会被 MSYS 揉成路径（CREW 2026-11-26 的坑）。
stop_pid() {
  local pid="$1"
  [ -z "$pid" ] && return 0
  if command -v taskkill >/dev/null 2>&1; then
    MSYS2_ARG_CONV_EXCL="*" taskkill -F -PID "$pid" >/dev/null 2>&1
  fi
  kill "$pid" 2>/dev/null
  for _ in $(seq 1 50); do
    kill -0 "$pid" 2>/dev/null || return 0
    sleep 0.1
  done
  echo "warning: 进程 $pid 没能在 5 秒内退出"
}
stop_pid "$PROXY_PID"
stop_pid "$HOST_PID"
echo "client exit=$CLIENT_EXIT（0=收满时长正常退出，1=有错误）"

# ---- 断言 ----
FAILED=0
check() {
  local name="$1" condition="$2" detail="$3"
  # condition 是一段 shell 表达式（如 "[ 3 -le 12 ] && [ 3 -ge 0 ]"），必须求值而不是比字符串。
  if eval "$condition"; then
    echo "PASS $name $detail"
  else
    echo "FAIL $name $detail"
    FAILED=$((FAILED + 1))
  fi
}

# 窗口锚点：限速的起止时刻都取代理打出的墙钟（宿主/客户端/代理三个进程同一时基）。
# 为什么不用"行数索引"划窗口：放开那一刻宿主可能正好在 flush 日志，索引会与它抢拍 ——
# 实测漏掉过一行 7 秒的慢拍（tick_max_us=7009854 落在窗口之外），A5 因此假绿。
THROTTLE_WALL=$(grep -m1 -o 'throttle rate_kbps=[1-9][0-9]* wall_us=[0-9]*' "$WORK/proxy.log" 2>/dev/null | sed 's/.*wall_us=//')
RELEASE_WALL=$(grep -m1 -o 'throttle rate_kbps=0 wall_us=[0-9]*' "$WORK/proxy.log" 2>/dev/null | sed 's/.*wall_us=//')
echo "anchors: throttle_wall=${THROTTLE_WALL:-未知} release_wall=${RELEASE_WALL:-未知}"

# ---- A1：限速窗口内，链路真的把我们压住了 ----
# 统计口径：放开那一刻之前打出的每一行 `video_live`（1 行/秒）取均值。用均值而不是
# 单行峰值，是因为采一帧的落点决定单行波动很大（实测 0.8–10.8 fps）。
THROTTLE_MEAN=$(awk -v limit="${LIVE_AT_RELEASE:-0}" '
  /^video_live / { n++; if (n <= limit) {
      match($0, /fps=[0-9.]+/); fps += substr($0, RSTART + 4, RLENGTH - 4);
      match($0, / kbps=[0-9.]+/); kbps += substr($0, RSTART + 6, RLENGTH - 6); c++ } }
  END { if (c > 0) printf "%.2f %.1f %d", fps / c, kbps / c, c; else print "0 0 0" }' "$WORK/host.log")
MEAN_FPS=$(echo "$THROTTLE_MEAN" | cut -d' ' -f1)
MEAN_KBPS=$(echo "$THROTTLE_MEAN" | cut -d' ' -f2)
MEAN_N=$(echo "$THROTTLE_MEAN" | cut -d' ' -f3)
CEIL_KBPS=$(( RATE_KBPS * 16 / 10 ))
echo "throttle window: ${MEAN_N} 行均值 fps=$MEAN_FPS kbps=$MEAN_KBPS（限速 ${RATE_KBPS} kbps，上限 ${CEIL_KBPS}）"

# 自适应降档的次数照旧打出来（不用它做断言，见文件头「没有的断言」）。
DEGRADE_STEPS=$(grep -c '^adaptive step=.* reason=loss' "$WORK/host.log" 2>/dev/null || true)
STALE_DROPPED=$(grep -m1 "^video_stale dropped=" "$WORK/host.log" | grep -o "dropped=[0-9]*" | cut -d= -f2)
echo "diagnostics: adaptive_degrade=${DEGRADE_STEPS:-0} video_stale_dropped=${STALE_DROPPED:-none}"

if [ "$EXPECT" = "congestion" ]; then
  check A1a-fps-collapse "[ ${MEAN_FPS%.*} -le 12 ] && [ ${MEAN_FPS%.*} -ge 0 ]"     "限速窗口均值 fps=$MEAN_FPS ≤ 12"
  # A1b 量的是**客户端实收**，不是宿主的 `video_live kbps`：后者是编码器这一秒产出的量，
  # 链路被压住时它照样保持在 ~1.4 Mbps（实测限速 400 时 video_live=1365–1662，而客户端
  # 只收到 263–397）。拿它断言"链路压住了发送"，断的是编码器，不是链路。
  # 窗口从限速生效那一刻起：之前是启动 burst（8000 kbps），算进来等于在测启动。
  DELIVERED=$(awk -v start="${THROTTLE_WALL:-0}" -v stop="${RELEASE_WALL:-0}" '
    /^fb_rx / {
      match($0, /wall_us=[0-9]+/); w = substr($0, RSTART + 8, RLENGTH - 8) + 0
      match($0, /interval_ms=[0-9]+/); iv = substr($0, RSTART + 12, RLENGTH - 12) + 0
      match($0, /recv_bytes=[0-9]+/); by = substr($0, RSTART + 11, RLENGTH - 11) + 0
      if (start > 0 && w < start) next
      if (stop > 0 && w > stop) next
      if (iv <= 0) next
      kbps += by * 8.0 / iv; n++   # 字节×8/毫秒 = kbps（×8000 会把 3.5 Mbps 算成 3.5 Gbps）
    }
    END { if (n > 0) printf "%.0f %d", kbps / n, n; else print "0 0" }' "$WORK/host.log")
  DELIVERED_KBPS=$(echo "$DELIVERED" | cut -d' ' -f1)
  DELIVERED_N=$(echo "$DELIVERED" | cut -d' ' -f2)
  echo "delivered(客户端实收, 限速窗口 ${DELIVERED_N} 个样本): 均值 ${DELIVERED_KBPS} kbps（限速 ${RATE_KBPS}）"
  check A1b-kbps-pinned "[ ${DELIVERED_N:-0} -ge 5 ] && [ ${DELIVERED_KBPS:-999999} -le $CEIL_KBPS ]"     "限速窗口客户端实收均值=${DELIVERED_KBPS}kbps ≤ ${CEIL_KBPS}（1.6×限速，${DELIVERED_N} 个样本）"
else
  check A1a-fps-collapse "[ ${MEAN_FPS%.*} -ge 25 ]"     "不限速时均值 fps=$MEAN_FPS 应 ≥ 25（这条就是 A1a 的反证）"
  check A1b-kbps-pinned "[ ${MEAN_KBPS%.*} -ge 6400 ]"     "不限速时均值 kbps=$MEAN_KBPS 应 ≥ 6400（这条就是 A1b 的反证）"
fi

# ---- A2：放开之后回到满档 ----
# 恢复上限是"最高那次失败峰值×80%"（既有语义），所以码率断言用 RECOVER_CAP 而不是 8000；
# 分辨率/帧率必须是满的。判据是**连续 3 行**都达到，避免抢拍一行就宣布恢复。
LAST_LIVE=$(grep '^video_live ' "$WORK/host.log" | tail -1)
LAST_KBPS=$(echo "$LAST_LIVE" | grep -o "target_kbps=[0-9]*" | cut -d= -f2)
LAST_WIDTH=$(echo "$LAST_LIVE" | grep -o "width_target=[0-9]*" | cut -d= -f2)
FULL_WIDTH=$(PYTHONIOENCODING=utf-8 python -c "
import json, os, sys
design = json.load(open(os.path.join(sys.argv[1], 'regions.json'), encoding='utf-8'))
print(design['width'])" "$(cygpath -w "$SCENE")")
RECOVER_CAP=$(( 8000 * 80 / 100 ))
echo "final: target_kbps=${LAST_KBPS:-?} width_target=${LAST_WIDTH:-?} (满档 width=$FULL_WIDTH, 恢复上限=$RECOVER_CAP)"
# width_target=0 是协议里的「不缩放」（等于满档宽度），不是「没宽度」。
if [ "${LAST_WIDTH:-0}" = "0" ]; then LAST_WIDTH=$FULL_WIDTH; fi

# 恢复判据用 **target**（产品自己决定的数），不用实测 kbps：实测的通过与否取决于编码器
# 码控噪声（同一二进制两次 28 s / 31 s，稳态实发 3.9–6.8 Mbps 在 6400 上下抖）。
# 判据是**连续 3 行**都达到，避免抢拍一行就宣布恢复。
RECOVER_AFTER_RELEASE=$(awk -v start="${LIVE_AT_RELEASE:-0}" -v cap="$RECOVER_CAP" -v full="$FULL_WIDTH" '
  /^video_live / {
    n++
    if (n > start) {
      match($0, /target_kbps=[0-9]+/); kb = substr($0, RSTART + 12, RLENGTH - 12) + 0
      match($0, /fps_target=[0-9]+/); ft = substr($0, RSTART + 11, RLENGTH - 11) + 0
      match($0, /width_target=[0-9]+/); wt = substr($0, RSTART + 13, RLENGTH - 13) + 0
      if (wt == 0) { wt = full }   # width_target=0 = 不缩放 = 满档
      if (kb >= cap && ft == 30 && wt == full) { run++; if (run >= 3 && !found) { found = n - start } }
      else { run = 0 }
    }
  }
  END { print (found ? found : -1) }' "$WORK/host.log")
echo "recovery: ${RECOVER_AFTER_RELEASE}s（预算 ${RECOVERY_BUDGET}s，-1=整段没回到满档；判据 target_kbps≥$RECOVER_CAP 且 fps=30 且 width=$FULL_WIDTH，连续 3 行）"

check A2a-recovered "[ ${LAST_WIDTH:-0} -eq $FULL_WIDTH ] && [ ${RECOVER_AFTER_RELEASE:--1} -ge 0 ]"   "width=${LAST_WIDTH:-0}/$FULL_WIDTH 连续 3 行 target≥$RECOVER_CAP kbps / 30fps：${RECOVER_AFTER_RELEASE}s"
check A2b-recovery-budget "[ ${RECOVER_AFTER_RELEASE:--1} -ge 0 ] && [ ${RECOVER_AFTER_RELEASE:--1} -le $RECOVERY_BUDGET ]"   "回到满档用了 ${RECOVER_AFTER_RELEASE}s / 预算 ${RECOVERY_BUDGET}s"

# A3：整帧——落盘的最后一帧尺寸对得上、不是全黑（黑帧会是"收到了但拼不出来"的假通过）。
FRAME_OK=0
if [ -f "$WORK/last-frame.bmp" ]; then
  FRAME_OK=$(python - "$(cygpath -w "$WORK/last-frame.bmp")" "$FULL_WIDTH" <<'PY'
import sys
from PIL import Image
import numpy as np
image = Image.open(sys.argv[1]).convert("L")
width = int(sys.argv[2])
data = np.asarray(image)
ok = 1 if (image.width == width and data.mean() > 16.0) else 0
print(ok)
PY
)
fi
# ---- A4：真拥塞下的自适应（NYCD-129）----
if [ "$EXPECT" = "congestion" ]; then
  FB_RATE=$(awk -v n="${FB_AT_RELEASE:-0}" -v sec="$RELEASE_AT" 'BEGIN { printf "%.2f", (sec > 0 ? n / sec : 0) }')
  # 用 awk 比小数：bash 的 [ -ge ] 只认整数，1.55 会报 integer expression expected。
  check A4a-feedback-rate "awk 'BEGIN{exit !(${FB_RATE:-0} >= 0.5)}'"     "限速窗口内宿主收到 ${FB_AT_RELEASE:-0} 个反馈样本（${FB_RATE} 个/秒，要求 >= 0.5）"
  check A4b-degrade-happened "[ ${DEGRADE_AT_RELEASE:-0} -ge 1 ]"     "限速窗口内降档步数=${DEGRADE_AT_RELEASE:-0}（要求 >= 1）"
  # 顺序：码率 → 帧率 → 分辨率。用每条的 rank 单调不减来判，顺带数出三类各出现没有。
  ORDER=$(awk '
    /^adaptive step=.* reason=loss/ {
      match($0, /step=[a-z]+/); kind = substr($0, RSTART + 5, RLENGTH - 5)
      rank = (kind == "bitrate") ? 0 : ((kind == "fps") ? 1 : 2)
      if (rank < last) bad = 1
      last = rank; seen[kind] = 1
    }
    END { print (bad ? 0 : 1), (seen["bitrate"] ? 1 : 0), (seen["fps"] ? 1 : 0), (seen["resolution"] ? 1 : 0) }'     "$WORK/host.log")
  ORDER_OK=$(echo "$ORDER" | cut -d' ' -f1)
  SEEN_B=$(echo "$ORDER" | cut -d' ' -f2)
  SEEN_F=$(echo "$ORDER" | cut -d' ' -f3)
  SEEN_R=$(echo "$ORDER" | cut -d' ' -f4)
  echo "degrade ladder: bitrate=$SEEN_B fps=$SEEN_F resolution=$SEEN_R 顺序正确=$ORDER_OK"
  # 断言的是**顺序**，不是"三档都要走到"：控制器只降到够用的那一档（降档只认拥塞证据，
  # 见 adaptive_rate.cpp），要求三档必然出现等于要求它过度降档 —— 那种断言会在"降到帧率
  # 就够"的场合假红，反过来逼人去改判据。
  check A4c-ladder-order "[ $ORDER_OK -eq 1 ] && [ $SEEN_B -eq 1 ]"     "降档顺序 码率→帧率→分辨率（依次出现 $SEEN_B/$SEEN_F/$SEEN_R，顺序正确=$ORDER_OK）"
  RECOVER_STEPS=$(grep -c '^adaptive step=.* reason=recover' "$WORK/host.log" 2>/dev/null || true)
  LAST_FPS_TARGET=$(echo "$LAST_LIVE" | grep -o "fps_target=[0-9]*" | cut -d= -f2)
  check A4d-ladder-recovers "[ ${RECOVER_STEPS:-0} -ge 1 ] && [ "${LAST_FPS_TARGET:-0}" = "30" ] && [ ${LAST_KBPS:-0} -ge $RECOVER_CAP ]"     "放开后升档步数=${RECOVER_STEPS:-0}、最后一帧 target_fps=${LAST_FPS_TARGET:-?}、target_kbps=${LAST_KBPS:-?}"
fi

# ---- A2c：放开之后不许来回抖（NYCD-132）----
# 抖动 = 一次**孤立**的降档：降档后 3 秒内又降一次算同一簇，簇才计数。
# 口径来自任务书：「降档后 3 秒内不再降第二档算一次抖动」。放开后 30 秒的窗口。
JITTER=$(awk -v release="${RELEASE_WALL:-0}" -v gap=3000000 -v win=30000000 '
  /^fb_rx / {
    match($0, /wall_us=[0-9]+/); now = substr($0, RSTART + 8, RLENGTH - 8) + 0
    next
  }
  /^adaptive step=.* reason=loss/ {
    if (release > 0 && (now < release || now > release + win)) next
    if (last == 0 || now - last >= gap) { clusters++ }
    last = now
  }
  END { print (clusters ? clusters : 0) }' "$WORK/host.log")
echo "jitter: ${JITTER} 簇（放开后 30s 内，release_wall=${RELEASE_WALL:-未知}）"
if [ "$EXPECT" = "congestion" ] && [ -n "${RELEASE_WALL:-}" ]; then
  check A2c-no-flap "[ ${JITTER:-99} -le 2 ]" "放开后 30 秒内降档簇=${JITTER}（要求 ≤ 2，3 秒内的连续降档算一簇）"
fi

# ---- A5：会话循环不再被写 socket 堵住（NYCD-132）----
# 判据：限速窗口内每秒 p90 的最差值 ≤ 50 ms，单拍最长 ≤ 200 ms（Captain 定的验收）。
# A5c 是归因：慢拍里不许有"写 socket 造成的"。`blocked_us` = 这一拍花在 SendSome 上的时间，
# 它才是"发送不再阻塞 Tick"的直接判据 —— 一个 7 秒的慢拍如果 blocked_us≈0，那它来自
# 采集层或调度（实测出现过：video_stall level=wgc 期间整个进程停了 7 秒），不是这条验收没做到。
# 改前实测：一拍堵 1.25 s，30 秒累计阻塞 12.7 s。
TICK_STATS=$(awk -v start="${THROTTLE_WALL:-0}" -v stop="${RELEASE_WALL:-0}" -v rate="$RATE_KBPS" '
  /^host_tick / {
    match($0, /wall_us=[0-9]+/); w = substr($0, RSTART + 8, RLENGTH - 8) + 0
    if (rate > 0 && start > 0 && w < start) next          # 限速之前不算
    if (rate > 0 && stop > 0 && w > stop) next            # 放开之后不算
    match($0, /tick_p90_us=[0-9]+/); p90 = substr($0, RSTART + 12, RLENGTH - 12) + 0
    match($0, /tick_max_us=[0-9]+/); mx = substr($0, RSTART + 12, RLENGTH - 12) + 0
    rows++; if (p90 > worst_p90) worst_p90 = p90
    if (mx > worst_max) worst_max = mx
  }
  END { printf "%d %d %d", rows + 0, worst_p90 + 0, worst_max + 0 }' "$WORK/host.log")
TICK_ROWS=$(echo "$TICK_STATS" | cut -d' ' -f1)
TICK_P90=$(echo "$TICK_STATS" | cut -d' ' -f2)
TICK_MAX=$(echo "$TICK_STATS" | cut -d' ' -f3)
SLOW_TICKS=$(grep -c '^host_slow_tick ' "$WORK/host.log" 2>/dev/null || true)
SLOW_TICKS_WRITE=$(awk '
  /^host_slow_tick / {
    match($0, /blocked_us=[0-9]+/); b = substr($0, RSTART + 11, RLENGTH - 11) + 0
    if (b >= 50000) bad++
    if (b > worst) worst = b
  }
  END { printf "%d %d", bad + 0, worst + 0 }' "$WORK/host.log")
SLOW_WRITE_N=$(echo "$SLOW_TICKS_WRITE" | cut -d' ' -f1)
SLOW_WRITE_MAX=$(echo "$SLOW_TICKS_WRITE" | cut -d' ' -f2)
echo "tick: ${TICK_ROWS} 行（限速窗口），最差 p90=${TICK_P90}us 单拍最长=${TICK_MAX}us；慢拍 ${SLOW_TICKS:-0} 条，其中写造成的 ${SLOW_WRITE_N} 条（单拍写最久 ${SLOW_WRITE_MAX}us）"
if [ "$EXPECT" = "congestion" ]; then
  check A5a-tick-p90 "[ ${TICK_ROWS:-0} -ge 3 ] && [ ${TICK_P90:-999999999} -le 50000 ]"     "限速窗口内 Tick p90 最差 ${TICK_P90}us（要求 ≤ 50000us，共 ${TICK_ROWS} 行）"
  check A5b-tick-max "[ ${TICK_MAX:-999999999} -le 200000 ]"     "限速窗口内单拍最长 ${TICK_MAX}us（要求 ≤ 200000us）；≥100ms 的慢拍 ${SLOW_TICKS:-0} 条"
  check A5c-no-write-stall "[ ${SLOW_WRITE_N:-99} -eq 0 ]"     "慢拍中由写 socket 造成的 ${SLOW_WRITE_N} 条（要求 0；单拍写最久 ${SLOW_WRITE_MAX}us，要求 < 50000us）"
fi

# ---- A6：反馈样本端到端时延（NYCD-132）----
# 宿主与客户端是同一台机器上的两个进程，两边都打墙钟微秒（WallUs）：按样本序号 n 配对，
# 时延 = fb_rx.wall_us - fb_tx.wall_us。只统计**限速窗口内发出**的样本（那里才被堵过）。
FB_LAT=$(awk -v release="${RELEASE_WALL:-0}" '
  FNR == NR {
    if ($1 == "fb_tx") {
      for (i = 1; i <= NF; ++i) {
        if ($i ~ /^n=/) { split($i, a, "="); n = a[2] + 0 }
        if ($i ~ /^wall_us=/) { split($i, b, "="); t = b[2] + 0 }
      }
      tx[n] = t
    }
    next
  }
  /^fb_rx / {
    nn = -1; w = 0
    for (i = 1; i <= NF; ++i) {
      if ($i ~ /^n=/) { split($i, a, "="); nn = a[2] + 0 }
      if ($i ~ /^wall_us=/) { split($i, b, "="); w = b[2] + 0 }
    }
    if (nn < 0 || !(nn in tx)) next
    if (release > 0 && tx[nn] > release) next      # 只算放开之前发出的样本
    d = w - tx[nn]
    if (d < 0) next
    lat[++cnt] = d
  }
  END {
    for (i = 2; i <= cnt; ++i) { v = lat[i]; j = i - 1
      while (j >= 1 && lat[j] > v) { lat[j + 1] = lat[j]; --j }
      lat[j + 1] = v }
    if (cnt == 0) { print "0 0 0 0"; exit }
    p = function_p ? 0 : 0
    p50 = lat[int((cnt - 1) * 0.50) + 1]
    p90 = lat[int((cnt - 1) * 0.90) + 1]
    printf "%d %.1f %.1f %.1f", cnt, p50 / 1000.0, p90 / 1000.0, lat[cnt] / 1000.0
  }' "$WORK/client.log" "$WORK/host.log")
FB_N=$(echo "$FB_LAT" | cut -d' ' -f1)
FB_P50=$(echo "$FB_LAT" | cut -d' ' -f2)
FB_P90=$(echo "$FB_LAT" | cut -d' ' -f3)
FB_MAX=$(echo "$FB_LAT" | cut -d' ' -f4)
echo "feedback latency (限速窗口): n=${FB_N} p50=${FB_P50}ms p90=${FB_P90}ms max=${FB_MAX}ms"
if [ "$EXPECT" = "congestion" ]; then
  check A6a-feedback-latency-p90 "[ ${FB_N:-0} -ge 5 ] && awk 'BEGIN{exit !(${FB_P90:-999} <= 100)}'"     "反馈样本 ${FB_N} 个，端到端 p90=${FB_P90}ms（要求 ≤ 100ms）"
fi

check A3-whole-frame "[ ${FRAME_OK:-0} -eq 1 ]" "最后一帧 bmp 尺寸/亮度检查=${FRAME_OK:-0}"

# ---- A7：单拍时长（NYCD-134）----
# 量的是**一整轮会话循环**（读 socket + 采集 + 编码 + 发送），窗口 60 秒。
# 为什么必须进 e2e 而且要进断言：NYCD-132 在这同一条链路上实测到 7–9 秒的完全停顿，
# 而当时唯一的慢拍计时区间只包着 `session.Pump()` —— 采集侧的停顿在日志里没有家，
# 于是原因只能从「后端名是 wgc」去猜（那次猜错了，见 reports/NYCD-134.md §1）。
# `loop_span` 是那一拍的分布账；坏输入下它会红，红/绿记录见同报告 §5。
field_of() {  # $1 = 一整行，$2 = 键名（按 ^key= 精确匹配，budget_p99_us 不会被当成 p99_us）
  printf '%s\n' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p" | head -1
}
SPAN_LINE=$(awk '/^loop_span /{line=$0} END{print line}' "$WORK/host.log")
SPAN_WINDOW=$(field_of "$SPAN_LINE" window_s)
SPAN_SAMPLES=$(field_of "$SPAN_LINE" samples)
SPAN_P99=$(field_of "$SPAN_LINE" p99_us)
SPAN_MAX=$(field_of "$SPAN_LINE" max_us)
SPAN_OK=$(field_of "$SPAN_LINE" budget_ok)
check A7-tick-span "[ -n \"${SPAN_LINE:-}\" ] && [ ${SPAN_WINDOW:-0} -ge 60 ] && [ ${SPAN_SAMPLES:-0} -gt 0 ] && [ \"${SPAN_OK:-0}\" -eq 1 ] && [ ${SPAN_P99:-999999999} -le 100000 ] && [ ${SPAN_MAX:-999999999} -le 250000 ]" "60s 窗口 samples=${SPAN_SAMPLES:-?} p99=${SPAN_P99:-?}us max=${SPAN_MAX:-?}us（要求 p99<=100000、max<=250000）"
# 同一件事的单拍明细：`host_slow_loop` 记的是"哪一拍慢、慢在哪一侧"（pump_us = 读/写 socket）。
SLOW_LOOP_MAX=$(awk '/^host_slow_loop /{for(i=1;i<=NF;i++) if ($i ~ /^dur_us=/) {sub("dur_us=","",$i); if ($i+0 > m) m = $i+0}} END{print m+0}' "$WORK/host.log")
check A7b-slow-loop "[ ${SLOW_LOOP_MAX:-0} -le 250000 ]" "最慢一整拍=${SLOW_LOOP_MAX:-0}us（host_slow_loop 的最大 dur_us，0 = 一条都没有）"

if [ "$FAILED" -eq 0 ]; then
  echo "RESULT: PASS expect=$EXPECT"
else
  echo "RESULT: FAIL ($FAILED 条断言没通过)"
fi
echo "日志：$WORK/{host,client,proxy}.log"
exit $([ "$FAILED" -eq 0 ] && echo 0 || echo 1)
