#!/usr/bin/env bash
# 会话进行中父进程消失 → **真实落点**验收（Linux / Xvfb + XTest）。
#
# 与 ctest 的 `host_parent_gone` 分工：那条断言"收工路径调用到平台边界"（假后端，逐字节记
# 扫描码，两侧编译器都跑）；这条断言**真实投递**：一个真 X 窗口收到了那个键的 KeyPress 与
# KeyRelease。NYCD-21 的教训是这两件事会分开——注入计数全绿、目标窗口零 keydown 是真实发生过的。
#
# 纪律（CREW）：
#   * 只用**自己起的 Xvfb :99**，绝不碰用户的 DISPLAY（本脚本会 `Xvfb :99` 并把 DISPLAY 定死）；
#   * 宿主必须带 `--profile test --instance-dir <临时目录> --identity-dir <临时目录>`，
#     不碰生产身份与生产锁；端口用 478xx 段；
#   * 自己起的进程（Xvfb / 宿主 / 客户端 / 键窗口 / 桌面壳）全部在 trap 里收掉。
#
# 用法（Linux 或 WSL2，需要 Xvfb 与 gcc）：
#   bash tools/test/e2e/parent-pid-linux-e2e.sh /path/to/nycdesk_host /path/to/nycdesk_client
#
# 判据（四条，与 Windows 侧同一口径）：
#   1. 宿主 exit 0（强杀拿不到）；
#   2. `session.done` 出现在宿主日志；
#   3. 实例记录被删；
#   4. 目标窗口收到 **同一个 keycode 的 KeyRelease**，且宿主日志把这次释放归因为
#      「父进程退出」——不是"通道关闭"、也不是管道自己的 2 秒卡键看门狗。

set -u
set -o pipefail

HOST_EXE="${1:?用法: parent-pid-linux-e2e.sh <nycdesk_host> <nycdesk_client>}"
CLIENT_EXE="${2:?用法: parent-pid-linux-e2e.sh <nycdesk_host> <nycdesk_client>}"
REPO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
PORT=47871
DISPLAY_NUM=":99"
ROOT=$(mktemp -d "${TMPDIR:-/tmp}/nycd-parent-pid-XXXXXX")
FAILS=0

