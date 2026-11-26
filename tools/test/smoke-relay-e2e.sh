#!/usr/bin/env bash
# 中继端到端：**真信令服务 + 真中继 + 真 host + 真 client**，走 --via-relay 强制中继路径。
#
# 为什么必须四个进程：这条链路上任何一段都能单独通过而没有真的经过中继 ——
#   * 只有 host+client 的 loopback 直连证明不了中继（那是老路径）；
#   * 只测 relay 的单测证明不了"票据是信令服务签的、客户端真的拿它去连了"；
#   * 只测信令证明不了"授权经推送到达宿主"。
# 所以这里的判据是**四份日志互相对得上**：信令签发 → 中继鉴权/配对 → host/client 各自
# 打印 relay_prelude=pairing_done → 会话里传过文本/媒体字节。
#
# 覆盖：
#   1) 会话 A（控制面 + 文本 + 往返）：client --input-selftest --text-script，
#      host --echo-input --echo-only；断言 input_echo ok:true、4 条 text_rx、
#      会话期间信令心跳 ping 仍在跑（host 每 3s 一次）。
#   2) 会话 B（媒体）：host --video --stimulus-bmp，client --frames；断言至少一帧到达。
#   3) 拒绝三例：伪造签名 / 过期 / 重放，全部由**真中继**回 ERR 并计入 metrics。
#
# 用法（仓库根）：bash tools/test/smoke-relay-e2e.sh
# 退出码：0 = PASS；1 = FAIL；2 = 环境错误（缺 exe / 端口占用）。

set -u -o pipefail

REPO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD_DIR="${NYCDESK_WIN_MEDIA_BUILD_DIR:-$REPO_ROOT/build/win_media}"
HOST_EXE="$BUILD_DIR/nycdesk_host.exe"
CLIENT_EXE="$BUILD_DIR/nycdesk_client.exe"
PROBE_EXE="$BUILD_DIR/mf_encode_probe.exe"
SIGNALING_DIR="$REPO_ROOT/server/signaling"

for exe in "$HOST_EXE" "$CLIENT_EXE" "$PROBE_EXE"; do
  if [[ ! -f "$exe" ]]; then
    echo "FAIL: 找不到 $exe（先 bash tools/build/build_win_media.sh）" >&2
    exit 2
  fi
done

# 会话 TLS 身份是**每次运行一把**的持久 CNG 容器（名字 = NYCDeskSession-<pid>-<serial>-<hex>），
# 被 TERM/KILL 收掉的 host/client 来不及跑析构，容器就永久留在用户的密钥库里。
# 这里按「本产品前缀 + pid 已死」收一遍，与 native 侧 ffi_smoke 第 0 段同一口径：
# 判据只认 pid 不存在（活着一概不碰），名字解析不出 pid 的也不碰。
sweep_dead_session_containers() {
  local name pid alive
  while IFS= read -r name; do
    name="${name#"${name%%[![:space:]]*}"}"
    case "$name" in NYCDeskSession-*) ;; *) continue ;; esac
    pid="${name#NYCDeskSession-}"
    pid="${pid%%-*}"
    [[ "$pid" =~ ^[0-9]+$ ]] || continue
    needle="\"${pid}\""
    alive=$(tasklist /FI "PID eq $pid" /FO CSV /NH 2>/dev/null | grep -c -- "$needle")
    [[ "$alive" != "0" ]] && continue
    if certutil -csp "Microsoft Software Key Storage Provider" -delkey -user "$name" >/dev/null 2>&1; then
      echo "NOTE: 清掉残留的会话容器 $name（pid=$pid 已不存在）"
    fi
  done < <(certutil -csp "Microsoft Software Key Storage Provider" -key -user 2>&1 | grep -E '^  ')
}

