#!/usr/bin/env bash
# NYCDesk 被控端（Linux）安装/升级/卸载脚本 —— 幂等，可反复执行。
#
# 它做四件事，每件都可在 --dry-run 下先看：
#   1. 装二进制到 /usr/local/bin（或 --bin 指定的位置）；
#   2. 生成/复用一个**稳定的**会话身份（PKCS#12）：进程内自签身份每次重启都会换，
#      主控端钉的 pin 就失效了 —— 长驻/开机自启必须有一份落盘的部署身份；
#   3. 渲染 systemd 单元（用户级优先）并 enable --now；
#   4. 打印会话 pin，交给主控端配置。
#
# 注入授权默认**关**：不加 --allow-input 时被控端只传画面。授权是一个显式动作。
#
# 认证必须显式选一种：--require-code <6 位数字>（写进 0600 环境文件，unit 里只有变量名），
# 或 --allow-unauthenticated（明确不认证，仅限回环自测）。两个都不给直接拒绝安装。
#
# 用法：
#   sudo ./install.sh --system --listen 127.0.0.1:7800 --require-code 310002 --allow-input
#   ./install.sh --user --listen 127.0.0.1:7800 --require-code 310002   # 默认用户级
#   ./install.sh --user --listen 127.0.0.1:7800 --require-code -        # 从 stdin 读码
#   ./install.sh --user --listen 127.0.0.1:7800 --require-code 310002 --dry-run
#   ./install.sh --user --listen 127.0.0.1:7800 --allow-unauthenticated --dry-run
#   ./install.sh --print-pin                             # 只打印当前会话身份 pin
#   ./install.sh --uninstall                             # 停服务并删除单元（保留身份与二进制）

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODE="user"            # user | system
BIN=""
LISTEN="127.0.0.1:7800"
ALLOW_INPUT=0
ALLOW_UNAUTHENTICATED=0
REQUIRE_CODE=""
DISPLAY_VALUE="${DISPLAY:-:0}"
SERVICE_USER="nycdesk"
SERVICE_USER_EXPLICIT=0
SERVICE_GROUP=""
SERVICE_HOME=""
DRY_RUN=0
DO_UNINSTALL=0
PRINT_PIN=0
UNIT_NAME="nycdesk-host"
AUTH_ENV_NAME="NYCDESK_HOST_REQUIRE_CODE"

usage() {
  sed -n '2,/^[^#]/p' "${BASH_SOURCE[0]}" | sed '$d' | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --user) MODE="user"; shift ;;
    --system) MODE="system"; shift ;;
    --bin) BIN="${2:?--bin 需要路径}"; shift 2 ;;
    --listen) LISTEN="${2:?--listen 需要 addr:port}"; shift 2 ;;
    --display) DISPLAY_VALUE="${2:?--display 需要 :N}"; shift 2 ;;
    --service-user) SERVICE_USER="${2:?}"; SERVICE_USER_EXPLICIT=1; shift 2 ;;
    --allow-input) ALLOW_INPUT=1; shift ;;
    --allow-unauthenticated) ALLOW_UNAUTHENTICATED=1; shift ;;
    --require-code) REQUIRE_CODE="${2:?--require-code 需要 6 位数字}"; shift 2 ;;
    --dry-run) DRY_RUN=1; shift ;;
    --uninstall) DO_UNINSTALL=1; shift ;;
    --print-pin) PRINT_PIN=1; shift ;;
    -h|--help) usage 0 ;;
    *) echo "未知参数：$1（--help 看用法）" >&2; exit 2 ;;
  esac
done

if [[ "${MODE}" == "system" && "$(id -u)" -ne 0 ]]; then
  echo "系统级安装需要 root：sudo $0 --system ..." >&2
  exit 2
fi

# 路径按模式分：用户级把状态放在 ~/.local/state，系统级放 /var/lib。
if [[ "${MODE}" == "user" ]]; then
  STATE_DIR="${XDG_STATE_HOME:-${HOME}/.local/state}/nycdesk"
  UNIT_DIR="${XDG_CONFIG_HOME:-${HOME}/.config}/systemd/user"
  UNIT_TEMPLATE="${HERE}/nycdesk-host-user.service.in"
