#!/usr/bin/env bash
# keyframe_request（id=7）端到端自测：真 host + 真 client，loopback 闭环。
#
# 为什么要这个脚本：`FrameAssembler::PollKeyframeRequest()` 长期**全仓零调用者**——
# 组帧器一直在正确判定「该重同步了」，但没有任何一层把它变成线上的 session.keyframe_request，
# 于是「丢包后花屏不恢复」在真机上表现为偶发且不可诊断；单测再绿也证明不了接线存在。
#
# 验的四跳（少任何一跳这条链就是断的）：
#   1. 整帧丢失 → 组帧器的跨帧跳跃判定（host 侧 --drop-video-frames 15:3 制造真实丢帧，
#      不是脚本直接发请求——直接发只能证明编码器会听话）；
#   2. 判定被泵成线上消息：client 打印 `keyframe_request_sent reason=Gap frame_id=18`；
#   3. 对端编码器真的被要求出 IDR：host 打印 `keyframe_force ... encoder=ok`；
#   4. 下一个包真的变成 IDR：host 打印 `keyframe_idr frame_id=.. forced=1`，
#      client 收到该 IDR 并打印 `keyframe_idr_rx`。
#
# 为什么 keyframes=2 才是对的：GOP 间隔是 60 帧，第 0 帧是首个 IDR，19 帧内如果强制
# 关键帧没生效就只会看到 1 个；客户端断言「请求后的新 IDR」正是这两者之差。
#
# 为什么宿主必须带 --no-static-skip：激励图是一张**静止**的合成图，而静止跳帧
# （2026-12-01 起是产品行为）会在 streak=3 之后一帧都不发 —— 整个会话只出 3 帧
# （`video_tx frames=3`），15 号帧永远不会出现，`--drop-video-frames 15:3` 也就
# 无从注入，五条断言必然全 FAIL（2026-12-01 NYCD-76 实测）。用对照开关先把
# 「静止不发帧」关掉，这条自测量的才是丢帧→请求→IDR 这条链本身。
#
# 用法（仓库根）：bash tools/test/keyframe-selftest.sh
# 退出码：0 = PASS；1 = FAIL；2 = 环境错误（缺 exe / 缺激励图生成器）。

set -u

REPO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD_DIR="${NYCDESK_WIN_MEDIA_BUILD_DIR:-$REPO_ROOT/build/win_media}"
HOST_EXE="$BUILD_DIR/nycdesk_host.exe"
CLIENT_EXE="$BUILD_DIR/nycdesk_client.exe"
PROBE_EXE="$BUILD_DIR/mf_encode_probe.exe"

for exe in "$HOST_EXE" "$CLIENT_EXE" "$PROBE_EXE"; do
  if [[ ! -f "$exe" ]]; then
    echo "FAIL: 找不到 $exe（先 bash tools/build/build_win_media.sh）" >&2
    exit 2
  fi
done

LOG_DIR="${TMPDIR:-/tmp}/nycdesk-keyframe-selftest-$$"
mkdir -p "$LOG_DIR"
HOST_LOG="$LOG_DIR/host.out"
CLIENT_LOG="$LOG_DIR/client.out"
STIMULUS="$LOG_DIR/stimulus.bmp"
HOST_PID=""

cleanup() {
  if [[ -n "$HOST_PID" ]] && kill -0 "$HOST_PID" 2>/dev/null; then
    kill "$HOST_PID" 2>/dev/null
    wait "$HOST_PID" 2>/dev/null
  fi
  rm -rf "$LOG_DIR"
}
trap cleanup EXIT

# 激励图：与 smoke-video-e2e.ps1 同一份生成器（探针只在 tests/ 里，产品代码不含造图逻辑）。
if ! "$PROBE_EXE" --make-bmp "$(cygpath -w "$STIMULUS")" --width 1280 --height 720 \
    > "$LOG_DIR/make-bmp.out" 2>&1; then
  echo "FAIL: mf_encode_probe --make-bmp 失败" >&2
  cat "$LOG_DIR/make-bmp.out" >&2
  exit 2
