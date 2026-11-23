#!/usr/bin/env bash
# 信令冒烟脚本：真进程 + 真 TCP + 真 NDJSON，跑通 P0 主链路与一条恢复路径。
#
# 为什么不用 `go test`：单测跑在进程内、用的是内存 Conn，覆盖不到「监听 / 端口分配 /
# 进程退出 / 真实 socket 半关闭」这些只有进程级才暴露的问题。这个脚本是 Stage B 的
# 第六项自检（B6），团队验收时直接用 `bash tools/test/smoke-signaling.sh` 复跑。
#
# 用法：
#   bash tools/test/smoke-signaling.sh          # 明文模式（默认，P0 回归路径）
#   bash tools/test/smoke-signaling.sh --tls    # TLS 1.3 模式（P1-1）
#
# 覆盖（每条承载各跑一遍：ndjson 与 ws，QA F11）：
#   第一段（长心跳超时，主链路不能被 Sweep 干扰）
#     1. register    -> register_reply(108) 带 6 位配对码（pair_code）
#     2. lookup      -> lookup_reply(109) 一次性配对码查出设备与候选（打印 lookup_ok）
#     3. lookup #2   -> PAIR_CODE_INVALID（一次性语义）
#     4. connect     -> connect_reply(110) 会话建立
#     5. candidate   -> candidate_reply(111) 候选交换回执
#     6. ping        -> ping_reply(112) nonce 回显（同时作为心跳续期）
#     7. bye         -> 半关闭后服务端必须回关（打印 server_closed=true）
#     8. [--tls] 错误 pin      -> signtool 退出码 3 + TLS_PIN_MISMATCH
#     9. [--tls] 明文客户端    -> 连不上（服务端只开 TLS，拒绝回落）
#   第二段（400ms 心跳超时 + 30ms Sweep，专测清理路径）
#    10. 注册后不再心跳，设备被 Sweep 清掉，再 connect 得 DEVICE_OFFLINE
#        （打印 heartbeat_timeout_cleaned）
#    11. SIGTERM -> 进程干净退出
#
# 为什么 ws 那轮必须存在：e2e 的 ws 覆盖跑在**测试进程内**（harness.StartServer 调 app.Run），
# 它证明不了「--transport 这个 flag 在真实二进制里接上了、真 socket 上握手能过」。
# 冒烟用真实二进制 + 真实 TCP，两者互补；`lookup_ok` / `heartbeat_timeout_cleaned`
# 两行在两种承载下断言完全相同（只多一个 transport= 字段），方便 CI 直接 grep。
#
# 为什么 TLS 模式复用同一份脚本（而不是另写一份）：
#   主链路的 7 个步骤、两段编排、进程管理、断言全部相同，唯一差别是「服务端多两个
#   证书参数 + 客户端多两个 TLS 参数」。另写一份 = 断言迟早漂移，而漂移的那份
#   通常是没人看的那份（此处是 TLS 那份）——这与 QA F4 抽 driveMainPath 的理由一致。
#
# ⚠ 回包键名是 snake_case（协议生成物决定）：pair_code / device_id / expires_at_ms。
#   第一版这里断言的是 PairCode（registry 内部结构体直接序列化的产物），QA F1 修复后
#   回包统一走生成类型，键名随之改变——脚本必须跟着改，否则它验的就不是 wire 上的协议。
#
# 为什么分两段：主链路的每一步都是一次新连接（signtool 无状态），中间没有心跳；
# 如果整段都用短超时，主链路自己会被 Sweep 掉（第一版就踩了这个坑，
# candidate 回 DEVICE_OFFLINE「会话不存在」）。分两段后每段只验证一件事。
#
# 约束：只用 bash + go + 自带 signtool/devcert，不依赖 jq / curl / nc；
#       退出码 0 表示全部断言通过。

set -u -o pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
SIGNALING_DIR="$REPO_ROOT/server/signaling"

MODE=plaintext
for ARG in "$@"; do
  case "$ARG" in
    --tls) MODE=tls ;;
    -h | --help)
      echo "用法: bash tools/test/smoke-signaling.sh [--tls]"
      exit 0
      ;;
    *)
      echo "FAIL: 未知参数 $ARG（支持 --tls）" >&2
      exit 2
      ;;
  esac
done

if [ ! -d "$SIGNALING_DIR" ]; then
  echo "FAIL: 找不到信令源码目录 $SIGNALING_DIR" >&2
  exit 1
