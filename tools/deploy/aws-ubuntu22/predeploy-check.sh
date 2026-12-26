#!/usr/bin/env bash
# NYCDesk 信令部署包**上线前**自检（在部署包里跑，也可以先在开发机上跑）。
#
# 用法：
#   bash predeploy-check.sh [--package DIR] [--port 8443] [--host 信令地址] [--repo DIR] [--skip-port]
#
# 它回答一个问题：**将被打到服务器上的这一份东西，有没有"装上去才炸"的错误。**
# 这里每一条都对应一次真实踩过的坑，不是形式主义：
#   - pin 与 ca.pem 不是一套 → 装完日志 pin 自检红，但那时已经重启过服务；
#   - cert.pem 只有叶子 → 客户端拿到 TLS_CHAIN_INCOMPLETE，而服务端日志一切正常；
#   - 私钥权限 644 → 同机任何用户都能冒充服务端；
#   - 端口被占 → systemd 单元反复重启，journal 里只有 bind: address already in use；
#   - 部署包里混进 devcert / 开发信任开关 → 生产环境多了一条"跳过校验"的路。
#
# 关于「仓库里 grep -r devcert 为空」这条口径（任务书原话）：
#   仓库**不可能**为空 —— `cmd/devcert` 与 `internal/secure/devcert` 是仓库里的开发工具。
#   要守的不变量是「**部署包与生产二进制里**没有 devcert」，以及「生产代码里没有对它的
#   可达引用（注释不算）」。本脚本按这个更强的口径检查，并把命令原样打印出来，
#   谁都能复核检查的到底是什么。
set -uo pipefail

PKG="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PORT="8443"
HOST=""
REPO=""
CHECK_PORT=1

while [ "$#" -gt 0 ]; do
  case "$1" in
    --package) PKG="$(cd "${2:?--package 需要值}" && pwd)"; shift 2 ;;
    --port) PORT="${2:?--port 需要值}"; shift 2 ;;
    --host) HOST="${2:?--host 需要值}"; shift 2 ;;
    --repo) REPO="$(cd "${2:?--repo 需要值}" && pwd)"; shift 2 ;;
    --skip-port) CHECK_PORT=0; shift ;;
    -h|--help) sed -n '2,10p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2; exit 0 ;;
    *) echo "predeploy-check: 未知选项 $1" >&2; exit 2 ;;
  esac
done

if [ -z "$REPO" ]; then
  for cand in "$PKG/../../.." "$PKG/../.."; do
    if [ -d "$cand/server/signaling" ]; then REPO="$(cd "$cand" && pwd)"; break; fi
  done
fi

PASS=0
FAIL=0
WARN=0
ok()   { PASS=$((PASS + 1)); printf 'PASS  %s%s\n' "$1" "${2:+  ($2)}"; }
bad()  { FAIL=$((FAIL + 1)); printf 'FAIL  %s%s\n' "$1" "${2:+  ($2)}"; }
warn() { WARN=$((WARN + 1)); printf 'WARN  %s%s\n' "$1" "${2:+  ($2)}"; }
skip() { printf 'SKIP  %s%s\n' "$1" "${2:+  ($2)}"; }
is_hex64() { printf '%s' "$1" | grep -Eq '^[0-9a-f]{64}$'; }
pin_of() {
  openssl x509 -in "$(native_path "$1")" -noout -pubkey 2>/dev/null \
    | openssl pkey -pubin -outform DER 2>/dev/null \
    | openssl dgst -sha256 -hex 2>/dev/null | sed 's/^.*= *//' | tr 'A-F' 'a-f' | tr -d '[:space:]'
}

echo "== NYCDesk signaling predeploy check =="
echo "  package=$PKG"
echo "  port=$PORT${HOST:+ host=$HOST}${REPO:+ repo=$REPO}"

command -v openssl >/dev/null 2>&1 || { echo "FAIL: 需要 openssl（证书/pin 核对全部依赖它）" >&2; exit 1; }