pass() { printf 'PASS  %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; FAILS=$((FAILS + 1)); }
die() { printf 'ERROR: %s\n' "$1" >&2; exit 1; }

cleanup() {
  # 只按**本脚本记下的 PID** 停，且宿主/客户端都是我们自己起的（不同实例目录、不同端口）。
  for pid in ${CLIENT_PID:-} ${HOST_PID:-} ${SHELL_PID:-} ${SINK_PID:-} ${XVFB_PID:-}; do
    [[ -n "${pid:-}" ]] && kill -9 "$pid" 2>/dev/null
  done
  wait 2>/dev/null
  rm -rf "$ROOT"
}
trap cleanup EXIT

command -v Xvfb >/dev/null || die "找不到 Xvfb（Ubuntu: apt-get install xvfb）"
command -v gcc >/dev/null || die "找不到 gcc"
[[ -x "$HOST_EXE" ]] || die "找不到宿主 $HOST_EXE"
[[ -x "$CLIENT_EXE" ]] || die "找不到客户端 $CLIENT_EXE"

echo "== 0) 隔离的 X 服务器 =="
Xvfb "$DISPLAY_NUM" -screen 0 1024x768x24 >"$ROOT/xvfb.log" 2>&1 &
XVFB_PID=$!
export DISPLAY="$DISPLAY_NUM"
for _ in $(seq 1 50); do
  xdpyinfo >/dev/null 2>&1 && break
  sleep 0.1
done
xdpyinfo >/dev/null 2>&1 || die "Xvfb $DISPLAY_NUM 没有就绪（日志：$ROOT/xvfb.log）"
pass "Xvfb $DISPLAY_NUM 就绪（pid=$XVFB_PID）"

echo "== 1) 目标窗口：真实 X 窗口，自己抢焦点 =="
gcc -O1 -o "$ROOT/key_sink" "$REPO_ROOT/tools/test/e2e/x11_key_sink.c" -lX11 || die "键窗口编译失败"
"$ROOT/key_sink" nycdesk-key-sink >"$ROOT/sink.log" 2>&1 &
SINK_PID=$!
for _ in $(seq 1 50); do
  grep -q '^ready ' "$ROOT/sink.log" 2>/dev/null && break
  sleep 0.1
done
grep -q '^ready ' "$ROOT/sink.log" || die "键窗口没起来（$ROOT/sink.log）"
pass "键窗口就绪（$(head -1 "$ROOT/sink.log")）"

echo "== 2) 桌面壳 + 带 --parent-pid 的宿主（测试档位、独立目录） =="
mkdir -p "$ROOT/inst" "$ROOT/identity"
# 扮演桌面壳：一个能被强杀的长睡进程。
sleep 300 &
SHELL_PID=$!
"$HOST_EXE" --profile test --serve --listen "127.0.0.1:$PORT" --print-port \
  --allow-input --require-code 310002 --insecure-plaintext \
  --instance-dir "$ROOT/inst" --identity-dir "$ROOT/identity" \
  --parent-pid "$SHELL_PID" >"$ROOT/host.log" 2>"$ROOT/host.err" &
HOST_PID=$!

wait_for() {  # wait_for <文件> <正则> <秒>
  local file="$1"
  local pattern="$2"
  local seconds="$3"
  local ticks=$((seconds * 20))
  local _=0
  for _ in $(seq 1 "$ticks"); do
    grep -qE "$pattern" "$file" 2>/dev/null && return 0
    sleep 0.05
  done
  return 1
}

wait_for "$ROOT/host.log" 'lock=acquired' 20 || die "宿主没取到锁（$(cat "$ROOT/host.log")）"
pass "宿主取到测试档位锁（$(grep -m1 'lock=acquired' "$ROOT/host.log")）"
wait_for "$ROOT/host.log" "host_parent_watch parent_pid=$SHELL_PID state=armed" 10 ||
  die "看门狗没武装（$(grep host_parent_watch "$ROOT/host.log")）"
pass "看门狗已武装（父进程 = 桌面壳 pid=$SHELL_PID）"
wait_for "$ROOT/host.log" "^port=$PORT$" 10 || die "宿主没报端口"

# 「好东西存在」先立住：记录必须已落盘且带父进程 PID。
RECORD=$(ls "$ROOT/inst"/host-instance-test-* 2>/dev/null | head -1)
[[ -n "$RECORD" ]] || die "实例记录没落盘（$ROOT/inst 是空的）"
grep -q "parent_pid=$SHELL_PID" "$RECORD" || die "记录里的 parent_pid 不是桌面壳"
pass "实例记录已落盘且 parent_pid 指向桌面壳（$(basename "$RECORD")）"

echo "== 3) 真会话：真客户端按下 'a' 并保持连接（SIGSTOP） =="
# 只发一条 Key down、不配 up：这样键在宿主那边是"按着"的状态。扫描码 30 = set-1 的 'A'
# （`kind` 是协议枚举名，大小写敏感：写 "key" 会在解码处就失败，客户端 exit 2——
#  这一版第一稿就是这么失败的，而它看起来像"注入没落到窗口"。）
# （evdev 侧由宿主翻回 X keycode；这里的数字是协议约定的 PC 扫描码）。
cat >"$ROOT/keys.ndjson" <<'JSON'
{"kind":"Key","seq":1,"scan_code":30,"modifiers":0,"down":true,"display_id":0}
JSON
# NYCDESK_ALLOW_INJECT=1 **只给这一个客户端进程**：`--input-script` 是产品里唯一能对真宿主
# 发键的入口，它的环境闸门正是 2026-11-30 事故后加的（见 docs/test-injection-gate.md）。
# 这里之所以开得起：DISPLAY 是本脚本自己起的 Xvfb :99，注入只可能落到我们自己建的窗口上，
# 与用户桌面的焦点窗口没有任何关系。关掉闸门是错的，指向真实 DISPLAY 也是错的。
env NYCDESK_ALLOW_INJECT=1 "$CLIENT_EXE" --host 127.0.0.1 --port "$PORT" --code 310002   --insecure-plaintext \
  --input-script "$ROOT/keys.ndjson" >"$ROOT/client.log" 2>&1 &
CLIENT_PID=$!

# 判据 0（前置）：目标窗口必须真的收到 KeyPress —— 否则"收到 KeyRelease"毫无意义。
wait_for "$ROOT/sink.log" '^KeyPress keycode=' 10 || die "目标窗口没收到 KeyPress（注入没落到窗口）"
KEYCODE=$(grep -m1 '^KeyPress keycode=' "$ROOT/sink.log" | sed 's/.*keycode=//')
pass "目标窗口收到 KeyPress keycode=$KEYCODE（真落点，不是注入计数）"

# 会话说明文（--insecure-plaintext，两端都显式给）：本用例验的是生命周期与真实投递，不是
# TLS 身份；服务端那条 64 位 pin 在**回环**上不增加任何证据，只多一处会漂的输入。
#
# 让客户端停住：连接不断开、也不再发任何东西。这样"放键"只可能来自宿主自己收工。
kill -STOP "$CLIENT_PID" 2>/dev/null
sleep 0.2

echo "== 4) 杀父进程：宿主必须自己收工并把键抬起来 =="
kill -9 "$SHELL_PID" 2>/dev/null
{ wait "$SHELL_PID"; } 2>/dev/null || true   # 收掉作业通知，免得它夹在 PASS 行中间
wait_for "$ROOT/sink.log" "^KeyRelease keycode=$KEYCODE\$" 20 ||
  die "目标窗口没收到 KeyRelease（sink: $(cat "$ROOT/sink.log")）"
pass "目标窗口收到 KeyRelease keycode=$KEYCODE（同一个键真的抬起来了）"

HOST_EXIT=""
for _ in $(seq 1 400); do
  if ! kill -0 "$HOST_PID" 2>/dev/null; then
    wait "$HOST_PID"
    HOST_EXIT=$?
    break
  fi
  sleep 0.05
done
[[ -n "$HOST_EXIT" ]] || die "宿主 20s 内没有退出"
[[ "$HOST_EXIT" == "0" ]] && pass "宿主 exit 0（强杀拿不到这个码）" || fail "宿主 exit $HOST_EXIT（期望 0）"
grep -q 'event=session.done' "$ROOT/host.log" && pass "宿主日志里有 session.done" ||
  fail "没有 session.done"
grep -q 'host_parent_watch state=gone action=shutdown' "$ROOT/host.log" &&
  pass "日志里有 host_parent_watch state=gone（不是被强杀）" || fail "缺少 state=gone"
# 归因：这次放键必须是"父进程退出"那条收工路径做的，而不是通道关闭或卡键看门狗。
grep -q '已释放全部注入键（父进程退出）' "$ROOT/host.err" &&
  pass "宿主把这次放键归因为「父进程退出」" ||
  fail "放键归因不对（宿主 stderr：$(cat "$ROOT/host.err")）"
grep -q 'stuck_key_released' "$ROOT/host.log" && fail "键是被 2 秒卡键看门狗补抬的（不是收工路径）" ||
  pass "没有 stuck_key_released（不是看门狗兜的底）"
ls "$ROOT/inst"/host-instance-* >/dev/null 2>&1 && fail "实例记录还在盘上" || pass "实例记录被删"

kill -CONT "$CLIENT_PID" 2>/dev/null

echo
if [[ "$FAILS" -gt 0 ]]; then
  echo "RESULT: FAILED $FAILS 项"
  echo "---- host.log"; cat "$ROOT/host.log"
  echo "---- host.err"; cat "$ROOT/host.err"
  echo "---- sink.log"; cat "$ROOT/sink.log"
  exit 1
fi
echo "RESULT: PASS"
