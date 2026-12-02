#!/usr/bin/env bash
# 被控端信令「静默下线」的进程级验收（P0，2026-12-02）。
#
# 现场：宿主日志 14:16:37 signaling.registered → 14:30:08 「信令心跳失败，停止心跳」；
# 服务器 06:30:09 sweep removed=1；主控端 14:37:58 查询得到「配对码无效」。
# 也就是：一次心跳失败让心跳线程永久停下，注册记录被 Sweep 删掉，这台机器从所有主控端
# 的视野里消失，而桌面端看起来一切正常，只能靠人重启被控端。
#
# 这个脚本复现的正是这条时间线，并断言它**现在会自己回来**：
#   阶段 A（服务器窗口 9s，与现场的旧配置一致）：
#     1. 宿主注册成功 → lookup 拿到 device_id；
#     2. 掐断宿主与服务器之间的连接（杀掉本地 TCP 转发器）→ 宿主报
#        `signaling_state state=reconnecting`，人读日志出现具体原因；
#     3. 服务器 Sweep 删掉设备 → 这期间 lookup 得到 PAIR_CODE_INVALID（就是主控端
#        看到的「配对码无效」，不是设备真的下线）；
#     4. 恢复转发器 → 宿主**自动**重新建连 + 用同一身份重新注册 → lookup 又能查到，
#        server.log 里出现第二条 register，宿主进程 PID 全程不变；
#     5. 宿主日志里不许再出现旧的致命行「信令心跳失败，停止心跳」。
#   阶段 B（服务器用协议默认窗口 30s）：6s 抖动**不再**导致设备被删 ——
#     抖动期间 lookup 仍然拿得到设备（主控端不会再看到"配对码无效"），宿主照样自愈。
#
# 为什么必须是脚本而不是单测：这条链的每一跳都跨进程（宿主的 TCP → 转发器 → 服务器的
# Timer/Sweep → 另一条连接上的 lookup）。单测只能证明策略（common 的 LinkSupervisor），
# 证明不了"注册记录真的消失了，又真的回来了"。
#
# 用法：
#   bash tools/test/e2e/signaling-heartbeat-recovery-e2e.sh [--host <nycdesk_host.exe>]
# 环境：
#   NYCDESK_HOST_BIN   宿主可执行文件（默认 <repo>/build/win_media/nycdesk_host.exe）
#   KEEP_LOGS=1        成功时也保留工作目录（默认删除，避免在用户机器上留状态）
#
# 只起自己的宿主（--profile test + 独立身份/设置/实例目录），不碰用户正在用的被控端。
# 退出码：0 = 全部断言通过；1 = 有断言失败；2 = 前置条件缺失。

set -u -o pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/../../.." && pwd)
SIGNALING_DIR="$REPO_ROOT/server/signaling"
WORK_DIR="${NYCDESK_SIGNALING_HEARTBEAT_WORK_DIR:-$REPO_ROOT/build/e2e-signaling-heartbeat}"
HOST_BIN="${NYCDESK_HOST_BIN:-$REPO_ROOT/build/win_media/nycdesk_host.exe}"
PAIR_CODE=246810

while [[ $# -gt 0 ]]; do
  case "$1" in
    --host)
      HOST_BIN="$2"
      shift 2
      ;;
    -h|--help)
      sed -n '2,/^$/p' "${BASH_SOURCE[0]}"
      exit 0
      ;;
    *)
      echo "未知参数：$1" >&2
      exit 2
      ;;
  esac
done

step() { printf '  - %s\n' "$*"; }
stamp() { printf '%s %s\n' "$(date '+%H:%M:%S')" "$*" >>"$WORK_DIR/timeline.log"; }

fail() {
  echo "FAIL: $*" >&2
  {
    echo "--- host-a.log 末尾 ---"
    tail -n 30 "$WORK_DIR/host-a.log" 2>/dev/null
    echo "--- host-b.log 末尾 ---"
    tail -n 20 "$WORK_DIR/host-b.log" 2>/dev/null
    echo "--- server-a.log 末尾 ---"
    tail -n 20 "$WORK_DIR/server-a.log" 2>/dev/null
    echo "--- timeline ---"
    cat "$WORK_DIR/timeline.log" 2>/dev/null
  } >&2
  exit 1
}

