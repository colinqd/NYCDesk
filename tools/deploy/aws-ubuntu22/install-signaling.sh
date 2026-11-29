#!/usr/bin/env bash
# NYCDesk 信令服务在 Ubuntu 22.04 上的安装/升级/卸载脚本。
#
# 用法（安装 / 升级，可重复执行 —— 同样的输入跑第二遍不会重启服务、也不会换证书）：
#   sudo bash install-signaling.sh <域名或IP> [端口=8443] [公网IP] \
#        --cert tls/server.pem --key tls/server.key [--ca tls/ca.pem]
#   sudo bash install-signaling.sh --uninstall [--purge-user]          # 卸载（默认保留 nycdesk 用户）
#   追加 --dry-run 只做参数校验与打印计划，不改系统（不需要 root）。
#   追加 --arch amd64|arm64 覆盖自动探测（交叉编译包里两个架构都有）。
#
# 为什么下标是「域名 → 端口 → 公网IP」：SAN 必须由这三个参数**推导**出来，而不是让人再手写一长串。
# 手写 SAN 的下场是「证书里少写一个名字」，而 pin 校验不检查主机名，故障要等换服务器那天才暴露。
# 推导规则（DNS/端口/两个本地回环全部自动带上）：
#   DNS:<域名>   IP:<公网IP>（给了才加）   IP:127.0.0.1   DNS:localhost
#
# 安全口径（不变）：TLS 1.3 + 私有 PKI + SPKI pin，明文入口不存在（-require-tls）。
# 服务器上不安装、不调用 devcert，也不生成任何私钥（见 docs/signaling-pki.md）。
# 这条是硬约束：一台能自己签"临时证书"的服务器，迟早会有人用它糊过一次告警。
# 证书与私钥一律 0600、属主 root、组 nycdesk（服务只读，不写）。
#
# pin 的对象是**签发 CA**（D-053），不是叶子：
#   - 叶子 90 天换一次私钥，钉叶子等于每次续期都要给每台客户端推新的 endpoint.json；
#   - 钉签发 CA 之后续期对客户端零动作，且叶子私钥泄露时 pin 仍然有效。
# 因此 cert.pem 必须**带链**（叶子 + 签发 CA），本脚本会拒绝只有叶子的 cert.pem ——
# 那种部署在切换后连新客户端都过不了，与其让运维从客户端那侧看到"连不上"，不如在这里红。
#
# 幂等性：脚本按内容比较，只有「二进制 / 证书 / systemd 单元」真的变了才重启服务；
# 用户、目录、ufw 规则存在即跳过。装完一定跑一次自检（healthz + 启动日志 pin + TLS 握手）。
#
# 边界（本脚本不做的事）：
#   - 不改 SSH 端口、不改 /etc/ssh/sshd_config、不 disable 防火墙；
#   - 不安装 nycdesk 之外的任何软件包；
#   - 不碰 relay（中继有独立单元 server/relay/nycdesk-relay.service）。
#   云厂商安全组必须在控制台单独放行同一端口（脚本管不到那一层）。

set -euo pipefail

SERVICE="nycdesk-signaling"
SVC_USER="nycdesk"
INSTALL_DIR="/opt/nycdesk/signaling"
STATE_DIR="/var/lib/nycdesk/signaling"
UNIT_PATH="/etc/systemd/system/${SERVICE}.service"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PKG_ROOT="$SCRIPT_DIR"
CHANGED=0

