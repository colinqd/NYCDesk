#!/usr/bin/env bash
# 中继端到端（NYCD-145）：同一台宿主**同时**服务局域网直连与经中继的远网主控端，
# 并且主控端在"候选到不了"时自动改走中继。全链：入口 8443 → 信令/中继 → 宿主。
#
# 为什么必须是脚本而不是单测：这条需求的每一跳都跨进程、跨机器形态 ——
# 「信令按角色各签一张票」→「中继按 (session_id, role) 配对」→「宿主在两条路里选先到的那条」。
# 任何一段只在同一进程里验，都证明不了下一段。
#
# 拓扑（与本机 8443 一样的形状）：
#
#   客户端 ──TLS──► muxd(:entry) ──TLS──► 信令(:sig)
#      └──明文前导──► muxd(:entry) ──────► 中继(:relay) ◄──前导── 宿主
#
# 用法：
#   bash tools/test/e2e/relay-dual-e2e.sh                      # 用默认二进制
#   bash tools/test/e2e/relay-dual-e2e.sh --host-bin <path> --client-bin <path>
#   NYCDESK_E2E_WORK_DIR=/tmp/x bash ...                       # 换工作目录
#   NYCDESK_E2E_KEEP=1 bash ...                                # 保留日志
#
# 退出码：0 = 全部断言通过；1 = 有断言失败；2 = 前置条件缺失。

set -u -o pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/../../.." && pwd)
SIGNALING_DIR="$REPO_ROOT/server/signaling"
INGRESS_DIR="$REPO_ROOT/server/ingress"
WORK_DIR="${NYCDESK_E2E_WORK_DIR:-$REPO_ROOT/build/e2e-relay-dual}"
HOST_BIN="${NYCDESK_HOST_BIN:-$REPO_ROOT/build/win_media/nycdesk_host.exe}"
CLIENT_BIN="${NYCDESK_CLIENT_BIN:-$REPO_ROOT/build/win_media/nycdesk_client.exe}"
PAIR_CODE="${NYCDESK_E2E_PAIR_CODE:-ABCD1234}"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --host-bin) HOST_BIN="$2"; shift 2 ;;
    --client-bin) CLIENT_BIN="$2"; shift 2 ;;
    -h|--help) sed -n '2,30p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "未知参数：$1" >&2; exit 2 ;;
  esac
done

step() { printf '  - %s\n' "$*"; }
note() { printf '    %s\n' "$*"; }
fail() {
  echo "FAIL: $*" >&2
  for log in "$WORK_DIR"/*.log; do
    [ -f "$log" ] || continue
    echo "--- $(basename "$log") 末尾 ---" >&2
    tail -n 12 "$log" >&2
  done
  exit 1
}

[ -f "$HOST_BIN" ] || { echo "FAIL: 找不到宿主 $HOST_BIN" >&2; exit 2; }
[ -f "$CLIENT_BIN" ] || { echo "FAIL: 找不到客户端 $CLIENT_BIN" >&2; exit 2; }

# 原生 Windows 程序不认 /c/... 形态：所有交给它们的**文件路径**先过 cygpath -w。
w() { cygpath -w "$1"; }

pick_port() {
  python - <<'PY'
import socket
s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()
PY
}

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR" || exit 1

PIDS=()
cleanup() {
  for pid in "${PIDS[@]:-}"; do [ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null; done
  sleep 0.3
  for pid in "${PIDS[@]:-}"; do [ -n "$pid" ] && kill -9 "$pid" 2>/dev/null; done
  if [ "${NYCDESK_E2E_KEEP:-0}" != "1" ]; then rm -rf "$WORK_DIR"; fi
}
trap cleanup EXIT

wait_for_pattern() {  # <file> <pattern> <ticks>
  local ticks=$3
  while [ "$ticks" -gt 0 ]; do
    grep -q -- "$2" "$1" 2>/dev/null && return 0
    sleep 0.1
    ticks=$((ticks - 1))
  done
  return 1
}

expect_in_log() {  # <file> <pattern> <why>
  grep -q -- "$2" "$1" 2>/dev/null || fail "$3（$1 里找不到 '$2'）"
}

expect_not_in_log() {  # <file> <pattern> <why>
  if grep -q -- "$2" "$1" 2>/dev/null; then fail "$3（$1 里不该出现 '$2'）"; fi
}

# 从一行里取 key=value（只取到空白为止）。
field() {  # <file> <key>
  sed -n "s/.*\b$2=\([^ ]*\).*/\1/p" "$1" | head -1
}

