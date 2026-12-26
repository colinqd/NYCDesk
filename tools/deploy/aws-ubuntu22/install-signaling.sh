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
# 安全口径（不变）：TLS 1.3 优先 / Win10 回退 1.2（强套件）+ 私有 PKI + SPKI pin，
# 明文入口不存在（-require-tls）。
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

# 生效配置校验（模板里有 ≠ 线上跑的是那条：drop-in 用「ExecStart= 空值 + 整行重写」
# 会把模板里的参数整条顶掉）。装完必须问 systemd 本身，不能 grep 模板。
if [ -f "$SCRIPT_DIR/unit-effective.sh" ]; then
  # shellcheck source=unit-effective.sh
  . "$SCRIPT_DIR/unit-effective.sh"
fi
# 终端二维码渲染器（纯标准库 python3，随部署包一起分发）。找不到 python 时只是不打图，
# 连接串照样打印——不能让「装完没有码」和「装失败」看起来一样。
QR_HELPER="$SCRIPT_DIR/connect-qr.py"

# openssl 是原生 PE 程序（Linux 上没有 cygpath，原样返回）：不转换的话它会把
# /c/... 当成「当前盘符下的 c\...」，读不到文件却仍然输出一个 SHA-256(空输入)——
# 那串 hex 长得完全正常，装完的自检就会变成假绿。转换函数在 tools/lib/native_path.sh，
# 部署包里随包带一份（build-deploy.sh 复制为 native_path.sh）。
if [ -f "$SCRIPT_DIR/native_path.sh" ]; then
  # shellcheck source=native_path.sh
  . "$SCRIPT_DIR/native_path.sh"
else
  # shellcheck source=../../../lib/native_path.sh
  . "$SCRIPT_DIR/../../../tools/lib/native_path.sh"
fi

# ---- 连接串与二维码（装完要发给客户端的东西） ----
# 只有两样：
#   * 服务器串 host:port —— 客户端的服务器地址，也是二维码的内容；
#   * 连接串 <配对码>@host:port —— 客户端一次粘贴就能连（码由被控端自己设，见 docs §12）。
# 为什么二维码只编码服务器串、不编码带码的整串：配对码随时可改，而二维码会印进交付文档、
# 贴到墙上、截进聊天记录；带码的图一改码就作废，host:port 在部署生命周期内不变。
# 为什么必须给二维码：自建场景下客户端要手打的正是 host:port，手打错一位的表现是「连不上」，
# 与证书、pin、防火墙问题长得一模一样。

# 找一个**真能跑**的 python3：Windows 的 App Execution Alias 里也放着叫 python3 的存根，
# `command -v` 找得到、执行时直接退出 9009，只看是否存在会挑中它。
qr_python() {
  local cand
  for cand in python3 python; do
    command -v "$cand" >/dev/null 2>&1 || continue
    if "$cand" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 6) else 1)' >/dev/null 2>&1; then
      printf '%s' "$cand"
      return 0
    fi
  done
  return 1
}

render_qr() {
  local text="$1" py
  if [ ! -f "$QR_HELPER" ]; then
    echo "  （跳过二维码：部署包里没有 $(basename "$QR_HELPER")）" >&2
    return 0
  fi
  if ! py="$(qr_python)"; then
    echo "  （跳过二维码：找不到能跑的 python3；连接串照上，客户端手输即可）" >&2
    return 0
  fi
  # python 崩了也只打警告：二维码是交付便利，不是安装门禁。
  # 路径要先转原生形式：Windows 的 python 是原生 PE 程序，`/c/...` 会被它当成本地盘符下的
  # `c\...`，报 "can't open file"——与 openssl、go 是同一类坑（见 native_path）。
  "$py" "$(native_path "$QR_HELPER")" --text "$text" 2>/dev/null || echo "  （二维码渲染失败；连接串照上）" >&2
  return 0
}

print_connect() {
  local host="$1" port="$2" source="$3"
  local server="$host:$port"
  echo
  echo "== 发这个给客户端 =="
  echo "  服务器串:  $server     （$source）"
  echo "             客户端粘这一条就够；二维码内容是同一个串。"
  echo "  连接串:    <配对码>@$server"
  echo "             例：A1B2C3D4@$server —— 把 A1B2C3D4 换成被控端上设的那个码。"
  echo
  echo "  二维码（内容 = $server）："
  render_qr "$server" | sed 's/^/    /'
  echo
  echo "  客户端怎么用、为什么自建不需要 pin：docs/signaling-deploy-runbook.md §13"
}