fi

# 工作目录放在仓库内 build/ 下（已被 .gitignore 忽略）：二进制 + 服务器日志 +
# 开发证书都在这里，脚本退出时整目录删除，不会在系统临时目录里留垃圾，
# 更不会把私钥留在仓库里（TLS 模式的证书只在这个目录存活几秒）。
WORK_DIR="$REPO_ROOT/build/smoke-signaling-$MODE"
rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR" || {
  echo "FAIL: 无法创建 $WORK_DIR" >&2
  exit 1
}

SERVER_PID=""
SERVER_LOG=""

cleanup() {
  stop_server
  rm -rf "$WORK_DIR"
}
trap cleanup EXIT

fail() {
  echo "FAIL: $*" >&2
  if [ -n "$SERVER_LOG" ] && [ -f "$SERVER_LOG" ]; then
    echo "--- 服务器日志（$SERVER_LOG） ---" >&2
    sed 's/^/  /' "$SERVER_LOG" >&2
  fi
  exit 1
}

step() { printf '  - %s\n' "$*"; }

# --- TLS 模式的服务端/客户端附加参数（明文模式下两者都为空） ---
TLS_SERVER_ARGS=""
TLS_CALL_ARGS=""
TLS_PIN=""

start_server() {
  SERVER_LOG="$WORK_DIR/$3"
  : >"$SERVER_LOG"
  # shellcheck disable=SC2086 # TLS_SERVER_ARGS 需要按空格拆分成多个参数
  "$SERVER_BIN" -listen 127.0.0.1:0 -transport "$TRANSPORT" \
    -heartbeat-timeout "$1" -sweep-interval "$2" $TLS_SERVER_ARGS \
    >"$SERVER_LOG" 2>&1 &
  SERVER_PID=$!

  ADDR=""
  for _ in $(seq 1 100); do
    if grep -q 'listen=' "$SERVER_LOG" 2>/dev/null; then
      ADDR=$(grep -o 'listen=[0-9.:]*' "$SERVER_LOG" | head -1 | cut -d= -f2)
      [ -n "$ADDR" ] && break
    fi
    kill -0 "$SERVER_PID" 2>/dev/null || fail "服务器进程提前退出（日志：$SERVER_LOG）"
    sleep 0.1
  done
  [ -n "$ADDR" ] || fail "10s 内没等到 listen= 日志"
  step "服务器监听 $ADDR（pid=$SERVER_PID，日志 $3）"

  # TLS 模式必须从日志里证明确实开启了 TLS，且 pin 与证书一致。
  # 只断言"连上了"是不够的：客户端带 --tls-ca/--tls-pin 时如果服务端其实还在明文，
  # 客户端握手会失败——但那会表现成"连不上"，容易被误判成端口问题。
  if [ "$MODE" = tls ]; then
    grep -q 'tls=on' "$SERVER_LOG" || fail "启用证书后日志必须打印 tls=on（日志：$SERVER_LOG）"
    grep -q 'min=1.3' "$SERVER_LOG" || fail "日志必须声明 min=1.3（日志：$SERVER_LOG）"
    PIN_PREFIX=$(printf '%s' "$TLS_PIN" | cut -c1-8)
    grep -q "pin=$PIN_PREFIX" "$SERVER_LOG" || fail "日志里的 pin 前缀与证书不一致（期望 $PIN_PREFIX）"
    step "TLS 已启用（tls=on min=1.3 pin=$PIN_PREFIX…）"
  else
    grep -q 'tls=off' "$SERVER_LOG" || fail "明文模式日志必须显式打印 tls=off（不得静默明文）"
    step "明文模式已确认（tls=off）"
  fi
}

