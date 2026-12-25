#!/usr/bin/env bash
# 设备身份密钥对端到端（P2.1 / NYCD-29）：真进程、真 TLS、真 CNG 密钥。
#
# 为什么必须是脚本而不是 Go 单测：本线程要证明的是「Windows CNG 生成的那把公钥，
# 经 register/lookup 上了 wire，再被服务端的 TOFU 判定当真」——Go 单测里的公钥是
# 任意字节，证明不了产生它的那一端（BCrypt + DPAPI + SPKI 编码）也对。
#
# 断言链（每一跳都有明确对象，别把"链路已通"当成一个笼统结论）：
#   1. host 首次运行在指定目录生成身份，打印 identity=ready fingerprint=<16 hex>；
#   2. host 注册到信令服务；lookup 回包里带回来的 pub_key 的 SHA-256 前缀 == host 打印的指纹
#      （证明"OS 生成的 SPKI 原样上了 wire"，且 91 字节/3059 开头＝标准 SPKI 而不是私有 blob）；
#   3. TOFU 正向：同一条连接 register(key A) → connect(key A) → connect_reply；
#   4. TOFU 反向：register(key A) → connect(key B) → IDENTITY_CHANGED（key B 是**另一把真实 CNG 密钥**，
#      由第二个 host 实例用另一个身份目录生成，不是随便翻一个字节）；
#   5. 旧路径不断：身份目录不可创建时 host 打印 identity=absent 且 pub_key 回退到 "nycdesk-dev"；
#   6. 主控端（nycdesk_client）自己生成身份 → register → connect 带同一把公钥 → signaling_connect 成功。
#
# 退出码 0 = 全部断言通过；非 0 = 失败（打印失败那一步与相关日志）。
#
# 依赖：go（起真服务端与 signtool）、devcert（仓库自带）、build/win_media 下已构建的
# nycdesk_host.exe / nycdesk_client.exe（tools/build/build_win_media.sh 产出）。

set -u -o pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/../../.." && pwd)
SIGNALING_DIR="$REPO_ROOT/server/signaling"
HOST_BIN="$REPO_ROOT/build/win_media/nycdesk_host.exe"
CLIENT_BIN="$REPO_ROOT/build/win_media/nycdesk_client.exe"
WORK_DIR="$REPO_ROOT/build/e2e-device-identity"

fail() {
  echo "FAIL: $*" >&2
  if [ -f "$WORK_DIR/server.log" ]; then
    echo "--- server.log 末尾 ---" >&2
    tail -n 20 "$WORK_DIR/server.log" >&2
  fi
  for log in "$WORK_DIR"/host*.log "$WORK_DIR"/client.log; do
    if [ -f "$log" ]; then
      echo "--- $(basename "$log") 末尾 ---" >&2
      tail -n 20 "$log" >&2
    fi
  done
  exit 1
}

step() { printf '  - %s\n' "$*"; }

# 原生 Windows 程序（go 构建的 server/signtool/devcert 与 MSVC 的 host/client）都不认
# MSYS 的 /c/... 路径：它们会把它当成「当前盘符下的 c/...」——实测 go build -o /c/...
# 会把产物写到 C:/c/... 下，然后脚本报「二进制不存在」。凡是交给原生程序的**文件路径**
# 都必须先过 cygpath -w；bash 自己用的路径（重定向、grep）保持 POSIX。
w() { cygpath -w "$1"; }

[ -f "$HOST_BIN" ] || {
  echo "FAIL: 找不到 $HOST_BIN；先跑 bash tools/build/build_win_media.sh" >&2
  exit 2
}
[ -f "$CLIENT_BIN" ] || {
  echo "FAIL: 找不到 $CLIENT_BIN；先跑 bash tools/build/build_win_media.sh" >&2
  exit 2
}

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR" || {
  echo "FAIL: 无法创建 $WORK_DIR" >&2
  exit 1
}

