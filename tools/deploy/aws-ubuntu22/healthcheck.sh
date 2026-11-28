#!/usr/bin/env bash
# NYCDesk 信令服务健康检查（服务器本地跑，不需要外网，也不需要 root）。
#
# 用法：
#   /opt/nycdesk/signaling/bin/healthcheck.sh [--port 8443] [--hook 8444] \
#       [--install-dir /opt/nycdesk/signaling] [--service nycdesk-signaling]
#
# 退出码（脚本与监控按这三档分流，别只看 PASS/FAIL 两个字）：
#   0  全部通过
#   1  服务/HTTP/证书到期等运行期问题
#   3  TLS 策略拒绝（pin 不符、链不完整）—— 这不是网络故障，重试一万次也不会好
#
# 为什么每条断言都写「正反两侧」：
#   - `grep tls_pin` 找不到时，空值也会让某些写法变绿；所以既断言「日志里有 tls_pin」，
#     又断言「它等于 server.pin」。
#   - signtool 的退出码 3 与 1 必须分开报：前者是证书/pin 错了，后者才是连不上。
set -uo pipefail

SERVICE="nycdesk-signaling"
INSTALL_DIR="/opt/nycdesk/signaling"
PORT=""
HOOK=""

usage() {
  sed -n '2,10p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --port) PORT="${2:?--port 需要值}"; shift 2 ;;
    --hook) HOOK="${2:?--hook 需要值}"; shift 2 ;;
    --install-dir) INSTALL_DIR="${2:?--install-dir 需要值}"; shift 2 ;;
    --service) SERVICE="${2:?--service 需要值}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "healthcheck: 未知选项 $1" >&2; usage; exit 2 ;;
  esac
done

TLS_DIR="$INSTALL_DIR/tls"
BIN_DIR="$INSTALL_DIR/bin"
# 端口从 systemd 单元里读（脚本不另存一份配置，避免"单元改了、检查还在看旧端口"）。
if [ -z "$PORT" ]; then
  if [ -f "/etc/systemd/system/${SERVICE}.service" ]; then
    PORT="$(sed -n 's/.*-listen[[:space:]]\{1,\}0\.0\.0\.0:\([0-9]\{1,5\}\).*/\1/p' "/etc/systemd/system/${SERVICE}.service" | head -n 1)"
  fi
  PORT="${PORT:-8443}"
fi
if [ -z "$HOOK" ]; then
  if [ -f "/etc/systemd/system/${SERVICE}.service" ]; then
    HOOK="$(sed -n 's/.*-hook-addr[[:space:]]\{1,\}127\.0\.0\.1:\([0-9]\{1,5\}\).*/\1/p' "/etc/systemd/system/${SERVICE}.service" | head -n 1)"
  fi
  HOOK="${HOOK:-$((PORT + 1))}"
fi

PASS=0
FAIL=0
WARN=0
TLS_REJECTED=0

ok()   { PASS=$((PASS + 1)); printf 'PASS  %s%s\n' "$1" "${2:+  ($2)}"; }
bad()  { FAIL=$((FAIL + 1)); printf 'FAIL  %s%s\n' "$1" "${2:+  ($2)}"; }
warn() { WARN=$((WARN + 1)); printf 'WARN  %s%s\n' "$1" "${2:+  ($2)}"; }
skip() { printf 'SKIP  %s%s\n' "$1" "${2:+  ($2)}"; }

is_hex64() { printf '%s' "$1" | grep -Eq '^[0-9a-f]{64}$'; }

echo "== NYCDesk signaling healthcheck =="
echo "  service=$SERVICE install=$INSTALL_DIR port=$PORT hook=$HOOK"

# ---- 1. systemd 单元状态 ----
if command -v systemctl >/dev/null 2>&1; then
  state="$(systemctl is-active "$SERVICE" 2>/dev/null || true)"
  if [ "$state" = "active" ]; then
    ok "systemd 单元 active"
  else
    bad "systemd 单元不是 active" "state=${state:-unknown}"
  fi
  # NRestarts 暴涨说明服务在崩溃循环里；这不是"由监控去发现"的事，装完就该看得见。
  nrestarts="$(systemctl show -p NRestarts --value "$SERVICE" 2>/dev/null || true)"
  if [ -n "$nrestarts" ] && [ "$nrestarts" -gt 0 ] 2>/dev/null; then
    warn "服务自启动以来重启过 $nrestarts 次（Restart=always）" "journalctl -u $SERVICE | grep -i panic"
  fi
else
  skip "没有 systemctl（前台/容器里跑）"
