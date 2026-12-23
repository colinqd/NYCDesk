#!/usr/bin/env bash
# 被控端自设配对码端到端（schema_rev 17）：真信令服务端、真宿主、真 TLS、真设置文件。
#
# 为什么必须是脚本而不是 Go/C++ 单测：这条需求的每一跳都跨进程 ——
#   「宿主把码发给服务器」→「服务器允许这个码长期有效」→「另一台宿主的同码被拒」→
#   「重启后本机还认得这个码」。任何一段只在同一进程里验，都证明不了下一段。
#
# 断言链（失败时打印对应的日志尾巴）：
#   1. `--pair-code 123456` 注册成功：pair_code=<redacted> pair_code_len=6（值不进日志，NYCD-351 N-01）、
#      pair_code_source=preset expires=never、
#      服务端日志 code_source=preset；
#   2. 自设码可重复查询（服务端没有 TTL 概念，码活到下次改码为止）；
#   3. 第二台不同身份的被控端用同一个码 → 服务端 PAIR_CODE_TAKEN、宿主退出码 2、
#      不打印注册成功行（pair_code=<redacted>），原设备的码不受影响；
#   4. 重启宿主**不传** --pair-code → 沿用本机保存的码；
#   5. 改码 → 新码可用、旧码立即 PAIR_CODE_INVALID；
#   6. 设置文件损坏 → 大声告警并**退出码 2**（rev 19：没有随机码可退），旧码仍有效；
#   7. `--reset-pair-code` 清除后不传码启动 → 退出码 2 + 中文提示（服务端不会替你发码）；
#   8. 不带 pair_code 直接注册 → 服务端 PAIR_CODE_REQUIRED，且不留注册。
#
# 用法：
#   bash tools/test/e2e/pair-code-preset-e2e.sh [--host <nycdesk_host.exe>]
# 环境：
#   NYCDESK_HOST_BIN   宿主可执行文件（默认 <repo>/build/win_media/nycdesk_host.exe）
#   KEEP_LOGS=1        成功时也保留工作目录（默认删除，避免在用户机器上留状态）
#
# 退出码：0 = 全部断言通过；1 = 有断言失败；2 = 前置条件缺失。

set -u -o pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/../../.." && pwd)
SIGNALING_DIR="$REPO_ROOT/server/signaling"
WORK_DIR="${NYCDESK_PAIR_CODE_WORK_DIR:-$REPO_ROOT/build/e2e-pair-code}"
HOST_BIN="${NYCDESK_HOST_BIN:-$REPO_ROOT/build/win_media/nycdesk_host.exe}"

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