usage() {
  cat >&2 <<'USAGE'
用法:
  sudo bash install-signaling.sh <域名或IP> [端口=8443] [公网IP] [选项]
  sudo bash install-signaling.sh --uninstall [--purge-user]

选项:
  --production          历史兼容开关（现在只有生产模式，给不给都一样）
  --cert <path>         生产模式必填：**叶子 + 签发 CA** 的 PEM（顺序：叶子在前）
  --key  <path>         生产模式必填：私钥 PEM
  --ca   <path>         生产模式可选：签发这张叶子的 CA PEM（不给则从 --cert 的第二张证书取；
                        两种来源都会被校验"确实签发了这张叶子"，对不上就拒绝安装）
  --arch amd64|arm64    选择二进制架构（默认按 uname -m 探测）
  --uninstall           停止并移除服务与安装目录（保留 nycdesk 用户与证书副本？不保留：见下方说明）
  --purge-user          配合 --uninstall：连 nycdesk 用户一起删（确认没有其它 nycdesk 服务再用它）
  --pair-code-ttl <dur>       临时放行：配对码有效期（0 = 永不过期；默认 10m）。
                              仅限联调/现场排障，启动日志会打 INSECURE 字样。
  --lookup-fail-limit <n>     临时放行：单来源失败次数上限（0 = 关闭限流；默认 10）。
                              仅限联调/现场排障，同上。
  --dry-run             只校验参数并打印计划，不改动系统
  -h | --help           显示本帮助
USAGE
}

# 只有生产模式：MODE 变量已删除，保留下面的 --production 仅为兼容旧命令与文档。
CERT_SRC=""
KEY_SRC=""
CA_SRC=""
DRY_RUN=0
UNINSTALL=0
PURGE_USER=0
ARCH=""
PAIR_CODE_TTL_ARG=""
LOOKUP_FAIL_LIMIT_ARG=""
POSITIONAL=()

while [ "$#" -gt 0 ]; do
  case "$1" in
    --production) shift ;;
    --cert) CERT_SRC="${2:?--cert 需要一个路径}"; shift 2 ;;
    --key) KEY_SRC="${2:?--key 需要一个路径}"; shift 2 ;;
    --ca) CA_SRC="${2:?--ca 需要一个路径}"; shift 2 ;;
    --arch) ARCH="${2:?--arch 需要 amd64 或 arm64}"; shift 2 ;;
    --pair-code-ttl)
      PAIR_CODE_TTL_ARG="${2:?--pair-code-ttl 需要一个时长（如 10m；0 = 永不过期）}"
      # 只接受 Go duration 会接受的形态里的安全子集：纯数字 + 单位，不许空格/分号/引号，
      # 因为它的最终去处是 systemd 单元里的 ExecStart —— 那就是一个 shell 词法边界。
      if ! printf '%s' "$PAIR_CODE_TTL_ARG" | grep -Eq '^[0-9]+(\.[0-9]+)?(ns|us|ms|s|m|h)?$'; then
        echo "FAIL: --pair-code-ttl 只接受 <数字>[单位] 形式（如 10m、0），收到：$PAIR_CODE_TTL_ARG" >&2
        exit 2
      fi
      shift 2 ;;
    --lookup-fail-limit)
      LOOKUP_FAIL_LIMIT_ARG="${2:?--lookup-fail-limit 需要次数（0 = 关闭限流）}"
      if ! printf '%s' "$LOOKUP_FAIL_LIMIT_ARG" | grep -Eq '^[0-9]+$'; then
        echo "FAIL: --lookup-fail-limit 只接受非负整数，收到：$LOOKUP_FAIL_LIMIT_ARG" >&2
        exit 2
      fi
      shift 2 ;;
    --uninstall) UNINSTALL=1; shift ;;
    --purge-user) PURGE_USER=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h|--help) usage; exit 0 ;;
    --*) echo "FAIL: 未知选项 $1" >&2; usage; exit 2 ;;
    *) POSITIONAL+=("$1"); shift ;;
  esac
done

# ---- 架构 ----
detect_arch() {
  case "$(uname -m)" in
    x86_64|amd64) echo amd64 ;;
    aarch64|arm64) echo arm64 ;;
    *) return 1 ;;
  esac
}
if [ -z "$ARCH" ]; then
  if ! ARCH="$(detect_arch)"; then
    echo "FAIL: 无法从 $(uname -m) 推断架构；请显式给 --arch amd64|arm64" >&2
    exit 1
  fi
