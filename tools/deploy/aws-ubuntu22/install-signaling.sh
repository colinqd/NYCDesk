#!/usr/bin/env bash
# NYCDesk 信令服务在 AWS Ubuntu 22.04 上的安装脚本。
#
# 用法：
#   sudo bash install-signaling.sh <域名> [端口=3000] [弹性IP]
#   sudo bash install-signaling.sh <域名> [端口] [弹性IP]                 # 开发模式：本机自签（devcert）
#   sudo bash install-signaling.sh <域名> [端口] [弹性IP] --production \
#        --cert /path/cert.pem --key /path/key.pem [--ca /path/ca.pem]    # 生产模式：外部 PKI 证书
#   追加 --dry-run 只做参数校验与打印计划，不改系统（本机也能跑，用来验负例）。
#
# 为什么下标是「域名 → 端口 → 弹性IP」：SAN 必须由这三个参数**推导**出来，而不是让人再手写一长串。
# 手写 SAN 的下场是「证书里少写一个名字」，而 pin 校验不检查主机名，故障要等换服务器那天才暴露。
# 推导规则（DNS/端口/两个本地回环全部自动带上）：
#   DNS:<域名>   IP:<弹性IP>（给了才加）   IP:127.0.0.1   DNS:localhost
#
# 安全口径（不变）：TLS 1.3 + 私有 PKI + SPKI pin，明文入口不存在（-require-tls）。
# 生产模式**不安装、不调用 devcert**：开发证书的私钥是生成在服务器上的，生产必须由运维 PKI 签发。
# 证书与私钥一律 0600、属主 root、组 nycdesk（服务只读，不写）。
#
# pin 的对象是**中间 CA**（D-053），不是叶子：
#   - 叶子 90 天换一次私钥，钉叶子等于每次续期都要给每台客户端推新的 endpoint.json；
#   - 钉中间 CA 之后续期对客户端零动作，且叶子私钥泄露时 pin 仍然有效。
# 因此 cert.pem 必须**带链**（叶子 + 中间），本脚本会拒绝只有叶子的 cert.pem ——
# 那种部署在切换后连新客户端都过不了，与其让运维从客户端那侧看到"连不上"，不如在这里红。

set -euo pipefail

SERVICE="nycdesk-signaling"
INSTALL_DIR="/opt/nycdesk/signaling"
SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

usage() {
  cat >&2 <<'USAGE'
用法: sudo bash install-signaling.sh <域名> [端口=3000] [弹性IP] [选项]
选项:
  --production          生产模式：不装 devcert，只接受外部证书
  --cert <path>         生产模式必填：**叶子 + 中间证书**的 PEM（顺序：叶子在前）
  --key  <path>         生产模式必填：私钥 PEM
  --ca   <path>         生产模式可选：签发这张叶子的**中间 CA** PEM（不给则从 --cert 的第二张证书取；
                        两种来源都会被校验"确实签发了这张叶子"，对不上就拒绝安装）
  --dry-run             只校验参数并打印计划，不改动系统
  -h | --help           显示本帮助
USAGE
}

MODE="dev"
CERT_SRC=""
KEY_SRC=""
CA_SRC=""
DRY_RUN=0
POSITIONAL=()

while [ "$#" -gt 0 ]; do
  case "$1" in
    --production) MODE="production"; shift ;;
    --cert) CERT_SRC="${2:?--cert 需要一个路径}"; shift 2 ;;
    --key) KEY_SRC="${2:?--key 需要一个路径}"; shift 2 ;;
    --ca) CA_SRC="${2:?--ca 需要一个路径}"; shift 2 ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h|--help) usage; exit 0 ;;
    --*) echo "FAIL: 未知选项 $1" >&2; usage; exit 2 ;;
    *) POSITIONAL+=("$1"); shift ;;
  esac
done

if [ "${#POSITIONAL[@]}" -lt 1 ] || [ "${#POSITIONAL[@]}" -gt 3 ]; then
  usage
  exit 2