fi

# --echo-only：自动化绝不劫持真实键鼠。视频仍走真实「编码 → 分片 → 发送」路径。
"$HOST_EXE" --listen 127.0.0.1:0 --print-port --video --fps 30 --bitrate 4000 --frames 400 \
  --stimulus-bmp "$(cygpath -w "$STIMULUS")" --echo-only --no-static-skip --drop-video-frames 15:3 \
  --allow-unauthenticated \
  > "$HOST_LOG" 2>&1 &
HOST_PID=$!

PORT=""
for _ in $(seq 1 150); do
  PORT=$(grep -a -m1 '^port=' "$HOST_LOG" 2>/dev/null | cut -d= -f2)
  [[ -n "${PORT:-}" ]] && break
  sleep 0.1
done
if [[ -z "${PORT:-}" ]]; then
  echo "FAIL: host 10s 内没打印 port=" >&2
  cat "$HOST_LOG" >&2
  exit 2
fi

# 会话通道默认 TLS：host 在 port= 之后打印本端证书 SPKI pin，客户端拿它做 --peer-tls-pin。
HOST_PIN=""
for _ in $(seq 1 50); do
  HOST_PIN=$(grep -a -o 'spki_pin=[0-9a-f]*' "$HOST_LOG" 2>/dev/null | head -1 | cut -d= -f2)
  [[ -n "${HOST_PIN:-}" ]] && break
  sleep 0.1
done
if [[ -z "${HOST_PIN:-}" ]]; then
  echo "FAIL: host 没打印会话 TLS pin（log: $(cat "$HOST_LOG")）" >&2
  exit 2
fi

"$CLIENT_EXE" --host 127.0.0.1 --port "$PORT" --keyframe-selftest --timeout-ms 15000   --peer-tls-pin "$HOST_PIN" \
  > "$CLIENT_LOG" 2>&1
CLIENT_EXIT=$?

wait "$HOST_PID" 2>/dev/null
HOST_EXIT=$?
HOST_PID=""

fail=0
check() {
  local label="$1" pattern="$2" file="$3"
  if grep -aqE "$pattern" "$file"; then
    echo "PASS  $label"
  else
    echo "FAIL  $label（$file 里没有 /$pattern/）"
    fail=1
  fi
}

echo "== client =="
sed -n '1,10p' "$CLIENT_LOG"
echo "== host（关键行）=="
grep -aE '^(port=|video_drop|keyframe_force|keyframe_idr|video_tx)' "$HOST_LOG" || true
echo "== 断言 =="

check "host_dropped_frames" 'video_drop frame_id=15' "$HOST_LOG"
check "client_sent_keyframe_request" 'keyframe_request_sent reason=Gap frame_id=18' "$CLIENT_LOG"
check "host_encoder_forced" 'keyframe_force reason=Gap frame_id=18 encoder=ok' "$HOST_LOG"
check "host_next_packet_is_idr" 'keyframe_idr frame_id=[0-9]+ forced=1' "$HOST_LOG"
check "client_received_idr_after_request" 'keyframe_idr_rx frame_id=[0-9]+ requested_frame=18' "$CLIENT_LOG"
check "selftest_ok" '"ok":true' "$CLIENT_LOG"

if [[ "$CLIENT_EXIT" -ne 0 ]]; then
  echo "FAIL  client 退出码 $CLIENT_EXIT"
  fail=1
fi
# host 收到 Bye 后自然退出；400 帧上限不会触发（client 早退）。
if [[ "$HOST_EXIT" -ne 0 ]]; then
  echo "FAIL  host 退出码 $HOST_EXIT（期望收到 Bye 后正常退出）"
  fail=1
fi

if [[ "$fail" -ne 0 ]]; then
  echo "== 完整 host 输出 =="
  cat "$HOST_LOG"
  exit 1
fi
echo "keyframe_request e2e: PASS"
exit 0