fi
case "$ARCH" in
  amd64|arm64) ;;
  *) echo "FAIL: --arch 只接受 amd64 或 arm64（收到 '$ARCH'）" >&2; exit 1 ;;
esac

# ---- 卸载（不需要域名/端口；也不需要读证书） ----
if [ "$UNINSTALL" -eq 1 ]; then
  if [ "${#POSITIONAL[@]}" -ne 0 ]; then
    echo "FAIL: --uninstall 不接受位置参数（收到 ${POSITIONAL[*]}）" >&2
    exit 2
  fi
  if [ "$DRY_RUN" -eq 0 ] && [ "$(id -u)" -ne 0 ]; then
    echo "FAIL: 卸载需要 root（sudo bash install-signaling.sh --uninstall）" >&2
    exit 1
  fi
  echo "== 卸载计划 =="
  echo "  服务:      $SERVICE"
  echo "  安装目录:  $INSTALL_DIR（删除）"
  echo "  状态目录:  $STATE_DIR（删除：identity store 会随之消失，客户端下次连接会重新 TOFU）"
  echo "  ufw 规则:  放行过的端口一并删除（若 ufw 启用）"
  echo "  nycdesk 用户: $([ "$PURGE_USER" -eq 1 ] && echo '删除（--purge-user）' || echo '保留（避免影响同机的 relay 等其它 nycdesk 服务）')"
  if [ "$DRY_RUN" -eq 1 ]; then
    echo "dry-run 结束：未改动系统。"
    exit 0
  fi
  # 先记录放行过的端口：删规则要在删文件之前，否则端口号就从配置里读不出来了。
  PORTS_TO_CLOSE=()
  if [ -f "$UNIT_PATH" ]; then
    while IFS= read -r p; do [ -n "$p" ] && PORTS_TO_CLOSE+=("$p"); done \
      < <(sed -n 's/.*-listen[[:space:]]\{1,\}0\.0\.0\.0:\([0-9]\{1,5\}\).*/\1/p' "$UNIT_PATH")
  fi
  systemctl disable --now "$SERVICE" >/dev/null 2>&1 || true
  rm -f "$UNIT_PATH"
  systemctl daemon-reload || true
  systemctl reset-failed "$SERVICE" >/dev/null 2>&1 || true
  rm -rf "$INSTALL_DIR" "$STATE_DIR"
  if command -v ufw >/dev/null 2>&1 && ufw status 2>/dev/null | grep -qi '^Status: active'; then
    for p in "${PORTS_TO_CLOSE[@]:-}"; do
      [ -n "$p" ] && ufw --force delete allow "${p}/tcp" >/dev/null 2>&1 || true
    done
  fi
  if [ "$PURGE_USER" -eq 1 ]; then
    if id "$SVC_USER" >/dev/null 2>&1; then
      userdel "$SVC_USER" 2>/dev/null || echo "WARN: userdel $SVC_USER 失败（可能仍有进程占用）" >&2
    fi
  fi
  echo "卸载完成。"
  echo "  已删除: $UNIT_PATH、$INSTALL_DIR、$STATE_DIR"
  [ "$PURGE_USER" -eq 1 ] && echo "  已删除用户: $SVC_USER"
  echo "  云安全组里的端口规则需要你在控制台手动收回（脚本管不到那一层）。"
  exit 0
fi

if [ "${#POSITIONAL[@]}" -lt 1 ] || [ "${#POSITIONAL[@]}" -gt 3 ]; then
  usage
  exit 2
fi
DOMAIN="${POSITIONAL[0]}"
PORT="${POSITIONAL[1]:-8443}"
ELASTIC_IP="${POSITIONAL[2]:-}"

# ---- 参数校验（在动系统之前全部做完：半启动的服务比拒绝启动难查得多） ----