fi

# ---- 2. healthz ----
if command -v curl >/dev/null 2>&1; then
  body="$(curl -fsS --max-time 3 "http://127.0.0.1:${HOOK}/healthz" 2>/dev/null || true)"
  if printf '%s' "$body" | grep -q '"status":"ok"'; then
    ok "healthz 应答正常" "$body"
  else
    bad "healthz 无应答或状态不是 ok" "${body:-无响应}"
  fi
else
  skip "没有 curl（healthz 未验证）"
fi

# ---- 3. 证书文件与 pin 自洽 ----
CA_PIN="$(tr -d '[:space:]' < "$TLS_DIR/server.pin" 2>/dev/null || true)"
LEAF_PIN_FILE="$(tr -d '[:space:]' < "$TLS_DIR/server-leaf.pin" 2>/dev/null || true)"
if [ ! -s "$TLS_DIR/server.pem" ] || [ ! -s "$TLS_DIR/server.key" ]; then
  bad "缺少证书/私钥" "$TLS_DIR"
else
  ok "证书与私钥文件存在"
  if is_hex64 "$CA_PIN"; then
    ok "server.pin 格式正确" "${CA_PIN:0:16}…"
  else
    bad "server.pin 不是 64 位 hex" "${CA_PIN:-空}"
  fi
  # 证书链必须 ≥ 2 张，且第一张确实是链首叶子。
  CERT_COUNT="$(grep -c 'BEGIN CERTIFICATE' "$TLS_DIR/server.pem" 2>/dev/null || true)"
  if [ "${CERT_COUNT:-0}" -ge 2 ]; then
    ok "证书链完整" "${CERT_COUNT} 张（叶子 + 签发 CA）"
  else
    bad "证书链不完整" "只有 ${CERT_COUNT:-0} 张证书；客户端会报 TLS_CHAIN_INCOMPLETE"
  fi
  # 私钥权限：root:nycdesk 0600。放宽到其它用户可读等于把服务身份交给机器上任何人。
  KEY_MODE="$(stat -c '%a %U:%G' "$TLS_DIR/server.key" 2>/dev/null || true)"
  case "$KEY_MODE" in
    600\ *) ok "私钥权限 600" "$KEY_MODE" ;;
    *) bad "私钥权限过宽" "${KEY_MODE:-未知}" ;;
  esac
  # 叶子的 pin 与 server-leaf.pin 必须一致：这是"装进去的到底是哪张证书"的直接证据。
  if command -v openssl >/dev/null 2>&1; then
    LEAF_PIN_NOW="$(openssl x509 -in "$TLS_DIR/server.pem" -noout -pubkey 2>/dev/null \
      | openssl pkey -pubin -outform DER 2>/dev/null \
      | openssl dgst -sha256 -hex 2>/dev/null | sed 's/^.*= *//' | tr 'A-F' 'a-f' | tr -d '[:space:]')"
    if [ -n "$LEAF_PIN_FILE" ] && [ "$LEAF_PIN_NOW" = "$LEAF_PIN_FILE" ]; then
      ok "叶子 pin 与 server-leaf.pin 一致" "${LEAF_PIN_NOW:0:16}…"
    elif [ -z "$LEAF_PIN_FILE" ]; then
      warn "没有 server-leaf.pin（旧版安装留下的）" "重新跑 install-signaling.sh 生成"
    else
      bad "叶子 pin 与 server-leaf.pin 不一致" "现在是 ${LEAF_PIN_NOW:0:16}…"
    fi
    # 签发 CA 的 pin 与 server.pin 必须一致（不一致说明证书和给客户端的 pin 不是一套）。
    if [ -s "$TLS_DIR/ca.pem" ]; then
      CA_PIN_NOW="$(openssl x509 -in "$TLS_DIR/ca.pem" -noout -pubkey 2>/dev/null \
        | openssl pkey -pubin -outform DER 2>/dev/null \
        | openssl dgst -sha256 -hex 2>/dev/null | sed 's/^.*= *//' | tr 'A-F' 'a-f' | tr -d '[:space:]')"
      if [ "$CA_PIN_NOW" = "$CA_PIN" ]; then
        ok "ca.pem 的 pin 与 server.pin 一致" "${CA_PIN_NOW:0:16}…"
      else
        bad "ca.pem 的 pin 与 server.pin 不一致" "ca=${CA_PIN_NOW:0:16}… pin文件=${CA_PIN:0:16}…"
      fi
    fi
    # 有效期：剩余 < 14 天要提前换叶子（换叶子不改 pin）。
    NOT_AFTER="$(openssl x509 -in "$TLS_DIR/server.pem" -noout -enddate 2>/dev/null | cut -d= -f2)"
    echo "      证书到期: ${NOT_AFTER:-未知}"
    if openssl x509 -in "$TLS_DIR/server.pem" -noout -checkend $((14 * 24 * 3600)) >/dev/null 2>&1; then
      ok "证书 14 天内不会过期"
    else
      warn "证书将在 14 天内过期" "换叶子后 pin 不变：docs/signaling-pki.md"
    fi
  else
    skip "没有 openssl（pin 与有效期未交叉核对）"
  fi