# 从证书里取「客户端会用的那个名字」：第一张 DNS SAN（去掉 localhost/回环）；
# 没有 DNS SAN（只签了 IP）时退回第一个非回环 IP SAN。既不是手写，也不从命令行参数猜。
cert_host() {
  local cert="$1" sans first_dns first_ip
  sans="$(openssl x509 -in "$(native_path "$cert")" -noout -ext subjectAltName 2>/dev/null \
    | tr ',' '\n' | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' || true)"
  first_dns="$(printf '%s\n' "$sans" | sed -n 's/^DNS://p' | grep -vE '^(localhost|127\.0\.0\.1)$' | head -n 1 || true)"
  first_ip="$(printf '%s\n' "$sans" | sed -n 's/^IP Address://p' | grep -vE '^(127\.0\.0\.1|::1)$' | head -n 1 || true)"
  if [ -n "$first_dns" ]; then printf '%s' "$first_dns"; return 0; fi
  printf '%s' "$first_ip"
}

# 证书 SAN 里没有这个主机名时提示一句：客户端用它连接，名字对不上就是握手期的主机名不匹配。
warn_if_host_not_in_cert() {
  local host="$1" cert="$2"
  [ -s "$cert" ] || return 0
  if ! openssl x509 -in "$(native_path "$cert")" -noout -ext subjectAltName 2>/dev/null \
      | grep -Eq "(DNS:|IP Address:)${host//./\\.}([,[:space:]]|$)"; then
    echo "WARN: 证书 SAN 里没有 '$host'；客户端用这个名字连会报主机名不匹配。" >&2
    echo "      要么让客户端连证书里的名字，要么用 --hosts 含 '$host' 重签证书。" >&2
  fi
}