# 域名：RFC 1123 主机名，不允许 scheme/端口/路径/空白。服务名不是域名（写 IP 也走这里，但提示一下）。
if ! printf '%s' "$DOMAIN" | grep -Eq '^[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?)*$'; then
  echo "FAIL: 域名/主机 '$DOMAIN' 非法（只接受主机名或点分 IP，不要带 scheme/端口/路径）" >&2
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
if [ "$PORT" -lt 1 ] || [ "$PORT" -gt 65534 ]; then
  echo "FAIL: 端口需在 1..65534 之间（$PORT）" >&2
  exit 1
fi
# 算术展开放在端口校验**之后**：`$((PORT + 1))` 会把非数字的 PORT 当成变量名，
# 在 `set -u` 下直接抛 `abc: unbound variable`（裸 bash 错误，看不出是端口写错了）。
HOOK_PORT=$((PORT + 1))

if [ -n "$ELASTIC_IP" ]; then
  OCTET='(25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])'
  if ! printf '%s' "$ELASTIC_IP" | grep -Eq "^${OCTET}(\.${OCTET}){3}$"; then
    echo "FAIL: 公网 IP '$ELASTIC_IP' 不是合法的 IPv4" >&2
    exit 1
  fi
fi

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
    echo "FAIL: $CERT_SRC 里只有 ${CERT_COUNT:-0} 张证书；客户端钉的是签发 CA，" >&2
    echo "      服务端必须把签发 CA 随叶子一起发出来（cert.pem = 叶子 + 签发 CA，叶子在前）。" >&2
    echo "      只有叶子的部署在切换后连新客户端都过不了（客户端会报 TLS_CHAIN_INCOMPLETE）。" >&2
    exit 1
  fi
  command -v openssl >/dev/null 2>&1 || {
    echo "FAIL: 生产模式需要 openssl 推导签发 CA 的 SPKI pin（运维要把它写进客户端配置）" >&2
    exit 1
  }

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

# PIN 是客户端要钉的值（签发 CA），LEAF_PIN 只在切换期用于核对旧客户端与审计。
TMP_DIR=""
cleanup_tmp() { [ -n "$TMP_DIR" ] && rm -rf "$TMP_DIR"; return 0; }
trap cleanup_tmp EXIT

openssl x509 -in "$(native_path "$CERT_SRC")" -noout -subject >/dev/null 2>&1 || {
    echo "FAIL: $CERT_SRC 不是可解析的证书（openssl 读不出来）" >&2
    exit 1
  }
  TMP_DIR="$(mktemp -d)"
  pem_nth_cert "$CERT_SRC" 1 > "$TMP_DIR/leaf.pem"
  LEAF_PIN="$(pin_of_cert "$TMP_DIR/leaf.pem")"
  require_pin "$LEAF_PIN" "$CERT_SRC"

  # 钉签发 CA：默认取 cert.pem 的第二张，--ca 给了就用它（但必须真的签了这张叶子）。
  if [ -n "$CA_SRC" ]; then
    CA_FILE="$CA_SRC"
  else
    pem_nth_cert "$CERT_SRC" 2 > "$TMP_DIR/issuer.pem"
    CA_FILE="$TMP_DIR/issuer.pem"
  fi
  # 签发关系必须自己验一遍：证书文件给错（例如把根当成签发 CA、或拿了另一套 PKI 的 cert）
  # 时，pin 会算出一串"看起来正常"的 hex，装完的自检就会变成假绿。
  if ! openssl verify -no_check_time -partial_chain -trusted "$(native_path "$CA_FILE")" \
      "$(native_path "$TMP_DIR/leaf.pem")" >/dev/null 2>&1; then
    echo "FAIL: $CA_FILE 里的证书没有签发 $CERT_SRC 的叶子（pin 的对象会错）" >&2
    echo "      签发 CA 与叶子必须来自同一次签发：tools/pki/issue-leaf.sh 的 server.pem + ca.pem。" >&2
    exit 1
  fi
  PIN="$(pin_of_cert "$CA_FILE")"
  require_pin "$PIN" "$CA_FILE"
  if [ "$PIN" = "$LEAF_PIN" ]; then
    echo "FAIL: 签发 CA 的 pin 与叶子 pin 相同（两张证书的公钥不可能一样，说明取错了对象）" >&2
    exit 1
  fi