# 工作目录放在仓库 build/ 下：Go（原生 Windows 程序）不认 /tmp 这类 MSYS 路径；
# build/ 已 gitignore，脚本失败时日志也留在原地便于复查。
WORK_DIR="$REPO_ROOT/build/relay-e2e-$$"
# 设备身份密钥目录：**跨运行稳定**，不能放进 $WORK_DIR（那里带 $$，每次跑路径都不同）。
# 不传 --identity-dir 时 host/client 用默认目录 %LOCALAPPDATA%/NYCDesk/identity，而设备身份是
# 每用户持久的 CNG 容器（名字 = 该目录路径的 SHA-256 前 16 位），于是**每跑一次 e2e 就在用户的
# 密钥库里多留一把真身份**。落在这里则第一次建立、之后复用，枚举不再增长。
IDENTITY_DIR="$REPO_ROOT/build/relay-e2e-identity"
mkdir -p "$IDENTITY_DIR/host" "$IDENTITY_DIR/client"
mkdir -p "$WORK_DIR"
# 上一轮被 Ctrl-C / 断电打断时 trap 可能没跑完，这里先收一遍死 pid 的会话容器。
sweep_dead_session_containers
SIG_LOG="$WORK_DIR/signaling.log"
RELAY_LOG="$WORK_DIR/relay.log"
RELAY_PROBE_LOG="$WORK_DIR/relay-probe.log"
CERT_DIR="$WORK_DIR/tls"
FAILURES=0

declare -a PIDS=()
cleanup() {
  for pid in "${PIDS[@]:-}"; do
    [[ -n "$pid" ]] || continue
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
  done
  # 放在 kill 之后：此刻本次运行的 host/client 才真的死了，它们的会话容器才判得出"pid 已死"。
  sweep_dead_session_containers
}
trap cleanup EXIT

check() {
  local name="$1" ok="$2" detail="$3"
  if [[ "$ok" == "1" ]]; then
    echo "PASS $name"
  else
    echo "FAIL $name — $detail"
    FAILURES=$((FAILURES + 1))
  fi
}
ok_if() { if "$@" >/dev/null 2>&1; then echo 1; else echo 0; fi; }

# 端口：固定高位段，逐个探到空闲为止（避免与既有进程抢）。
pick_port() {
  local port=$1
  while (echo > "/dev/tcp/127.0.0.1/$port") 2>/dev/null; do
    port=$((port + 1))
    if [[ $port -gt $(($1 + 40)) ]]; then
      echo "FAIL: 找不到空闲端口（$1..$(($1 + 40)) 全占）" >&2
      exit 2
    fi
  done
  echo "$port"
}
SIG_PORT=$(pick_port 33100)
RELAY_PORT=$(pick_port 33200)
HOOK_PORT=$(pick_port 33300)