echo "relay-dual-e2e: 构建 Go 侧二进制"
EXE=$(go env GOEXE)
SIG_BIN="$WORK_DIR/signaling$EXE"
RELAY_BIN="$WORK_DIR/relay$EXE"
MUXD_BIN="$WORK_DIR/muxd$EXE"
DEVCERT_BIN="$WORK_DIR/devcert$EXE"
( cd "$SIGNALING_DIR" && go build -o "$(w "$SIG_BIN")" ./cmd/signaling-windows ) || fail "go build signaling 失败"
( cd "$SIGNALING_DIR" && go build -o "$(w "$RELAY_BIN")" ./cmd/relay ) || fail "go build relay 失败"
( cd "$INGRESS_DIR" && go build -o "$(w "$MUXD_BIN")" ./cmd/muxd ) || fail "go build muxd 失败"
( cd "$SIGNALING_DIR" && go build -o "$(w "$DEVCERT_BIN")" ./cmd/devcert ) || fail "go build devcert 失败"

echo "relay-dual-e2e: 生成开发证书"
DEVCERT_OUT=$("$DEVCERT_BIN" -out "$(w "$WORK_DIR/tls")" -hosts 127.0.0.1,localhost) || fail "devcert 失败"
TLS_CA=$(sed -n 's/^ca=//p' <<<"$DEVCERT_OUT")
TLS_CERT=$(sed -n 's/^cert=//p' <<<"$DEVCERT_OUT")
TLS_KEY=$(sed -n 's/^key=//p' <<<"$DEVCERT_OUT")
TLS_PIN=$(sed -n 's/^pin=//p' <<<"$DEVCERT_OUT")
[ -n "$TLS_CERT" ] && [ -n "$TLS_KEY" ] && [ -n "$TLS_PIN" ] || fail "devcert 输出不完整：$DEVCERT_OUT"

# 中继和信令共用同一把票据密钥：不一致的表现为"票拿到了，中继回 bad_token"。
export NYCDESK_RELAY_SECRET
NYCDESK_RELAY_SECRET=$(python - <<'PY'
import secrets
print(secrets.token_hex(32))
PY
)

start_relay() {  # <log>
  "$RELAY_BIN" -listen 127.0.0.1:0 -hook-addr 127.0.0.1:0 -pair-timeout 10s \
    >"$1" 2>&1 &
  RELAY_PID=$!
  PIDS+=("$RELAY_PID")
  wait_for_pattern "$1" 'event=relay_ready' 100 || fail "中继 10s 内没就绪"
  # 只从 relay_ready 那一行取地址：hook 那一行也带 listen=，先到先得会取到 hook 端口，
  # 于是所有中继连接都会被送往一个只回答 /healthz 的 HTTP 端口（表现为 1ms 就 IoError）。
  RELAY_ADDR=$(grep -o 'event=relay_ready listen=[^ ]*' "$1" | head -1 | cut -d= -f3)
  step "中继 $RELAY_ADDR"
}

start_muxd() {  # <log> <signaling-addr> <relay-addr>
  "$MUXD_BIN" -listen 127.0.0.1:0 -signaling "$2" -relay "$3" \
    -sniff-timeout 5s -dial-timeout 2s >"$1" 2>&1 &
  MUXD_PID=$!
  PIDS+=("$MUXD_PID")
  wait_for_pattern "$1" 'event=muxd_ready' 100 || fail "入口 10s 内没就绪"
  ENTRY_ADDR=$(field "$1" listen)
  step "入口 $ENTRY_ADDR（relay -> $3）"
}