else
  STATE_DIR="/var/lib/nycdesk"
  UNIT_DIR="/etc/systemd/system"
  UNIT_TEMPLATE="${HERE}/nycdesk-host.service.in"
fi
UNIT_PATH="${UNIT_DIR}/${UNIT_NAME}.service"
DROPIN_DIR="${UNIT_DIR}/${UNIT_NAME}.service.d"
PFX_PATH="${STATE_DIR}/session.pfx"
AUTH_ENV_PATH="${STATE_DIR}/host-auth.env"
PFX_PASSWORD=""   # 空口令 + 0600 文件权限：与 Windows 侧的 --tls-cert-password 默认同口径
if [[ -z "${BIN}" ]]; then
  BIN="/usr/local/bin/nycdesk_host"
fi

systemctl_cmd() {
  if [[ "${MODE}" == "user" ]]; then
    systemctl --user "$@"
  else
    systemctl "$@"
  fi
}

run() {
  if [[ "${DRY_RUN}" -eq 1 ]]; then
    echo "  [dry-run] $*"
    return 0
  fi
  "$@"
}

pin_of_pfx() {
  # SPKI = 公钥 DER；pin = SHA-256(SPKI)。与宿主日志里的 spki_pin= 同口径。
  openssl pkcs12 -in "${PFX_PATH}" -passin "pass:${PFX_PASSWORD}" -nokeys -clcerts 2>/dev/null \
    | openssl x509 -pubkey -noout 2>/dev/null \
    | openssl pkey -pubin -outform der 2>/dev/null \
    | openssl dgst -sha256 -r 2>/dev/null | awk '{print $1}'
}

if [[ "${PRINT_PIN}" -eq 1 ]]; then
  if [[ ! -f "${PFX_PATH}" ]]; then
    echo "会话身份不存在：${PFX_PATH}（先跑一次安装）" >&2
    exit 1
  fi
  pin_of_pfx
  exit 0
fi

if [[ "${DO_UNINSTALL}" -eq 1 ]]; then
  echo "== 停止并卸载 ${UNIT_NAME}（${MODE}）"
  systemctl_cmd disable --now "${UNIT_NAME}" 2>/dev/null || true
  run rm -f "${UNIT_PATH}"
  run rm -rf "${DROPIN_DIR}"
  run systemctl_cmd daemon-reload
  echo "== 已卸载。保留：${BIN}、${STATE_DIR}（身份与 pin 不变，重装后主控端不需要重新配对）"
  exit 0
fi

# 运行时输入：--require-code - 从 stdin 读一行，避免码出现在安装命令自己的 argv 里。
if [[ "${REQUIRE_CODE}" == "-" ]]; then
  if ! IFS= read -r REQUIRE_CODE; then
    REQUIRE_CODE=""
  fi
  REQUIRE_CODE="${REQUIRE_CODE%$'\r'}"
  if [[ -z "${REQUIRE_CODE}" ]]; then
    echo "--require-code - 没有从 stdin 读到配对码。" >&2
    exit 2
  fi
fi

# 命令行只有一处来源：单元文件与 drop-in 都渲染这一串。两份各写一遍必然漂移
# （实测踩过：单元里带 `--tls-cert-password` 而口令为空时，systemd 把后面的选项当成它的值，
#  宿主报参数错、单元 status=2 反复重启）。
#
# 认证（2026-12-01，NYCD-82）：空码不再等于"跳过认证"；2026-12-23（NYCD-358）起
# 默认 fail-closed：没给 --require-code 就必须显式 --allow-unauthenticated，
# 不再由安装脚本替人选"不认证"。配对码本身不进 unit/drop-in（默认 0644）：
# 写入 0600 的 EnvironmentFile，单元只引用变量名。
if [[ -n "${REQUIRE_CODE}" && "${ALLOW_UNAUTHENTICATED}" -eq 1 ]]; then
  echo "--require-code 与 --allow-unauthenticated 只能二选一。" >&2
  exit 2
fi
if [[ -z "${REQUIRE_CODE}" && "${ALLOW_UNAUTHENTICATED}" -eq 0 ]]; then
  echo "拒绝安装：必须选一种认证方式。" >&2
  echo "  要认证：加 --require-code <6 位数字>（主控端连接时用同一个码；- 表示从 stdin 读一行）。" >&2
  echo "  明确不认证：加 --allow-unauthenticated（仅限回环自测；任何能连上 ${LISTEN} 的客户端都能看画面并操作）。" >&2
  exit 2