# 密钥只进环境变量：脚本自己的命令行（ps 可见）里不出现密钥，日志里也不打。
export NYCDESK_RELAY_SECRET
NYCDESK_RELAY_SECRET=$(head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n')
if [[ ${#NYCDESK_RELAY_SECRET} -ne 64 ]]; then
  echo "FAIL: 生成密钥失败" >&2
  exit 2
fi

# ---- 1. 构建 Go 侧三个二进制（信令 / 中继 / 探针） ----
BIN_DIR="$WORK_DIR/bin"
mkdir -p "$BIN_DIR"
SIG_BIN="$BIN_DIR/signaling.exe"
RELAY_BIN="$BIN_DIR/relay.exe"
PROBE_BIN="$BIN_DIR/relay-probe.exe"
DEVCERT_BIN="$BIN_DIR/devcert.exe"
(cd "$SIGNALING_DIR" && go build -o "$(cygpath -w "$SIG_BIN")" ./cmd/signaling-windows) || { echo "FAIL: go build signaling" >&2; exit 2; }
(cd "$SIGNALING_DIR" && go build -o "$(cygpath -w "$RELAY_BIN")" ./cmd/relay) || { echo "FAIL: go build relay" >&2; exit 2; }
(cd "$SIGNALING_DIR" && go build -o "$(cygpath -w "$PROBE_BIN")" ./cmd/relay-probe) || { echo "FAIL: go build relay-probe" >&2; exit 2; }
(cd "$SIGNALING_DIR" && go build -o "$(cygpath -w "$DEVCERT_BIN")" ./cmd/devcert) || { echo "FAIL: go build devcert" >&2; exit 2; }

# ---- 2. 信令服务的 TLS 材料（自签，只落 build/tmp） ----
DEVCERT_OUT=$("$DEVCERT_BIN" -out "$(cygpath -w "$CERT_DIR")" -hosts 127.0.0.1,localhost) || { echo "FAIL: devcert" >&2; exit 2; }
CERT_FILE=$(echo "$DEVCERT_OUT" | grep -o 'cert=.*' | cut -d= -f2- | tr -d '\r')
KEY_FILE=$(echo "$DEVCERT_OUT" | grep -o 'key=.*' | cut -d= -f2- | tr -d '\r')
SIG_PIN=$(echo "$DEVCERT_OUT" | grep -o 'pin=.*' | cut -d= -f2- | tr -d '\r')
if [[ -z "$CERT_FILE" || -z "$KEY_FILE" || -z "$SIG_PIN" ]]; then
  echo "FAIL: devcert 输出不完整" >&2
  exit 2
fi

# ---- 3. 信令服务：TLS + 中继授权配置（TTL 60s，与生产同一条路径） ----
"$SIG_BIN" -listen "127.0.0.1:$SIG_PORT" -log-level debug \
  -tls-cert "$CERT_FILE" -tls-key "$KEY_FILE" -require-tls \
  -identity-store "$(cygpath -w "$WORK_DIR/identities.json")" \
  -relay-addr 127.0.0.1 -relay-port "$RELAY_PORT" -relay-ttl 60s \
  > "$SIG_LOG" 2>&1 &
SIG_PID=$!
PIDS+=("$SIG_PID")

# ---- 4. 中继：同端口族 + 健康检查 ----
"$RELAY_BIN" -listen "127.0.0.1:$RELAY_PORT" -hook-addr "127.0.0.1:$HOOK_PORT" \
  -idle-timeout 60s -pair-timeout 15s > "$RELAY_LOG" 2>&1 &
RELAY_PID=$!
PIDS+=("$RELAY_PID")

wait_for_log() {
  local file=$1 pattern=$2 pid=$3 budget=${4:-200}
  for _ in $(seq 1 "$budget"); do
    grep -q "$pattern" "$file" 2>/dev/null && return 0
    kill -0 "$pid" 2>/dev/null || return 1
    sleep 0.05
  done
  return 1
}

wait_for_log "$SIG_LOG" "ready=" "$SIG_PID" || { echo "FAIL: 信令服务未就绪" >&2; cat "$SIG_LOG" >&2; exit 1; }
wait_for_log "$RELAY_LOG" "event=relay_ready" "$RELAY_PID" || { echo "FAIL: 中继未就绪" >&2; cat "$RELAY_LOG" >&2; exit 1; }

# 中继侧必须证明"确实配了密钥与上限"（不是隐式默认值）。
check "中继启动日志带上限参数" \
  "$(ok_if grep -q 'event=relay_ready .*chunk=32768 queue=4 idle=1m0s pair_timeout=15s' "$RELAY_LOG")" \
  "$(grep 'relay_ready' "$RELAY_LOG" || echo '(缺失)')"
check "信令服务已开启中继授权" \
  "$(ok_if grep -q "relay=127.0.0.1:$RELAY_PORT" "$SIG_LOG")" \
  "$(grep 'relay=' "$SIG_LOG" || echo '(缺失)')"
check "信令日志不含密钥明文" \
  "$([[ "$(grep -c "$NYCDESK_RELAY_SECRET" "$SIG_LOG" "$RELAY_LOG" | awk -F: '{s+=$2} END {print s+0}')" == "0" ]] && echo 1 || echo 0)" \
  "密钥出现在日志里"

# ---------------------------------------------------------------------------
# 会话 A：控制面 + 文本 + 输入往返（ping/echo）
# ---------------------------------------------------------------------------
A_HOST_LOG="$WORK_DIR/host-a.log"
A_CLIENT_LOG="$WORK_DIR/client-a.log"
TEXT_FIXTURE="$WORK_DIR/text.ndjson"
cat > "$TEXT_FIXTURE" <<'EOF'
# 纯 ASCII（字节数 5）
{"text":"hello","seq":0}
# 中文：UTF-8 各 3 字节（字节数 6，不是 2）
{"text":"你好","seq":0}
# 回改：replace_len 必须原样透传
{"text":"世界","seq":0,"replace_len":1}
# 中英混合（字节数 5）
{"text":"a你b","seq":0}
EOF

"$HOST_EXE" --via-signaling "127.0.0.1:$SIG_PORT" --tls-pin "$SIG_PIN" \
  --identity-dir "$(cygpath -w "$IDENTITY_DIR/host")" \
  --via-relay --relay-wait-ms 20000 \
  --echo-input --echo-only --max-messages 60 > "$A_HOST_LOG" 2>&1 &
A_HOST_PID=$!
PIDS+=("$A_HOST_PID")

wait_for_log "$A_HOST_LOG" "^pair_code=" "$A_HOST_PID" || {
  echo "FAIL: host A 未完成信令注册" >&2; cat "$A_HOST_LOG" >&2; exit 1; }

PAIR_CODE=$(grep -o 'pair_code=[0-9]*' "$A_HOST_LOG" | head -1 | cut -d= -f2)
if [[ -z "$PAIR_CODE" ]]; then
  echo "FAIL: 没有取到配对码" >&2; cat "$A_HOST_LOG" >&2; exit 1
fi
# 会话通道是端到端 TLS：客户端要对**宿主**的证书 pin 做校验。中继模式下两端不在一台
# 机器上（真实部署由端点配置下发），本脚本是单机联调，所以从宿主日志取（他在等授权之前就打了）。
HOST_PIN=$(grep -o 'spki_pin=[0-9a-f]*' "$A_HOST_LOG" | head -1 | cut -d= -f2)
if [[ -z "$HOST_PIN" ]]; then
  echo "FAIL: host A 没有打印会话 TLS pin" >&2; cat "$A_HOST_LOG" >&2; exit 1
fi

"$CLIENT_EXE" --via-signaling "127.0.0.1:$SIG_PORT" --tls-pin "$SIG_PIN" \
  --identity-dir "$(cygpath -w "$IDENTITY_DIR/client")" \
  --code "$PAIR_CODE" --via-relay --relay-wait-ms 20000 --peer-tls-pin "$HOST_PIN" \
  --input-selftest --input-echo-wait 6500 --text-script "$(cygpath -w "$TEXT_FIXTURE")" \
  --timeout-ms 20000 > "$A_CLIENT_LOG" 2>&1
CLIENT_A_STATUS=$?

# 等 host 自然收尾（收到 Bye 后退出）。
for _ in $(seq 1 200); do
  kill -0 "$A_HOST_PID" 2>/dev/null || break
  sleep 0.05
done

check "会话 A：client 退出码 0" "$([[ "$CLIENT_A_STATUS" == "0" ]] && echo 1 || echo 0)" \
  "$(tail -5 "$A_CLIENT_LOG")"
check "会话 A：两端都拿到中继授权（各一张票）" \
  "$([[ "$(ok_if grep -q 'relay_grant role=host' "$A_HOST_LOG")$(ok_if grep -q 'relay_grant role=viewer' "$A_CLIENT_LOG")" == "11" ]] && echo 1 || echo 0)" \
  "host=$(grep -c relay_grant "$A_HOST_LOG") client=$(grep -c relay_grant "$A_CLIENT_LOG")"
check "会话 A：两端都经中继完成配对" \
  "$([[ "$(ok_if grep -q 'relay_prelude=pairing_done role=host' "$A_HOST_LOG")$(ok_if grep -q 'relay_prelude=pairing_done role=viewer' "$A_CLIENT_LOG")" == "11" ]] && echo 1 || echo 0)" \
  "host=$(grep relay_prelude "$A_HOST_LOG" | head -2) client=$(grep relay_prelude "$A_CLIENT_LOG" | head -2)"
check "会话 A：中继会话仍是端到端 TLS" \
  "$(ok_if grep -q 'session_tls=on spki_pin=' "$A_HOST_LOG")" \
  "$(grep session_tls "$A_HOST_LOG" | head -2)"
check "会话 A：输入往返（ping/echo）全收且无差异" \
  "$(ok_if grep -q 'input_echo ok:true' "$A_CLIENT_LOG")" \
  "$(grep input_echo "$A_CLIENT_LOG" || echo '(缺失)')"
check "会话 A：host 收到 4 条文本注入" \
  "$([[ "$(grep -c '^text_rx ' "$A_HOST_LOG")" == "4" ]] && echo 1 || echo 0)" \
  "实际 $(grep -c '^text_rx ' "$A_HOST_LOG") 条"
check "会话 A：中文按 UTF-8 字节计长（你好=6）" \
  "$(ok_if grep -q '^text_rx seq=1 len=6 ' "$A_HOST_LOG")" \
  "$(grep '^text_rx ' "$A_HOST_LOG" | head -4 | tr '\n' ' ')"
check "会话 A：会话期间信令心跳 ping 仍在跑" \
  "$([[ "$(grep -c 'ping device=' "$SIG_LOG")" -ge 2 ]] && echo 1 || echo 0)" \
  "实际 $(grep -c 'ping device=' "$SIG_LOG") 次"

# ---------------------------------------------------------------------------
# 会话 B：媒体（至少一帧经中继到达）
# ---------------------------------------------------------------------------
B_HOST_LOG="$WORK_DIR/host-b.log"
B_CLIENT_LOG="$WORK_DIR/client-b.log"
BMP_PATH="$WORK_DIR/stimulus.bmp"
"$PROBE_EXE" --make-bmp "$(cygpath -w "$BMP_PATH")" > "$WORK_DIR/make-bmp.log" 2>&1 || {
  echo "FAIL: 生成激励图失败" >&2; cat "$WORK_DIR/make-bmp.log" >&2; exit 1; }

"$HOST_EXE" --via-signaling "127.0.0.1:$SIG_PORT" --tls-pin "$SIG_PIN" \
  --identity-dir "$(cygpath -w "$IDENTITY_DIR/host")" \
  --via-relay --relay-wait-ms 20000 \
  --video --fps 30 --bitrate 8000 --frames 60 --stimulus-bmp "$(cygpath -w "$BMP_PATH")" \
  > "$B_HOST_LOG" 2>&1 &
B_HOST_PID=$!
PIDS+=("$B_HOST_PID")
wait_for_log "$B_HOST_LOG" "^pair_code=" "$B_HOST_PID" || {
  echo "FAIL: host B 未完成信令注册" >&2; cat "$B_HOST_LOG" >&2; exit 1; }
PAIR_CODE_B=$(grep -o 'pair_code=[0-9]*' "$B_HOST_LOG" | head -1 | cut -d= -f2)
HOST_PIN_B=$(grep -o 'spki_pin=[0-9a-f]*' "$B_HOST_LOG" | head -1 | cut -d= -f2)
if [[ -z "$PAIR_CODE_B" || -z "$HOST_PIN_B" ]]; then
  echo "FAIL: host B 没有就绪（pair_code/pin）" >&2; cat "$B_HOST_LOG" >&2; exit 1
fi

"$CLIENT_EXE" --via-signaling "127.0.0.1:$SIG_PORT" --tls-pin "$SIG_PIN" \
  --identity-dir "$(cygpath -w "$IDENTITY_DIR/client")" \
  --code "$PAIR_CODE_B" --via-relay --relay-wait-ms 20000 --peer-tls-pin "$HOST_PIN_B" \
  --frames 3 --timeout-ms 20000 > "$B_CLIENT_LOG" 2>&1
CLIENT_B_STATUS=$?
for _ in $(seq 1 200); do
  kill -0 "$B_HOST_PID" 2>/dev/null || break
  sleep 0.05
done

check "会话 B：client 退出码 0" "$([[ "$CLIENT_B_STATUS" == "0" ]] && echo 1 || echo 0)" \
  "$(tail -5 "$B_CLIENT_LOG")"
check "会话 B：两端经中继完成配对" \
  "$([[ "$(ok_if grep -q 'relay_prelude=pairing_done role=host' "$B_HOST_LOG")$(ok_if grep -q 'relay_prelude=pairing_done role=viewer' "$B_CLIENT_LOG")" == "11" ]] && echo 1 || echo 0)" \
  "host=$(grep relay_prelude "$B_HOST_LOG") client=$(grep relay_prelude "$B_CLIENT_LOG")"
check "会话 B：host 确实发了帧" \
  "$(ok_if grep -q '^video_tx frames=[1-9]' "$B_HOST_LOG")" \
  "$(grep '^video_tx ' "$B_HOST_LOG" || echo '(缺失)')"
check "会话 B：client 至少收到一帧媒体" \
  "$(ok_if grep -q '^video_rx frames=[1-9]' "$B_CLIENT_LOG")" \
  "$(grep '^video_rx ' "$B_CLIENT_LOG" || echo '(缺失)')"

# ---------------------------------------------------------------------------
# 拒绝三例：伪造 / 过期 / 重放（真中继，真 TCP）
# ---------------------------------------------------------------------------
run_probe() {
  "$PROBE_BIN" -relay "127.0.0.1:$RELAY_PORT" -sid "probe-session" -role host -mode "$1" >> "$RELAY_PROBE_LOG" 2>&1
  echo $?
}
PROBE_FORGED=$(run_probe forged)
PROBE_EXPIRED=$(run_probe expired)
PROBE_REPLAY=$(run_probe replay)

check "拒绝：伪造签名" \
  "$(ok_if grep -q 'probe mode=forged .*reply="ERR bad_token"' "$RELAY_PROBE_LOG")" \
  "$(grep 'mode=forged' "$RELAY_PROBE_LOG" || echo '(缺失)')"
check "拒绝：过期票据" \
  "$(ok_if grep -q 'probe mode=expired .*reply="ERR expired"' "$RELAY_PROBE_LOG")" \
  "$(grep 'mode=expired' "$RELAY_PROBE_LOG" || echo '(缺失)')"
check "拒绝：重放票据" \
  "$(ok_if grep -q 'probe mode=replay .*reply="ERR replay"' "$RELAY_PROBE_LOG")" \
  "$(grep 'mode=replay' "$RELAY_PROBE_LOG")"
check "拒绝：中继日志逐例留痕" \
  "$([[ "$(grep -c 'event=relay_rejected' "$RELAY_LOG")" -ge 3 ]] && echo 1 || echo 0)" \
  "实际 $(grep -c 'event=relay_rejected' "$RELAY_LOG") 条"

# 指标：拒绝分类、双向字节数、会话数都要能读到（运维判据，不是装饰）。
METRICS=$(curl -s "http://127.0.0.1:$HOOK_PORT/metrics" 2>/dev/null || true)
if [[ -z "$METRICS" ]]; then
  # 没有 curl 时退回 python（本仓库脚本不依赖 curl，见 smoke-signaling.sh 的头注释）。
  METRICS=$(python -c "import urllib.request,sys;sys.stdout.write(urllib.request.urlopen('http://127.0.0.1:$HOOK_PORT/metrics').read().decode())" 2>/dev/null || true)
fi
check "指标：拒绝分类可读" \
  "$([[ "$(echo "$METRICS" | grep -c 'relay_rejected_by_reason_total{reason=')" -ge 3 ]] && echo 1 || echo 0)" \
  "$(echo "$METRICS" | grep rejected_by_reason || echo '(缺失)')"
check "指标：双向字节数非零（是真的透传，不是只握手）" \
  "$([[ "$(echo "$METRICS" | grep -o 'direction="host_to_viewer"} [0-9]*' | grep -o '[0-9]*$' | head -1)" -gt 0 ]] && echo 1 || echo 0)" \
  "$(echo "$METRICS" | grep relay_bytes_total || echo '(缺失)')"
check "指标：会话数为 2（A/B 各一次）" \
  "$(ok_if grep -q '^relay_sessions_total 2$' <<< "$METRICS")" \
  "$(echo "$METRICS" | grep relay_sessions_total || echo '(缺失)')"

# ---------------------------------------------------------------------------
# 会话 C：重新授权（中继进程被打断 → 两端各自换票 → 会话恢复）
#
# 票据一次性，所以"恢复会话"不可能是复用旧连接：两端必须各自重新向信令申请一张新票。
# 场景刻意做成 **中继进程被杀 + 同端口起一个新的**，因为这样才能逼出"重新拨号 + 重新配对"，
# 只拔链路会留下一条可以续用的 TCP，验不出换票。
# ---------------------------------------------------------------------------
RELAY_C_LOG="$WORK_DIR/relay-c.log"
RELAY_D_LOG="$WORK_DIR/relay-d.log"
HOST_C_LOG="$WORK_DIR/host-c.log"
CLIENT_C_LOG="$WORK_DIR/client-c.log"

start_relay() {
  local log=$1
  "$RELAY_BIN" -listen "127.0.0.1:$RELAY_PORT" -hook-addr "127.0.0.1:$HOOK_PORT" \
    -idle-timeout 60s -pair-timeout 15s > "$log" 2>&1 &
  RELAY_PID=$!
  PIDS+=("$RELAY_PID")
  wait_for_log "$log" "event=relay_ready" "$RELAY_PID" || {
    echo "FAIL: 新中继未就绪（$log）" >&2; cat "$log" >&2; exit 1; }
}

restart_relay() {
  kill "$RELAY_PID" 2>/dev/null || true
  wait "$RELAY_PID" 2>/dev/null || true
  start_relay "$1"
}

restart_relay "$RELAY_C_LOG"

"$HOST_EXE" --via-signaling "127.0.0.1:$SIG_PORT" --tls-pin "$SIG_PIN" \
  --identity-dir "$(cygpath -w "$IDENTITY_DIR/host")" \
  --via-relay --relay-wait-ms 20000 --relay-reauth --relay-sessions 2 \
  --echo-input --echo-only --max-messages 80 > "$HOST_C_LOG" 2>&1 &
HOST_C_PID=$!
PIDS+=("$HOST_C_PID")
wait_for_log "$HOST_C_LOG" "^pair_code=" "$HOST_C_PID" || {
  echo "FAIL: host C 未完成信令注册" >&2; cat "$HOST_C_LOG" >&2; exit 1; }
PAIR_CODE_C=$(grep -o 'pair_code=[0-9]*' "$HOST_C_LOG" | head -1 | cut -d= -f2)
HOST_PIN_C=$(grep -o 'spki_pin=[0-9a-f]*' "$HOST_C_LOG" | head -1 | cut -d= -f2)
if [[ -z "$PAIR_CODE_C" || -z "$HOST_PIN_C" ]]; then
  echo "FAIL: host C 缺配对码或会话 pin" >&2; cat "$HOST_C_LOG" >&2; exit 1
fi

"$CLIENT_EXE" --via-signaling "127.0.0.1:$SIG_PORT" --tls-pin "$SIG_PIN" \
  --identity-dir "$(cygpath -w "$IDENTITY_DIR/client")" \
  --code "$PAIR_CODE_C" --via-relay --relay-wait-ms 20000 --peer-tls-pin "$HOST_PIN_C" \
  --relay-reauth --relay-attempts 3 \
  --input-selftest --input-echo-wait 6500 --timeout-ms 30000 > "$CLIENT_C_LOG" 2>&1 &
CLIENT_C_PID=$!
PIDS+=("$CLIENT_C_PID")

# 第一轮会话建立（两端都完成中继配对）之后再把中继打掉。
wait_for_log "$HOST_C_LOG" "relay_prelude=pairing_done role=host" "$HOST_C_PID" || {
  echo "FAIL: 会话 C 第一轮未建立" >&2; cat "$HOST_C_LOG" >&2; exit 1; }
wait_for_log "$CLIENT_C_LOG" "relay_prelude=pairing_done role=viewer" "$CLIENT_C_PID" || {
  echo "FAIL: 会话 C 第一轮未建立（客户端）" >&2; cat "$CLIENT_C_LOG" >&2; exit 1; }

# 打断：杀掉中继并立刻在同端口起一个新的。旧票在新中继上不被认（票据无状态，
# 一次性由信令侧的 nonce 判定），所以恢复只能靠重新申请，见 README「重新授权」一节。
restart_relay "$RELAY_D_LOG"

# 两端都应该察觉断链并重新申请票据（授权等待 + 退避，窗口给 20s）。
for _ in $(seq 1 400); do
  grep -q "relay_reauth role=viewer attempt=" "$CLIENT_C_LOG" 2>/dev/null && break
  sleep 0.05
done
for _ in $(seq 1 400); do
  grep -q "relay_reauth role=host session=2" "$HOST_C_LOG" 2>/dev/null && break
  sleep 0.05
done

# 等客户端跑完第二轮（每轮 selftest 约 6.5s，给足 30s）。
for _ in $(seq 1 600); do
  kill -0 "$CLIENT_C_PID" 2>/dev/null || break
  sleep 0.05
done
CLIENT_C_STATUS=0
wait "$CLIENT_C_PID" 2>/dev/null || CLIENT_C_STATUS=$?

CLIENT_C_TICKETS=$(grep -c 'relay_grant role=viewer' "$CLIENT_C_LOG")
HOST_C_TICKETS=$(grep -c 'relay_grant role=host' "$HOST_C_LOG")
HOST_C_LOOP=$(ok_if grep -q 'relay_reauth role=host session=2' "$HOST_C_LOG")
CLIENT_C_ECHO=$(grep -c 'input_echo ok:true' "$CLIENT_C_LOG")
REAUTH_LINE=$(grep -n 'relay_reauth role=viewer attempt=' "$CLIENT_C_LOG" | head -1 | cut -d: -f1)
RECOVERED_LINE=$(grep -n 'input_echo ok:true' "$CLIENT_C_LOG" | tail -1 | cut -d: -f1)
# 断链那一轮是被"打断"的（selftest 跑到一半就发不出去了），所以它不会留下 ok:true。
# 判据因此是"重新授权之后还有一轮完整的输入往返"，不是"ok:true 出现两次"。
RECOVERED_OK=0
if [[ -n "$REAUTH_LINE" && -n "$RECOVERED_LINE" && "$RECOVERED_LINE" -gt "$REAUTH_LINE" ]]; then
  RECOVERED_OK=1
fi

check "会话 C：客户端在断链后重新申请到票" \
  "$([[ "$CLIENT_C_TICKETS" -ge 2 ]] && echo 1 || echo 0)" \
  "实际 $CLIENT_C_TICKETS 张（$(grep 'relay_grant role=viewer' "$CLIENT_C_LOG" | tr '\n' ' ')）"
check "会话 C：宿主也换到新票并重启会话" \
  "$([[ "$HOST_C_TICKETS" -ge 2 && "$HOST_C_LOOP" == "1" ]] && echo 1 || echo 0)" \
  "host 票 $HOST_C_TICKETS 张；$(grep 'relay_reauth role=host' "$HOST_C_LOG" || echo '(缺失)')"
check "会话 C：恢复后的会话完整跑完一轮输入往返" \
  "$([[ "$RECOVERED_OK" == "1" ]] && echo 1 || echo 0)" \
  "ok:true 在第 $RECOVERED_LINE 行（重新授权在第 $REAUTH_LINE 行），共 $CLIENT_C_ECHO 次"
check "会话 C：新中继上确实重建了配对并透传字节" \
  "$([[ "$(ok_if grep -q 'event=relay_paired' "$RELAY_D_LOG")$(ok_if grep -q 'event=relay_closed .*v2h=[1-9]' "$RELAY_D_LOG")" == "11" ]] && echo 1 || echo 0)" \
  "paired=$(grep -c 'relay_paired' "$RELAY_D_LOG")；$(grep 'relay_closed' "$RELAY_D_LOG" | tail -1 || echo '(缺失)')"
check "会话 C：客户端退出码 0（不是靠超时收场）" \
  "$([[ "$CLIENT_C_STATUS" == "0" ]] && echo 1 || echo 0)" \
  "exit=$CLIENT_C_STATUS；$(tail -3 "$CLIENT_C_LOG" | tr '\n' ' ')"

# 负例：旧一代票再也进不来（代数作废）。探针先出示第 2 代、再出示第 1 代，
# 打印出来的是第 1 代那次被拒的应答。
PROBE_SUPERSEDED=$(run_probe superseded)
check "拒绝：旧一代票据（superseded）" \
  "$(ok_if grep -q 'probe mode=superseded .*reply="ERR superseded"' "$RELAY_PROBE_LOG")" \
  "$(grep 'mode=superseded' "$RELAY_PROBE_LOG" || echo '(缺失)')"
check "拒绝：superseded 在中继日志留痕" \
  "$(ok_if grep -q 'event=relay_rejected reason=superseded' "$RELAY_D_LOG")" \
  "$(grep 'reason=superseded' "$RELAY_D_LOG" || echo '(缺失)')"

# 指标：superseded 计数可读。"被新票顶掉的旧连接"在本场景里随旧中继一起消失，
# 所以这里只判"计数器存在且可读"；被顶的次数由 relay_test.go 的
# TestNewerGenerationSupersedesOlder 断言（它有活的旧连接可以踢）。
METRICS_D=$(curl -s "http://127.0.0.1:$HOOK_PORT/metrics" 2>/dev/null || true)
if [[ -z "$METRICS_D" ]]; then
  METRICS_D=$(python -c "import urllib.request,sys;sys.stdout.write(urllib.request.urlopen('http://127.0.0.1:$HOOK_PORT/metrics').read().decode())" 2>/dev/null || true)
fi
check "指标：superseded 计数器可读" \
  "$([[ "$(echo "$METRICS_D" | grep -c 'relay_rejected_by_reason_total{reason="superseded"}')" -ge 1 ]] && echo 1 || echo 0)" \
  "$(echo "$METRICS_D" | grep superseded || echo '(缺失)')"


echo
if [[ "$FAILURES" == "0" ]]; then
  echo "PASS: 中继端到端（四份日志：$WORK_DIR）"
  echo "  signaling: $SIG_LOG"
  echo "  relay    : $RELAY_LOG"
  echo "  host A/B : $A_HOST_LOG / $B_HOST_LOG"
  echo "  clientA/B: $A_CLIENT_LOG / $B_CLIENT_LOG"
  exit 0
fi
echo "FAIL: $FAILURES 项断言失败（日志：$WORK_DIR）" >&2
for f in "$SIG_LOG" "$RELAY_LOG" "$RELAY_PROBE_LOG" "$A_HOST_LOG" "$A_CLIENT_LOG"; do
  echo "--- $f ---" >&2
  tail -40 "$f" >&2
done
exit 1