usage() {
  cat >&2 <<'USAGE'
用法:
  sudo bash install-signaling.sh <域名或IP> [端口=8443] [公网IP] [选项]
  sudo bash install-signaling.sh --uninstall [--purge-user]
  sudo bash install-signaling.sh --print-connect [--unit <path>] [--cert <path>]

选项:
  --production          历史兼容开关（现在只有生产模式，给不给都一样）
  --cert <path>         生产模式必填：**叶子 + 签发 CA** 的 PEM（顺序：叶子在前）
  --key  <path>         生产模式必填：私钥 PEM
  --ca   <path>         生产模式可选：签发这张叶子的 CA PEM（不给则从 --cert 的第二张证书取；
                        两种来源都会被校验"确实签发了这张叶子"，对不上就拒绝安装）
  --arch amd64|arm64    选择二进制架构（默认按 uname -m 探测）
  --uninstall           停止并移除服务与安装目录（保留 nycdesk 用户与证书副本？不保留：见下方说明）
  --purge-user          配合 --uninstall：连 nycdesk 用户一起删（确认没有其它 nycdesk 服务再用它）
  --lookup-fail-limit <n>     临时放行：单来源失败次数上限（0 = 关闭限流；默认 10）。
                              仅限联调/现场排障，同上。
  --relay-addr <host>         打开中继：这是**下发给会话两端去拨**的地址（NYCD-145），
                              经 8443 入口部署时给公网入口（如 100.27.204.28），
                              **不是** relay 单元的 -listen（那是 127.0.0.1:9444）。
  --relay-port <port>         下发地址的端口：经入口部署时是入口端口 8443。与 --relay-addr
                              必须成对给出；不给 = 不启用中继，单元与旧部署逐字节相同。
  --relay-secret-env <NAME>   中继密钥的环境变量名（默认 NYCDESK_RELAY_SECRET）。密钥值本身
                              只在 EnvironmentFile 里，不进命令行、不进单元。
  --relay-secret-file <path>  要装成 EnvironmentFile 的密钥文件（默认 /etc/nycdesk/relay.secret，
                              与 relay 单元 LoadCredential 的来源同一份）。
  --print-connect       只重新打印当前部署的连接串与二维码（不改系统）。端口取自单元的
                        -listen，主机名取自证书 SAN —— 都是实际配置，不是手写。
                        读 /opt/nycdesk/signaling/tls/server.pem 需要 root，故用 sudo 跑。
  --unit <path>         配合 --print-connect：从这份 systemd 单元读监听端口
                        （默认 /etc/systemd/system/nycdesk-signaling.service）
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
PRINT_CONNECT=0
UNIT_ARG=""
ARCH=""
LOOKUP_FAIL_LIMIT_ARG=""
RELAY_ADDR=""
RELAY_PORT=""
RELAY_SECRET_ENV="NYCDESK_RELAY_SECRET"
RELAY_SECRET_FILE="/etc/nycdesk/relay.secret"
POSITIONAL=()

while [ "$#" -gt 0 ]; do
  case "$1" in
    --production) shift ;;
    --print-connect) PRINT_CONNECT=1; shift ;;
    --unit) UNIT_ARG="${2:?--unit 需要一个路径}"; shift 2 ;;
    --cert) CERT_SRC="${2:?--cert 需要一个路径}"; shift 2 ;;
    --key) KEY_SRC="${2:?--key 需要一个路径}"; shift 2 ;;
    --ca) CA_SRC="${2:?--ca 需要一个路径}"; shift 2 ;;
    --arch) ARCH="${2:?--arch 需要 amd64 或 arm64}"; shift 2 ;;
    --lookup-fail-limit)
      LOOKUP_FAIL_LIMIT_ARG="${2:?--lookup-fail-limit 需要次数（0 = 关闭限流）}"
      if ! printf '%s' "$LOOKUP_FAIL_LIMIT_ARG" | grep -Eq '^[0-9]+$'; then
        echo "FAIL: --lookup-fail-limit 只接受非负整数，收到：$LOOKUP_FAIL_LIMIT_ARG" >&2
        exit 2
      fi
      shift 2 ;;
    --relay-addr) RELAY_ADDR="${2:?--relay-addr 需要主机名或 IP}"; shift 2 ;;
    --relay-port)
      RELAY_PORT="${2:?--relay-port 需要端口}"
      if ! printf '%s' "$RELAY_PORT" | grep -Eq '^[0-9]+$' || [ "$RELAY_PORT" -lt 1 ] || [ "$RELAY_PORT" -gt 65535 ]; then
        echo "FAIL: --relay-port 只接受 1-65535，收到：$RELAY_PORT" >&2
        exit 2
      fi
      shift 2 ;;
    --relay-secret-env) RELAY_SECRET_ENV="${2:?--relay-secret-env 需要变量名}"; shift 2 ;;
    --relay-secret-file) RELAY_SECRET_FILE="${2:?--relay-secret-file 需要路径}"; shift 2 ;;
    --uninstall) UNINSTALL=1; shift ;;
    --purge-user) PURGE_USER=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h|--help) usage; exit 0 ;;
    --*) echo "FAIL: 未知选项 $1" >&2; usage; exit 2 ;;
    *) POSITIONAL+=("$1"); shift ;;
  esac
done

# 中继参数会经 sed 模板替换拼进 systemd 单元：地址/变量名必须是受控字符集，
# 否则含 | & 换行 空格的输入会破坏 unit 内容或注入额外指令。
valid_relay_addr() {
  local addr="$1"
  [ -n "$addr" ] || return 1
  if printf '%s' "$addr" | grep -Eq '^[0-9A-Fa-f:]+$' && [[ "$addr" == *:* ]]; then
    return 0
  fi
  if printf '%s' "$addr" | grep -Eq '^([0-9]{1,3}\.){3}[0-9]{1,3}$'; then
    return 0
  fi
  printf '%s' "$addr" | grep -Eq '^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?)*$'
}
if [ -n "$RELAY_ADDR" ]; then
  case "$RELAY_ADDR" in
    *$'\n'*|*$'\r'*) echo "FAIL: --relay-addr 不能含换行" >&2; exit 2 ;;
  esac
  if ! valid_relay_addr "$RELAY_ADDR"; then
    echo "FAIL: --relay-addr 只接受主机名或 IP（收到：'$RELAY_ADDR'）" >&2
    exit 2
  fi
fi
case "$RELAY_SECRET_ENV" in
  *$'\n'*|*$'\r'*) echo "FAIL: --relay-secret-env 不能含换行" >&2; exit 2 ;;