# Windows 上的 openssl 是原生 PE 程序，不认 /c/... 这种 POSIX 路径：读不到文件却仍然
# 输出一个 SHA-256(空输入)，让「pin 一致」变成假绿。所有交给它的路径都先转成原生路径
# （tools/lib/native_path.sh；部署包里随包带一份）。
if [ -f "$PKG/native_path.sh" ]; then
  # shellcheck source=native_path.sh
  . "$PKG/native_path.sh"
else
  # shellcheck source=../../../lib/native_path.sh
  . "$PKG/../../../tools/lib/native_path.sh"
fi

# ---------------------------------------------------------------- 1. 包完整性
echo
echo "-- 1. 包完整性"
for rel in install-signaling.sh healthcheck.sh connect-qr.py unit-effective.sh native_path.sh \
           tls/server.pem tls/server.key tls/server.pin tls/ca.pem endpoint.json; do
  if [ -s "$PKG/$rel" ]; then
    ok "存在 $rel"
  else
    bad "缺少 $rel"
  fi
done
BINS_FOUND=0
for arch in amd64 arm64; do
  if [ -s "$PKG/bin/signaling-linux-$arch" ] && [ -s "$PKG/bin/signtool-linux-$arch" ]; then
    ok "存在 $arch 二进制对" "signaling-linux-$arch / signtool-linux-$arch"
    BINS_FOUND=$((BINS_FOUND + 1))
  fi
done
if [ "$BINS_FOUND" -eq 0 ]; then
  bad "没有任何架构的 Linux 二进制" "期望 bin/signaling-linux-{amd64,arm64}"
fi
if [ -f "$PKG/SHA256SUMS" ]; then
  if ( cd "$PKG" && sha256sum -c SHA256SUMS >/dev/null 2>&1 ); then
    ok "SHA256SUMS 全部匹配"
  else
    bad "SHA256SUMS 有不匹配项（包在传输/打包后被改过）"
  fi
else
  warn "没有 SHA256SUMS（无法证明包未被改动）" "用 build-deploy.sh 重新打包"
fi
# 二维码渲染器自检：装完要打的那张码，宁可在打包机上先证明它会编码。
# 没有可用的 python 只告警：目标是「装完没有码」而不是「装不上」，别让它变成上线门禁。
# 探测方式与 install-signaling.sh 的 qr_python 同口径：`command -v python3` 在 Windows 上会
# 命中 App Execution Alias 的空壳（存在但退出 9009），只判存在就会把「没装 python」误报成「编码器坏了」。
QRPY=""
if [ -f "$PKG/connect-qr.py" ]; then
  for cand in python3 python; do
    command -v "$cand" >/dev/null 2>&1 || continue
    "$cand" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 6) else 1)' >/dev/null 2>&1 || continue
    QRPY="$cand"
    break
  done
fi
if [ ! -f "$PKG/connect-qr.py" ]; then
  :  # 缺文件这条由上面的包完整性检查负责报
elif [ -z "$QRPY" ]; then
  warn "没有可用的 python3，跳过二维码渲染器自检" "目标机上没有 python3 时装完不会打印二维码"
elif "$QRPY" "$(native_path "$PKG/connect-qr.py")" --selftest >/dev/null 2>&1; then
  ok "connect-qr.py 自检通过" "金样板 + RS 伴随式 + 数据区格数"
else
  bad "connect-qr.py 自检失败" "$QRPY connect-qr.py --selftest 看具体哪一项（Windows 上路径要转原生）"
fi

# ---------------------------------------------------------------- 2. 部署包里没有开发后门
echo
echo "-- 2. 生产包不含 devcert / dev-trust"
# 2a. **服务器上会执行的文件**里不许出现 devcert 的可执行引用。
#     只扫 install/healthcheck/单元模板：predeploy 自己就是检查工具，它当然要提到 devcert；
#     注释也不参与判断（解释"为什么不用 devcert"是有效信息，不是后门）。
#     注释剥离用「空白 + # 之后整段删掉」：对这几个脚本足够，且不会把命令本身吃掉。
strip_shell_comments() {
  sed -e 's/[[:space:]]#.*$//' -e '/^[[:space:]]*#/d' "$1" 2>/dev/null
}
DEVCERT_HITS=""
for f in "$PKG/install-signaling.sh" "$PKG/healthcheck.sh"; do
  [ -f "$f" ] || continue
  # 注意：这里不能用 `grep -q` —— 文件大时 grep 提前退出会让 sed 收 SIGPIPE，
  # 在 `set -o pipefail` 下整条管道变成非 0，于是"有 devcert"被读成"没有"。
  # 去掉 -q 让 grep 读完整个流，重定向到 /dev/null 只隐藏输出。
  if strip_shell_comments "$f" | grep 'devcert' >/dev/null; then DEVCERT_HITS="$DEVCERT_HITS $f"; fi