# 原生 Windows 程序不认 /c/... 形态：交给它们的**文件路径**先过 cygpath -w。
w() { cygpath -w "$1"; }

# 转发器要用 Python。先确认它真能跑：本机 `python` 有可能只是 Microsoft Store 的占位
# （它会打印"未安装"并退出 49），那会让 pick_port 静默返回空串。
PYTHON_BIN=""
for candidate in python python3 py; do
  if command -v "$candidate" >/dev/null 2>&1 && "$candidate" -c 'import sys' >/dev/null 2>&1; then
    PYTHON_BIN="$candidate"
    break
  fi
done
[ -n "$PYTHON_BIN" ] || {
  echo "FAIL: 找不到可用的 python（TCP 转发器与端口分配要用）" >&2
  exit 2
}

[ -f "$HOST_BIN" ] || {
  echo "FAIL: 找不到宿主 $HOST_BIN（先构建 win_media，或用 --host 指定）" >&2
  exit 2
}

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR" || {
  echo "FAIL: 无法创建 $WORK_DIR" >&2
  exit 1
}

SERVER_PIDS=()
HOST_PIDS=()
FORWARDER_PIDS=()

# 删掉**本脚本创建**的设备身份（Windows 上是 CNG 密钥容器，进程退出不会带走）。
# 容器名由身份目录派生（platform::ContainerNameForDirectory），所以这里只可能删到自己那一份；
# 绝不按前缀扫整个密钥库 —— 归属不明的键一律不动（CREW 2026-11-26）。
reset_identity() {  # <identity dir>
  [ -d "$1" ] || return 0
  "$HOST_BIN" --profile test --identity-dir "$(w "$1")" --reset-identity >/dev/null 2>&1 || true
}