fail() {
  echo "FAIL: $*" >&2
  for log in "$WORK_DIR"/server.log "$WORK_DIR"/*.log; do
    [ -f "$log" ] || continue
    [ "$log" = "$WORK_DIR/server.log" ] && continue
    echo "--- $(basename "$log") 末尾 ---" >&2
    tail -n 15 "$log" >&2
  done
  if [ -f "$WORK_DIR/server.log" ]; then
    echo "--- server.log 末尾 ---" >&2
    tail -n 15 "$WORK_DIR/server.log" >&2
  fi
  exit 1
}

step() { printf '  - %s\n' "$*"; }

# 原生 Windows 程序不认 /c/... 形态：所有交给它们的**文件路径**先过 cygpath -w。
w() { cygpath -w "$1"; }

[ -f "$HOST_BIN" ] || {
  echo "FAIL: 找不到宿主 $HOST_BIN（先构建 win_media，或用 --host 指定）" >&2
  exit 2
}

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR" || {
  echo "FAIL: 无法创建 $WORK_DIR" >&2
  exit 1
}

SERVER_PID=""
HOST_PIDS=()
cleanup() {
  for pid in "${HOST_PIDS[@]:-}"; do
    [ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null
  done
  [ -n "$SERVER_PID" ] && kill -TERM "$SERVER_PID" 2>/dev/null
  if [ "${KEEP_LOGS:-0}" != "1" ]; then
    rm -rf "$WORK_DIR"
  fi
}
trap cleanup EXIT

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

assert_contains() {  # <file> <pattern> <why>
  grep -q -- "$2" "$1" 2>/dev/null || fail "$3（$1 里找不到 '$2'）"
}

assert_not_contains() {  # <file> <pattern> <why>
  if grep -q -- "$2" "$1" 2>/dev/null; then
    fail "$3（$1 里不该出现 '$2'）"
  fi
}

# 等某个文件里出现某一行（最多 N×0.1 秒）。
wait_for_pattern() {  # <file> <pattern> <ticks>
  local ticks=$3
  while [ "$ticks" -gt 0 ]; do
    grep -q -- "$2" "$1" 2>/dev/null && return 0
    sleep 0.1
    ticks=$((ticks - 1))
  done
  return 1
}

# 等进程自己退出（宿主在冲突场景下必须自己死，而不是等人杀）。
wait_for_exit() {  # <pid> <ticks>
  local ticks=$2
  while [ "$ticks" -gt 0 ]; do
    kill -0 "$1" 2>/dev/null || return 0
    sleep 0.1
    ticks=$((ticks - 1))
  done
  return 1
}

pick_port() {
  python - <<'PY'
import socket
s = socket.socket()
s.bind(("127.0.0.1", 0))
print(s.getsockname()[1])
s.close()
PY
}

lookup() {  # <code> —— 回包原样输出（成功是 lookup_reply，失败是 error 信封）
  "$TOOL_BIN" lookup -code "$1" -addr "$ADDR" -tls-ca "$(w "$TLS_CA")" -tls-pin "$TLS_PIN" 2>&1
}

echo "pair-code-preset-e2e: 构建 Go 侧二进制"
EXE_SUFFIX=$(go env GOEXE)
SERVER_BIN="$WORK_DIR/signaling$EXE_SUFFIX"
TOOL_BIN="$WORK_DIR/signtool$EXE_SUFFIX"
DEVCERT_BIN="$WORK_DIR/devcert$EXE_SUFFIX"
(cd "$SIGNALING_DIR" && go build -o "$(w "$SERVER_BIN")" ./cmd/signaling-windows) || fail "go build signaling 失败"
(cd "$SIGNALING_DIR" && go build -o "$(w "$TOOL_BIN")" ./cmd/signtool) || fail "go build signtool 失败"
(cd "$SIGNALING_DIR" && go build -o "$(w "$DEVCERT_BIN")" ./cmd/devcert) || fail "go build devcert 失败"

echo "pair-code-preset-e2e: 生成开发证书（TLS 1.3 + SPKI pin）"
DEVCERT_OUT=$("$DEVCERT_BIN" -out "$(w "$WORK_DIR/tls")" -hosts 127.0.0.1,localhost) || fail "devcert 失败"
TLS_CA=$(sed -n 's/^ca=//p' <<<"$DEVCERT_OUT")
TLS_CERT=$(sed -n 's/^cert=//p' <<<"$DEVCERT_OUT")
TLS_KEY=$(sed -n 's/^key=//p' <<<"$DEVCERT_OUT")
TLS_PIN=$(sed -n 's/^pin=//p' <<<"$DEVCERT_OUT")
[ -n "$TLS_CA" ] && [ -n "$TLS_CERT" ] && [ -n "$TLS_KEY" ] && [ -n "$TLS_PIN" ] ||
  fail "devcert 输出不完整：$DEVCERT_OUT"

# 心跳超时给 30s：断言期间设备不该被判离线（那会把"码失效"和"设备被清理"混成一团）。
echo "pair-code-preset-e2e: 起信令服务端（TTL 5s，心跳超时 30s）"
"$SERVER_BIN" -listen 127.0.0.1:0 -transport ndjson -heartbeat-timeout 30s -sweep-interval 200ms \
  -identity-store "$(w "$WORK_DIR/device_identities.json")" \
  -tls-cert "$(w "$TLS_CERT")" -tls-key "$(w "$TLS_KEY")" -tls-min 1.3 -require-tls \
  >"$WORK_DIR/server.log" 2>&1 &
SERVER_PID=$!
ADDR=""
for _ in $(seq 1 100); do
  if grep -q 'listen=' "$WORK_DIR/server.log" 2>/dev/null; then
    ADDR=$(grep -o 'listen=[0-9.:]*' "$WORK_DIR/server.log" | head -1 | cut -d= -f2)
    [ -n "$ADDR" ] && break
  fi
  kill -0 "$SERVER_PID" 2>/dev/null || fail "服务器进程提前退出"
  sleep 0.1
done
[ -n "$ADDR" ] || fail "10s 内没等到 listen= 日志"
step "服务端 $ADDR（tls=on，配对码无到期）"

# 一个被控端实例 = 独立身份目录 + 独立设置文件 + 独立监听端口。
# 独立身份是必须的：同一身份重复注册会被当成"同一台设备重连"，测不出冲突。
start_host() {  # <identity-dir> <settings-file> <log> [--pair-code <n> | 其它 flag...]
  local identity_dir=$1
  local settings_file=$2
  local log=$3
  shift 3
  local port
  port=$(pick_port)
  "$HOST_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN" \
    --listen "127.0.0.1:$port" --advertise 127.0.0.1 \
    --identity-dir "$identity_dir" --settings-file "$settings_file" \
    --echo-only --no-input --serve --allow-unauthenticated "$@" >"$WORK_DIR/$log" 2>&1 &
  HOST_PID=$!
  HOST_PIDS+=("$HOST_PID")
}

stop_host() {  # <pid> —— 只杀本次脚本自己起的进程
  kill -TERM "$1" 2>/dev/null
  for _ in $(seq 1 50); do
    kill -0 "$1" 2>/dev/null || return 0
    sleep 0.1
  done
  return 1
}

SETTINGS_A="$(w "$WORK_DIR/settings-a.json")"
ID_A="$(w "$WORK_DIR/identity-a")"

echo "pair-code-preset-e2e: 1) 自设码注册成功且长期有效"
start_host "$ID_A" "$SETTINGS_A" "host-a.log" --pair-code 123456
wait_for_pattern "$WORK_DIR/host-a.log" 'pair_code_source=' 300 || fail "宿主没有完成注册"
assert_contains "$WORK_DIR/host-a.log" 'pair_code=<redacted> pair_code_len=6 ' "宿主没有打印脱敏的注册成功行"
assert_not_contains "$WORK_DIR/host-a.log" 'pair_code=123456' "日志里不许出现配对码明文"
assert_contains "$WORK_DIR/host-a.log" 'pair_code_source=preset expires=never' "自设码必须报"长期有效""
assert_contains "$WORK_DIR/host-a.log" 'pair_code_persist=saved' "自设码必须落盘（否则重启就丢）"
assert_contains "$WORK_DIR/server.log" 'code_source=preset' "服务端必须认出这是自设码"
DEVICE_A=$(json_string "$(lookup 123456)" device_id)
[ -n "$DEVICE_A" ] || fail "第一次 lookup 没拿到 device_id"
step "注册成功，device_id=$DEVICE_A，码已落盘"

SECOND_LOOKUP=$(lookup 123456)
[ -n "$(json_string "$SECOND_LOOKUP" device_id)" ] || fail "自设码第二次查询失败：$SECOND_LOOKUP"
echo "  自设码可重复查询（1/2）"

sleep 2
THIRD_LOOKUP=$(lookup 123456)
[ "$(json_string "$THIRD_LOOKUP" device_id)" = "$DEVICE_A" ] ||
  fail "重复查询后自设码失效或指向了别的设备：$THIRD_LOOKUP"
step "重复查询仍有效，仍指向 $DEVICE_A"

echo "pair-code-preset-e2e: 2) 另一台被控端用同一个码必须被明确拒绝"
ID_B="$(w "$WORK_DIR/identity-b")"
SETTINGS_B="$(w "$WORK_DIR/settings-b.json")"
HOST_B_PORT=$(pick_port)
"$HOST_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN" \
  --listen "127.0.0.1:$HOST_B_PORT" --advertise 127.0.0.1 \
  --identity-dir "$ID_B" --settings-file "$SETTINGS_B" \
  --echo-only --no-input --serve --allow-unauthenticated --pair-code 123456 >"$WORK_DIR/host-b.log" 2>&1 &
HOST_B_PID=$!
wait_for_exit "$HOST_B_PID" 600 || fail "冲突的宿主没有自己退出（应 return 2，不许静默改随机码）"
wait "$HOST_B_PID"
HOST_B_STATUS=$?
[ "$HOST_B_STATUS" -eq 2 ] || fail "冲突时宿主退出码必须是 2，实际 $HOST_B_STATUS"
assert_contains "$WORK_DIR/host-b.log" 'PAIR_CODE_TAKEN' "冲突提示里必须出现服务端错误码"
assert_contains "$WORK_DIR/host-b.log" 'pair_code_conflict code=PAIR_CODE_TAKEN' "冲突必须有可断言的输出行"
assert_not_contains "$WORK_DIR/host-b.log" 'pair_code=<redacted>' "冲突时不许打印"注册成功"的码行"
assert_not_contains "$WORK_DIR/host-b.log" '123456' "冲突提示里不许回显配对码"
assert_not_contains "$WORK_DIR/host-b.log" 'pair_code_source=random' "冲突时不许静默改成随机码"
[ ! -f "$(cygpath -u "$SETTINGS_B")" ] || fail "冲突时不该把码写进第二台的设置文件"
AFTER_CONFLICT=$(lookup 123456)
[ "$(json_string "$AFTER_CONFLICT" device_id)" = "$DEVICE_A" ] ||
  fail "被拒之后原设备的码失效了：$AFTER_CONFLICT"
step "冲突被拒（exit=2，PAIR_CODE_TAKEN），原设备的码不受影响"

echo "pair-code-preset-e2e: 3) 重启不传 --pair-code 必须沿用本机保存的码"
stop_host "$HOST_PID" || fail "无法停掉第一个宿主"
start_host "$ID_A" "$SETTINGS_A" "host-a2.log"
wait_for_pattern "$WORK_DIR/host-a2.log" 'pair_code_source=' 300 || fail "重启后没有完成注册"
assert_contains "$WORK_DIR/host-a2.log" 'pair_code=<redacted> pair_code_len=6 ' "重启后没有打印脱敏的注册成功行"
assert_not_contains "$WORK_DIR/host-a2.log" 'pair_code=123456' "重启后的日志里不许出现配对码明文"
assert_contains "$WORK_DIR/host-a2.log" 'pair_code_source=preset expires=never' "重启后应仍报"长期有效""
assert_not_contains "$WORK_DIR/host-a2.log" 'pair_code_persist=saved' "从文件读出的码不需要再写一遍"
step "重启后仍用 123456（持久化生效）"

echo "pair-code-preset-e2e: 3.5) 改码：新码生效、旧码立即失效"
stop_host "$HOST_PID" || fail "无法停掉宿主"
start_host "$ID_A" "$SETTINGS_A" "host-a-changed.log" --pair-code 654321
wait_for_pattern "$WORK_DIR/host-a-changed.log" 'pair_code_source=' 300 || fail "改码后没有完成注册"
assert_contains "$WORK_DIR/host-a-changed.log" 'pair_code=<redacted> pair_code_len=6 ' "改码后没有打印脱敏的注册成功行"
assert_not_contains "$WORK_DIR/host-a-changed.log" 'pair_code=654321' "改码后的日志里不许出现配对码明文"
CHANGED_LOOKUP=$(lookup 654321)
[ "$(json_string "$CHANGED_LOOKUP" device_id)" = "$DEVICE_A" ] || fail "新码查询失败：$CHANGED_LOOKUP"
OLD_LOOKUP=$(lookup 123456)
grep -q 'PAIR_CODE_INVALID' <<<"$OLD_LOOKUP" || fail "改码后旧码必须立即失效：$OLD_LOOKUP"
step "改码 123456 → 654321：新码可用，旧码 PAIR_CODE_INVALID"

echo "pair-code-preset-e2e: 4) 设置文件损坏 → 告警 + 退出码 2（rev 19 没有随机码可退）"
stop_host "$HOST_PID" || fail "无法停掉宿主"
printf '{"version":1,"pair_code":"12' >"$(cygpath -u "$SETTINGS_A")"
HOST_E_PORT=$(pick_port)
"$HOST_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN"   --listen "127.0.0.1:$HOST_E_PORT" --advertise 127.0.0.1   --identity-dir "$ID_A" --settings-file "$SETTINGS_A"   --echo-only --no-input --serve --allow-unauthenticated >"$WORK_DIR/host-a3.log" 2>&1 &
HOST_E_PID=$!
wait_for_exit "$HOST_E_PID" 300 || fail "设置文件损坏时宿主必须自己退出（不许带着空码去注册）"
wait "$HOST_E_PID"
HOST_E_STATUS=$?
[ "$HOST_E_STATUS" -eq 2 ] || fail "设置文件损坏时退出码必须是 2，实际 $HOST_E_STATUS"
assert_contains "$WORK_DIR/host-a3.log" 'pair_code_settings=unreadable' "损坏的设置文件必须有可断言的告警行"
assert_contains "$WORK_DIR/host-a3.log" '设置文件不可用' "损坏的设置文件必须有人读告警"
assert_not_contains "$WORK_DIR/host-a3.log" 'pair_code_source=' "退出前不该完成注册"
CORRUPT_LOOKUP=$(lookup 654321)
[ "$(json_string "$CORRUPT_LOOKUP" device_id)" = "$DEVICE_A" ] ||
  fail "宿主没注册，服务端上原来的码不该受影响：$CORRUPT_LOOKUP"
step "损坏 → 告警 + exit=2，服务端上的旧码仍有效"

echo "pair-code-preset-e2e: 5) --reset-pair-code 清除后不传码启动 → exit=2 + 中文提示"
RESET_OUT=$("$HOST_BIN" --reset-pair-code --settings-file "$SETTINGS_A" 2>&1) || fail "--reset-pair-code 失败：$RESET_OUT"
grep -q 'pair_code=reset' <<<"$RESET_OUT" || fail "--reset-pair-code 没有打印成功：$RESET_OUT"
[ ! -f "$(cygpath -u "$SETTINGS_A")" ] || fail "--reset-pair-code 之后设置文件仍然存在"
HOST_F_PORT=$(pick_port)
"$HOST_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN"   --listen "127.0.0.1:$HOST_F_PORT" --advertise 127.0.0.1   --identity-dir "$ID_A" --settings-file "$SETTINGS_A"   --echo-only --no-input --serve --allow-unauthenticated >"$WORK_DIR/host-a4.log" 2>&1 &
HOST_F_PID=$!
wait_for_exit "$HOST_F_PID" 300 || fail "清除后无码启动必须自己退出（服务端不会替你发码）"
wait "$HOST_F_PID"
HOST_F_STATUS=$?
[ "$HOST_F_STATUS" -eq 2 ] || fail "无码启动退出码必须是 2，实际 $HOST_F_STATUS"
assert_contains "$WORK_DIR/host-a4.log" '走信令必须自设配对码' "无码启动必须给出能照做的中文提示"
assert_contains "$WORK_DIR/host-a4.log" 'pair_code_required reason=missing-preset' "必须有可断言的输出行"
step "清除后无码启动 → exit=2（中文提示）"

echo "pair-code-preset-e2e: 6) 服务端自己也不收无码注册（PAIR_CODE_REQUIRED）"
# 用 signtool 直接发一条不带 pair_code 的 register：绕过宿主的本地校验，
# 证明这道拒绝不依赖宿主配合 —— 宿主校验只影响提示体验，不是安全边界。
REJECT=$("$TOOL_BIN" register -addr "$ADDR" -tls-ca "$(w "$TLS_CA")" -tls-pin "$TLS_PIN" 2>&1 || true)
grep -q 'PAIR_CODE_REQUIRED' <<<"$REJECT" || fail "无码注册应被服务端 PAIR_CODE_REQUIRED 拒绝：$REJECT"
NO_RESIDUE=$(lookup 654321)
# 用 grep 而不是 json_string：signtool 在 stdout 上还会打一行端点横幅，
# json_string 取第一个匹配可能取到横幅里的字。
grep -q "\"device_id\":\"$DEVICE_A\"" <<<"$NO_RESIDUE" ||
  fail "无码注册被拒之后，已有设备的码不该受影响：$NO_RESIDUE"
step "无码注册 → PAIR_CODE_REQUIRED，且没有留下新注册"

echo "pair-code-preset-e2e: 7) 不传 --settings-file 时必须落在应用私有目录"
stop_host "$HOST_PID" || fail "无法停掉宿主"
# 把 LOCALAPPDATA 指到临时目录：既验证"默认路径就是 %LOCALAPPDATA%\NYCDesk\host-settings.json"，
# 又不在用户真实的用户配置目录里留任何东西（测试不许在生产机上留持久状态）。
LOCALAPPDATA_DIR="$WORK_DIR/localappdata"
mkdir -p "$LOCALAPPDATA_DIR"
ID_D="$(w "$WORK_DIR/identity-d")"
HOST_D_PORT=$(pick_port)
LOCALAPPDATA="$(w "$LOCALAPPDATA_DIR")" "$HOST_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN" \
  --listen "127.0.0.1:$HOST_D_PORT" --advertise 127.0.0.1 \
  --identity-dir "$ID_D" --echo-only --no-input --serve --allow-unauthenticated --pair-code 445566 \
  >"$WORK_DIR/host-d.log" 2>&1 &
HOST_D_PID=$!
HOST_PIDS+=("$HOST_D_PID")
wait_for_pattern "$WORK_DIR/host-d.log" 'pair_code_source=' 300 || fail "默认设置路径场景没有完成注册"
DEFAULT_SETTINGS="$LOCALAPPDATA_DIR/NYCDesk/host-settings.json"
[ -f "$DEFAULT_SETTINGS" ] || fail "默认位置没有设置文件：$DEFAULT_SETTINGS"
assert_contains "$WORK_DIR/host-d.log" 'pair_code_persist=saved path=' "默认路径也必须报保存位置"
assert_contains "$DEFAULT_SETTINGS" '"pair_code":"445566"' "默认位置的设置文件内容不对"
step "默认位置 = $(cygpath -w "$DEFAULT_SETTINGS")"
stop_host "$HOST_D_PID" || fail "无法停掉默认路径场景的宿主"


# 8) 直连模式下 --pair-code 收下但不参与鉴权（GUI 的"参数始终带码"依赖这条）。
#    不再 exit 2，而是明确打一行 pair_code_ignored mode=direct —— 不说话的忽略会让用户
#    以为码生效了，然后拿着它去主控端连不上。
echo "pair-code-preset-e2e: 8) 直连带码：收下、忽略、明说"
DIRECT_PORT=$(pick_port)
ID_E="$(w "$WORK_DIR/identity-e")"
"$HOST_BIN" --listen "127.0.0.1:$DIRECT_PORT" --identity-dir "$ID_E" --echo-only --no-input --allow-unauthenticated   --pair-code 778899 >"$WORK_DIR/host-direct-code.log" 2>&1 &
HOST_E_PID=$!
HOST_PIDS+=("$HOST_E_PID")
wait_for_pattern "$WORK_DIR/host-direct-code.log" 'pair_code_ignored mode=direct' 300 ||
  fail "直连带码时必须打 pair_code_ignored mode=direct"
kill -0 "$HOST_E_PID" 2>/dev/null || fail "直连带码不该退出（参数校验拦的是格式，不是模式）"
assert_not_contains "$WORK_DIR/host-direct-code.log" 'PAIR_CODE' "直连模式不该出现任何信令侧的错误码"
stop_host "$HOST_E_PID" || fail "无法停掉直连带码的宿主"
step "直连带码：接受并忽略（mode=direct）"

# 8.5) 码格式非法：两种模式都必须在解析参数时就 exit 2（本地先拒，不浪费一次注册）。
#      反例必须是**真的**非法：长度 5（"12345"）与长度 7（"abcdefg"）——
#      6 位字母数字（"abcdef"）在 NYCD-119 之后是合法码（受理 A-Z0-9、长度 6 或 8）。
echo "pair-code-preset-e2e: 8.5) 非法码格式：直连与信令都必须 exit 2"
set +e
"$HOST_BIN" --listen "127.0.0.1:$(pick_port)" --identity-dir "$(w "$WORK_DIR/identity-f")"   --echo-only --no-input --pair-code 12345 >"$WORK_DIR/host-badcode-direct.log" 2>&1
BAD_DIRECT=$?
"$HOST_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN" --listen "127.0.0.1:$(pick_port)"   --advertise 127.0.0.1 --identity-dir "$(w "$WORK_DIR/identity-g")" --echo-only --no-input   --pair-code abcdefg >"$WORK_DIR/host-badcode-signaling.log" 2>&1
BAD_SIGNALING=$?
set -e
[ "$BAD_DIRECT" -eq 2 ] || fail "直连模式的非法码必须 exit 2（实际 $BAD_DIRECT）"
[ "$BAD_SIGNALING" -eq 2 ] || fail "信令模式的非法码必须 exit 2（实际 $BAD_SIGNALING）"
assert_contains "$WORK_DIR/host-badcode-direct.log" '--pair-code 需要 6 或 8 位字母数字' "直连模式要给格式提示"
assert_contains "$WORK_DIR/host-badcode-signaling.log" '--pair-code 需要 6 或 8 位字母数字' "信令模式要给格式提示"
step "非法码：两种模式都 exit 2"

echo "PASS: 自设配对码端到端 13 组场景全部通过（服务端 $ADDR）"