echo "== 计划 =="
echo "  域名:      $DOMAIN"
echo "  端口:      $PORT   (hook: $HOOK_PORT)"
echo "  公网 IP:   ${ELASTIC_IP:-（未提供，证书不含 IP SAN）}"
echo "  SAN:       DNS:$DOMAIN $( [ -n "$ELASTIC_IP" ] && printf 'IP:%s ' "$ELASTIC_IP" )IP:127.0.0.1 DNS:localhost"
echo "  架构:      $ARCH"
echo "  模式:      production（服务器只安装外部证书，不生成身份）$([ "$DRY_RUN" -eq 1 ] && echo ' (dry-run：不改系统)')"
echo "  安装目录:  $INSTALL_DIR   状态目录: $STATE_DIR"
  echo "  证书:      $CERT_SRC"
  echo "  私钥:      $KEY_SRC"
  echo "  CA:        ${CA_SRC:-（未提供；从 cert.pem 第二张取）}"
  echo "  签发 CA pin: $PIN   <- 客户端 endpoint.json 的 pins 就是它（新客户端钉这个）"
  echo "  叶子 pin:    $LEAF_PIN   <- 切换期旧客户端钉的值；审计核对用"

if [ "$DRY_RUN" -eq 1 ]; then
  echo "dry-run 结束：未改动系统。"
  exit 0
fi

# ---- 真正的安装（以下都需要 root） ----
if [ "$(id -u)" -ne 0 ]; then
  echo "FAIL: 请用 sudo 运行本脚本（或先 --dry-run 检查参数）" >&2
  exit 1
fi

# 二进制来源：优先部署包布局 bin/<name>-linux-<arch>，兼容旧的扁平布局 <name>-linux。
resolve_bin() {
  local base="$1"
  local cand
  for cand in "$PKG_ROOT/bin/${base}-linux-${ARCH}" "$PKG_ROOT/bin/${base}"               "$PKG_ROOT/${base}-linux-${ARCH}" "$PKG_ROOT/${base}-linux" "$PKG_ROOT/${base}"; do
    if [ -f "$cand" ]; then printf '%s' "$cand"; return 0; fi
  done
  return 1
}

if ! SIGNALING_SRC="$(resolve_bin signaling)"; then
  echo "FAIL: 找不到 $ARCH 的 signaling 二进制（期望 $PKG_ROOT/bin/signaling-linux-$ARCH）" >&2
  exit 1
fi
if ! SIGNTOOL_SRC="$(resolve_bin signtool)"; then
  echo "FAIL: 找不到 $ARCH 的 signtool 二进制（装完的自检要用它）" >&2
  exit 1
fi
SIGNALING_BIN="signaling-linux-$ARCH"


if ! id "$SVC_USER" >/dev/null 2>&1; then
  useradd --system --no-create-home --shell /usr/sbin/nologin "$SVC_USER"
  echo "已创建系统用户: $SVC_USER"
fi

install -d -m 0750 -o "$SVC_USER" -g "$SVC_USER" "$INSTALL_DIR" "$INSTALL_DIR/bin" "$INSTALL_DIR/tls"
# identity store 目录：systemd 的 StateDirectory 也会建，但安装阶段先建好可以让
# 卸载/重装路径一致，也让 healthcheck 在服务没起来时仍能读到它。
install -d -m 0750 -o "$SVC_USER" -g "$SVC_USER" "$STATE_DIR"