fi
DOMAIN="${POSITIONAL[0]}"
PORT="${POSITIONAL[1]:-3000}"
ELASTIC_IP="${POSITIONAL[2]:-}"

# ---- 参数校验（在动系统之前全部做完：半启动的服务比拒绝启动难查得多） ----

# 域名：RFC 1123 主机名，不允许 scheme/端口/路径/空白。服务名不是域名（写 IP 也走这里，但提示一下）。
if ! printf '%s' "$DOMAIN" | grep -Eq '^[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?)*$'; then
  echo "FAIL: 域名 '$DOMAIN' 非法（只接受主机名，不要带 scheme/端口/路径）" >&2
  exit 1
fi
case "$DOMAIN" in
  *.*) ;;
  *) echo "WARN: '$DOMAIN' 是单标签名，公网访问通常需要一个 FQDN" >&2 ;;
esac

if ! printf '%s' "$PORT" | grep -Eq '^[0-9]+$'; then
  echo "FAIL: 端口必须是数字（收到 '$PORT'）" >&2
  exit 1
fi
if [ "$PORT" -lt 1024 ] || [ "$PORT" -gt 65534 ]; then
  echo "FAIL: 端口需在 1024..65534 之间（$PORT）" >&2
  exit 1
fi
# 算术展开放在端口校验**之后**：`$((PORT + 1))` 会把非数字的 PORT 当成变量名，
# 在 `set -u` 下直接抛 `abc: unbound variable`（裸 bash 错误，看不出是端口写错了）。
HOOK_PORT=$((PORT + 1))

if [ -n "$ELASTIC_IP" ]; then
  OCTET='(25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])'
  if ! printf '%s' "$ELASTIC_IP" | grep -Eq "^${OCTET}(\.${OCTET}){3}$"; then
    echo "FAIL: 弹性 IP '$ELASTIC_IP' 不是合法的 IPv4" >&2
    exit 1
  fi
fi

if [ "$MODE" = "production" ]; then
  # 生产模式的最小条件：外部证书 + 私钥都必须给，且必须真的是证书/私钥。
  [ -n "$CERT_SRC" ] || { echo "FAIL: --production 必须用 --cert 指定叶子证书 PEM" >&2; exit 1; }
  [ -n "$KEY_SRC" ] || { echo "FAIL: --production 必须用 --key 指定私钥 PEM" >&2; exit 1; }
  for pair in "cert:$CERT_SRC" "key:$KEY_SRC"; do
    kind="${pair%%:*}"; path="${pair#*:}"
    if [ ! -s "$path" ]; then
      echo "FAIL: 生产模式缺少 $kind 文件或文件为空：$path（拒绝启动：绝不回退到自签）" >&2
      exit 1
    fi
  done
  if ! grep -q 'BEGIN CERTIFICATE' "$CERT_SRC"; then
    echo "FAIL: $CERT_SRC 里没有 CERTIFICATE 块" >&2
    exit 1
  fi
  if ! grep -Eq 'BEGIN (EC |RSA )?PRIVATE KEY' "$KEY_SRC"; then
    echo "FAIL: $KEY_SRC 里没有 PRIVATE KEY 块" >&2
    exit 1
  fi
  if [ -n "$CA_SRC" ] && [ ! -s "$CA_SRC" ]; then
    echo "FAIL: --ca 指定的文件不存在或为空：$CA_SRC" >&2
    exit 1
  fi
  CERT_COUNT="$(grep -c 'BEGIN CERTIFICATE' "$CERT_SRC" || true)"
  if [ "${CERT_COUNT:-0}" -lt 2 ]; then
    echo "FAIL: $CERT_SRC 里只有 ${CERT_COUNT:-0} 张证书；客户端钉的是中间 CA，" >&2
    echo "      服务端必须把中间证书随叶子一起发出来（cert.pem = 叶子 + 中间，叶子在前）。" >&2
    echo "      只有叶子的部署在切换后连新客户端都过不了（客户端会报 TLS_CHAIN_INCOMPLETE）。" >&2
    exit 1
  fi
  command -v openssl >/dev/null 2>&1 || {
    echo "FAIL: 生产模式需要 openssl 推导中间 CA 的 SPKI pin（运维要把它写进客户端配置）" >&2
    exit 1
  }
