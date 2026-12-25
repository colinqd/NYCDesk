#!/usr/bin/env bash
# Linux 主控端 × Windows 被控端（L→W）交叉验证（NYCD-195）。
#
# 为什么要这条脚本：Linux 侧的 `nycdesk_client` 与桌面壳长期只有单测，没有任何一条
# 「Linux 进程真的连上 Windows 宿主、真的解码出画面、真的把输入发上去」的进程级证据。
# 单测把两端各自的假设都固化了，唯独没人验过两边接起来。
#
# 硬约束（违反则整批不算数）：
#   1. Windows 被控端**一律** `--echo-only`：宿主不创建注入后端，输入只被统计/回声。
#      验收口径是宿主的 `input_rx` / `input_stats` 数字，不是桌面上真出现一个字。
#   2. 本脚本不向任何真实桌面注入输入（不调 SendInput / keybd_event / mouse_event）。
#   3. 图形只跑在 Xvfb（壳的上屏验证在 docs/linux-desktop.md §6，不在本脚本里）。
#
# 用法（在 WSL2 里跑；Windows 宿主通过 interop 起）：
#   bash tools/test/e2e/linux_controller_w_e2e.sh \
#     --client-bin ~/nycdesk-195/build/linux_host/nycdesk_client \
#     --host-bin /mnt/c/.../repo/build/win_media/nycdesk_host.exe
#
# 环境：
#   NYCDESK_E2E_WORK_DIR     工作目录（默认 /mnt/c/Users/<win user>/AppData/Local/Temp/nycdesk-lw-e2e）
#   NYCDESK_WIN_ADDR         Windows 侧地址（默认 WSL 默认网关）
#   NYCDESK_PORT_BASE        起始端口（默认 17840，脚本自增避开占用）
#   NYCDESK_SIGNALING_DIR    server/signaling 目录（默认 $REPO_ROOT/server/signaling）
#   NYCDESK_GO               go 可执行文件（默认先找 go.exe；找不到就跳过信令段）
#   NYCDESK_E2E_KEEP=1       成功时也保留产物目录
#
# 退出码：0 = 全部通过（允许 SKIP）；1 = 有 FAIL；2 = 前置条件缺失。

set -u -o pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/../../.." && pwd)
CLIENT_BIN="${NYCDESK_CLIENT_BIN:-$REPO_ROOT/build/linux_host/nycdesk_client}"
HOST_BIN="${NYCDESK_WIN_HOST_BIN:-$REPO_ROOT/build/win_media/nycdesk_host.exe}"
SIGNALING_DIR="${NYCDESK_SIGNALING_DIR:-$REPO_ROOT/server/signaling}"
PAIR_CODE=310002
PORT_BASE="${NYCDESK_PORT_BASE:-17840}"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --client-bin) CLIENT_BIN="$2"; shift 2 ;;
    --host-bin) HOST_BIN="$2"; shift 2 ;;
    -h|--help) sed -n '2,30p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "未知参数：$1" >&2; exit 2 ;;
  esac
done

PASS=0
FAILS=0
SKIPS=0
pass() { printf '[PASS] %s\n' "$*"; PASS=$((PASS + 1)); }
fail() { printf '[FAIL] %s\n' "$*"; FAILS=$((FAILS + 1)); }
skip() { printf '[SKIP] %s\n' "$*"; SKIPS=$((SKIPS + 1)); }

need() {  # <条件> <说明>
  if ! eval "$1"; then
    echo "FAIL: 前置条件不满足：$2" >&2
    exit 2
  fi
}

need '[ -x "$CLIENT_BIN" ]' "缺少 Linux 主控端（--client-bin）：$CLIENT_BIN"
need '[ -f "$HOST_BIN" ]' "缺少 Windows 被控端（--host-bin）：$HOST_BIN"
need 'command -v wslpath >/dev/null' 'wslpath 不存在：这条脚本只能在 WSL2 里跑'
need '[ -x /mnt/c/Windows/System32/cmd.exe ]' '看不到 Windows 侧（/mnt/c 未挂载）'

# ---- 工作目录：必须在 Windows 文件系统上（宿主是 Windows 进程，写不了 ext4） ----
if [ -z "${NYCDESK_E2E_WORK_DIR:-}" ]; then
  WIN_TEMP=$(cmd.exe /c 'echo %TEMP%' 2>/dev/null | tr -d '\r')
  NYCDESK_E2E_WORK_DIR="$(wslpath -u "$WIN_TEMP")/nycdesk-lw-e2e"