done
for f in "$PKG"/systemd/*; do
  [ -f "$f" ] || continue
  if grep -v '^[[:space:]]*#' "$f" | grep 'devcert' >/dev/null; then DEVCERT_HITS="$DEVCERT_HITS $f"; fi
done
if [ -z "$DEVCERT_HITS" ]; then
  ok "服务器端脚本/单元里没有 devcert 的可执行引用"
else
  bad "服务器端脚本/单元引用了 devcert" "$DEVCERT_HITS"
fi
# 2b. 生产二进制里不许有 devcert 字符串，也不许注册 --dev-trust。
#     正向对照：先证明扫描真的读到了内容（否则"没有 devcert"可能只是没读文件）。
#     strings 属于 binutils，服务器上默认**没装**；为了不为了一个检查去装包，缺它时退回 grep -a
#     （二进制当文本搜，效果等价，只是慢一点）。
scan_bin() {  # <file>  -> 打印可打印字符串
  if command -v strings >/dev/null 2>&1; then
    strings "$1" 2>/dev/null
  else
    grep -a -o -E '[[:print:]]{4,}' "$1" 2>/dev/null
  fi
}
SCAN_TOOL="strings"
command -v strings >/dev/null 2>&1 || SCAN_TOOL="grep -a"
for arch in amd64 arm64; do
  st="$PKG/bin/signtool-linux-$arch"
  [ -s "$st" ] || continue
  if ! scan_bin "$st" | grep -F -- '--tls-pin' >/dev/null; then
    bad "读不到 $arch 二进制的已知字符串（检查无效，不是通过）" "scan=$SCAN_TOOL"
    continue
  fi
  if scan_bin "$st" | grep -i 'devcert' >/dev/null; then
    bad "生产 signtool 二进制里含 devcert 字符串（$arch）"
  else
    ok "生产 signtool 二进制无 devcert 字符串（$arch）" "scan=$SCAN_TOOL，正向对照 --tls-pin 存在"
  fi
  if scan_bin "$st" | grep -F -- '--dev-trust' >/dev/null; then
    bad "生产 signtool 注册了 --dev-trust（必须是 -tags dev 才存在）"
  else
    ok "生产 signtool 没有 --dev-trust（$arch）"
  fi
done
# 2c. 生产 Go 代码里没有对 devcert 的可达引用（排除工具自身/测试/dev build-tag 文件/注释）。
if [ -n "$REPO" ] && [ -d "$REPO/server/signaling" ]; then
  PROD_HITS="$(grep -rn 'devcert' --include='*.go' "$REPO/server/signaling" 2>/dev/null \
    | grep -v '_test\.go:' \
    | grep -v '/internal/secure/devcert/' \
    | grep -v '/cmd/devcert/' \
    | grep -v '/cmd/signtool/devflags_dev\.go:' \
    | grep -v '/test/' \
    | sed 's/^[^:]*:[0-9]*:[[:space:]]*//' \
    | grep -v '^//' || true)"
  if [ -n "$PROD_HITS" ]; then
    bad "生产代码引用了 devcert" "$(printf '%s' "$PROD_HITS" | head -n 3 | tr '\n' ' ')"
  else
    ok "生产代码无 devcert 可达引用（注释/工具/测试除外）"
  fi
  # 正向对照：同一棵树上确实存在 devcert 文件，否则上面那条「没命中」是空扫。
  if [ -n "$(find "$REPO/server/signaling" -path '*devcert*' -name '*.go' -print -quit 2>/dev/null)" ]; then
    ok "扫描确实覆盖了含 devcert 的源码树" "正向对照命中"
  else
    bad "扫描范围里找不到 devcert 源码（--repo 指错了？检查无效）"
  fi