# 按内容安装：内容变了才替换并置 CHANGED=1；权限每次都规范化（升级时权限修正也算"变了"，
# 但那不需要重启 —— 权限写错只影响下一轮读取，不改变运行中的进程）。
install_if_changed() {
  local src="$1" dst="$2" mode="$3" owner="$4"
  local content_changed=0
  if [ -f "$dst" ] && cmp -s "$src" "$dst"; then
    :
  else
    install -m "$mode" -o "${owner%%:*}" -g "${owner##*:}" "$src" "$dst"
    content_changed=1
  fi
  chmod "$mode" "$dst"
  chown "$owner" "$dst"
  [ "$content_changed" -eq 1 ] && CHANGED=1
  return 0
}

# 文本文件同理：identical 就不动它（避免无谓的重启与 mtime 抖动）。
write_if_changed() {
  local content="$1" dst="$2"
  if [ -f "$dst" ] && [ "$(cat "$dst")" = "$content" ]; then
    return 0
  fi
  printf '%s
' "$content" > "$dst"
  CHANGED=1
}

install_if_changed "$SIGNALING_SRC" "$INSTALL_DIR/bin/$SIGNALING_BIN" 0755 "$SVC_USER:$SVC_USER"
install_if_changed "$SIGNTOOL_SRC" "$INSTALL_DIR/bin/signtool" 0755 "$SVC_USER:$SVC_USER"

if [ -f "$PKG_ROOT/healthcheck.sh" ]; then
  install_if_changed "$PKG_ROOT/healthcheck.sh" "$INSTALL_DIR/bin/healthcheck.sh" 0755 "$SVC_USER:$SVC_USER"
fi

# 生产：只接受运维给的证书，**不安装 devcert**（装了就迟早有人用它签一次"临时"证书）。
install_if_changed "$CERT_SRC" "$INSTALL_DIR/tls/server.pem" 0600 "root:$SVC_USER"
install_if_changed "$KEY_SRC" "$INSTALL_DIR/tls/server.key" 0600 "root:$SVC_USER"
# server.pin 存的是**客户端要钉的值**（签发 CA pin）：它是"这个部署对外的身份"，
# 与客户端 endpoint.json 里的那条应当一字不差。叶子 pin 另存 server-leaf.pin，
# 只给切换期核对旧客户端与审计用。
write_if_changed "$PIN" "$INSTALL_DIR/tls/server.pin"
write_if_changed "$LEAF_PIN" "$INSTALL_DIR/tls/server-leaf.pin"
chown root:"$SVC_USER" "$INSTALL_DIR/tls/server.pin" "$INSTALL_DIR/tls/server-leaf.pin"
chmod 0644 "$INSTALL_DIR/tls/server.pin" "$INSTALL_DIR/tls/server-leaf.pin"
if [ -n "$CA_SRC" ]; then
  install_if_changed "$CA_SRC" "$INSTALL_DIR/tls/ca.pem" 0644 "root:$SVC_USER"
else
  pem_nth_cert "$CERT_SRC" 2 > "$TMP_DIR/issuer.pem"
  install_if_changed "$TMP_DIR/issuer.pem" "$INSTALL_DIR/tls/ca.pem" 0644 "root:$SVC_USER"
fi
echo "已安装外部证书（0600，root:$SVC_USER）；未安装任何证书生成工具。"

# ---- systemd 单元：从包里的模板渲染，内容不变就不重写 ----
UNIT_TEMPLATE="$PKG_ROOT/systemd/nycdesk-signaling.service.in"
if [ ! -f "$UNIT_TEMPLATE" ]; then
  echo "FAIL: 部署包缺少 systemd 单元模板：$UNIT_TEMPLATE" >&2
  echo "      不要在这里重写一份内联单元——模板是加固项的唯一来源。" >&2
  exit 1
fi
if [ "$PORT" -lt 1024 ]; then
  # 非 root 服务绑定特权端口：只授予绑定能力，不用 root 跑整个进程。
  AMBIENT_CAPS="AmbientCapabilities=CAP_NET_BIND_SERVICE