fi
WORK_DIR="$NYCDESK_E2E_WORK_DIR"
rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR/recv" || { echo "FAIL: 建不了工作目录 $WORK_DIR" >&2; exit 2; }
w() { wslpath -w "$1"; }

WIN_ADDR="${NYCDESK_WIN_ADDR:-$(ip route show default | sed -n 's/^default via \([0-9.]*\).*/\1/p')}"
[ -n "$WIN_ADDR" ] || { echo "FAIL: 取不到 Windows 侧地址（设 NYCDESK_WIN_ADDR）" >&2; exit 2; }

HOST_PIDS=()
CLIENT_PIDS=()
cleanup() {
  for pid in "${CLIENT_PIDS[@]:-}"; do [ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null; done
  for pid in "${HOST_PIDS[@]:-}"; do [ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null; done
  if [ "${NYCDESK_E2E_KEEP:-0}" != "1" ]; then
    rm -rf "$WORK_DIR"
  else
    echo "产物目录（保留）：$WORK_DIR"
  fi
}
trap cleanup EXIT

# 宿主日志是 Windows 进程写的：CRLF，读数值一律先 tr -d '\r'。
field() {  # <文件> <key=> -> 值（取第一次出现；宿主日志带 CRLF）
  grep -ao "$2[^ ]*" "$1" 2>/dev/null | head -1 | sed "s/^$2//" | tr -d '\r'
}
wait_for_count() {  # <文件> <正则> <至少几条> <秒>
  local ticks=$(( ${4:-10} * 10 ))
  while [ "$ticks" -gt 0 ]; do
    [ "$(grep -ac -- "$2" "$1" 2>/dev/null)" -ge "$3" ] && return 0
    sleep 0.1
    ticks=$((ticks - 1))
  done
  return 1
}
wait_for() {  # <文件> <正则> <秒>
  local ticks=$(( ${3:-10} * 10 ))
  while [ "$ticks" -gt 0 ]; do
    grep -aq -- "$2" "$1" 2>/dev/null && return 0
    sleep 0.1
    ticks=$((ticks - 1))
  done
  return 1
}

# 端口：先问 Windows 侧是否空闲（netstat 经 cmd.exe），占用就顺延。
win_port_free() {
  ! netstat.exe -ano 2>/dev/null | tr -d '\r' | grep -q ":$1 .*LISTENING"
}
# 取一个对 Windows 侧空闲的端口，结果放进 PICKED。
# 不用 `$(next_port)`：命令替换是子 shell，PORT_BASE 的推进会被丢掉，
# 于是每个调用方拿到同一个端口（2026-12-09 实测：信令服务和宿主撞在 17840，
# 主控端连过去撞上宿主的会话 TLS，报 ChainIncomplete）。
next_port() {
  local port=$PORT_BASE
  while ! win_port_free "$port"; do port=$((port + 1)); done
  PORT_BASE=$((port + 1))
  PICKED=$port
}

# 从 "k=v k=v" 一行里取某个键的**精确**值。不能用 sed 's/.*key=//'：
# 贪婪匹配会取到最后一个同名尾巴（frames= 会命中 keyframes=，applied= 会命中 text_applied=）。
token() {  # <行> <键名>
  local kv
  for kv in $1; do
    case "$kv" in "$2="*) echo "${kv#"$2="}"; return 0 ;; esac
  done
  return 1
}

# ---- 每段一段宿主：参数最小化，跑完就杀 ----
start_host() {  # <tag> <port> <额外参数...> -> 设 HOST_PID
  local tag=$1 port=$2 pid
  shift 2
  printf '%s\n' --echo-only "$@" >"$WORK_DIR/host-$tag.args"
  "$HOST_BIN" --listen "0.0.0.0:$port" --print-port --echo-only --require-code "$PAIR_CODE" "$@" \
    >"$WORK_DIR/host-$tag.log" 2>"$WORK_DIR/host-$tag.err" &
  HOST_PID=$!
  HOST_PIDS+=("$HOST_PID")
  wait_for "$WORK_DIR/host-$tag.log" "^port=$port" 15 || {
    echo "宿主 $tag 没起来（$(tail -n 5 "$WORK_DIR/host-$tag.err" 2>/dev/null)）" >&2
    return 1
  }
  HOST_PORT=$port
  HOST_PIN=$(sed -n 's/.*spki_pin=//p' "$WORK_DIR/host-$tag.log" | head -1 | tr -d '\r')
  [ -n "$HOST_PIN" ]
}

# ---- 客户端：同一个壳，参数不同；日志留在工作目录 ----
run_client() {  # <tag> <port> <超时秒> [额外参数...] -> 设 CLIENT_EXIT
  local tag=$1 port=$2 budget=$3
  shift 3
  timeout "$budget" "$CLIENT_BIN" --host "$WIN_ADDR" --port "$port" --code "$PAIR_CODE" \
    --peer-tls-pin "$HOST_PIN" --identity-dir "$WORK_DIR/identity" \
    --timeout-ms $((budget * 1000 - 5000)) "$@" >"$WORK_DIR/client-$tag.log" 2>&1
  CLIENT_EXIT=$?
}

echo "== NYCD-195 L→W 交叉验证 =="
echo "   Linux 主控端: $CLIENT_BIN"
echo "   Windows 被控端: $HOST_BIN @ $WIN_ADDR"
echo "   产物目录: $WORK_DIR"

# ---------------------------------------------------------------------------
echo "== 1) 视频（宿主 --stimulus-bmp，主控端解码 300 帧） =="
PROBE_BIN="$(dirname "$HOST_BIN")/mf_encode_probe.exe"
[ -f "$PROBE_BIN" ] || { echo "FAIL: 缺 mf_encode_probe.exe（$PROBE_BIN）" >&2; exit 2; }
STIMULUS="$WORK_DIR/stimulus.bmp"
"$PROBE_BIN" --make-bmp "$(w "$STIMULUS")" --width 1280 --height 720 >"$WORK_DIR/make-bmp.log" 2>&1 ||
  { echo "FAIL: 生成 stimulus.bmp 失败（$(cat "$WORK_DIR/make-bmp.log")）" >&2; exit 2; }

next_port; PORT=$PICKED
start_host video "$PORT" --serve --echo-input --video --stimulus-bmp "$(w "$STIMULUS")" \
  --fps 30 --no-static-skip || exit 2
pass "宿主起来了：port=$PORT pin=${HOST_PIN:0:16}…（--echo-only，无注入后端）"

run_client video "$PORT" 40 --frames 300 --save-frame "$WORK_DIR/frame.bmp" --reference-bmp "$STIMULUS"
VIDEO_LINE=$(grep -a '^video_rx ' "$WORK_DIR/client-video.log" | tail -1)
QUALITY_LINE=$(grep -a '^video_quality ' "$WORK_DIR/client-video.log" | tail -1)
FRAMES=$(token "$VIDEO_LINE" frames)
FPS=$(token "$VIDEO_LINE" fps)
DECODE_ERR=$(token "$VIDEO_LINE" decode_errors)
SSIM=$(token "$QUALITY_LINE" ssim_y)
PSNR=$(token "$QUALITY_LINE" psnr_y_db)
NB=$(token "$QUALITY_LINE" non_black_ratio)
[ "${FRAMES:-0}" -ge 300 ] && pass "收到 $FRAMES 帧（要求 ≥300）" || fail "只收到 ${FRAMES:-0} 帧"
awk -v v="${FPS:-0}" 'BEGIN{exit !(v>=20)}' && pass "实测 ${FPS} fps（要求 ≥20，30fps 目标）" ||
  fail "fps=${FPS:-?} 低于 20"
[ "${DECODE_ERR:-1}" = "0" ] && pass '解码零错误（decode_errors=0）' || fail "decode_errors=${DECODE_ERR:-?}"
awk -v v="${SSIM:-0}" 'BEGIN{exit !(v>=0.99)}' && pass "与 stimulus 对比：ssim_y=$SSIM" ||
  fail "ssim_y=${SSIM:-?} 低于 0.99（画面不对？）"
awk -v v="${PSNR:-0}" 'BEGIN{exit !(v>=40)}' && pass "psnr_y_db=$PSNR（要求 ≥40dB）" || fail "psnr=${PSNR:-?}"
awk -v v="${NB:-0}" 'BEGIN{exit !(v>=0.99)}' && pass "non_black_ratio=$NB（不是黑屏）" || fail "non_black_ratio=${NB:-?}"

# ---------------------------------------------------------------------------
echo "== 2) 输入上行（--input-script，宿主只统计/回声） =="
INPUT_NDJSON="$WORK_DIR/input.ndjson"
{
  seq=0
  for i in $(seq 1 40); do
    seq=$((seq + 1))
    printf '{"kind":"MouseMove","seq":%d,"x_norm":%d,"y_norm":%d,"display_id":0}\n' \
      "$seq" $((1000 + i * 100)) $((500 + i * 50))
  done
  for i in 1 2 3 4 5; do
    seq=$((seq + 1)); printf '{"kind":"MouseButton","seq":%d,"button":"Left","down":true,"display_id":0}\n' "$seq"
    seq=$((seq + 1)); printf '{"kind":"MouseButton","seq":%d,"button":"Left","down":false,"display_id":0}\n' "$seq"
  done
  for i in 1 2 3 4; do
    seq=$((seq + 1)); printf '{"kind":"Key","seq":%d,"scan_code":30,"modifiers":0,"down":true,"display_id":0}\n' "$seq"
    seq=$((seq + 1)); printf '{"kind":"Key","seq":%d,"scan_code":30,"modifiers":0,"down":false,"display_id":0}\n' "$seq"
  done
  seq=$((seq + 1)); printf '{"kind":"MouseWheel","seq":%d,"wheel":-120,"display_id":0}\n' "$seq"
  seq=$((seq + 1)); printf '{"kind":"MouseWheel","seq":%d,"wheel":120,"display_id":0}\n' "$seq"
  # 两条故意非法的扫描码：宿主必须计入 rejected，且**不应用**。
  seq=$((seq + 1)); printf '{"kind":"Key","seq":%d,"scan_code":0,"modifiers":0,"down":true,"display_id":0}\n' "$seq"
  seq=$((seq + 1)); printf '{"kind":"Key","seq":%d,"scan_code":65535,"modifiers":0,"down":true,"display_id":0}\n' "$seq"
} >"$INPUT_NDJSON"
LINES=$(wc -l <"$INPUT_NDJSON")

CLIENT_EXIT=1
# 主控端的环境闸门：--input-script 是产品里唯一能把输入发给真宿主的入口（见
# docs/test-injection-gate.md）。这里给得起是因为对端是 --echo-only 的测试宿主：
# 输入最多被统计与回声，不可能落到任何桌面。
NYCDESK_ALLOW_INJECT=1 run_client input "$HOST_PORT" 40 --input-script "$INPUT_NDJSON"
SCRIPT_LINE=$(grep -a '^{"input_script"' "$WORK_DIR/client-input.log" | tail -1)
SENT=$(sed -n 's/.*"sent":\([0-9]*\).*/\1/p' <<<"$SCRIPT_LINE")
ECHOED=$(sed -n 's/.*"echoed":\([0-9]*\).*/\1/p' <<<"$SCRIPT_LINE")
FAILED=$(sed -n 's/.*"failed":\([0-9]*\).*/\1/p' <<<"$SCRIPT_LINE")
[ "${SENT:-0}" = "$LINES" ] && pass "主控端发出 $SENT/$LINES 条" || fail "sent=${SENT:-?} 期望 $LINES"
[ "${FAILED:-1}" = "0" ] && pass '发送零失败（failed=0）' || fail "failed=${FAILED:-?}"
[ "${ECHOED:-0}" = "$LINES" ] && pass "收到 $ECHOED 条回声" || fail "echoed=${ECHOED:-?} 期望 $LINES"
[ "$CLIENT_EXIT" = "0" ] && pass '主控端 exit 0' || fail "主控端 exit $CLIENT_EXIT"

# 宿主侧：input_rx 条数 + 会话结束的 input_stats。
wait_for_count "$WORK_DIR/host-video.log" '^input_stats ' 2 5 || true
RX_COUNT=$(grep -ac '^input_rx ' "$WORK_DIR/host-video.log")
[ "$RX_COUNT" = "$LINES" ] && pass "宿主收到并回声 $RX_COUNT 条（input_rx）" || fail "宿主 input_rx=$RX_COUNT 期望 $LINES"
STATS_LINE=$(grep -a '^input_stats ' "$WORK_DIR/host-video.log" | tail -1 | tr -d '\r')
APPLIED=$(token "$STATS_LINE" applied)
REJECTED=$(token "$STATS_LINE" rejected)
# applied = 合法条数 (LINES-2) + 1：宿主在 Bye 收工时会自己合成一条 ReleaseAll 走同一条
# 策略管道，所以它也算一条 applied（release_all=1）。这个 +1 在一条只发 1 条的脚本上
# 单独验过（applied=2 release_all=1），不是猜的。
[ "${APPLIED:-0}" = "$((LINES - 1))" ] && pass "宿主 applied=$APPLIED（$((LINES - 2)) 条合法 + 1 条收工 ReleaseAll）" ||
  fail "applied=${APPLIED:-?} 期望 $((LINES - 1))"
[ "${REJECTED:-0}" = "2" ] && pass '两条非法扫描码被拒（rejected=2）' || fail "rejected=${REJECTED:-?} 期望 2"
# 桌面零注入不是靠日志证明的：宿主是用 --echo-only 起的（start_host 里写死），
# 这条路根本不创建注入后端（host_runner.cpp:657 的 NullInputBackend 分支）。
# 判据用**记下来的启动参数**，不用日志：日志里看不到"没发生过的事"。
grep -aq -- '--echo-only' "$WORK_DIR/host-video.args" &&
  pass '宿主启动参数含 --echo-only（输入最多被统计/回声，见 docs/test-injection-gate.md）' ||
  fail '宿主不是 --echo-only 起的（输入可能落到真实桌面）'

# ---------------------------------------------------------------------------
echo "== 3) TLS + SRP 配对码：错误码被拒，两端错误码一致 =="
# 刻意给错码：run_client 用的总是正确码，这里单开一次调用。
timeout 30 "$CLIENT_BIN" --host "$WIN_ADDR" --port "$HOST_PORT" --code 310003 \
  --peer-tls-pin "$HOST_PIN" --identity-dir "$WORK_DIR/identity" \
  --timeout-ms 20000 --frames 1 >"$WORK_DIR/client-badcode.log" 2>&1
CLIENT_EXIT=$?
CODE=$(sed -n 's/.*"error_code":"\([A-Z_]*\)".*/\1/p' "$WORK_DIR/client-badcode.log" | head -1)
[ "$CODE" = "AUTH_FAILED" ] && pass "主控端 error_code=AUTH_FAILED（exit $CLIENT_EXIT）" ||
  fail "主控端错误码 ${CODE:-?}（期望 AUTH_FAILED）"
[ "$CLIENT_EXIT" != "0" ] && pass "错码连接被拒（exit $CLIENT_EXIT，不是 0）" || fail '错码居然连上了'
wait_for "$WORK_DIR/host-video.log" 'srp_failed code=AUTH_FAILED' 5 || true
grep -aq 'srp_failed code=AUTH_FAILED' "$WORK_DIR/host-video.log" && pass '宿主侧同样记 AUTH_FAILED（两端判定一致）' ||
  fail '宿主侧没有 srp_failed（拒绝可能没发生）'

# ---------------------------------------------------------------------------
echo "== 4) 断线重连：kill 掉主控端，宿主不崩、可以再连 =="
"$CLIENT_BIN" --host "$WIN_ADDR" --port "$HOST_PORT" --code "$PAIR_CODE" --peer-tls-pin "$HOST_PIN" \
  --identity-dir "$WORK_DIR/identity" --receive-sec 30 --timeout-ms 60000 \
  >"$WORK_DIR/client-killed.log" 2>&1 &
KILLED_PID=$!
CLIENT_PIDS+=("$KILLED_PID")
sleep 4
kill -9 "$KILLED_PID" 2>/dev/null
wait "$KILLED_PID" 2>/dev/null
sleep 1
kill -0 "$HOST_PID" 2>/dev/null && pass '主控端被 kill -9 之后宿主进程还活着' || fail '宿主跟着死了'
printf '%s\n' '{"kind":"Key","seq":1,"scan_code":30,"modifiers":0,"down":true,"display_id":0}' \
  >"$WORK_DIR/one.ndjson"
CLIENT_EXIT=1
NYCDESK_ALLOW_INJECT=1 run_client reconnect "$HOST_PORT" 30 --input-script "$WORK_DIR/one.ndjson"
RECONNECT_ECHO=$(grep -a '^{"input_script"' "$WORK_DIR/client-reconnect.log" | sed -n 's/.*"echoed":\([0-9]*\).*/\1/p')
[ "$CLIENT_EXIT" = "0" ] && [ "${RECONNECT_ECHO:-0}" = "1" ] &&
  pass "同一宿主上再连成功（echoed=$RECONNECT_ECHO，exit 0）" || fail "重连失败（exit $CLIENT_EXIT）"

kill -TERM "$HOST_PID" 2>/dev/null
wait "$HOST_PID" 2>/dev/null
HOST_PIDS=("${HOST_PIDS[@]/$HOST_PID}")

# ---------------------------------------------------------------------------
echo "== 5) 文件互传（1 MB / 10 MB，sha256 对齐） =="
"$PROBE_BIN" --make-bmp "$(w "$WORK_DIR/stimulus.bmp")" >/dev/null 2>&1 || true
head -c 1048576 /dev/urandom >"$WORK_DIR/send1m.bin"
head -c 10485760 /dev/urandom >"$WORK_DIR/send10m.bin"

next_port; PORT=$PICKED
start_host file-recv "$PORT" --serve --allow-file-transfer --file-recv-dir "$(w "$WORK_DIR/recv")" || exit 2
for name in send1m.bin send10m.bin; do
  run_client "send-$name" "$PORT" 60 --receive-sec 30 --send-file "$WORK_DIR/$name"
  WANT=$(sha256sum "$WORK_DIR/$name" | cut -d' ' -f1)
  GOT=$(sha256sum "$WORK_DIR/recv/$name" 2>/dev/null | cut -d' ' -f1)
  [ -n "$GOT" ] && [ "$WANT" = "$GOT" ] && pass "$name L→W 往返 sha256 一致（${GOT:0:16}…）" ||
    fail "$name 传过去后 sha256 对不上（want $WANT got ${GOT:-<缺失>}）"
done
kill -TERM "$HOST_PID" 2>/dev/null
wait "$HOST_PID" 2>/dev/null

next_port; PORT=$PICKED
start_host file-send "$PORT" --serve --allow-file-transfer --send-file "$(w "$WORK_DIR/send10m.bin")" || exit 2
CLIENT_EXIT=1
OUT_DIR="$WORK_DIR/recv-client"
mkdir -p "$OUT_DIR"
run_client recv "$PORT" 60 --receive-sec 30 --recv-dir "$OUT_DIR"
WANT=$(sha256sum "$WORK_DIR/send10m.bin" | cut -d' ' -f1)
GOT=$(sha256sum "$OUT_DIR/send10m.bin" 2>/dev/null | cut -d' ' -f1)
[ -n "$GOT" ] && [ "$WANT" = "$GOT" ] && pass "10 MB W→L sha256 一致（${GOT:0:16}…）" ||
  fail "10 MB W→L sha256 对不上（want $WANT got ${GOT:-<缺失>}）"
kill -TERM "$HOST_PID" 2>/dev/null
wait "$HOST_PID" 2>/dev/null

# ---------------------------------------------------------------------------
echo "== 6) 剪贴板 =="
skip 'Linux 宿主 clipboard 后端为 x11_not_implemented 桩（native/linux_media/clipboard_stub_linux.cpp 返回 NotSupported），双向文本往返无从验起'

# ---------------------------------------------------------------------------
echo "== 7) 信令：lookup + 直连回落 =="
GO_BIN="${NYCDESK_GO:-}"
if [ -z "$GO_BIN" ]; then
  if command -v go.exe >/dev/null 2>&1; then GO_BIN=go.exe; elif command -v go >/dev/null 2>&1; then GO_BIN=go; fi
fi
if [ -z "$GO_BIN" ] || [ ! -d "$SIGNALING_DIR" ]; then
  skip "没有 go 或 $SIGNALING_DIR（编译信令服务需要 Go），本段跳过"
else
  ( cd "$SIGNALING_DIR" && "$GO_BIN" build -o "$(w "$WORK_DIR/signaling.exe")" ./cmd/signaling-windows &&
    "$GO_BIN" build -o "$(w "$WORK_DIR/devcert.exe")" ./cmd/devcert ) >"$WORK_DIR/go-build.log" 2>&1 ||
    { fail "信令服务编译失败（见 go-build.log）"; GO_BIN=""; }
  if [ -n "$GO_BIN" ]; then
    "$WORK_DIR/devcert.exe" -out "$(w "$WORK_DIR/dev-tls")" -hosts "127.0.0.1,localhost,$WIN_ADDR" \
      >"$WORK_DIR/devcert.log" 2>&1 || fail 'devcert 生成证书失败'
    SIG_PIN=$(sed -n 's/^pin=//p' "$WORK_DIR/devcert.log" | tr -d '\r')
    next_port; PORT=$PICKED
    "$WORK_DIR/signaling.exe" -listen "0.0.0.0:$PORT" -require-tls \
      -tls-cert "$(w "$WORK_DIR/dev-tls/server.pem")" -tls-key "$(w "$WORK_DIR/dev-tls/server.key")" \
      -identity-store "$(w "$WORK_DIR/sig/devices.json")" -lookup-fail-limit 0 \
      >"$WORK_DIR/signaling.log" 2>&1 &
    SIG_PID=$!
    HOST_PIDS+=("$SIG_PID")
    if wait_for "$WORK_DIR/signaling.log" 'ready=' 15; then
      next_port; HPORT=$PICKED
      "$HOST_BIN" --via-signaling "$WIN_ADDR:$PORT" --tls-pin "$SIG_PIN" \
        --listen "0.0.0.0:$HPORT" --advertise "$WIN_ADDR:$HPORT" --profile test \
        --identity-dir "$(w "$WORK_DIR/sig/identity")" --settings-file "$(w "$WORK_DIR/sig/settings.json")" \
        --instance-dir "$(w "$WORK_DIR/sig/instance")" --pair-code "$PAIR_CODE" --require-code "$PAIR_CODE" \
        --echo-only --echo-input --video --stimulus-bmp "$(w "$STIMULUS")" --fps 30 --no-static-skip --serve \
        >"$WORK_DIR/host-signaling.log" 2>"$WORK_DIR/host-signaling.err" &
      HOST_PID=$!
      HOST_PIDS+=("$HOST_PID")
      if wait_for "$WORK_DIR/host-signaling.log" 'signaling.registered' 25; then
        pass "宿主注册到信令（device_id=$(field "$WORK_DIR/host-signaling.log" 'device_id=')）"
        HOST_PIN=$(sed -n 's/.*spki_pin=//p' "$WORK_DIR/host-signaling.log" | head -1 | tr -d '\r')
        timeout 60 "$CLIENT_BIN" --via-signaling "$WIN_ADDR:$PORT" --tls-pin "$SIG_PIN" \
          --code "$PAIR_CODE" --identity-dir "$WORK_DIR/identity" --frames 60 --timeout-ms 45000 \
          >"$WORK_DIR/client-signaling.log" 2>&1
        SIG_EXIT=$?
        RACE=$(grep -a '^candidate_race winner=' "$WORK_DIR/client-signaling.log" | tail -1)
        SIG_FRAMES=$(token "$(grep -a '^video_rx ' "$WORK_DIR/client-signaling.log" | tail -1)" frames)
        [ -n "$RACE" ] && pass "lookup 后直连：$RACE" || fail '信令 lookup 之后没有候选竞速结果'
        [ "${SIG_FRAMES:-0}" -ge 60 ] && [ "$SIG_EXIT" = "0" ] &&
          pass "经信令建会话收到 $SIG_FRAMES 帧（exit 0）" || fail "经信令只收到 ${SIG_FRAMES:-0} 帧（exit $SIG_EXIT）"
      else
        fail '宿主没能注册到信令服务器'
      fi
    else
      fail '信令服务器没起来'
    fi
  fi
fi

# ---------------------------------------------------------------------------
echo
echo "== 摘要 =="
printf '   PASS=%d FAIL=%d SKIP=%d\n' "$PASS" "$FAILS" "$SKIPS"
printf '   产物：%s（NYCDESK_E2E_KEEP=1 保留）\n' "$WORK_DIR"
if [ "$FAILS" -gt 0 ]; then
  echo "RESULT: FAILED"
  exit 1
fi
echo "RESULT: PASS"