fi

# ---------------------------------------------------------------- 3. 证书链
echo
echo "-- 3. 证书链与私钥"
CERT_COUNT="$(grep -c 'BEGIN CERTIFICATE' "$PKG/tls/server.pem" 2>/dev/null || true)"
if [ "${CERT_COUNT:-0}" -ge 2 ]; then
  ok "cert.pem 带链" "${CERT_COUNT} 张（叶子在前）"
else
  bad "cert.pem 只有 ${CERT_COUNT:-0} 张证书" "客户端钉签发 CA，必须带链"
fi
# 把第 1 张抽出来验证：多证书 PEM 直接交给 openssl verify 会拿最后一张当目标。
TMPC="$(mktemp -d)"
trap 'rm -rf "$TMPC"' EXIT
awk '/BEGIN CERTIFICATE/ { n++ } n == 1 { print } /END CERTIFICATE/ && n == 1 { exit }' \
  "$PKG/tls/server.pem" > "$TMPC/leaf.pem"
if openssl verify -no_check_time -partial_chain -trusted "$(native_path "$PKG/tls/ca.pem")" "$(native_path "$TMPC/leaf.pem")" >/dev/null 2>&1; then
  ok "ca.pem 确实签发了 cert.pem 的叶子"
else
  bad "ca.pem 没有签发 cert.pem 的叶子" "pin 会指向另一个对象"
fi
LEAF_PUB="$(openssl x509 -in "$(native_path "$TMPC/leaf.pem")" -noout -pubkey 2>/dev/null | openssl pkey -pubin -outform DER 2>/dev/null | openssl dgst -sha256 -hex 2>/dev/null | sed 's/^.*= *//')"
KEY_PUB="$(openssl pkey -in "$(native_path "$PKG/tls/server.key")" -pubout -outform DER 2>/dev/null | openssl dgst -sha256 -hex 2>/dev/null | sed 's/^.*= *//')"
if [ -n "$LEAF_PUB" ] && [ "$LEAF_PUB" = "$KEY_PUB" ]; then
  ok "私钥与证书公钥匹配"
else
  bad "私钥与证书不匹配" "装上去第一次握手就会失败"
fi
KEY_MODE="$(stat -c '%a' "$PKG/tls/server.key" 2>/dev/null || stat -f '%Lp' "$PKG/tls/server.key" 2>/dev/null || true)"
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*)
    # Windows 文件系统只有只读位，chmod 600 落不成 0600 —— 这里报 SKIP 而不是假绿，
    # 真正的强制发生在服务器上：安装脚本用 `install -m 0600` 装进 /opt。
    skip "私钥权限在 Windows 打包机上无法表达 0600" "mode=${KEY_MODE:-未知}；服务器由 install 0600 强制"
    ;;
  *)
    if [ "$KEY_MODE" = "600" ]; then
      ok "私钥权限 600"
    else
      # 跨 Windows 文件系统（/mnt/c 之类）拷过来会丢权限位，这时的 644/755 不是"包做错了"，
      # 而是运输过程丢了；真正的强制在服务器上（install 0600），安装后的 healthcheck 会核对。
      # 所以这里只报 WARN，并明确要求去服务器上核对，而不是把一个失真的数字当通过。
      warn "包内私钥权限不是 600" "mode=${KEY_MODE:-未知}；安装脚本会强制 0600，装完用 healthcheck.sh 核对"
    fi
    ;;
esac
# 安装脚本必须自己再兜一次底（不能只依赖打包机上的权限）。
if strip_shell_comments "$PKG/install-signaling.sh" | grep -E 'install_if_changed .*server\.key" 0600' >/dev/null; then
  ok "安装脚本以 0600 安装私钥"
else
  bad "安装脚本没有以 0600 安装私钥" "grep install_if_changed.*server.key 0600"