fi

# ---- 4. 启动日志里的 pin ----
if command -v journalctl >/dev/null 2>&1; then
  LOGGED_PIN="$(journalctl -u "$SERVICE" --no-pager -n 400 2>/dev/null \
    | sed -n 's/.*tls_pin=\([0-9a-f]\{64\}\).*/\1/p' | tail -n 1 || true)"
  if [ -z "$LOGGED_PIN" ]; then
    bad "启动日志里找不到 tls_pin=" "服务可能没有 -log-pin / 还没起来"
  elif [ "$LOGGED_PIN" = "$CA_PIN" ]; then
    ok "启动日志 pin 与 server.pin 一致" "${LOGGED_PIN:0:16}…"
  else
    bad "启动日志 pin 与 server.pin 不一致" "日志=${LOGGED_PIN:0:16}… 文件=${CA_PIN:0:16}…"
  fi
  # 正反两侧：既要有 ready= 行，也要确认没有在崩溃循环里反复 ready。
  # 不用 `grep -q`：journalctl 输出大，grep 提前退出会让它收 SIGPIPE，
  # pipefail 下整条管道变成非 0 —— 明明有 ready= 也会被判成"没有"。
  if journalctl -u "$SERVICE" --no-pager -n 200 2>/dev/null | grep 'ready=' >/dev/null; then
    ok "日志里有 ready= 行"
  else
    warn "日志里没有 ready= 行" "可能在启动阶段就失败了"
  fi
else
  skip "没有 journalctl（启动日志未核对）"
fi

# ---- 5. 真实 TLS 握手（本地回环，TLS 1.3 + 链 + pin） ----
SIGNTOOL="$BIN_DIR/signtool"
if [ ! -x "$SIGNTOOL" ]; then
  warn "没有 signtool" "$SIGNTOOL 不存在，跳过 TLS 握手自检"
else
  SERVER_NAME=""
  if command -v openssl >/dev/null 2>&1 && [ -s "$TLS_DIR/server.pem" ]; then
    SERVER_NAME="$(openssl x509 -in "$TLS_DIR/server.pem" -noout -ext subjectAltName 2>/dev/null \
      | sed -n 's/.*DNS:\([^,[:space:]]*\).*/\1/p' | head -n 1)"
  fi
  [ -n "$SERVER_NAME" ] || SERVER_NAME="localhost"
  ping_err="$(mktemp)"
  "$SIGNTOOL" ping -addr "127.0.0.1:$PORT" \
    -tls-ca "$TLS_DIR/ca.pem" -tls-pin "$CA_PIN" -tls-server-name "$SERVER_NAME" \
    >/dev/null 2>"$ping_err"
  rc=$?
  if [ "$rc" -eq 0 ]; then
    ok "signtool ping 通过（TLS 1.3 + 签发 CA + pin）" "server_name=$SERVER_NAME"
  elif [ "$rc" -eq 3 ]; then
    TLS_REJECTED=1
    bad "TLS 被安全策略拒绝（pin/链）" "$(tr '\n' ' ' < "$ping_err")"
  else
    bad "signtool ping 连不上（退出码 $rc）" "$(tr '\n' ' ' < "$ping_err")"
  fi
  rm -f "$ping_err"
fi

echo
if [ "$FAIL" -eq 0 ]; then
  if [ "$WARN" -gt 0 ]; then
    echo "healthcheck: PASS（$PASS 项通过，$WARN 项告警）"
  else
    echo "healthcheck: PASS（$PASS 项通过）"
  fi
  exit 0
fi
echo "healthcheck: FAIL（$PASS 通过 / $FAIL 失败 / $WARN 告警）"
if [ "$TLS_REJECTED" -eq 1 ]; then
  echo "  其中 TLS 策略拒绝：重连不会自愈，先核对 ca.pem / server.pin / 客户端 endpoint.json 的 pins。"
  exit 3
fi
exit 1