fi
if [[ -n "${REQUIRE_CODE}" && ! "${REQUIRE_CODE}" =~ ^[0-9]{6}$ ]]; then
  # 不回显收到的值：安装命令的日志/终端可能被收集。
  echo "--require-code 必须是 6 位数字（当前长度 ${#REQUIRE_CODE}）；已拒绝。" >&2
  exit 2
fi

AUTH_ENV_LINE=""
if [[ -n "${REQUIRE_CODE}" ]]; then
  # 宿主目前只收命令行 --require-code；systemd 在 ExecStart 里把 ${...} 作为单个参数展开，
  # 明文因此不出现在 unit/drop-in 文件里（宿主 argv 仍可见，见 docs/linux-host.md §4）。
  AUTH_ARGS="--require-code \${${AUTH_ENV_NAME}}"
  AUTH_ENV_LINE="EnvironmentFile=${AUTH_ENV_PATH}"
else
  AUTH_ARGS="--allow-unauthenticated"
  echo "警告：本单元**不认证**（--allow-unauthenticated）。任何能连上 ${LISTEN} 的客户端都能看到画面并操作这台机器。" >&2
  echo "      仅限回环自测使用；要认证请改用 --require-code <6 位数字>。" >&2
fi
EXEC_ARGS="--serve --listen ${LISTEN} --tls-cert-pfx ${PFX_PATH} ${AUTH_ARGS}"
if [[ -n "${PFX_PASSWORD}" ]]; then
  EXEC_ARGS+=" --tls-cert-password ${PFX_PASSWORD}"
fi
if [[ "${ALLOW_INPUT}" -eq 1 ]]; then
  EXEC_ARGS+=" --allow-input"
fi

echo "== NYCDesk 被控端安装（模式=${MODE}）"
echo "   二进制   ${BIN}"
echo "   监听     ${LISTEN}"
echo "   状态目录 ${STATE_DIR}"
echo "   会话身份 ${PFX_PATH}"
echo "   注入授权 $([[ ${ALLOW_INPUT} -eq 1 ]] && echo 允许 || echo '关闭（默认）')"

# 1) 二进制
if [[ ! -x "${BIN}" ]]; then
  echo "!! 找不到可执行的宿主：${BIN}" >&2
  echo "   先构建：cmake -S native/host -B build/linux_host -G Ninja && cmake --build build/linux_host" >&2
  echo "   再用 --bin build/linux_host/nycdesk_host 指定，或把它装到 /usr/local/bin。" >&2
  exit 1
fi

# 服务用户（system 模式）：单元以 User=@SERVICE_USER@ 运行；用户不存在时 systemd 直接
# 217/USER，状态目录与 session.pfx 由 root 建的话服务既读不到身份也写不进状态目录。
if [[ "${MODE}" == "system" ]]; then
  if [[ ! "${SERVICE_USER}" =~ ^[a-z_][a-z0-9_-]*$ ]]; then
    echo "--service-user 不是合法的用户名：${SERVICE_USER}" >&2
    exit 2
  fi
  if ! id -u "${SERVICE_USER}" >/dev/null 2>&1; then
    if [[ "${SERVICE_USER_EXPLICIT}" -eq 1 ]]; then
      echo "服务用户 ${SERVICE_USER} 不存在（显式 --service-user 时不会自动创建）。" >&2
      echo "  先创建：useradd --system --home-dir ${STATE_DIR} --no-create-home --shell /usr/sbin/nologin ${SERVICE_USER}" >&2
      exit 2
    fi
    if ! command -v useradd >/dev/null 2>&1; then
      echo "找不到 useradd，无法创建服务用户 ${SERVICE_USER}；请先创建或用 --service-user 指定已有用户。" >&2
      exit 2
    fi
    NOLOGIN="$(command -v nologin || true)"
    [[ -n "${NOLOGIN}" ]] || NOLOGIN="/usr/sbin/nologin"
    echo "== 创建服务用户 ${SERVICE_USER}（系统账户，无登录 shell）"
    if [[ "${DRY_RUN}" -eq 1 ]]; then
      echo "  [dry-run] useradd --system --user-group --home-dir ${STATE_DIR} --no-create-home --shell ${NOLOGIN} ${SERVICE_USER}"
    else
      useradd --system --user-group --home-dir "${STATE_DIR}" --no-create-home --shell "${NOLOGIN}" "${SERVICE_USER}"
      if ! id -u "${SERVICE_USER}" >/dev/null 2>&1; then
        echo "创建服务用户 ${SERVICE_USER} 失败。" >&2
        exit 1
      fi
    fi
  fi
  if [[ "${DRY_RUN}" -eq 1 ]] && ! id -u "${SERVICE_USER}" >/dev/null 2>&1; then
    SERVICE_GROUP="${SERVICE_USER}"
    SERVICE_HOME="${STATE_DIR}"
  else
    SERVICE_GROUP="$(id -gn "${SERVICE_USER}" 2>/dev/null || true)"
    [[ -n "${SERVICE_GROUP}" ]] || SERVICE_GROUP="${SERVICE_USER}"
    SERVICE_PASSWD="$(getent passwd "${SERVICE_USER}" 2>/dev/null || true)"
    SERVICE_HOME="$(printf '%s\n' "${SERVICE_PASSWD}" | cut -d: -f6)"
    [[ -n "${SERVICE_HOME}" ]] || SERVICE_HOME="${STATE_DIR}"
  fi