fi
NOT_AFTER_TS="$(openssl x509 -in "$(native_path "$TMPC/leaf.pem")" -noout -enddate 2>/dev/null | cut -d= -f2)"
if openssl x509 -in "$(native_path "$TMPC/leaf.pem")" -noout -checkend $((30 * 24 * 3600)) >/dev/null 2>&1; then
  ok "叶子证书 30 天内不会过期" "$NOT_AFTER_TS"
else
  bad "叶子证书已过期或 30 天内过期" "$NOT_AFTER_TS"
fi
# SAN：至少覆盖 127.0.0.1（服务器本地自检要用），给了 --host 就必须覆盖它。
SAN_TEXT="$(openssl x509 -in "$(native_path "$TMPC/leaf.pem")" -noout -ext subjectAltName 2>/dev/null | tr -d ' ')"
if printf '%s' "$SAN_TEXT" | grep -q 'IPAddress:127.0.0.1'; then
  ok "SAN 含 127.0.0.1（服务器本地自检可用）"
else
  warn "SAN 不含 127.0.0.1" "install 的自检会改用域名；若域名也解析不到就装完报红"
fi
if [ -n "$HOST" ]; then
  if printf '%s' "$SAN_TEXT" | grep -Eq "DNS:$HOST([,[:space:]]|\$)|IPAddress:$HOST([,[:space:]]|\$)"; then
    ok "SAN 覆盖 $HOST"
  else
    bad "SAN 不覆盖 $HOST" "$SAN_TEXT"
  fi
fi

# ---------------------------------------------------------------- 4. pin 三处一致
echo
echo "-- 4. pin 一致性（server.pin / ca.pem / endpoint.json）"
CA_PIN_FILE="$(tr -d '[:space:]' < "$PKG/tls/server.pin" 2>/dev/null || true)"
CA_PIN_NOW="$(pin_of "$PKG/tls/ca.pem")"
if is_hex64 "$CA_PIN_FILE"; then
  ok "server.pin 是 64 位 hex"
else
  bad "server.pin 不是 64 位 hex" "${CA_PIN_FILE:-空}"
fi
if [ "$CA_PIN_FILE" = "$CA_PIN_NOW" ]; then
  ok "server.pin 等于 ca.pem 的 SPKI pin" "${CA_PIN_NOW:0:16}…"
else
  bad "server.pin 与 ca.pem 的 pin 不一致" "文件=${CA_PIN_FILE:0:16}… 证书=${CA_PIN_NOW:0:16}…"
fi
if [ -f "$PKG/tls/server-leaf.pin" ]; then
  LEAF_PIN_FILE="$(tr -d '[:space:]' < "$PKG/tls/server-leaf.pin")"
  LEAF_PIN_NOW="$(pin_of "$TMPC/leaf.pem")"
  if [ "$LEAF_PIN_FILE" = "$LEAF_PIN_NOW" ]; then
    ok "server-leaf.pin 等于叶子的 SPKI pin"
  else
    bad "server-leaf.pin 与叶子不一致" "文件=${LEAF_PIN_FILE:0:16}… 叶子=${LEAF_PIN_NOW:0:16}…"
  fi
fi
if [ -s "$PKG/endpoint.json" ]; then
  # 不假设 JSON 的空白排版：endpoint.json 里唯一的 64 位 hex 就是 pins。
  EP_PIN="$(grep -oE '"[0-9a-f]{64}"' "$PKG/endpoint.json" | head -n 1 | tr -d '"' || true)"
  if [ "$EP_PIN" = "$CA_PIN_FILE" ]; then
    ok "endpoint.json 的 pins 与 server.pin 一致"
  else
    bad "endpoint.json 的 pins 与 server.pin 不一致" "endpoint=${EP_PIN:0:16}… pin文件=${CA_PIN_FILE:0:16}…"
  fi