else
  if [ -n "$CERT_SRC" ] || [ -n "$KEY_SRC" ]; then
    echo "FAIL: --cert/--key 只在 --production 下使用；开发模式用 devcert 生成" >&2
    exit 1
  fi
fi

# ---- SAN 推导：域名 + 弹性 IP + 两个本地回环，全部由参数得出 ----
SAN_HOSTS="$DOMAIN"
[ -n "$ELASTIC_IP" ] && SAN_HOSTS="$SAN_HOSTS,$ELASTIC_IP"
SAN_HOSTS="$SAN_HOSTS,127.0.0.1,localhost"

# openssl 是原生 PE 程序（Linux 上没有 cygpath，原样返回）：不转换的话它会把
# /c/... 当成「当前盘符下的 c\...」，读不到文件却仍然输出一个 SHA-256(空输入)——
# 那串 hex 长得完全正常，装完的自检就会变成假绿。tools/pki/lib.sh 里同名函数同口径。
native_path() {
  if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi
}

# 证书的 SPKI pin：对 SubjectPublicKeyInfo DER 做 SHA-256（与客户端校验算法一致，
# 不是对整张证书）。多证书 PEM 只取**第一张**，所以调用方必须先确定文件的第一张是谁。
pin_of_cert() {
  local public_key
  public_key="$(openssl x509 -in "$(native_path "$1")" -noout -pubkey 2>/dev/null || true)"
  if [ -z "$public_key" ]; then
    return 0  # 空输出交给 require_pin 报错；别在这里返回一个"SHA-256(空输入)"
  fi
  printf '%s' "$public_key" \
    | openssl pkey -pubin -outform DER 2>/dev/null \
    | openssl dgst -sha256 -hex 2>/dev/null \
    | sed 's/^.*= *//' \
    | tr 'A-F' 'a-f' \
    | tr -d '[:space:]'
}

require_pin() {
  if ! printf '%s' "$1" | grep -Eq '^[0-9a-f]{64}$'; then
    echo "FAIL: 无法从 $2 推导 SPKI pin（证书是否可解析？）" >&2
    exit 1
  fi
}

# 把 PEM 里的第 n 张证书单独抽出来（第 1 张常用于"叶子"）。
pem_nth_cert() {
  awk -v want="$2" '
    /BEGIN CERTIFICATE/ { n++ }
    n == want { print }
    /END CERTIFICATE/ && n == want { exit }
  ' "$1"
}

# PIN 是客户端要钉的值（中间 CA），LEAF_PIN 只在切换期用于核对旧客户端与审计。
TMP_DIR=""
cleanup_tmp() { [ -n "$TMP_DIR" ] && rm -rf "$TMP_DIR"; }
trap cleanup_tmp EXIT

if [ "$MODE" = "production" ]; then
  openssl x509 -in "$(native_path "$CERT_SRC")" -noout -subject >/dev/null 2>&1 || {
    echo "FAIL: $CERT_SRC 不是可解析的证书（openssl 读不出来）" >&2
    exit 1
  }
  TMP_DIR="$(mktemp -d)"
  pem_nth_cert "$CERT_SRC" 1 > "$TMP_DIR/leaf.pem"
  LEAF_PIN="$(pin_of_cert "$TMP_DIR/leaf.pem")"
  require_pin "$LEAF_PIN" "$CERT_SRC"

  # 钉中间 CA：默认取 cert.pem 的第二张，--ca 给了就用它（但必须真的签了这张叶子）。
  if [ -n "$CA_SRC" ]; then
    CA_FILE="$CA_SRC"
  else
    pem_nth_cert "$CERT_SRC" 2 > "$TMP_DIR/issuer.pem"
    CA_FILE="$TMP_DIR/issuer.pem"
  fi
  # 签发关系必须自己验一遍：证书文件给错（例如把根当成中间、或拿了另一套 PKI 的 cert）
  # 时，pin 会算出一串"看起来正常"的 hex，装完的自检就会变成假绿。
  if ! openssl verify -no_check_time -partial_chain -trusted "$(native_path "$CA_FILE")" \
      "$(native_path "$TMP_DIR/leaf.pem")" >/dev/null 2>&1; then
    echo "FAIL: $CA_FILE 里的证书没有签发 $CERT_SRC 的叶子（pin 的对象会错）" >&2
    echo "      中间 CA 与叶子必须来自同一次签发：tools/pki/issue-leaf.sh 的 server.pem + ca.pem。" >&2
    exit 1
  fi
  PIN="$(pin_of_cert "$CA_FILE")"
  require_pin "$PIN" "$CA_FILE"
  if [ "$PIN" = "$LEAF_PIN" ]; then
    echo "FAIL: 中间 CA 的 pin 与叶子 pin 相同（两张证书的公钥不可能一样，说明取错了对象）" >&2
    exit 1
  fi