else
  SERVICE_GROUP="$(id -gn 2>/dev/null || true)"
  SERVICE_HOME="${HOME:-${STATE_DIR}}"
fi

# 2) 目录与身份（幂等：已存在就不动 —— 换身份等于让所有主控端的 pin 失效）
run mkdir -p "${STATE_DIR}"
run chmod 0700 "${STATE_DIR}"
if [[ -f "${PFX_PATH}" ]]; then
  echo "== 复用已有会话身份（不重新生成）"
  run chmod 0600 "${PFX_PATH}"
else
  echo "== 生成会话身份（EC P-256，2 年有效）"
  if [[ "${DRY_RUN}" -eq 0 ]]; then
    TMP_KEY="$(mktemp)"; TMP_CERT="$(mktemp)"
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
      -keyout "${TMP_KEY}" -out "${TMP_CERT}" -days 730 -sha256 \
      -subj "/CN=nycdesk-session" >/dev/null 2>&1
    ( umask 077; openssl pkcs12 -export -inkey "${TMP_KEY}" -in "${TMP_CERT}" \
      -out "${PFX_PATH}" -passout "pass:${PFX_PASSWORD}" >/dev/null 2>&1 )
    rm -f "${TMP_KEY}" "${TMP_CERT}"
    chmod 0600 "${PFX_PATH}"
  fi
fi

# 认证文件：0600，只有属主/root 可读；unit 里只出现变量名，不出现码。
if [[ -n "${REQUIRE_CODE}" ]]; then
  if [[ "${DRY_RUN}" -eq 0 ]]; then
    # 先删再建（umask 077）：已有文件若是旧权限，绝不能让新码先落到宽权限文件里。
    rm -f "${AUTH_ENV_PATH}"
    ( umask 077; printf '%s=%s\n' "${AUTH_ENV_NAME}" "${REQUIRE_CODE}" > "${AUTH_ENV_PATH}" )
    chmod 0600 "${AUTH_ENV_PATH}"
  else
    echo "  [dry-run] 写 ${AUTH_ENV_PATH}（0600，含 ${AUTH_ENV_NAME}）"
  fi
else
  run rm -f "${AUTH_ENV_PATH}"
fi

if [[ "${MODE}" == "system" ]]; then
  # 状态目录、会话身份与认证文件一并归服务用户：ProtectSystem=strict 下只有
  # ReadWritePaths (=STATE_DIR) 对服务可写，属主不对就启动失败或读不到身份。
  run chown -R "${SERVICE_USER}:${SERVICE_GROUP}" "${STATE_DIR}"
fi