cleanup() {
  for pid in "${FORWARDER_PIDS[@]:-}"; do
    [ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null
  done
  for pid in "${HOST_PIDS[@]:-}"; do
    [ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null
  done
  for pid in "${SERVER_PIDS[@]:-}"; do
    [ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null
  done
  # 身份目录要在删工作目录**之前**清理：容器名从目录路径派生，目录没了就删不掉那份身份。
  reset_identity "$WORK_DIR/identity-a"
  reset_identity "$WORK_DIR/identity-b"
  if [ "${KEEP_LOGS:-0}" != "1" ] && [ "${KEEP_WORK_DIR_ON_FAIL:-0}" != "1" ]; then
    rm -rf "$WORK_DIR"
  fi
}
trap 'KEEP_WORK_DIR_ON_FAIL=1; cleanup' EXIT

assert_contains() {  # <file> <pattern> <why>
  grep -q -- "$2" "$1" 2>/dev/null || fail "$3（$1 里找不到 '$2'）"
}

assert_not_contains() {  # <file> <pattern> <why>
  if grep -q -- "$2" "$1" 2>/dev/null; then
    fail "$3（$1 里不该出现 '$2'）"
  fi
}

count_of() {  # <file> <pattern> -> 出现次数
  grep -c -- "$2" "$1" 2>/dev/null || true
}

wait_for_pattern() {  # <file> <pattern> <ticks(0.1s)>
  local ticks=$3
  while [ "$ticks" -gt 0 ]; do
    grep -q -- "$2" "$1" 2>/dev/null && return 0
    sleep 0.1
    ticks=$((ticks - 1))
  done
  return 1
}

wait_for_count() {  # <file> <pattern> <at-least> <ticks(0.1s)>
  local ticks=$4
  while [ "$ticks" -gt 0 ]; do
    [ "$(count_of "$1" "$2")" -ge "$3" ] && return 0
    sleep 0.1
    ticks=$((ticks - 1))
  done
  return 1
}

pick_port() {
  "$PYTHON_BIN" - <<'PY'
import socket
s = socket.socket()
s.bind(("127.0.0.1", 0))
print(s.getsockname()[1])
s.close()
PY
}

# 从 JSON 信封里取第一个字符串字段（服务端回包是扁平对象）。
json_string() {
  awk -v needle="\"$2\":\"" '{
    at = index($0, needle)
    if (at > 0) {
      rest = substr($0, at + length(needle))
      quote = index(rest, "\"")
      print substr(rest, 1, quote - 1)
      exit
    }
  }' <<<"$1"
}

lookup() {  # <addr> <code> —— 回包原样输出（成功是 lookup_reply，失败是 error 信封）
  "$TOOL_BIN" lookup -code "$2" -addr "$1" -tls-ca "$(w "$TLS_CA")" -tls-pin "$TLS_PIN" 2>&1
}

echo "signaling-heartbeat-recovery-e2e: 构建 Go 侧二进制"
EXE_SUFFIX=$(go env GOEXE)
SERVER_BIN="$WORK_DIR/signaling$EXE_SUFFIX"
TOOL_BIN="$WORK_DIR/signtool$EXE_SUFFIX"
DEVCERT_BIN="$WORK_DIR/devcert$EXE_SUFFIX"
(cd "$SIGNALING_DIR" && go build -o "$(w "$SERVER_BIN")" ./cmd/signaling-windows) || fail "go build signaling 失败"
(cd "$SIGNALING_DIR" && go build -o "$(w "$TOOL_BIN")" ./cmd/signtool) || fail "go build signtool 失败"
(cd "$SIGNALING_DIR" && go build -o "$(w "$DEVCERT_BIN")" ./cmd/devcert) || fail "go build devcert 失败"

echo "signaling-heartbeat-recovery-e2e: 生成开发证书"
DEVCERT_OUT=$("$DEVCERT_BIN" -out "$(w "$WORK_DIR/tls")" -hosts 127.0.0.1,localhost) || fail "devcert 失败"
TLS_CA=$(sed -n 's/^ca=//p' <<<"$DEVCERT_OUT")
TLS_CERT=$(sed -n 's/^cert=//p' <<<"$DEVCERT_OUT")
TLS_KEY=$(sed -n 's/^key=//p' <<<"$DEVCERT_OUT")
TLS_PIN=$(sed -n 's/^pin=//p' <<<"$DEVCERT_OUT")
[ -n "$TLS_CA" ] && [ -n "$TLS_CERT" ] && [ -n "$TLS_KEY" ] && [ -n "$TLS_PIN" ] ||
  fail "devcert 输出不完整：$DEVCERT_OUT"

start_server() {  # <log> <heartbeat-timeout 或空> -> 设 ADDR
  local log=$1
  local timeout_flag=${2:-}
  local args=(-listen 127.0.0.1:0 -transport ndjson -sweep-interval 100ms
    -identity-store "$(w "$WORK_DIR/device_identities-$(basename "$log" .log).json")"
    -tls-cert "$(w "$TLS_CERT")" -tls-key "$(w "$TLS_KEY")" -tls-min 1.3 -require-tls)
  if [ -n "$timeout_flag" ]; then
    args+=(-heartbeat-timeout "$timeout_flag")
  fi
  "$SERVER_BIN" "${args[@]}" >"$WORK_DIR/$log" 2>&1 &
  local pid=$!
  SERVER_PIDS+=("$pid")
  ADDR=""
  for _ in $(seq 1 100); do
    if grep -q 'listen=' "$WORK_DIR/$log" 2>/dev/null; then
      ADDR=$(grep -o 'listen=[0-9.:]*' "$WORK_DIR/$log" | head -1 | cut -d= -f2)
      [ -n "$ADDR" ] && break
    fi
    kill -0 "$pid" 2>/dev/null || fail "服务器 $log 提前退出"
    sleep 0.1
  done
  [ -n "$ADDR" ] || fail "10s 内没等到 $log 的 listen= 日志"
}

# 恢复网络时必须**绑回同一个端口**：宿主记的是这个端口的地址，换一个端口等于
# 让它在对着空气重连（2026-12-02 首跑就是这么错的：转发器回到 53381，宿主还在拨 52680）。
start_forwarder() {  # <log> <target addr> [listen port]
  local listen_port=${3:-0}
  # 脚本路径必须过 cygpath -w：Windows 的 python 看到 /c/... 会拼成 C:\c\... 然后找不到文件。
  "$PYTHON_BIN" "$(w "$SCRIPT_DIR/tcp_forwarder.py")" --listen-port "$listen_port" --target "$2"     >"$WORK_DIR/$1" 2>&1 &
  local pid=$!
  FORWARDER_PIDS+=("$pid")
  FORWARD_PID=$pid
  FORWARD_PORT=""
  for _ in $(seq 1 100); do
    FORWARD_PORT=$(sed -n 's/.*listen=127\.0\.0\.1:\([0-9]*\).*/\1/p' "$WORK_DIR/$1" | head -1)
    [ -n "$FORWARD_PORT" ] && break
    kill -0 "$pid" 2>/dev/null || fail "TCP 转发器 $1 提前退出"
    sleep 0.1
  done
  [ -n "$FORWARD_PORT" ] || fail "转发器 $1 没报出 listen= 行"
}

start_host() {  # <tag: a|b> <signaling addr:port>
  local tag=$1
  local signaling=$2
  local port
  port=$(pick_port)
  "$HOST_BIN" --via-signaling "$signaling" --tls-pin "$TLS_PIN" \
    --listen "127.0.0.1:$port" --advertise 127.0.0.1 \
    --profile test \
    --identity-dir "$(w "$WORK_DIR/identity-$tag")" \
    --settings-file "$(w "$WORK_DIR/settings-$tag.json")" \
    --instance-dir "$(w "$WORK_DIR/instance-$tag")" \
    --echo-only --no-input --serve --allow-unauthenticated \
    --pair-code "$PAIR_CODE" >"$WORK_DIR/host-$tag.log" 2>&1 &
  HOST_PID=$!
  HOST_PIDS+=("$HOST_PID")
}

stop_forwarder() {  # <pid>
  kill -TERM "$1" 2>/dev/null
  for _ in $(seq 1 50); do
    kill -0 "$1" 2>/dev/null || return 0
    sleep 0.1
  done
  return 1
}

# ---------------------------------------------------------------------------
# 阶段 A：服务器窗口 9s（现场配置）—— 设备真的被 Sweep 删掉，然后自己回来
# ---------------------------------------------------------------------------
echo "signaling-heartbeat-recovery-e2e: 阶段 A（服务器 -heartbeat-timeout 9s）"
start_server server-a.log 9s
SERVER_A_ADDR=$ADDR
step "服务端 A $SERVER_A_ADDR（心跳窗口 9s，sweep 100ms）"

start_forwarder forwarder-a.log "$SERVER_A_ADDR"
step "TCP 转发器 127.0.0.1:$FORWARD_PORT -> $SERVER_A_ADDR"
stamp "阶段 A：起宿主（经转发器 $FORWARD_PORT）"

start_host a "127.0.0.1:$FORWARD_PORT"
HOST_A_PID=$HOST_PID
wait_for_pattern "$WORK_DIR/host-a.log" 'pair_code=' 300 || fail "宿主没有完成注册"
wait_for_pattern "$WORK_DIR/host-a.log" 'signaling_state state=online' 100 ||
  fail "宿主没有报出 state=online"
DEVICE_A=$(json_string "$(lookup "127.0.0.1:$FORWARD_PORT" "$PAIR_CODE")" device_id)
[ -n "$DEVICE_A" ] || fail "注册后 lookup 没拿到 device_id"
stamp "阶段 A：注册成功 device=$DEVICE_A，lookup 通过"
step "注册成功 device_id=$DEVICE_A"
ONLINE_BEFORE=$(grep -c 'signaling_state state=online' "$WORK_DIR/host-a.log" || true)

# ---- 故障注入：掐掉宿主到服务器的这条路 ----
stamp "阶段 A：杀掉转发器（注入断链）"
stop_forwarder "$FORWARD_PID" || fail "转发器没有按 TERM 退出"
wait_for_pattern "$WORK_DIR/host-a.log" 'signaling_state state=reconnecting' 200 ||
  fail "心跳失败后宿主没有报告 reconnecting（旧行为：永久停止心跳）"
assert_contains "$WORK_DIR/host-a.log" 'attempt=1 ' "第一次重连次数必须是 1"
assert_contains "$WORK_DIR/host-a.log" 'host: 信令链路断开' "人读日志必须说清断开与下次重试"
stamp "阶段 A：宿主报 reconnecting（pid $HOST_A_PID 仍在跑）"
step "断链后宿主进入重连（进程未退出）"

# 设备被 Sweep 删掉：这正是现场服务器日志里那一行。
wait_for_pattern "$WORK_DIR/server-a.log" 'sweep removed=1' 300 ||
  fail "服务器没有在 9s 窗口后删掉设备（sweep removed=1）"
stamp "阶段 A：服务器 sweep removed=1（设备与配对码已删除）"

# 这期间主控端查到的是「配对码无效」—— 与现场 Android 的报错一致。
# 转发器已死，lookup 连不上转发器；直接查服务器本体才能看到"没有设备认领这个码"。
DURING=$(lookup "$SERVER_A_ADDR" "$PAIR_CODE")
grep -q 'PAIR_CODE_INVALID' <<<"$DURING" ||
  fail "设备被删后 lookup 应得到 PAIR_CODE_INVALID，实际：$DURING"
stamp "阶段 A：断链期间 lookup 得到 PAIR_CODE_INVALID（主控端的「配对码无效」）"
step "断链期间主控端查到 PAIR_CODE_INVALID（与现场一致）"
assert_not_contains "$WORK_DIR/host-a.log" '信令心跳失败，停止心跳' "旧版致命行不许再出现"
kill -0 "$HOST_A_PID" 2>/dev/null || fail "宿主在断链期间退出了（不许因为一次心跳失败退出）"

# ---- 恢复网络 ----
start_forwarder forwarder-a2.log "$SERVER_A_ADDR" "$FORWARD_PORT"
step "恢复转发器 127.0.0.1:$FORWARD_PORT（同一端口）"
wait_for_count "$WORK_DIR/host-a.log" 'signaling_state state=online' $((ONLINE_BEFORE + 1)) 400 ||
  fail "网络恢复后宿主没有自动回到 online"
stamp "阶段 A：宿主自动回到 online"

DEVICE_A2=$(json_string "$(lookup "127.0.0.1:$FORWARD_PORT" "$PAIR_CODE")" device_id)
[ "$DEVICE_A2" = "$DEVICE_A" ] ||
  fail "恢复后 lookup 拿到的不是同一台设备（$DEVICE_A2 vs $DEVICE_A）"
stamp "阶段 A：恢复后 lookup 通过，device=$DEVICE_A2（同一身份）"
step "恢复后 lookup 再次可用，且仍是 $DEVICE_A"

[ "$(count_of "$WORK_DIR/server-a.log" "register device=$DEVICE_A")" -ge 2 ] ||
  fail "服务器日志里没有出现第二条 register（说明没有重新注册）"
assert_contains "$WORK_DIR/host-a.log" 'signaling_state state=online attempt=0' "恢复后必须报在线"
[ "$(grep -c 'pair_code=' "$WORK_DIR/host-a.log" || true)" -eq 1 ] ||
  fail "重连不该重新走一次配对码流程（pair_code= 应只出现一次）"
kill -0 "$HOST_A_PID" 2>/dev/null || fail "宿主在恢复过程中退出了"
step "服务器出现第二条 register，宿主 PID 未变（$HOST_A_PID）"

# ---------------------------------------------------------------------------
# 阶段 B：服务器用协议默认窗口（30s）—— 6s 抖动不再删设备，主控端不会看到"配对码无效"
# ---------------------------------------------------------------------------
echo "signaling-heartbeat-recovery-e2e: 阶段 B（服务器默认窗口 30s）"
start_server server-b.log ""
SERVER_B_ADDR=$ADDR
step "服务端 B $SERVER_B_ADDR（协议默认窗口 = 30s）"
grep -q 'heartbeat_timeout=30s\|heartbeat_timeout=30' "$WORK_DIR/server-b.log" 2>/dev/null ||
  step "（服务端日志未打印窗口，默认值由 Go 单测与 protocol.toml 钉住）"

start_forwarder forwarder-b.log "$SERVER_B_ADDR"
start_host b "127.0.0.1:$FORWARD_PORT"
HOST_B_PID=$HOST_PID
wait_for_pattern "$WORK_DIR/host-b.log" 'signaling_state state=online' 400 ||
  fail "阶段 B 宿主没有注册成功"
DEVICE_B=$(json_string "$(lookup "$SERVER_B_ADDR" "$PAIR_CODE")" device_id)
[ -n "$DEVICE_B" ] || fail "阶段 B 注册后 lookup 没拿到 device_id"
ONLINE_B_BEFORE=$(grep -c 'signaling_state state=online' "$WORK_DIR/host-b.log" || true)

stamp "阶段 B：杀掉转发器（6s 抖动）"
stop_forwarder "$FORWARD_PID" || fail "阶段 B 转发器没有退出"
wait_for_pattern "$WORK_DIR/host-b.log" 'signaling_state state=reconnecting' 200 ||
  fail "阶段 B 宿主没有报告 reconnecting"
sleep 6
DURING_B=$(lookup "$SERVER_B_ADDR" "$PAIR_CODE")
[ "$(json_string "$DURING_B" device_id)" = "$DEVICE_B" ] ||
  fail "30s 窗口内 6s 抖动不该删设备，实际：$DURING_B"
stamp "阶段 B：6s 抖动期间 lookup 仍拿到 device=$DEVICE_B（注册没被删）"
step "6s 抖动期间注册仍在（主控端不会看到「配对码无效」）"

start_forwarder forwarder-b2.log "$SERVER_B_ADDR" "$FORWARD_PORT"
wait_for_count "$WORK_DIR/host-b.log" 'signaling_state state=online' $((ONLINE_B_BEFORE + 1)) 400 ||
  fail "阶段 B 网络恢复后宿主没有自动回到 online"
stamp "阶段 B：宿主自动回到 online"
assert_not_contains "$WORK_DIR/server-b.log" 'sweep removed=1' "30s 窗口内不该发生清扫"
kill -0 "$HOST_B_PID" 2>/dev/null || fail "阶段 B 宿主退出了"
step "宿主自动恢复，且服务器没有清扫任何设备"

# ---------------------------------------------------------------------------
# 证据输出（报告直接引用这段）
# ---------------------------------------------------------------------------
echo
echo "signaling-heartbeat-recovery-e2e: 证据"
echo "--- 宿主进程（阶段 A）从未重启：pid $HOST_A_PID ---"
echo "--- 宿主日志（关键行）---"
grep -n -E 'signaling_state|signaling\.link|pair_code=|信令链路断开|信令在线' "$WORK_DIR/host-a.log" | tail -n 20
echo "--- 服务器日志（关键行）---"
grep -n -E 'register device=|sweep removed=' "$WORK_DIR/server-a.log" | tail -n 10
echo "--- 时间线 ---"
cat "$WORK_DIR/timeline.log"

echo
echo "signaling-heartbeat-recovery-e2e: PASS"
if [ "${KEEP_LOGS:-0}" != "1" ]; then
  echo "（工作目录已清理；要保留证据用 KEEP_LOGS=1 重跑）"
fi