fi

echo "== 计划 =="
echo "  域名:      $DOMAIN"
echo "  端口:      $PORT   (hook: $HOOK_PORT)"
echo "  弹性 IP:   ${ELASTIC_IP:-（未提供，证书不含 IP SAN）}"
echo "  SAN:       DNS:$DOMAIN $( [ -n "$ELASTIC_IP" ] && printf 'IP:%s ' "$ELASTIC_IP" )IP:127.0.0.1 DNS:localhost"
echo "  模式:      $MODE$([ "$DRY_RUN" -eq 1 ] && echo ' (dry-run：不改系统)')"
if [ "$MODE" = "production" ]; then
  echo "  证书:      $CERT_SRC"
  echo "  私钥:      $KEY_SRC"
  echo "  CA:        ${CA_SRC:-（未提供；装完不做 signtool pin 自检）}"
  echo "  中间 CA pin: $PIN   <- 客户端 endpoint.json 的 pins 就是它（新客户端钉这个）"
  echo "  叶子 pin:    $LEAF_PIN   <- 切换期旧客户端钉的值；审计核对用"
fi

if [ "$DRY_RUN" -eq 1 ]; then
  echo "dry-run 结束：未改动系统。"
  exit 0
fi

# ---- 真正的安装（以下都需要 root） ----
if [ "$(id -u)" -ne 0 ]; then
  echo "FAIL: 请用 sudo 运行本脚本（或先 --dry-run 检查参数）" >&2
  exit 1
fi

if [ "$MODE" = "dev" ]; then
  for file in signaling-linux devcert signtool; do
    [ -f "$SRC_DIR/$file" ] || { echo "FAIL: 缺少二进制 $SRC_DIR/$file" >&2; exit 1; }
  done
else
  for file in signaling-linux signtool; do
    [ -f "$SRC_DIR/$file" ] || { echo "FAIL: 缺少二进制 $SRC_DIR/$file" >&2; exit 1; }
  done
fi

if ! id nycdesk >/dev/null 2>&1; then
  useradd --system --no-create-home --shell /usr/sbin/nologin nycdesk
fi

install -d -m 0750 -o nycdesk -g nycdesk "$INSTALL_DIR" "$INSTALL_DIR/bin" "$INSTALL_DIR/tls"
install -m 0755 -o nycdesk -g nycdesk "$SRC_DIR/signaling-linux" "$INSTALL_DIR/bin/signaling-linux"
install -m 0755 -o nycdesk -g nycdesk "$SRC_DIR/signtool" "$INSTALL_DIR/bin/signtool"

