#!/usr/bin/env bash
# W2.3：peer 单二进制 `--both` 同进程自连回环（20s 超时）。
#
# 判据（三条缺一不可）：
#   1. 进程在 20s 内自己退出，且退出码 0 —— 证明它没有挂死在监听/接受循环里；
#   2. 日志里出现 `handshake ok` —— 证明自连真的建成、客户端发出的输入全部收回声；
#   3. 我能看到完整日志（失败时原样打印，便于定位卡在哪一步）。
#
# 说明：这里验的是 TCP 建链 + 协议回声闭环。TLS/pin 与真实跨机不在本脚本范围内，
# 证据 README 的「未覆盖与阻塞」会明确标注。
#
# 用法（仓库根，Git Bash）：
#   bash tools/test/matrix/loopback.sh          # 默认端口 24800
#   bash tools/test/matrix/loopback.sh 25800    # 指定端口
#
# 退出码：0 = PASS；非 0 = FAIL（缺产物 / 超时 / 退出码非 0 / 缺握手标志）。

set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
PEER="$ROOT/build/win_media/nycdesk_peer.exe"
PORT="${1:-24800}"
TIMEOUT_SEC=20

fail() { printf 'FAIL：%s\n' "$1" >&2; exit 1; }

[ -x "$PEER" ] || fail "找不到 $PEER（先跑 bash tools/build/build_win_media.sh）"
command -v timeout >/dev/null 2>&1 || fail "缺少 timeout 命令（Git Bash 的 coreutils 自带它）"

case "$PORT" in
  ''|*[!0-9]*) fail "端口必须是数字：$PORT" ;;
esac
if [ "$PORT" -lt 1 ] || [ "$PORT" -gt 65535 ]; then
  fail "端口超出 1..65535：$PORT"
fi

LOG="$(mktemp)"
trap 'rm -f "$LOG"' EXIT

printf '== peer --both %s（timeout %ss）\n' "$PORT" "$TIMEOUT_SEC"
timeout "$TIMEOUT_SEC" "$PEER" --both "$PORT" >"$LOG" 2>&1
RC=$?

printf -- '-- 原始输出 --\n'
cat "$LOG"
printf -- '-- 原始输出结束 --\n'

if [ "$RC" -eq 124 ] || [ "$RC" -eq 137 ]; then
  fail "超时（${TIMEOUT_SEC}s）未自行退出"
fi
if [ "$RC" -ne 0 ]; then
  fail "退出码 $RC（日志见上）"
fi
grep -q 'handshake ok' "$LOG" || fail "日志里没有 handshake ok（自连/回声没有真正完成）"

printf 'PASS：peer --both %s 自连回环成功（rc=0，handshake ok）\n' "$PORT"