esac
if ! printf '%s' "$RELAY_SECRET_ENV" | grep -Eq '^[A-Za-z_][A-Za-z0-9_]*$'; then
  echo "FAIL: --relay-secret-env 只接受环境变量名（[A-Za-z_][A-Za-z0-9_]*，收到：'$RELAY_SECRET_ENV'）" >&2
  exit 2
fi

# ---- --print-connect：只读地重新打印连接串与二维码 ----
# 取值来源固定在**实际配置**上：端口 = 单元 ExecStart 里的 -listen 端口，主机名 = 证书 SAN。
# 不接受位置参数里的地址，是因为运维常常记错当时装的是哪个名字；以配置为准才不会打印出
# 一条「看着合理、客户端连不上」的串。
if [ "$PRINT_CONNECT" -eq 1 ]; then
  if [ "${#POSITIONAL[@]}" -ne 0 ]; then
    echo "FAIL: --print-connect 不接受位置参数（收到 ${POSITIONAL[*]}）：主机名与端口都从实际配置读" >&2
    exit 2
  fi
  CONNECT_UNIT="${UNIT_ARG:-$UNIT_PATH}"
  CONNECT_CERT="${CERT_SRC:-$INSTALL_DIR/tls/server.pem}"
  if [ ! -f "$CONNECT_UNIT" ]; then
    echo "FAIL: 找不到单元文件 $CONNECT_UNIT（这台机器上还没装？装完才有可打印的连接串）" >&2
    exit 1
  fi
  if [ ! -s "$CONNECT_CERT" ]; then
    echo "FAIL: 读不到证书 $CONNECT_CERT（非 root 读不了 0600 的 server.pem，请用 sudo 运行；" >&2
    echo "      或用 --cert 显式指定一份可读的叶子证书）" >&2
    exit 1
  fi
  command -v openssl >/dev/null 2>&1 || { echo "FAIL: --print-connect 需要 openssl（读证书 SAN）" >&2; exit 1; }

  # 取 -listen 后面的**一个 token**再剥端口：不用字符类去描述地址形状，
  # 因为 `[::1]:8443` 这种 IPv6 写法一写字符类就会漏字（第一次实现就漏成了 "0"）。
  LISTEN_ADDR="$(sed -n 's/.*-listen[[:space:]][[:space:]]*\([^[:space:]]*\).*/\1/p' "$CONNECT_UNIT" | tail -n 1)"
  if [ -z "$LISTEN_ADDR" ]; then
    echo "FAIL: $CONNECT_UNIT 的 ExecStart 里没有 -listen，无法确定端口（不要在这里猜默认值）" >&2
    exit 1
  fi
  CONNECT_PORT="${LISTEN_ADDR##*:}"
  case "$CONNECT_PORT" in
    ''|*[!0-9]*) echo "FAIL: 单元里的监听地址 '$LISTEN_ADDR' 解析不出端口" >&2; exit 1 ;;
  esac
  CONNECT_HOST="$(cert_host "$CONNECT_CERT")"
  if [ -z "$CONNECT_HOST" ]; then
    echo "FAIL: 证书 $CONNECT_CERT 里没有任何非回环 SAN，无法确定客户端该连哪个名字" >&2
    exit 1
  fi
  echo "== 当前部署（读自实际配置）=="
  echo "  单元:      $CONNECT_UNIT"
  echo "  监听:      $LISTEN_ADDR   -> 端口 $CONNECT_PORT"
  echo "  证书:      $CONNECT_CERT"
  echo "  SAN:       $(openssl x509 -in "$(native_path "$CONNECT_CERT")" -noout -ext subjectAltName 2>/dev/null | tail -n 1 | sed 's/^[[:space:]]*//')"
  # 端口只绑回环时（前置代理/中继形态），这个串**不能直接发给客户端**：
  # 客户端要连的是代理的对外地址。这里不猜代理地址，而是把这件事写进输出的那一行里。
  CONNECT_NOTE="主机名取自证书 SAN，端口取自单元的 -listen"
  case "$LISTEN_ADDR" in
    127.*|localhost*|\[::1\]*)
      CONNECT_NOTE="前置代理形态：端口只监听回环，客户端要连代理的对外地址，不是这个端口"
      echo "  注意:      单元只监听 $LISTEN_ADDR；下面的串只描述信令端口本身。" >&2 ;;
  esac
  print_connect "$CONNECT_HOST" "$CONNECT_PORT" "$CONNECT_NOTE"
  exit 0