# stop_server：发 SIGTERM 并在 5s 内确认进程退出。
# 返回值：0 = 进程已退出（退出码记录在 SERVER_EXIT_CODE），1 = 5s 内没退出（挂死）。
#
# ⚠ 平台差异（实测）：Windows 没有真正的 SIGTERM，Msys 的 `kill -TERM` 实际走
# TerminateProcess，进程不会执行 signal.NotifyContext 的清理分支，退出码 143；
# `kill -INT` 更糟——根本投递不到原生 Windows 进程（进程继续存活）。
# 因此这里只断言「进程在 5s 内退出」，退出码是否 0 只在 POSIX 上断言；
# 「ctx 取消 -> app.Run 返回 nil 且监听关闭」由 internal/app 的 TestRunStopsOnCtxCancel
# 在进程内验证（那才是真正的优雅退出证据）。
SERVER_EXIT_CODE=""
stop_server() {
  [ -n "$SERVER_PID" ] || return 0
  kill -TERM "$SERVER_PID" 2>/dev/null || true
  local gone=0
  for _ in $(seq 1 50); do
    if ! kill -0 "$SERVER_PID" 2>/dev/null; then
      gone=1
      break
    fi
    sleep 0.1
  done
  if [ "$gone" -ne 1 ]; then
    return 1
  fi
  wait "$SERVER_PID" 2>/dev/null
  SERVER_EXIT_CODE=$?
  SERVER_PID=""
  return 0
}

# assert_clean_exit：POSIX 要求 exit=0；Msys/Cygwin 只记录实际退出码（见上面的平台说明）。
assert_clean_exit() {
  local label=$1
  case "$(uname -o 2>/dev/null)" in
    Msys | Cygwin)
      step "$label：进程已退出（Windows/Msys exit=$SERVER_EXIT_CODE，TerminateProcess，不计为优雅退出）"
      ;;
    *)
      [ "$SERVER_EXIT_CODE" -eq 0 ] || fail "$label：期望 exit=0，实际 exit=$SERVER_EXIT_CODE"
      step "$label：SIGTERM 后优雅退出（exit=0）"
      ;;
  esac
}

# call <子命令> [参数...] —— 打印服务器回包的单行 JSON
# 承载跟着 TRANSPORT 走（QA F11）；TLS 模式额外带 --tls-ca / --tls-pin。
call() {
  # shellcheck disable=SC2086 # TLS_CALL_ARGS 需要按空格拆分成多个参数
  "$TOOL_BIN" "$@" -transport "$TRANSPORT" -addr "$ADDR" $TLS_CALL_ARGS ||
    fail "signtool $* 连不上 $ADDR（transport=$TRANSPORT mode=$MODE）"
}

# 从回包里取 JSON 字段（避免引入 jq）
json_string() { sed -n "s/.*\"$2\":\"\([^\"]*\)\".*/\1/p" <<<"$1"; }
json_number() { sed -n "s/.*\"$2\":\([0-9]*\).*/\1/p" <<<"$1"; }

# --- 0. 构建二进制（用 go build 而不是 go run：进程管理更可控，且能量到真实退出码） ---
EXE_SUFFIX=$(go env GOEXE)
SERVER_BIN="$WORK_DIR/signaling$EXE_SUFFIX"
TOOL_BIN="$WORK_DIR/signtool$EXE_SUFFIX"
DEVCERT_BIN="$WORK_DIR/devcert$EXE_SUFFIX"

echo "smoke-signaling: 构建二进制（mode=$MODE）"
(cd "$SIGNALING_DIR" && go build -o "$SERVER_BIN" ./cmd/signaling-windows) || fail "go build ./cmd/signaling-windows 失败"
(cd "$SIGNALING_DIR" && go build -o "$TOOL_BIN" ./cmd/signtool) || fail "go build ./cmd/signtool 失败"

# --- 0b. TLS 模式：生成开发证书（自签 CA + 叶子证书 + SPKI pin） ---
if [ "$MODE" = tls ]; then
  (cd "$SIGNALING_DIR" && go build -o "$DEVCERT_BIN" ./cmd/devcert) || fail "go build ./cmd/devcert 失败"
  CERT_DIR="$WORK_DIR/tls"
  DEVCERT_OUT=$("$DEVCERT_BIN" -out "$CERT_DIR" -hosts 127.0.0.1,localhost) || fail "devcert 生成证书失败"
  TLS_CA=$(sed -n 's/^ca=//p' <<<"$DEVCERT_OUT")
  TLS_CERT=$(sed -n 's/^cert=//p' <<<"$DEVCERT_OUT")
  TLS_KEY=$(sed -n 's/^key=//p' <<<"$DEVCERT_OUT")
  TLS_PIN=$(sed -n 's/^pin=//p' <<<"$DEVCERT_OUT")
  [ -n "$TLS_CA" ] && [ -n "$TLS_CERT" ] && [ -n "$TLS_KEY" ] && [ -n "$TLS_PIN" ] ||
    fail "devcert 输出不完整：$DEVCERT_OUT"
  TLS_SERVER_ARGS="-tls-cert $TLS_CERT -tls-key $TLS_KEY -tls-min 1.3 -require-tls"
  TLS_CALL_ARGS="-tls-ca $TLS_CA -tls-pin $TLS_PIN"
  step "开发证书已生成（pin=${TLS_PIN:0:8}…，目录 $CERT_DIR，脚本退出即删除）"