# 3) 单元
render_unit() {
  sed -e "s|@BIN@|${BIN}|g" \
      -e "s|@EXEC_ARGS@|${EXEC_ARGS}|g" \
      -e "s|@AUTH_ENV_LINE@|${AUTH_ENV_LINE}|g" \
      -e "s|@DISPLAY@|${DISPLAY_VALUE}|g" \
      -e "s|@SERVICE_USER@|${SERVICE_USER}|g" \
      -e "s|@SERVICE_HOME@|${SERVICE_HOME}|g" \
      -e "s|@STATE_DIR@|${STATE_DIR}|g" \
      "${UNIT_TEMPLATE}"
}

run mkdir -p "${UNIT_DIR}"
if [[ "${DRY_RUN}" -eq 0 ]]; then
  render_unit > "${UNIT_PATH}"
else
  echo "  [dry-run] 写 ${UNIT_PATH}"
fi

# 注入授权：单独一个 drop-in，而不是改单元文件 —— 单元文件保持「模板渲染结果」这一件事，
# 授权状态在 `ls *.d/` 里一眼可见，卸载时也不会留下被手改过的单元。
if [[ "${ALLOW_INPUT}" -eq 1 ]]; then
  run mkdir -p "${DROPIN_DIR}"
  EXEC_LINE="ExecStart=${BIN} ${EXEC_ARGS}"
  if [[ "${DRY_RUN}" -eq 0 ]]; then
    {
      echo "# 由 install.sh --allow-input 生成：显式授权远程注入。"
      echo "# 删除本文件（或跑 install.sh 不带 --allow-input）即回到「只传画面」。"
      echo "[Service]"
      # 先清空再重设：systemd 对 ExecStart 是追加语义，只写一行会得到两条 ExecStart。
      echo "ExecStart="
      echo "${EXEC_LINE}"
    } > "${DROPIN_DIR}/10-allow-input.conf"
  else
    echo "  [dry-run] 写 ${DROPIN_DIR}/10-allow-input.conf"
  fi
else
  run rm -f "${DROPIN_DIR}/10-allow-input.conf"
  # 空目录留着会让 `systemctl status` 显示一个空的 Drop-In 段，容易让人以为还有配置。
  if [[ "${DRY_RUN}" -eq 0 && -d "${DROPIN_DIR}" ]]; then
    rmdir "${DROPIN_DIR}" 2>/dev/null || true
  fi
fi

# 4) 生效
#
# 为什么是 enable + restart 而不是 enable --now：重复安装时服务已经在跑，
# `--now` 只保证「起来了」，不会让**新的** ExecStart 生效。systemd 在这种情况下会报
# 「Current command vanished from the unit file, execution of the command list won't be resumed」，
# 于是「加了 --allow-input 但注入仍然被拒」——一个看起来装好了、实际没生效的状态。
# restart 在未运行时等价于 start，所以两条路径用同一个动词。
run systemctl_cmd daemon-reload
run systemctl_cmd enable "${UNIT_NAME}"
run systemctl_cmd restart "${UNIT_NAME}"

echo
if [[ "${DRY_RUN}" -eq 1 ]]; then
  echo "== dry-run 结束，没有改动系统"
  exit 0
fi

PIN="$(pin_of_pfx || true)"
echo "== 完成"
echo "   会话 pin（主控端 --peer-tls-pin 用它）：${PIN:-（读取失败，检查 ${PFX_PATH}）}"
if [[ -n "${REQUIRE_CODE}" ]]; then
  echo "   认证     --require-code 已写入 ${AUTH_ENV_PATH}（0600；unit 通过 ${AUTH_ENV_NAME} 引用，不含明文）"
else
  echo "   认证     **未认证**（--allow-unauthenticated），任何能连上 ${LISTEN} 的客户端都可查看/操作"
fi
if [[ "${MODE}" == "user" ]]; then
  echo "   查看状态：systemctl --user status ${UNIT_NAME}"
  echo "   查看日志：journalctl --user -u ${UNIT_NAME} -f"
  echo "   开机自启（未登录也运行）：loginctl enable-linger $(id -un)   # 由你决定是否开"
else
  echo "   查看状态：systemctl status ${UNIT_NAME}"
  echo "   查看日志：journalctl -u ${UNIT_NAME} -f"
fi
echo "   注入授权：$([[ ${ALLOW_INPUT} -eq 1 ]] && echo '已允许（--allow-input）' || echo '关闭；要允许请重跑并加 --allow-input')"