fi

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
  # dry-run 也照样打印连接串与二维码：装箱前就能核对「发给客户端的东西」长什么样，
  # 而不是等装完在服务器上第一次看见它。
  warn_if_host_not_in_cert "$DOMAIN" "$CERT_SRC"
  print_connect "$DOMAIN" "$PORT" "dry-run：按本次参数与证书预览"
  echo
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

# 自升级工具与它的验签公钥。工具以 root 跑（要替换二进制、重启单元），所以属主 root、
# 不属 nycdesk：一个能改自己二进制的服务用户等于把提权路径留在那里。
UPGRADE_SRC="$PKG_ROOT/bin/nycdesk-upgrade-linux-$ARCH"
if [ -f "$UPGRADE_SRC" ]; then
  install_if_changed "$UPGRADE_SRC" "$INSTALL_DIR/bin/nycdesk-upgrade" 0755 "root:root"
else
  echo "注意: 部署包里没有 nycdesk-upgrade（--arch $ARCH）；自升级不可用，仍然可以手工重装。"
fi
install -d -m 0755 -o root -g root "$INSTALL_DIR/pki"
# 升级发布目录：信令进程以 nycdesk 读它（单元里的 -upgrade-dir）。发布是"把文件丢进来"，
# 所以这里只建目录、不清理已有内容 —— 覆盖一次发布目录等于让所有服务器收到旧清单。
install -d -m 0750 -o root -g "$SVC_USER" /var/lib/nycdesk/upgrade
for f in upgrade-pub.pem manifest-pub.pem; do
  if [ -f "$PKG_ROOT/pki/$f" ]; then
    install_if_changed "$PKG_ROOT/pki/$f" "$INSTALL_DIR/pki/$f" 0644 "root:$SVC_USER"
  fi
done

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
if [ -n "$LOOKUP_FAIL_LIMIT_ARG" ]; then
  RELAXED_ARGS="$RELAXED_ARGS -lookup-fail-limit $LOOKUP_FAIL_LIMIT_ARG"
  echo "WARN: 本次安装带临时放行参数：$RELAXED_ARGS（联调专用，用完请重跑安装去掉）"
fi

# 中继（NYCD-145）：两个参数成对给出才启用；常态为空串，渲染出的单元与旧部署逐字节相同。
# 密钥不写进单元也不进命令行：单元里只放 EnvironmentFile 的路径与变量名，值在 0600 文件里。
RELAY_ARGS=""
RELAY_ENV=""
if [ -n "$RELAY_ADDR" ] || [ -n "$RELAY_PORT" ]; then
  if [ -z "$RELAY_ADDR" ] || [ -z "$RELAY_PORT" ]; then
    echo "FAIL: --relay-addr 与 --relay-port 必须成对给出（收到 addr='$RELAY_ADDR' port='$RELAY_PORT'）" >&2
    exit 2
  fi
  if [ ! -s "$RELAY_SECRET_FILE" ]; then
    echo "FAIL: 读不到中继密钥 $RELAY_SECRET_FILE（先按 docs/ingress.md 3.4 生成一次；" >&2
    echo "      中继与信令必须用同一份密钥，两份就是两把密钥，客户端拿到票后中继回 ERR bad_token）" >&2
    exit 1
  fi
  RELAY_ARGS=" -relay-addr $RELAY_ADDR -relay-port $RELAY_PORT -relay-secret-env $RELAY_SECRET_ENV"
  # EnvironmentFile 里是 KEY=VALUE 纯文本：权限 0640 root:nycdesk，属主 root 才不会被服务自身改写。
  RELAY_ENV_FILE="$INSTALL_DIR/relay.env"
  write_if_changed "$(printf '%s=%s\n' "$RELAY_SECRET_ENV" "$(tr -d '\n' < "$RELAY_SECRET_FILE")")" "$RELAY_ENV_FILE"
  chown root:"$SVC_USER" "$RELAY_ENV_FILE"
  chmod 0640 "$RELAY_ENV_FILE"
  RELAY_ENV="EnvironmentFile=-$RELAY_ENV_FILE"
  echo "已启用中继：-relay-addr $RELAY_ADDR -relay-port $RELAY_PORT（密钥经 $RELAY_ENV_FILE）"