if [ "$MODE" = "production" ]; then
  # 生产：只接受运维给的证书，**不装 devcert**（装了就迟早有人用它签一次"临时"证书）。
  install -m 0600 -o root -g nycdesk "$CERT_SRC" "$INSTALL_DIR/tls/server.pem"
  install -m 0600 -o root -g nycdesk "$KEY_SRC" "$INSTALL_DIR/tls/server.key"
  # server.pin 存的是**客户端要钉的值**（中间 CA pin）：它是"这个部署对外的身份"，
  # 与客户端 endpoint.json 里的那条应当一字不差。叶子 pin 另存 server-leaf.pin，
  # 只给切换期核对旧客户端与审计用。
  printf '%s\n' "$PIN" > "$INSTALL_DIR/tls/server.pin"
  printf '%s\n' "$LEAF_PIN" > "$INSTALL_DIR/tls/server-leaf.pin"
  chown root:nycdesk "$INSTALL_DIR/tls/server.pin" "$INSTALL_DIR/tls/server-leaf.pin"
  chmod 0644 "$INSTALL_DIR/tls/server.pin" "$INSTALL_DIR/tls/server-leaf.pin"
  if [ -n "$CA_SRC" ]; then
    install -m 0644 -o root -g nycdesk "$CA_SRC" "$INSTALL_DIR/tls/ca.pem"
  fi
  echo "生产模式：已安装外部证书（0600，root:nycdesk）；未安装 devcert。"
else
  install -m 0700 -o root -g root "$SRC_DIR/devcert" "$INSTALL_DIR/bin/devcert"
  # 仅在证书缺失时生成：重装不应静默换 pin（客户端 pin 是带外配置）。
  if [ ! -s "$INSTALL_DIR/tls/server.pem" ] || [ ! -s "$INSTALL_DIR/tls/server.key" ] || [ ! -s "$INSTALL_DIR/tls/ca.pem" ]; then
    "$INSTALL_DIR/bin/devcert" -out "$INSTALL_DIR/tls" -hosts "$SAN_HOSTS"
  else
    echo "提示: 复用已有证书；若公网地址变更需重新签发并同步更新客户端 pin"
  fi
  chown -R nycdesk:nycdesk "$INSTALL_DIR/tls"
  chmod 0644 "$INSTALL_DIR/tls/ca.pem" "$INSTALL_DIR/tls/server.pem" "$INSTALL_DIR/tls/server.pin"
  chmod 0600 "$INSTALL_DIR/tls/server.key"
  # devcert 的 server.pin 是**中间 CA** 的 pin（服务端证书文件带链），与生产同一口径。
  PIN="$(tr -d '[:space:]' < "$INSTALL_DIR/tls/server.pin")"
  TMP_DIR="${TMP_DIR:-$(mktemp -d)}"
  pem_nth_cert "$INSTALL_DIR/tls/server.pem" 1 > "$TMP_DIR/leaf.pem"
  LEAF_PIN="$(pin_of_cert "$TMP_DIR/leaf.pem")"
fi

cat > "/etc/systemd/system/$SERVICE.service" <<EOF
[Unit]
Description=NYCDesk Signaling Server (TLS 1.3 / NDJSON)
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
User=nycdesk
Group=nycdesk
WorkingDirectory=$INSTALL_DIR
ExecStart=$INSTALL_DIR/bin/signaling-linux \\
  -listen 0.0.0.0:$PORT \\
  -transport ndjson \\
  -hook-addr 127.0.0.1:$HOOK_PORT \\
  -tls-cert $INSTALL_DIR/tls/server.pem \\
  -tls-key $INSTALL_DIR/tls/server.key \\
  -tls-min 1.3 \\
  -require-tls \\
  $([ "$MODE" = "production" ] && echo "-log-pin") \\
  -log-level info
Restart=on-failure
RestartSec=2
TimeoutStopSec=10
NoNewPrivileges=true
PrivateTmp=true
ProtectHome=true
ProtectSystem=strict
ReadWritePaths=$INSTALL_DIR
LimitNOFILE=65535

[Install]
WantedBy=multi-user.target
EOF

systemctl daemon-reload
systemctl enable "$SERVICE" >/dev/null
systemctl restart "$SERVICE"

# 若 UFW 启用则放行；AWS Security Group 仍需单独放行同一端口。
if command -v ufw >/dev/null 2>&1 && ufw status 2>/dev/null | grep -qi '^Status: active'; then
  ufw allow "${PORT}/tcp" comment 'NYCDesk signaling' >/dev/null
fi