fi
# 仓库里那份 pki/manifest.json 是客户端要内置的公开物；它必须与部署包这份同源，
# 否则客户端拿到的 endpoint 与服务器实际身份分叉，表现是全员 TLS_PIN_MISMATCH。
if [ -n "$REPO" ] && [ -f "$REPO/pki/manifest.json" ] && [ -f "$PKG/pki/manifest.json" ]; then
  if cmp -s "$PKG/pki/manifest.json" "$REPO/pki/manifest.json"; then
    ok "仓库 pki/manifest.json 与部署包一致"
  else
    bad "仓库 pki/manifest.json 与部署包不一致" "cp $PKG/pki/manifest.json $REPO/pki/manifest.json（并提交）"
  fi
  if [ -f "$REPO/pki/manifest-pub.pem" ] && cmp -s "$PKG/pki/manifest-pub.pem" "$REPO/pki/manifest-pub.pem"; then
    ok "仓库 pki/manifest-pub.pem 与部署包一致"
  else
    bad "仓库 pki/manifest-pub.pem 缺失或与部署包不一致" "cp $PKG/pki/manifest-pub.pem $REPO/pki/"
  fi
fi

# ---------------------------------------------------------------- 5. systemd 单元加固项
echo
echo "-- 5. systemd 单元模板加固项"
UNIT="$PKG/systemd/nycdesk-signaling.service.in"
if [ -s "$UNIT" ]; then
  check_unit() {
    if grep -qE "$1" "$UNIT"; then ok "单元包含 $2"; else bad "单元缺少 $2"; fi
  }
  check_unit '^User=nycdesk$' 'User=nycdesk'
  check_unit '^Restart=always$' 'Restart=always'
  check_unit '^RestartSec=' 'RestartSec'
  check_unit '^LimitNOFILE=' 'LimitNOFILE'
  check_unit '^NoNewPrivileges=yes$' 'NoNewPrivileges'
  check_unit '^ProtectSystem=strict$' 'ProtectSystem=strict'
  check_unit '^ReadWritePaths=.*@STATE_DIR@' 'ReadWritePaths 含 identity store 目录'
  check_unit '^StateDirectory=nycdesk/signaling$' 'StateDirectory'
  check_unit '\-require-tls' '-require-tls（明文入口必须不存在）'
  check_unit '\-tls-min 1\.2' '-tls-min 1.2（Win10 回退；1.3 仍优先协商）'
  # 升级托管必须在**信令**这一端（它终止 TLS）：入口 muxd 不终止 TLS，挂上去只能发明文清单。
  check_unit '\-upgrade-dir /var/lib/nycdesk/upgrade' '-upgrade-dir /var/lib/nycdesk/upgrade'
  # 私钥 0600 root 与"服务能读"只能通过 LoadCredential 同时成立（见单元里的注释）。
  check_unit '^LoadCredential=server\.key:@INSTALL_DIR@/tls/server\.key$' 'LoadCredential 加载私钥'
  check_unit '\-tls-key \$\{CREDENTIALS_DIRECTORY\}/server\.key' 'ExecStart 用凭证里的私钥'
  if grep -qE '^(StandardOutput|StandardError)=(file|append|truncate):' "$UNIT"; then
    bad "单元把日志写到文件" "ProtectSystem=strict 下会写不进去，必须走 journald"
  else
    ok "日志走 journald（没有文件重定向）"
  fi
  if strip_shell_comments "$PKG/install-signaling.sh" | grep -E 'sshd_config|systemctl[[:space:]]+(stop|disable|restart)[[:space:]]+ssh|ufw[[:space:]]+(disable|--force[[:space:]]+reset)' >/dev/null; then
    bad "安装脚本出现 SSH/防火墙开关操作" "会把人锁在服务器外面"
  else
    ok "安装脚本不碰 SSH 与防火墙开关（注释不算）"
  fi
else
  bad "缺少单元模板 $UNIT"
fi