fi

TMP_DIR="${TMP_DIR:-$(mktemp -d)}"
RENDERED_UNIT="$TMP_DIR/nycdesk-signaling.service"
sed -e "s|@INSTALL_DIR@|$INSTALL_DIR|g" \
    -e "s|@STATE_DIR@|$STATE_DIR|g" \
    -e "s|@BIN_NAME@|$SIGNALING_BIN|g" \
    -e "s|@SIGNALING_PORT@|$PORT|g" \
    -e "s|@HOOK_PORT@|$HOOK_PORT|g" \
    -e "s|@AMBIENT_CAPS@|$AMBIENT_CAPS|g" \
    -e "s|@RELAXED_ARGS@|$RELAXED_ARGS|g" \
    -e "s|@RELAY_ARGS@|$RELAY_ARGS|g" \
    -e "s|@RELAY_ENV@|$RELAY_ENV|g" \
    "$UNIT_TEMPLATE" > "$RENDERED_UNIT"

if [ -f "$UNIT_PATH" ] && cmp -s "$RENDERED_UNIT" "$UNIT_PATH"; then
  echo "systemd 单元无变化：$UNIT_PATH"
else
  install -m 0644 -o root -g root "$RENDERED_UNIT" "$UNIT_PATH"
  CHANGED=1
  echo "已写入 systemd 单元：$UNIT_PATH"
fi

systemctl daemon-reload

# ---- 生效配置校验：模板里有 ≠ 线上有 ----
# 本站点实测过：relay.conf / override.conf 用「ExecStart=（空值）+ 整行重写」覆盖启动参数，
# 模板里那条带 -upgrade-dir 的 ExecStart 被整条顶掉 —— 安装"成功"、重启"成功"，而
# /upgrade/ 是 404。所以这里读 systemctl show，缺参数就中止（此时服务还没重启，旧进程仍在跑）。
if declare -F require_unit_args >/dev/null 2>&1; then
  if ! require_unit_args "$SERVICE" "$UNIT_PATH" "-upgrade-dir /var/lib/nycdesk/upgrade"; then
    echo "FAIL: 生效配置缺 -upgrade-dir，已中止安装（未重启服务）。" >&2
    echo "      把 -upgrade-dir /var/lib/nycdesk/upgrade 加进你那条 drop-in 的 ExecStart 行后重跑本脚本。" >&2
    exit 1
  fi
  if [ -n "$RELAY_ARGS" ]; then
    if ! require_unit_args "$SERVICE" "$UNIT_PATH" "-relay-addr" "-relay-port"; then
      echo "FAIL: 本次安装要启用中继，但生效的 ExecStart 里没有中继参数，已中止安装（未重启服务）。" >&2
      exit 1
    fi
  fi
else
  echo "WARN: 部署包缺少 unit-effective.sh，跳过生效配置校验（-upgrade-dir 是否生效未确认）" >&2
fi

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
  HEALTH_FILE="$TMP_DIR/health.json"
  for _ in 1 2 3 4 5; do
    if curl -fsS "http://127.0.0.1:${HOOK_PORT}/healthz" >"$HEALTH_FILE" 2>/dev/null; then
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
  echo "healthz: $(cat "$HEALTH_FILE")"
  rm -f "$HEALTH_FILE"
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
warn_if_host_not_in_cert "$DOMAIN" "$INSTALL_DIR/tls/server.pem"
print_connect "$DOMAIN" "$PORT" "host 取自本次安装的主机名，port 取自单元的 -listen"
echo
echo "  随时可重新打印这两条串与二维码: sudo bash $0 --print-connect"
echo "  客户端 endpoint.json 的下发内容（host/port/pins 三者一起换，别只改一半）:"
echo "    { \"schema\": 1, \"version\": $(date -u +%Y%m%d), \"endpoints\": ["
echo "        { \"host\": \"$DOMAIN\", \"port\": $PORT, \"pins\": [\"$PIN\"] } ],"
echo "      \"valid_from\": \"$(date -u +%Y-%m-%dT%H:%M:%SZ)\","
echo "      \"valid_until\": \"$(date -u -d '+90 days' +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || date -u +%Y-%m-%dT%H:%M:%SZ)\" }"