# 自检：hook 只看进程健康，signtool 才真正走 TLS 1.3 + CA + pin。
HEALTH_OK=0
if command -v curl >/dev/null 2>&1; then
  for _ in 1 2 3 4 5; do
    if curl -fsS "http://127.0.0.1:${HOOK_PORT}/healthz" >/tmp/nycdesk-health.json 2>/dev/null; then
      HEALTH_OK=1
      break
    fi
    sleep 1
  done
  if [ "$HEALTH_OK" -ne 1 ]; then
    echo "FAIL: /healthz 5 秒内未响应；服务状态：" >&2
    systemctl status "$SERVICE" --no-pager >&2 || true
    exit 1
  fi
  echo "healthz: $(cat /tmp/nycdesk-health.json)"
else
  echo "WARN: 未找到 curl，跳过 healthz 断言；下方 signtool ping 仍是硬性门禁"
fi

# 启动日志里必须有本端**中间 CA** 的 pin：这是运维核对「部署的证书」与「客户端下发的 pin」
# 是否同一个对象的唯一入口。服务端（server.go）打印的 tls_pin= 就是 cert.pem 里签发 CA 的
# SPKI 指纹，与客户端钉的值同口径。日志里没有就先把它找出来，别让人去猜。
if [ "$MODE" = "production" ]; then
  LOGGED_PIN=""
  for _ in 1 2 3 4 5; do
    LOGGED_PIN="$(journalctl -u "$SERVICE" --no-pager -n 200 2>/dev/null \
      | sed -n 's/.*tls_pin=\([0-9a-f]\{64\}\).*/\1/p' | tail -n 1 || true)"
    [ -n "$LOGGED_PIN" ] && break
    sleep 1
  done
  if [ "$LOGGED_PIN" != "$PIN" ]; then
    echo "FAIL: 启动日志里的中间 CA pin（${LOGGED_PIN:-缺失}）与证书推导值（$PIN）不一致" >&2
    systemctl status "$SERVICE" --no-pager >&2 || true
    exit 1
  fi
  echo "启动日志 pin 核对通过: $LOGGED_PIN"
fi

# 自检的 TLS 部分：有 CA 才做（生产可能用系统根签发的证书，此时由系统信任链负责）。
if [ -s "$INSTALL_DIR/tls/ca.pem" ]; then
  "$INSTALL_DIR/bin/signtool" ping \
    -addr "127.0.0.1:$PORT" \
    -tls-ca "$INSTALL_DIR/tls/ca.pem" \
    -tls-pin "$PIN" \
    -tls-server-name "$DOMAIN" >/dev/null
  echo "signtool ping 通过（TLS 1.3 + CA + 中间 CA pin）"
else
  echo "WARN: 没有 ca.pem，跳过 signtool pin 自检（生产用公有 CA 时属正常）"
fi

echo
echo "安装完成。"
echo "  服务: systemctl status $SERVICE"
echo "  日志: journalctl -u $SERVICE -f"
echo "  端口: TCP $PORT（同时需在 AWS Security Group 放行）"
echo "  SAN:  DNS:$DOMAIN $( [ -n "$ELASTIC_IP" ] && printf 'IP:%s ' "$ELASTIC_IP" )IP:127.0.0.1 DNS:localhost"
echo "  中间 CA pin: $PIN   （客户端 pins；续期换叶子时它不变）"
echo "  叶子 pin:    $LEAF_PIN   （切换期旧客户端钉的值；可直接 grep server-leaf.pin 核对）"
echo "  客户端 endpoint.json 的下发内容（host/port/pins 三者一起换，别只改一半）:"
echo "    { \"schema\": 1, \"version\": $(date -u +%Y%m%d), \"endpoints\": ["
echo "        { \"host\": \"$DOMAIN\", \"port\": $PORT, \"pins\": [\"$PIN\"] } ],"
echo "      \"valid_from\": \"$(date -u +%Y-%m-%dT%H:%M:%SZ)\","
echo "      \"valid_until\": \"$(date -u -d '+90 days' +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || date -u +%Y-%m-%dT%H:%M:%SZ)\" }"