SERVER_PID=""
HOST_PID=""
HOST2_PID=""
cleanup() {
  for pid in "$HOST_PID" "$HOST2_PID" "$SERVER_PID"; do
    [ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null
  done
  # 成功时清理工作目录（日志与开发证书都是临时的）；失败时保留，便于复盘。
  if [ "${KEEP_LOGS:-0}" != "1" ]; then
    rm -rf "$WORK_DIR"
  fi
}
trap cleanup EXIT

# 从 JSON 信封里取一个字符串字段（取第一处命中）。用 awk 而不是 sed：
# 这里要在 shell 与正则之间穿两层引号与反斜杠，sed 版本写错过一次（反斜杠 1 被吃掉）。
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

echo "device-identity-e2e: 构建 Go 侧二进制"
EXE_SUFFIX=$(go env GOEXE)
SERVER_BIN="$WORK_DIR/signaling$EXE_SUFFIX"
TOOL_BIN="$WORK_DIR/signtool$EXE_SUFFIX"
DEVCERT_BIN="$WORK_DIR/devcert$EXE_SUFFIX"
(cd "$SIGNALING_DIR" && go build -o "$(w "$SERVER_BIN")" ./cmd/signaling-windows) || fail "go build signaling 失败"
(cd "$SIGNALING_DIR" && go build -o "$(w "$TOOL_BIN")" ./cmd/signtool) || fail "go build signtool 失败"
(cd "$SIGNALING_DIR" && go build -o "$(w "$DEVCERT_BIN")" ./cmd/devcert) || fail "go build devcert 失败"

echo "device-identity-e2e: 生成开发证书（TLS 1.3 + SPKI pin）"
DEVCERT_OUT=$("$DEVCERT_BIN" -out "$(w "$WORK_DIR/tls")" -hosts 127.0.0.1,localhost) || fail "devcert 失败"
TLS_CA=$(sed -n 's/^ca=//p' <<<"$DEVCERT_OUT")
TLS_CERT=$(sed -n 's/^cert=//p' <<<"$DEVCERT_OUT")
TLS_KEY=$(sed -n 's/^key=//p' <<<"$DEVCERT_OUT")
TLS_PIN=$(sed -n 's/^pin=//p' <<<"$DEVCERT_OUT")
[ -n "$TLS_CA" ] && [ -n "$TLS_CERT" ] && [ -n "$TLS_KEY" ] && [ -n "$TLS_PIN" ] ||
  fail "devcert 输出不完整：$DEVCERT_OUT"
step "pin=${TLS_PIN:0:8}…（证书只在本目录存活到脚本退出）"

echo "device-identity-e2e: 起信令服务端（heartbeat 30s，注册记录不会在断言中途过期）"
# --identity-store 指到工作目录：身份信任记录是**跨会话**的（NYCD-31），不隔离的话
# 第二次跑这个脚本时 e2e-viewer 会在 register 阶段就被上一次的绑定拒掉（换钥）。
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
grep -q 'tls=on' "$WORK_DIR/server.log" || fail "服务端没有开启 TLS"
step "服务端 $ADDR（tls=on）"

# start_host <配对码> <身份目录> <日志名> [额外参数...] —— 起一个被控端并等它的 identity/pair_code 行。
# 配对码由调用方显式给出（宿主日志只打 pair_code=<redacted>，不再输出码值；NYCD-351 N-01）。
start_host() {
  local pair_code=$1
  local identity_dir=$2
  local log=$3
  shift 3
  "$HOST_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN" --pair-code "$pair_code" \
    --settings-file "$(w "$WORK_DIR/${log}.settings.json")" --listen 127.0.0.1:0 \
    --advertise 127.0.0.1 --identity-dir "$identity_dir" --allow-unauthenticated "$@" \
    >"$WORK_DIR/$log" 2>&1 &
  local pid=$!
  for _ in $(seq 1 150); do
    if grep -q 'pair_code=' "$WORK_DIR/$log" 2>/dev/null; then
      printf '%s' "$pid"
      return 0
    fi
    kill -0 "$pid" 2>/dev/null || return 1
    sleep 0.1
  done
  return 1
}

echo "device-identity-e2e: 1) host 首次运行生成身份并注册"
PAIR_CODE=111111
HOST_PID=$(start_host "$PAIR_CODE" "$(w "$WORK_DIR/identity-host")" "host.log") || fail "host 没有完成注册"
HOST_LINE=$(grep -m1 'identity=ready' "$WORK_DIR/host.log" || true)
[ -n "$HOST_LINE" ] || fail "host 没有打印 identity=ready（当前日志：$(head -3 "$WORK_DIR/host.log")）"
HOST_FP=$(sed -n 's/.*fingerprint=\([0-9a-f]*\).*/\1/p' <<<"$HOST_LINE")
[ "${#HOST_FP}" -eq 16 ] || fail "host 指纹长度不是 16 hex：'$HOST_FP'"
grep -q 'pair_code=<redacted> pair_code_len=6' "$WORK_DIR/host.log" || fail "host 没有打印脱敏的注册成功行"
step "host 身份就绪，指纹前 8 字节 = $HOST_FP"

echo "device-identity-e2e: 2) lookup 带回来的公钥必须就是那把 CNG 生成的身份"
LOOKUP=$("$TOOL_BIN" lookup -code "$PAIR_CODE" -addr "$ADDR" -tls-ca "$(w "$TLS_CA")" -tls-pin "$TLS_PIN") ||
  fail "signtool lookup 连不上"
HOST_DEVICE_ID=$(json_string "$LOOKUP" device_id)
PUB_KEY_HEX=$(sed -n 's/^lookup_pub_key_hex=//p' <<<"$LOOKUP")
PUB_KEY_SHA=$(sed -n 's/^lookup_pub_key_sha256=//p' <<<"$LOOKUP")
[ -n "$HOST_DEVICE_ID" ] || fail "lookup 没有带回 device_id"
[ -n "$PUB_KEY_HEX" ] || fail "lookup 没有带回 pub_key"
[ -n "$PUB_KEY_SHA" ] || fail "lookup 没有带回 pub_key 指纹"
[ "${#PUB_KEY_HEX}" -eq 182 ] || fail "公钥不是 91 字节 SPKI（hex 长度 ${#PUB_KEY_HEX}）"
[ "${PUB_KEY_HEX:0:4}" = "3059" ] || fail "公钥不是 DER SEQUENCE/0x59（前 4 hex：${PUB_KEY_HEX:0:4}）"
[ "${PUB_KEY_SHA:0:16}" = "$HOST_FP" ] ||
  fail "wire 上的公钥指纹 ${PUB_KEY_SHA:0:16} 与 host 打印的 $HOST_FP 不一致"
step "lookup 的 pub_key 指纹 == host 指纹（$HOST_FP…），91 字节 SPKI 0x3059"

echo "device-identity-e2e: 3) TOFU 正向：同一把公钥 register→connect"
TOFU_OK=$("$TOOL_BIN" tofu -addr "$ADDR" -tls-ca "$(w "$TLS_CA")" -tls-pin "$TLS_PIN" \
  -device-id e2e-viewer -target-id "$HOST_DEVICE_ID" -session-id sess-tofu-ok -pair-code 555555 \
  -register-pub-key-hex "$PUB_KEY_HEX" -connect-pub-key-hex "$PUB_KEY_HEX") ||
  fail "signtool tofu 正向连不上"
TOFU_OK_REG=$(sed -n 's/^tofu_register=//p' <<<"$TOFU_OK")
TOFU_OK_CONN=$(sed -n 's/^tofu_connect=//p' <<<"$TOFU_OK")
grep -q '"device_id":"e2e-viewer"' <<<"$TOFU_OK_REG" || fail "正向 register 没有确认 device_id：$TOFU_OK_REG"
grep -q '"code"' <<<"$TOFU_OK_REG" && fail "正向 register 被拒：$TOFU_OK_REG"
grep -q '"code"' <<<"$TOFU_OK_CONN" && fail "正向 connect 被拒：$TOFU_OK_CONN"
grep -q '"session_id":"sess-tofu-ok"' <<<"$TOFU_OK_CONN" ||
  fail "正向 connect 回包缺 session_id：$TOFU_OK_CONN"
step "register(去重键) → connect(同一键) → connect_reply"

echo "device-identity-e2e: 4) TOFU 反向：另一把真实 CNG 密钥必须被 IDENTITY_CHANGED 拒掉"
PAIR_CODE2=222222
HOST2_PID=$(start_host "$PAIR_CODE2" "$(w "$WORK_DIR/identity-host-2")" "host2.log") || fail "第二个 host 没有完成注册"
LOOKUP2=$("$TOOL_BIN" lookup -code "$PAIR_CODE2" -addr "$ADDR" -tls-ca "$(w "$TLS_CA")" -tls-pin "$TLS_PIN") ||
  fail "第二次 lookup 连不上"
OTHER_KEY_HEX=$(sed -n 's/^lookup_pub_key_hex=//p' <<<"$LOOKUP2")
[ "${#OTHER_KEY_HEX}" -eq 182 ] || fail "第二把公钥不是 91 字节 SPKI"
[ "$OTHER_KEY_HEX" != "$PUB_KEY_HEX" ] || fail "两次生成的身份公钥居然相同（CNG 生成有问题）"
TOFU_BAD=$("$TOOL_BIN" tofu -addr "$ADDR" -tls-ca "$(w "$TLS_CA")" -tls-pin "$TLS_PIN" \
  -device-id e2e-viewer-bad -target-id "$HOST_DEVICE_ID" -session-id sess-tofu-bad -pair-code 666666 \
  -register-pub-key-hex "$PUB_KEY_HEX" -connect-pub-key-hex "$OTHER_KEY_HEX") ||
  fail "signtool tofu 反向连不上（是不是把 AUTH_FAILED 当成传输失败了？）"
TOFU_BAD_CONN=$(sed -n 's/^tofu_connect=//p' <<<"$TOFU_BAD")
grep -q '"code":"IDENTITY_CHANGED"' <<<"$TOFU_BAD_CONN" ||
  fail "换一把公钥后 connect 没有被 IDENTITY_CHANGED 拒绝：$TOFU_BAD_CONN"
# 设计稿 §4：拒绝必须是可机器识别的 IDENTITY_CHANGED（schema_rev 9 起是独立错误码，
# rev 8 是 AUTH_FAILED + 文案标记），客户端才能区分"身份变了"和"别的原因失败"。
grep -q 'IDENTITY_CHANGED' <<<"$TOFU_BAD_CONN" ||
  fail "IDENTITY_CHANGED 的错误文案里没有可读指引：$TOFU_BAD_CONN"
step "register(键 A) → connect(键 B) → IDENTITY_CHANGED（schema_rev 9 的一等错误码）"

echo "device-identity-e2e: 5) 降级路径：身份拿不到时仍能注册，且日志明确说身份不可用"
# 怎么**真实地**让身份不可用：不给 --identity-dir，同时抹掉 LOCALAPPDATA。
# 这不是造一个假故障——服务账号/精简环境里 LOCALAPPDATA 缺失是真实情况，而
# DefaultIdentityDirectory() 此时返回空串，身份模块按设计返回 kNotReady。
# （早期版本用"父级是文件"的路径来造失败，但改成 CNG 持久容器后身份目录只是**命名空间**，
#  文件系统故障不再影响身份，那条用例已经失去意义——它验的其实是旧实现的落盘失败。）
env -u LOCALAPPDATA \
  "$HOST_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN" --pair-code 333333 \
  --settings-file "$(w "$WORK_DIR/host3.log.settings.json")" --listen 127.0.0.1:0 \
  --advertise 127.0.0.1 --allow-unauthenticated \
  >"$WORK_DIR/host3.log" 2>&1 &
HOST3_PID=$!
for _ in $(seq 1 150); do
  grep -q 'pair_code=' "$WORK_DIR/host3.log" 2>/dev/null && break
  kill -0 "$HOST3_PID" 2>/dev/null || fail "身份不可用时 host 没有完成注册"
  sleep 0.1
done
ABSENT_LINE=$(grep -m1 'identity=unavailable' "$WORK_DIR/host3.log" || true)
[ -n "$ABSENT_LINE" ] || fail "身份不可用时 host 没有打印 identity=unavailable（设计稿 §5 的口径）"
PAIR_CODE3=333333
grep -q 'pair_code=<redacted> pair_code_len=6' "$WORK_DIR/host3.log" || fail "身份不可用时 host 没能注册（降级路径必须仍可用）"
LOOKUP3=$("$TOOL_BIN" lookup -code "$PAIR_CODE3" -addr "$ADDR" -tls-ca "$(w "$TLS_CA")" -tls-pin "$TLS_PIN") ||
  fail "第三次 lookup 连不上"
FALLBACK_HEX=$(sed -n 's/^lookup_pub_key_hex=//p' <<<"$LOOKUP3")
[ "$FALLBACK_HEX" = "6e79636465736b2d646576" ] ||
  fail "降级路径的 pub_key 不是 \"nycdesk-dev\"（实际 $FALLBACK_HEX）"
step "identity=unavailable，注册照常成功，pub_key 回退到 nycdesk-dev（旧报文形态不变）"
kill -TERM "$HOST3_PID" 2>/dev/null || true
HOST3_PID=""

echo "device-identity-e2e: 6) 主控端自己生成身份 → register → connect 带同一把公钥"
# host 的配对码在步骤 2 已被消费（一次性）；这里重跑一次 host 拿新码，确保 lookup 能成。
kill -TERM "$HOST_PID" 2>/dev/null
PAIR_CODE4=444444
HOST_PID=$(start_host "$PAIR_CODE4" "$(w "$WORK_DIR/identity-host-3")" "host4.log") || fail "第四个 host 没有完成注册"
"$CLIENT_BIN" --via-signaling "$ADDR" --tls-pin "$TLS_PIN" --code "$PAIR_CODE4" \
  --identity-dir "$(w "$WORK_DIR/identity-client")" --count 1 >"$WORK_DIR/client.log" 2>&1 &
CLIENT_PID=$!
CLIENT_OK=0
for _ in $(seq 1 150); do
  if grep -q 'signaling_connect session=' "$WORK_DIR/client.log" 2>/dev/null; then
    CLIENT_OK=1
    break
  fi
  if grep -q 'signaling.connect 失败' "$WORK_DIR/client.log" 2>/dev/null; then
    break
  fi
  kill -0 "$CLIENT_PID" 2>/dev/null || break
  sleep 0.1
done
CLIENT_IDENTITY=$(grep -m1 'identity=ready fingerprint=' "$WORK_DIR/client.log" || true)
[ -n "$CLIENT_IDENTITY" ] || fail "主控端没有生成身份：$(head -5 "$WORK_DIR/client.log")"
[ -n "$(grep -m1 'binding=registered' "$WORK_DIR/client.log" || true)" ] ||
  fail "主控端身份就位但没有完成 register：$(head -10 "$WORK_DIR/client.log")"
[ "$CLIENT_OK" -eq 1 ] ||
  fail "主控端 connect 没有成功（携带 pub_key 时被拒？）：$(grep -m3 'signaling' "$WORK_DIR/client.log")"
CLIENT_FP=$(sed -n 's/.*fingerprint=\([0-9a-f]*\).*/\1/p' <<<"$CLIENT_IDENTITY")
step "主控端身份指纹前 8 字节 = $CLIENT_FP，register+connect(带 pub_key) 均成功"
kill -TERM "$CLIENT_PID" 2>/dev/null

echo "device-identity-e2e: PASS（6 段断言全部通过）"
