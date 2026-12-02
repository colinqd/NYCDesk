#!/usr/bin/env bash
# 传输骨架闭环（P1-3 验收）：host + client 在单机 loopback 上跑
# "编码 → 发送 → 接收 → 解码 → 回声 → 再解码"，断言**零丢失、零乱序**，并打印 RTT 分布。
#
# 为什么不用更简单的方式证明"能通"：
#   * host 打印端口后 client 连上、发一条、收到一条 —— 这条只能证明"连上了"；
#   * 真正的判据是 1000 条消息**全部按 seq 顺序回来**：丢一条、乱一条都会让 ordered/received 露馅。
#
# 三个反证（缺了任何一个，这个脚本都可能"因为没测到而绿"）：
#   1. 超上限消息必须被**本地**拒收（--oversize），证明 1 MiB 上限真的在代码路径里；
#   2. 收到的条数必须**恰好**等于发送条数（少一条就是丢包）；
#   3. host 进程必须能**自然退出**（exit 0），证明关连接不是靠 kill。
#
# 用法：bash tools/test/smoke-transport.sh [条数，默认 1000]

set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BIN="$ROOT/build/win_media"
HOST_EXE="$BIN/nycdesk_host.exe"
CLIENT_EXE="$BIN/nycdesk_client.exe"
COUNT="${1:-1000}"

fail() { printf 'FAIL：%s\n' "$1" >&2; exit 1; }
step() { printf '\n== %s\n' "$1"; }

[ -x "$HOST_EXE" ] || fail "找不到 $HOST_EXE（先跑 bash tools/build/build_win_media.sh）"
[ -x "$CLIENT_EXE" ] || fail "找不到 $CLIENT_EXE（先跑 bash tools/build/build_win_media.sh）"

HOST_PID=""
cleanup() {
  if [ -n "$HOST_PID" ] && kill -0 "$HOST_PID" 2>/dev/null; then
    kill "$HOST_PID" 2>/dev/null
  fi
}
trap cleanup EXIT

# 启动 host，等它打印 port=<N>（端口 0 由内核分配，不猜端口）。
# ⚠ 端口写进全局 PORT 而不是用 $(...) 取返回值：命令替换会开子 shell，
#   在里面启动的 host 进程 PID 传不回来，后面 kill/wait 全部失效（脚本会挂住）。
PORT=""
HOST_PIN=""
start_host() {
  local log="$1"
  shift
  : >"$log"
  "$HOST_EXE" --listen 127.0.0.1:0 --print-port --allow-unauthenticated "$@" >"$log" 2>&1 &
  HOST_PID=$!
  PORT=""
  HOST_PIN=""
  for _ in $(seq 1 100); do
    PORT="$(grep -o 'port=[0-9]*' "$log" | head -1 | cut -d= -f2)"
    # 会话通道自 2026-11-26 起默认走 TLS：host 把本端证书 SPKI pin 打在同一份启动日志里
    # （stderr 的 session_tls=on 行），客户端必须拿它做 --peer-tls-pin，否则握手不了。
    HOST_PIN="$(grep -o 'spki_pin=[0-9a-f]*' "$log" | head -1 | cut -d= -f2)"
    [ -n "$PORT" ] && [ -n "$HOST_PIN" ] && break
    sleep 0.05
  done
  [ -n "$PORT" ] || fail "host 没有打印端口（log: $(cat "$log")）"
  [ -n "$HOST_PIN" ] || fail "host 没有打印会话 TLS pin（log: $(cat "$log")）"
}

# ---------------------------------------------------------------------------
step "反证 1/2：超上限消息必须被本地拒收"
# ---------------------------------------------------------------------------
LOG_OVER="$(mktemp)"
start_host "$LOG_OVER"
OVER_OUT="$("$CLIENT_EXE" --host 127.0.0.1 --port "$PORT" --oversize --peer-tls-pin "$HOST_PIN" 2>&1)"
printf '%s\n' "$OVER_OUT"
printf '%s' "$OVER_OUT" | grep -q '"oversize":"rejected"' || fail "超上限消息没有被拒收（上限形同虚设）"
# 反证模式不发送任何真实消息：host 会看到对端正常关闭并自行退出。
wait "$HOST_PID" 2>/dev/null
HOST_PID=""
rm -f "$LOG_OVER"

# ---------------------------------------------------------------------------
step "主路径：$COUNT 条消息零丢失零乱序"
# ---------------------------------------------------------------------------
LOG="$(mktemp)"
start_host "$LOG" --echo-input --max-messages "$COUNT"

CLIENT_OUT="$("$CLIENT_EXE" --host 127.0.0.1 --port "$PORT" --count "$COUNT" --peer-tls-pin "$HOST_PIN" 2>&1)"
CLIENT_RC=$?
printf '%s\n' "$CLIENT_OUT"
[ "$CLIENT_RC" -eq 0 ] || fail "client 退出码 $CLIENT_RC"

printf '%s' "$CLIENT_OUT" | grep -q "\"received\":$COUNT" || fail "没有收回全部 $COUNT 条（丢包）"
printf '%s' "$CLIENT_OUT" | grep -q '"ordered":true' || fail "消息乱序"

wait "$HOST_PID" 2>/dev/null
HOST_RC=$?
HOST_PID=""
[ "$HOST_RC" -eq 0 ] || fail "host 退出码 $HOST_RC（应为 0：对端正常关闭/达到 max-messages）"
grep -q "\"handled\":$COUNT" "$LOG" || fail "host 没有处理满 $COUNT 条（log: $(cat "$LOG")）"
cat "$LOG"
rm -f "$LOG"

printf '\nPASS：%s 条消息经 host 解码→编码回声，client 全部按序收回\n' "$COUNT"