CapabilityBoundingSet=CAP_NET_BIND_SERVICE"
else
  AMBIENT_CAPS="# 端口 >= 1024：无需绑定特权端口，不授予任何 capability"
fi
# 临时放行参数拼进 ExecStart：常态为空串（不留尾随空格）。
RELAXED_ARGS=""
if [ -n "$PAIR_CODE_TTL_ARG" ]; then
  RELAXED_ARGS="$RELAXED_ARGS -pair-code-ttl $PAIR_CODE_TTL_ARG"
fi
if [ -n "$LOOKUP_FAIL_LIMIT_ARG" ]; then
  RELAXED_ARGS="$RELAXED_ARGS -lookup-fail-limit $LOOKUP_FAIL_LIMIT_ARG"
fi
if [ -n "$RELAXED_ARGS" ]; then
  echo "WARN: 本次安装带临时放行参数：$RELAXED_ARGS（联调专用，用完请重跑安装去掉）"
fi

TMP_DIR="${TMP_DIR:-$(mktemp -d)}"
RENDERED_UNIT="$TMP_DIR/nycdesk-signaling.service"
sed -e "s|@INSTALL_DIR@|$INSTALL_DIR|g" \
    -e "s|@STATE_DIR@|$STATE_DIR|g" \
    -e "s|@BIN_NAME@|$SIGNALING_BIN|g" \
    -e "s|@SIGNALING_PORT@|$PORT|g" \
    -e "s|@HOOK_PORT@|$HOOK_PORT|g" \
    -e "s|@AMBIENT_CAPS@|$AMBIENT_CAPS|g"     -e "s|@RELAXED_ARGS@|$RELAXED_ARGS|g" \
    "$UNIT_TEMPLATE" > "$RENDERED_UNIT"

if [ -f "$UNIT_PATH" ] && cmp -s "$RENDERED_UNIT" "$UNIT_PATH"; then
  echo "systemd 单元无变化：$UNIT_PATH"
else
  install -m 0644 -o root -g root "$RENDERED_UNIT" "$UNIT_PATH"
  CHANGED=1
  echo "已写入 systemd 单元：$UNIT_PATH"
fi

systemctl daemon-reload
systemctl enable "$SERVICE" >/dev/null

if [ "$CHANGED" -eq 1 ]; then
  echo "检测到变更，重启服务。"
  systemctl restart "$SERVICE"
else
  echo "安装内容无变化：保持现有进程（如需强制重启用 systemctl restart $SERVICE）。"
  systemctl start "$SERVICE" 2>/dev/null || true
fi

# 若 UFW 启用则放行（存在即跳过）；云安全组仍需单独放行同一端口。
if command -v ufw >/dev/null 2>&1 && ufw status 2>/dev/null | grep -qi '^Status: active'; then
  if ufw status 2>/dev/null | grep -Eq "^${PORT}/tcp[[:space:]]+ALLOW"; then
    echo "ufw: ${PORT}/tcp 已放行（跳过）"
  else
    ufw allow "${PORT}/tcp" comment 'NYCDesk signaling' >/dev/null
    echo "ufw: 已放行 ${PORT}/tcp"
  fi
fi

# ---- 自检 ----
# hook 只看进程健康，signtool 才真正走 TLS 1.3 + 签发 CA + pin。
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
  rm -f /tmp/nycdesk-health.json
else
  echo "WARN: 未找到 curl，跳过 healthz 断言；下方 signtool ping 仍是硬性门禁"
fi