fi

# run_round <承载>：同一条链路在指定承载上跑一遍（ndjson 与 ws 各一次，QA F11）。
#
# 为什么两种承载都要跑：e2e 走的是**测试进程内**起的服务端（能验业务，验不到真实
# 二进制/真实 socket 上的握手）；冒烟走真实二进制。两者的断言必须一致，
# 否则「进程内全绿、真部署连不上」这类问题只会在端侧联调时爆发。
run_round() {
  TRANSPORT=$1

  # ============================ 第一段：主链路 ============================
  echo "smoke-signaling: [$TRANSPORT/$MODE] 第一段 · 主链路（心跳超时 30s，排除 Sweep 干扰）"
  start_server 30s 200ms "main-$TRANSPORT.log"

  # 1. register：拿一次性配对码（回包是 register_reply，键名 snake_case）
  REPLY=$(call register -device-id smoke-host -port 24801) || exit 1
  PAIR_CODE=$(json_string "$REPLY" pair_code)
  case "$PAIR_CODE" in
    [0-9][0-9][0-9][0-9][0-9][0-9]) step "register 成功，pair_code=$PAIR_CODE" ;;
    *) fail "register 回包没有 6 位配对码：$REPLY" ;;
  esac
  grep -q '"expires_at_ms":[1-9]' <<<"$REPLY" || fail "register 回包缺 expires_at_ms：$REPLY"

  # 2. lookup：一次性配对码查出设备 + 候选
  REPLY=$(call lookup -code "$PAIR_CODE" -device-id smoke-viewer) || exit 1
  grep -q '"device_id":"smoke-host"' <<<"$REPLY" || fail "lookup 没有带回 smoke-host：$REPLY"
  # 候选字段在生成物里是小写命名（addr/port/proto/kind）；回包里只有顶层 candidates 一份，
  # 所以按「不同端口数」计数，报出来的数字才有意义。
  CANDIDATES=$(grep -o '"port":[0-9]*' <<<"$REPLY" | sort -u | wc -l | tr -d ' ')
  [ "$CANDIDATES" -ge 1 ] || fail "lookup 回包没有候选：$REPLY"
  # 回包不得出现服务器内部状态 / PascalCase 键（QA F1 的 wire 级断言）。
  # 注意：candidates[] 里的 addr 是 Candidate 自己的协议字段（合法），所以这里只查
  # last_seen 与 PascalCase 两种「内部结构体直接序列化」的指纹；device 对象的键集合
  # 由 e2e 的 AssertWireKeys 精确校验（那里能区分嵌套层级）。
  grep -q '"last_seen"\|"LastSeen"\|"PairCode"\|"DeviceID"' <<<"$REPLY" && fail "lookup 回包泄漏了内部字段：$REPLY"
  echo "lookup_ok transport=$TRANSPORT mode=$MODE device=smoke-host candidates=$CANDIDATES"

  # 3. lookup 再来一次：一次性语义
  REPLY=$(call lookup -code "$PAIR_CODE" -device-id smoke-viewer) || exit 1
  ERR=$(json_string "$REPLY" code)
  [ "$ERR" = "PAIR_CODE_INVALID" ] || fail "配对码应一次性，第二次期望 PAIR_CODE_INVALID，实际 $REPLY"
  step "配对码一次性生效（第二次 PAIR_CODE_INVALID）"

  # 4. connect：建立会话（connect_reply 必须带 session_id）
  REPLY=$(call connect -session-id sess-smoke -device-id smoke-host) || exit 1
  grep -q '"code"' <<<"$REPLY" && fail "connect 应该成功，实际 $REPLY"
  grep -q '"session_id":"sess-smoke"' <<<"$REPLY" || fail "connect_reply 缺 session_id：$REPLY"
  CONNECT_ID=$(json_number "$REPLY" id)
  step "connect 成功（回包 id=$CONNECT_ID）"

  # 5. candidate：候选交换（candidate_reply 回执）
  REPLY=$(call candidate -session-id sess-smoke -port 50000) || exit 1
  grep -q '"code"' <<<"$REPLY" && fail "candidate 应该成功，实际 $REPLY"
  step "candidate 交换成功"

  # 6. ping：nonce 回显 + 心跳续期（ping_reply 带 server_at_ms）
  REPLY=$(call ping -nonce 57005) || exit 1
  NONCE=$(json_number "$REPLY" nonce)
  [ "$NONCE" = "57005" ] || fail "ping nonce 应回显 57005，实际 $REPLY"
  grep -q '"server_at_ms":[1-9]' <<<"$REPLY" || fail "ping_reply 缺 server_at_ms：$REPLY"
  step "ping nonce 回显正确"

  # 7. bye：真的半关闭连接，并断言服务端回关了（QA F9）
  # shellcheck disable=SC2086
  BYE_OUT=$("$TOOL_BIN" bye -transport "$TRANSPORT" -addr "$ADDR" $TLS_CALL_ARGS) || fail "signtool bye 失败：$BYE_OUT"
  grep -q '"server_closed":true' <<<"$BYE_OUT" || fail "bye 没确认服务端断开：$BYE_OUT"
  step "bye 成功（服务端已关闭连接）"

  # 8/9. TLS 专属反例：错误 pin 必须被拒；明文客户端必须连不上。
  if [ "$MODE" = tls ]; then
    WRONG_PIN=$(printf '%0*d' 64 0)
    # shellcheck disable=SC2086
    set +e
    PIN_OUT=$("$TOOL_BIN" ping -transport "$TRANSPORT" -addr "$ADDR" \
      -tls-ca "$TLS_CA" -tls-pin "$WRONG_PIN" 2>&1)
    PIN_CODE=$?
    set -e
    [ "$PIN_CODE" -eq 3 ] || fail "错误 pin 应以退出码 3 结束，实际 $PIN_CODE；输出：$PIN_OUT"
    grep -q 'TLS_PIN_MISMATCH' <<<"$PIN_OUT" || fail "错误 pin 的输出必须含 TLS_PIN_MISMATCH：$PIN_OUT"
    echo "pin_mismatch_rejected transport=$TRANSPORT mode=$MODE exit=$PIN_CODE"

    set +e
    PLAIN_OUT=$("$TOOL_BIN" ping -transport "$TRANSPORT" -addr "$ADDR" 2>&1)
    PLAIN_CODE=$?
    set -e
    [ "$PLAIN_CODE" -ne 0 ] || fail "TLS 服务端下的明文客户端必须失败，实际退出码 0：$PLAIN_OUT"
    echo "plaintext_rejected transport=$TRANSPORT mode=$MODE exit=$PLAIN_CODE"
  fi

  stop_server || fail "第一段服务器收到 SIGTERM 后 5s 内没有退出"
  assert_clean_exit "第一段（$TRANSPORT/$MODE）"

  # ====================== 第二段：心跳超时清理 ======================
  echo "smoke-signaling: [$TRANSPORT/$MODE] 第二段 · 心跳超时清理（心跳 400ms / Sweep 30ms）"
  start_server 400ms 30ms "ghost-$TRANSPORT.log"

  call register -device-id smoke-ghost -port 24802 >/dev/null || exit 1
  CLEAN_OK=0
  for _ in $(seq 1 120); do
    REPLY=$(call connect -session-id sess-ghost -device-id smoke-ghost 2>/dev/null) || true
    if [ "$(json_string "$REPLY" code)" = "DEVICE_OFFLINE" ]; then
      CLEAN_OK=1
      break
    fi
    sleep 0.05
  done
  [ "$CLEAN_OK" -eq 1 ] || fail "6s 内 smoke-ghost 没有被心跳超时清理（transport=$TRANSPORT mode=$MODE）"
  echo "heartbeat_timeout_cleaned transport=$TRANSPORT mode=$MODE device=smoke-ghost code=DEVICE_OFFLINE"

  stop_server || fail "第二段服务器收到 SIGTERM 后 5s 内没有退出"
  assert_clean_exit "第二段（$TRANSPORT/$MODE）"
}

set -e
for TRANSPORT in ndjson ws; do
  run_round "$TRANSPORT"
done
set +e

echo "smoke-signaling: PASS（mode=$MODE，ndjson + ws 各一轮：主链路 7 步$([ "$MODE" = tls ] && echo ' + TLS 反例 2 步') + 心跳超时清理 1 步）"
exit 0
