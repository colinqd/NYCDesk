#!/usr/bin/env bash
# F4 / F9 / F11 复验：真子进程 + ws 承载全链路（QA 自己写的脚本，不复用仓库冒烟脚本）。
# 用法：bash tests/qa/software-qa-engineer/ws_e2e.sh
set -u

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
BIN="$ROOT/build/qa"
LOG="$BIN/ws-server.log"
ADDR_FILE="$BIN/ws-server.addr"

mkdir -p "$BIN"
rm -f "$LOG" "$ADDR_FILE"

start_server() {
  : >"$LOG"
  "$BIN/signaling-ws.exe" -transport ws -listen 127.0.0.1:0 -heartbeat-timeout 30s >"$LOG" 2>&1 &
  SRV_PID=$!
  for _ in $(seq 1 100); do
    if grep -q "listen=" "$LOG" 2>/dev/null; then break; fi
    sleep 0.1
  done
  grep -o "listen=[^ ]*" "$LOG" | head -1 | cut -d= -f2 >"$ADDR_FILE"
  ADDR="$(cat "$ADDR_FILE")"
}

cleanup() {
  if [ -n "${SRV_PID:-}" ]; then
    kill "$SRV_PID" 2>/dev/null
    wait "$SRV_PID" 2>/dev/null
  fi
}
trap cleanup EXIT

start_server
echo "[1] 服务端 addr=$ADDR"
echo "[1] 日志首行: $(head -1 "$LOG")"
case "$(head -1 "$LOG")" in
  *transport=ws*) echo "[1] PASS 日志声明 transport=ws" ;;
  *) echo "[1] FAIL 日志里没有 transport=ws"; exit 1 ;;
esac

REG="$("$BIN/signtool.exe" register -addr "$ADDR" -transport ws -device-id qa-ws-dev)"
echo "[2] register 回包: $REG"
CODE="$(printf '%s' "$REG" | grep -o '"pair_code":"[0-9]*"' | cut -d'"' -f4)"
if [ -z "$CODE" ]; then echo "[2] FAIL 没拿到 pair_code"; exit 1; fi
echo "[2] PASS pair_code=$CODE"

LOOKUP="$("$BIN/signtool.exe" lookup -addr "$ADDR" -transport ws -code "$CODE")"
echo "[3] lookup 回包: $LOOKUP"
case "$LOOKUP" in
  *'"device"'*'"device_id":"qa-ws-dev"'*) echo "[3] PASS lookup 带回 device" ;;
  *) echo "[3] FAIL lookup 回包不对"; exit 1 ;;
esac

PING="$("$BIN/signtool.exe" ping -addr "$ADDR" -transport ws -nonce 7)"
echo "[4] ping 回包: $PING"
case "$PING" in
  *'"nonce":7'*) echo "[4] PASS ping 回显 nonce" ;;
  *) echo "[4] FAIL ping 没回显"; exit 1 ;;
esac

BYE_OUT="$("$BIN/signtool.exe" bye -addr "$ADDR" -transport ws 2>&1)"
BYE_EXIT=$?
echo "[5] bye 输出: $BYE_OUT (exit=$BYE_EXIT)"
if [ "$BYE_EXIT" -ne 0 ]; then echo "[5] FAIL bye 对活服务端失败"; exit 1; fi
echo "[5] PASS bye 成功连上并退出 0"

# 反证：不可达地址必须失败（证明它真的在建连）
"$BIN/signtool.exe" bye -addr 127.0.0.1:1 -transport ws >/dev/null 2>&1
BAD=$?
echo "[6] 不可达地址 bye exit=$BAD（期望非 0）"
if [ "$BAD" -eq 0 ]; then echo "[6] FAIL bye 仍是本地打印"; exit 1; fi
echo "[6] PASS bye 真的联网"

echo "--- 服务端日志（全文） ---"
cat "$LOG"

# ws 轮必须真的建立过 ws 连接：服务端日志里 register/lookup 行只能来自 ws 路径
if grep -q "register device=qa-ws-dev" "$LOG" && grep -q "lookup device=qa-ws-dev" "$LOG"; then
  echo "[7] PASS 服务端记录了 register/lookup（承载=ws）"
else
  echo "[7] FAIL 服务端没有记录 register/lookup"; exit 1
fi
echo "ALL_PASS"