# 启动日志里必须有本端**签发 CA** 的 pin：这是运维核对「部署的证书」与「客户端下发的 pin」
# 是否同一个对象的唯一入口。服务端（server.go）打印的 tls_pin= 就是 cert.pem 里签发 CA 的
# SPKI 指纹，与客户端钉的值同口径。日志里没有就先把它找出来，别让人去猜。
LOGGED_PIN=""
for _ in 1 2 3 4 5; do
  LOGGED_PIN="$(journalctl -u "$SERVICE" --no-pager -n 200 2>/dev/null \
    | sed -n 's/.*tls_pin=\([0-9a-f]\{64\}\).*/\1/p' | tail -n 1 || true)"
  [ -n "$LOGGED_PIN" ] && break
  sleep 1
done
if [ "$LOGGED_PIN" != "$PIN" ]; then
  echo "FAIL: 启动日志里的签发 CA pin（${LOGGED_PIN:-缺失}）与证书推导值（$PIN）不一致" >&2
  systemctl status "$SERVICE" --no-pager >&2 || true
  exit 1
fi
echo "启动日志 pin 核对通过: $LOGGED_PIN"

# 自检的 TLS 部分：用服务端同一个脚本自己的 CA 与 pin 做一次真实握手。
# signtool 的退出码 3 = 被安全策略拒（pin/链），1 = 连不上；两者要分开报。
SERVER_NAME="$(openssl x509 -in "$(native_path "$INSTALL_DIR/tls/server.pem")" -noout \
  -ext subjectAltName 2>/dev/null | sed -n 's/.*DNS:\([^,[:space:]]*\).*/\1/p' | head -n 1 || true)"
[ -n "$SERVER_NAME" ] || SERVER_NAME="$DOMAIN"
set +e
"$INSTALL_DIR/bin/signtool" ping \
  -addr "127.0.0.1:$PORT" \
  -tls-ca "$INSTALL_DIR/tls/ca.pem" \
  -tls-pin "$PIN" \
  -tls-server-name "$SERVER_NAME" >/dev/null 2>"$TMP_DIR/ping.err"
PING_RC=$?
set -e
if [ "$PING_RC" -eq 3 ]; then
  echo "FAIL: signtool 被 TLS 策略拒绝（pin/链不匹配）；详情：" >&2
  cat "$TMP_DIR/ping.err" >&2
  exit 3
elif [ "$PING_RC" -ne 0 ]; then
  echo "FAIL: signtool ping 失败（退出码 $PING_RC）；详情：" >&2
  cat "$TMP_DIR/ping.err" >&2
  exit 1
fi
echo "signtool ping 通过（TLS 1.3 + 签发 CA 校验 + pin）"

NOT_AFTER="$(openssl x509 -in "$(native_path "$INSTALL_DIR/tls/server.pem")" -noout -enddate | cut -d= -f2)"

echo
echo "安装完成。"
echo "  服务: systemctl status $SERVICE"
echo "  日志: journalctl -u $SERVICE -f"
echo "  端口: TCP $PORT（同时需在云安全组放行）"
echo "  SAN:  DNS:$DOMAIN $( [ -n "$ELASTIC_IP" ] && printf 'IP:%s ' "$ELASTIC_IP" )IP:127.0.0.1 DNS:localhost"
echo "  证书到期: $NOT_AFTER"
echo "  签发 CA pin: $PIN   （客户端 pins；续期换叶子时它不变）"
echo "  叶子 pin:    $LEAF_PIN   （切换期旧客户端钉的值；可直接 grep server-leaf.pin 核对）"
echo "  健康检查: $INSTALL_DIR/bin/healthcheck.sh"
echo "  客户端 endpoint.json 的下发内容（host/port/pins 三者一起换，别只改一半）:"
echo "    { \"schema\": 1, \"version\": $(date -u +%Y%m%d), \"endpoints\": ["
echo "        { \"host\": \"$DOMAIN\", \"port\": $PORT, \"pins\": [\"$PIN\"] } ],"
echo "      \"valid_from\": \"$(date -u +%Y-%m-%dT%H:%M:%SZ)\","
echo "      \"valid_until\": \"$(date -u -d '+90 days' +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || date -u +%Y-%m-%dT%H:%M:%SZ)\" }"