start_signaling() {  # <log> <port> [relay-entry-addr]
  local log=$1 port=$2 relay_entry=${3:-}
  local relay_args=()
  if [ -n "$relay_entry" ]; then
    local host=${relay_entry%:*} rport=${relay_entry##*:}
    relay_args=(-relay-addr "$host" -relay-port "$rport" -relay-secret-env NYCDESK_RELAY_SECRET)
  fi
  "$SIG_BIN" -listen 127.0.0.1:$port -transport ndjson -heartbeat-timeout 30s -sweep-interval 200ms \
    -identity-store "$(w "$log.identities.json")" \
    -tls-cert "$(w "$TLS_CERT")" -tls-key "$(w "$TLS_KEY")" -tls-min 1.3 -require-tls \
    "${relay_args[@]}" >"$log" 2>&1 &
  SIG_PID=$!
  PIDS+=("$SIG_PID")
  wait_for_pattern "$log" 'ready=' 100 || fail "信令 10s 内没就绪"
}

start_host() {  # <log> <listen-port> <advertise> <signaling-entry>
  local log=$1 port=$2 advertise=$3 entry=$4
  "$HOST_BIN" --serve --listen "127.0.0.1:$port" --print-port \
    --advertise "$advertise" \
    --via-signaling "$entry" --tls-pin "$TLS_PIN" \
    --pair-code "$PAIR_CODE" --require-code "$PAIR_CODE" \
    --echo-input --echo-only \
    --identity-dir "$(w "$WORK_DIR/host-identity")" \
    --instance-dir "$(w "$WORK_DIR/host-instance")" \
    --settings-file "$(w "$WORK_DIR/host-settings.json")" \
    >"$log" 2>&1 &
  HOST_PID=$!
  PIDS+=("$HOST_PID")
  wait_for_pattern "$log" 'pair_code=' 150 || fail "宿主 15s 内没注册上信令"
  HOST_PORT=$(field "$log" port)
  HOST_PIN=$(field "$log" spki_pin)
  step "宿主 port=$HOST_PORT candidate=$advertise:$HOST_PORT pin=$HOST_PIN"
}

# 一个主控端会话。成功判据是客户端自己的 `srp_ok ... role=client` 与退出码 0。
run_client() {  # <log> <args...>
  local log=$1
  shift
  timeout 40 "$CLIENT_BIN" "$@" >"$log" 2>&1
  return $?
}

echo
echo "== 场景 1：同一宿主同时服务 中继会话 与 局域网直连会话 =="
RELAY_LOG="$WORK_DIR/relay.log"
MUXD_LOG="$WORK_DIR/muxd.log"
SIG_LOG="$WORK_DIR/signaling.log"
HOST_LOG="$WORK_DIR/host.log"
start_relay "$RELAY_LOG"
# 端口先定下来再起进程：入口必须知道信令在哪（反过来起，入口就会被指向一个还没监听的
# 端口，表现为所有 TLS 连接 5 秒后 502——那会把"分流错了"和"后端没起来"混成一团）。
SIG_PORT=$(pick_port)
start_muxd "$MUXD_LOG" "127.0.0.1:$SIG_PORT" "$RELAY_ADDR"
start_signaling "$SIG_LOG" "$SIG_PORT" "$ENTRY_ADDR"
expect_in_log "$SIG_LOG" "relay=127.0.0.1:" "信令没有开中继（启动日志应有 relay=host:port）"
note "信令：$(grep -o 'relay=[^ ]* ttl=[^ ]* secret_fp=[0-9a-f]*' "$SIG_LOG" | head -1)"

HOST_LISTEN=$(pick_port)
start_host "$HOST_LOG" "$HOST_LISTEN" "127.0.0.1" "$ENTRY_ADDR"

# 1a）先跑**中继**会话：远网主控端的形状（只经入口，碰不到宿主的监听端口）。
note "1a 中继会话"
run_client "$WORK_DIR/client-relay.log" \
  --via-signaling "$ENTRY_ADDR" --code "$PAIR_CODE" --tls-pin "$TLS_PIN" \
  --via-relay --count 1 || true
if ! grep -q 'srp_ok method=.*role=client' "$WORK_DIR/client-relay.log"; then
  # 不直接退出：把"中继会话失败"的原文留下来，后面的直连判定才有意义。
  echo "  1a 未通过，客户端原文：" >&2
  tail -n 8 "$WORK_DIR/client-relay.log" >&2
fi
expect_in_log "$WORK_DIR/client-relay.log" 'srp_ok method=.*role=client' "中继会话没建立"
expect_in_log "$HOST_LOG" 'session_link=relay' "宿主日志没有 session_link=relay（这次会话不是走中继的）"
expect_in_log "$RELAY_LOG" 'event=relay_paired' "中继没有配对记录"

# 1b）同一个宿主进程上再跑**直连**会话：局域网主控端的形状。
note "1b 直连会话（同一宿主进程）"
run_client "$WORK_DIR/client-direct.log" \
  --host 127.0.0.1 --port "$HOST_PORT" --code "$PAIR_CODE" --peer-tls-pin "$HOST_PIN" --count 1 || true
expect_in_log "$WORK_DIR/client-direct.log" 'srp_ok method=.*role=client' "直连会话没建立"
expect_in_log "$HOST_LOG" 'session_link=direct' "宿主日志没有 session_link=direct（局域网直连被中继模式关掉了）"
expect_in_log "$HOST_LOG" 'link_armed direct=1 relay=1' "宿主启动日志没有声明两条路都武装"
[ "${HOST_PORT:-0}" -gt 0 ] || fail "宿主报的 port=0：它根本没有监听本地端口（中继与直连互斥）"
kill -TERM "$HOST_PID" 2>/dev/null
# 只等这一个子进程：裸 `wait` 会等本脚本起的**全部**后台作业（中继/入口/信令），
# 于是脚本在这里一直挂到 300 秒超时——看起来像"会话卡住了"，其实是等错了对象。
wait "$HOST_PID" 2>/dev/null || true
step "两条会话都通过：$(grep -c 'session_link=' "$HOST_LOG") 条会话，transport = $(grep -o 'session_link=[a-z]*' "$HOST_LOG" | tr '\n' ' ')"

echo
echo "== 场景 2：候选是到不了的私网地址 → 主控端自动改走中继 =="
# 宿主对外公布一个**本机网络里不存在**的私网候选（192.168.250.0/24），监听仍在回环上：
# 这正是现场那一幕（被控端公布 192.168.110.228，主控端在移动网络 10.69.x）。
HOST_LOG2="$WORK_DIR/host-blackhole.log"
HOST2_PORT=$(pick_port)
start_host "$HOST_LOG2" "$HOST2_PORT" "192.168.250.250" "$ENTRY_ADDR"
BLACK_START=$(python -c 'import time; print(int(time.time()*1000))')
run_client "$WORK_DIR/client-auto.log" \
  --via-signaling "$ENTRY_ADDR" --code "$PAIR_CODE" --tls-pin "$TLS_PIN" --count 1 || true
BLACK_END=$(python -c 'import time; print(int(time.time()*1000))')
ELAPSED=$((BLACK_END - BLACK_START))
note "候选不可达时的这一轮耗时 ${ELAPSED}ms"
expect_in_log "$WORK_DIR/client-auto.log" 'transport_choice=relay' "客户端没有判定为「先申请中继」"
expect_in_log "$WORK_DIR/client-auto.log" 'srp_ok method=.*role=client' "自动改走中继后会话没建立"
# 2 秒是判据：判定在拨号之前，所以到不了的时候一次都不拨（不需要"等 6 秒再换"）。
[ "$ELAPSED" -lt 2000 ] || fail "候选不可达时用了 ${ELAPSED}ms 才建立会话（判据是 < 2000ms）"
step "自动中继：${ELAPSED}ms 内建立会话"
kill -TERM "$HOST_PID" 2>/dev/null

echo
echo "== 场景 3：服务器没有中继时的降级（两半都要验） =="
# 3a 远网主控端（候选是到不了的私网地址）：自动模式会去申请中继，服务器回 RELAY_REQUIRED。
#    正确行为是**显式回落直连**（一行 relay_unavailable），然后直连照样失败——
#    没有中继时远网就是连不上，这一点要如实留下证据，而不是假装成功。
# 3b 局域网主控端（候选可达）：全程走直连，行为与今天完全一致（中继没配不影响同网段）。
SIG_LOG3="$WORK_DIR/signaling-norelay.log"
SIG3_PORT=$(pick_port)
start_signaling "$SIG_LOG3" "$SIG3_PORT"
expect_in_log "$SIG_LOG3" "relay=off" "信令启动日志应明说 relay=off"
MUXD3_LOG="$WORK_DIR/muxd-norelay.log"
"$MUXD_BIN" -listen 127.0.0.1:0 -signaling "127.0.0.1:$SIG3_PORT" >"$MUXD3_LOG" 2>&1 &
MUXD3_PID=$!
PIDS+=("$MUXD3_PID")
wait_for_pattern "$MUXD3_LOG" 'event=muxd_ready' 100 || fail "入口 10s 内没就绪"
ENTRY3=$(field "$MUXD3_LOG" listen)

note "3a 远网（候选 192.168.250.250，服务器无中继）"
HOST_LOG3="$WORK_DIR/host-norelay-far.log"
HOST3_PORT=$(pick_port)
start_host "$HOST_LOG3" "$HOST3_PORT" "192.168.250.250" "$ENTRY3"
run_client "$WORK_DIR/client-norelay-far.log" \
  --via-signaling "$ENTRY3" --code "$PAIR_CODE" --tls-pin "$TLS_PIN" --count 1 || true
expect_in_log "$WORK_DIR/client-norelay-far.log" 'relay_unavailable code=RELAY_REQUIRED fallback=direct' \
  "没有中继时客户端应显式回落直连"
expect_not_in_log "$WORK_DIR/client-norelay-far.log" 'srp_ok method=.*role=client' \
  "没有中继时远网主控端不该连上（连上了说明直连其实可达，这一格就没测到东西）"
kill -TERM "$HOST_PID" 2>/dev/null

note "3b 同网段（候选 127.0.0.1，服务器无中继）"
HOST_LOG4="$WORK_DIR/host-norelay-near.log"
HOST4_PORT=$(pick_port)
start_host "$HOST_LOG4" "$HOST4_PORT" "127.0.0.1" "$ENTRY3"
run_client "$WORK_DIR/client-norelay-near.log" \
  --via-signaling "$ENTRY3" --code "$PAIR_CODE" --tls-pin "$TLS_PIN" --count 1 || true
expect_in_log "$WORK_DIR/client-norelay-near.log" 'transport_choice=direct' \
  "候选可达时应判定为直连"
expect_in_log "$WORK_DIR/client-norelay-near.log" 'srp_ok method=.*role=client' "可达候选的直连会话没建立"
kill -TERM "$HOST_PID" "$MUXD3_PID" 2>/dev/null
step "relay=off：远网显式回落直连（失败），同网段照旧直连成功"
kill -TERM "$SIG_PID" 2>/dev/null

echo
echo "== 场景 4：入口的首字节分流真的把明文前导送去了中继 =="
# 一张假票：中继必须自己在**中继**那边拒绝（ERR bad_token），而不是被入口丢掉 0 字节。
PROBE_PY="$WORK_DIR/prelude_probe.py"
cat >"$PROBE_PY" <<'PY'
# 经入口打一行明文前导，把入口/中继回的第一行原样打出来。
# 为什么不用 nc：Windows 上没有可靠的 nc，而这一步的判据就是"有没有回应"。
import socket
import sys

host, port = sys.argv[1].rsplit(":", 1)
s = socket.create_connection((host, int(port)), timeout=5)
s.settimeout(5)
s.sendall(b"NYCDESK-RELAY/1 viewer e2e-session fake-token\n")
try:
    reply = s.recv(256).decode("utf-8", "replace").strip()
except Exception as exc:  # 连接被入口关掉时这里会空手而归
    reply = "recv_error=%s" % exc
s.close()
print(reply)
PY
PRELUDE_OUT=$(python "$(w "$PROBE_PY")" "$ENTRY_ADDR")
note "入口回应：${PRELUDE_OUT}"
case "$PRELUDE_OUT" in
  ERR*) step "中继在入口后面回了 ERR（分流生效）" ;;
  *) fail "经入口打一行中继前导没有得到中继的 ERR（入口没把明文分给中继）：$PRELUDE_OUT" ;;
esac
expect_in_log "$RELAY_LOG" 'event=relay_rejected reason=bad_token' "中继日志里没有 bad_token 拒绝记录"

echo
echo "relay-dual-e2e: PASS（4 个场景全部通过）"