# ---------------------------------------------------------------- 5b. 生效启动参数
# 模板里有 ≠ 线上跑的是那条：站点常用 drop-in（`ExecStart=` 空值 + 整行重写）叠加参数，
# 那会把模板里的整条 ExecStart 顶掉 —— 2026-12-07 线上实测：模板有 -upgrade-dir，生效配置没有，
# 安装"成功"而 /upgrade/ 404。本机若是打包机（没有 systemd），这里只能 SKIP，不能算通过。
echo
echo "-- 5b. 生效启动参数（读 systemd，不看模板）"
if [ -f "$PKG/unit-effective.sh" ]; then
  # shellcheck source=unit-effective.sh
  . "$PKG/unit-effective.sh"
  MISSING="$(unit_args_state nycdesk-signaling "-upgrade-dir /var/lib/nycdesk/upgrade")"
  STATE=$?
  case "$STATE" in
    1) ok "生效 ExecStart 含 -upgrade-dir" "systemctl show nycdesk-signaling" ;;
    2) unit_missing_remedy /etc/systemd/system/nycdesk-signaling.service nycdesk-signaling "$MISSING"
       bad "生效 ExecStart 缺：$MISSING" "drop-in 覆盖了 ExecStart？按上面的处置加进那条 drop-in" ;;
    *) skip "没有可用的 systemctl/单元（本机不是目标服务器）" "在服务器上重跑本脚本才算验过" ;;
  esac
else
  bad "部署包缺少 unit-effective.sh" "生效配置无法校验"
fi


# ---------------------------------------------------------------- 6. 端口
echo
echo "-- 6. 端口占用（$PORT 与 $((PORT + 1))）"
if [ "$CHECK_PORT" -eq 0 ]; then
  skip "按 --skip-port 跳过"
elif command -v ss >/dev/null 2>&1; then
  BUSY="$(ss -ltnH 2>/dev/null | awk '{print $4}' | grep -E "[:.]($PORT|$((PORT + 1)))\$" | tr '\n' ' ' || true)"
  if [ -z "$BUSY" ]; then
    ok "端口空闲" "$PORT / $((PORT + 1))"
  else
    # 升级场景：本服务已经装着并且在跑，端口当然被自己占着。这时报 FAIL 会训练运维忽略这条检查，
    # 所以只在「监听者确实是 nycdesk-signaling」时降级为 WARN。
    # 注意 ss -p 的行尾是 users:(("signaling-linux",...))，不能拿端口当行尾锚点。
    OWNED=0
    UNIT_ACTIVE=0
    if command -v systemctl >/dev/null 2>&1 && systemctl is-active --quiet "nycdesk-signaling" 2>/dev/null; then
      UNIT_ACTIVE=1
    fi
    if [ "$UNIT_ACTIVE" -eq 1 ] \
       && ss -ltnpH 2>/dev/null | grep -E "[:.]($PORT|$((PORT + 1))) " | grep 'signaling-linux' >/dev/null; then
      OWNED=1
    fi
    # 非 root 时 `ss -p` 读不到进程名：这时用「单元在跑 + 两个端口都在监听且地址形态符合」推断，
    # 并在告警文案里说清楚这是推断（不是"看到了进程"）。
    if [ "$OWNED" -eq 0 ] && [ "$UNIT_ACTIVE" -eq 1 ] \
       && printf '%s' "$BUSY" | grep -Eq "(^| )(\*|0\.0\.0\.0):$PORT " \
       && printf '%s' "$BUSY" | grep -Eq "(^| )127\.0\.0\.1:$((PORT + 1)) " \
       && [ "$(printf '%s' "$BUSY" | wc -w)" -eq 2 ]; then
      OWNED=2
    fi
    if [ "$OWNED" -eq 1 ]; then
      warn "端口由已安装的 nycdesk-signaling 占用（升级场景）" "$BUSY"
    elif [ "$OWNED" -eq 2 ]; then
      warn "端口形态与已安装服务一致，按升级场景处理" "$BUSY（非 root 看不到进程名，未能直接核对监听者）"
    else
      bad "端口已被占用" "$BUSY"
    fi
  fi
else
  skip "没有 ss（端口未检查）" "在目标服务器上重跑本脚本"
fi

echo
if [ "$FAIL" -eq 0 ]; then
  if [ "$WARN" -gt 0 ]; then
    echo "predeploy-check: PASS（$PASS 项通过，$WARN 项告警）"
  else
    echo "predeploy-check: PASS（$PASS 项通过）"
  fi
  exit 0
fi
echo "predeploy-check: FAIL（$PASS 通过 / $FAIL 失败 / $WARN 告警）"
exit 1
