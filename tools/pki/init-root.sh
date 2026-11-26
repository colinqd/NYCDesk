#!/usr/bin/env bash
# 建 NYCDesk 离线根 CA。**只在离网机器上跑。**
#
# 用法：
#   bash tools/pki/init-root.sh --pki /srv/nycdesk-pki [--days 3650] [--cn "NYCDesk Root CA R1"] [--yes]
#
# 为什么根 CA 必须离线：
#   根私钥能签任何中间 CA，等于「能冒充任何 NYCDesk 服务器」。它一旦落在联网机器上，
#   攻击者拿到的不是一张证书，而是**永久签发权**——客户端钉的中间 CA 可以被他换掉。
#   所以：根私钥生成在离网机器、留在离线介质（HSM/U 盘保险柜），联网的签发机上只有中间 CA。
#
# 本脚本产出的目录结构（后续脚本都依赖这套布局）：
#   <pki>/root/ca.key        根私钥（0600）：签完中间 CA 之后就该离开这台机器
#   <pki>/root/ca.crt        根证书（默认 10 年）
#   <pki>/root/openssl.cnf   根 CA 的 openssl 配置（index/serial/crlnumber 一并生成，吊销要用）
#
# 本脚本**不生成**任何服务器证书；叶子证书一律由 issue-leaf.sh 用中间 CA 签。

set -euo pipefail

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=tools/pki/lib.sh
. "$SELF_DIR/lib.sh"

usage() {
  cat >&2 <<'USAGE'
用法: bash tools/pki/init-root.sh --pki <目录> [选项]
选项:
  --pki <dir>     PKI 根目录（必填；不允许落在 git 工作区内）
  --days <n>      根 CA 有效期，默认 3650（10 年），允许 365..7300
  --cn <name>     根 CA 的 CN，默认 "NYCDesk Root CA R1"
  --yes           跳过交互确认（仅用于自动化验证；人工操作请手动确认）
  -h | --help     显示本帮助
USAGE
}

PKI_DIR="${PKI_DIR:-}"
DAYS=3650
CN="NYCDesk Root CA R1"
ASSUME_YES=0

while [ "$#" -gt 0 ]; do
  case "$1" in
    --pki)  PKI_DIR="${2:?--pki 需要一个目录}"; shift 2 ;;
    --days) DAYS="${2:?--days 需要天数}"; shift 2 ;;
    --cn)   CN="${2:?--cn 需要一个名字}"; shift 2 ;;
    --yes)  ASSUME_YES=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "FAIL: 未知参数 $1" >&2; usage; exit 2 ;;
  esac
done

[ -n "$PKI_DIR" ] || { usage; die "必须用 --pki 指定 PKI 目录（不给默认值：根私钥放错地方的代价不可逆）"; }
require_cmd openssl
validate_days "$DAYS" 7300 "根 CA 有效期"
[ "$DAYS" -ge 365 ] || die "根 CA 有效期至少 365 天（收到 $DAYS）；根 CA 过期要重新下发全网 pin"

cat >&2 <<'WARN'
============================================================
 离线根 CA —— 请在【离网】机器上执行
------------------------------------------------------------
 1. 本机断网（拔网线 / 关闭无线 / 不接任何共享总线）。
 2. 产出的 root/ca.key 是签发权的根，不得复制到任何联网机器。
 3. 签完中间 CA 后，把 ca.key 写入离线介质并从本机删除。
 4. 泄露一次 = 全网 pin 必须重建，客户端要重装。
============================================================
WARN

if [ "$ASSUME_YES" -ne 1 ]; then
  printf '确认本机已离网，输入 OFFLINE-CA 继续（其他任意输入中止）：' >&2
  read -r ANSWER || ANSWER=""
  [ "$ANSWER" = "OFFLINE-CA" ] || die "中止（未确认离线）。"
fi

# 先用「可能还不存在」的路径挡一次，再由真实路径复查（防经由符号链接落进工作区）。
ensure_outside_git "$PKI_DIR"
mkdir -p "$PKI_DIR"
PKI_DIR="$(abs_path "$PKI_DIR")"
ensure_outside_git "$PKI_DIR"

ROOT_DIR="$PKI_DIR/root"
[ ! -e "$ROOT_DIR/ca.key" ] || die "根私钥已存在：$ROOT_DIR/ca.key。重建根 CA 需要先让全网客户端换 pin，不是可以顺手重跑的命令；确认要重建就手动换目录。"

mkdir -p "$ROOT_DIR/newcerts" "$ROOT_DIR/crl"
: > "$ROOT_DIR/index.txt"
printf '1000\n' > "$ROOT_DIR/serial"
printf '1000\n' > "$ROOT_DIR/crlnumber"

ROOT_NATIVE="$(native_path "$ROOT_DIR")"
cat > "$ROOT_DIR/openssl.cnf" <<EOF
# NYCDesk 根 CA 配置（由 tools/pki/init-root.sh 生成，勿手改 dir 之外的字段）。
# 保留 [ca] 段是为了 init-intermediate.sh 能用 openssl ca 记账（index.txt/serial），
# 这样中间 CA 也被登记在根 CA 的签发记录里——吊销时找得到它是第几号证书。
[ ca ]
default_ca = CA_root

[ CA_root ]
dir               = $ROOT_NATIVE
database          = \$dir/index.txt
serial            = \$dir/serial
crlnumber         = \$dir/crlnumber
new_certs_dir     = \$dir/newcerts
certificate       = \$dir/ca.crt
private_key       = \$dir/ca.key
default_days      = 730
default_md        = sha256
default_crl_days  = 365
policy            = policy_loose
unique_subject    = no
email_in_dn       = no
copy_extensions   = none

[ policy_loose ]
commonName             = optional
countryName            = optional
stateOrProvinceName    = optional
localityName           = optional
organizationName       = optional
organizationalUnitName = optional
emailAddress           = optional

[ req ]
distinguished_name = req_dn
prompt             = no

[ req_dn ]
CN = placeholder

[ v3_root_ca ]
basicConstraints       = critical, CA:true, pathlen:1
keyUsage               = critical, keyCertSign, cRLSign
subjectKeyIdentifier   = hash

[ v3_intermediate_ca ]
basicConstraints       = critical, CA:true, pathlen:0
keyUsage               = critical, keyCertSign, cRLSign
subjectKeyIdentifier   = hash
authorityKeyIdentifier = keyid, issuer
EOF

info "生成根 CA 私钥（ECDSA P-256，与 devcert / 客户端支持范围一致）…"
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$(native_path "$ROOT_DIR/ca.key")" 2>/dev/null
[ -s "$ROOT_DIR/ca.key" ] || die "生成根私钥失败（openssl genpkey 没有产出文件）"
chmod 600 "$ROOT_DIR/ca.key"

info "自签根证书（$DAYS 天）…"
openssl req -x509 -new -key "$(native_path "$ROOT_DIR/ca.key")" -sha256 -days "$DAYS" \
  -config "$(native_path "$ROOT_DIR/openssl.cnf")" -extensions v3_root_ca \
  -subj "/O=NYCDesk/OU=PKI/CN=$CN" \
  -out "$(native_path "$ROOT_DIR/ca.crt")" 2>/dev/null
[ -s "$ROOT_DIR/ca.crt" ] || die "自签根证书失败"
chmod 644 "$ROOT_DIR/ca.crt"

# ---- 自检：CA 标志、私钥与证书配对、自验 -------------------------------
# 不写 `openssl ... | grep -q`：grep -q 命中即退出会让 openssl 收到 SIGPIPE，
# 在 `set -o pipefail` 下这条管道被判失败——一个「看起来随机失败」的自检。
CHECKDIR="$(mktemp -d "${TMPDIR:-/tmp}/nycdesk-rootcheck.XXXXXX")"
trap 'rm -rf "$CHECKDIR"' EXIT
openssl x509 -in "$(native_path "$ROOT_DIR/ca.crt")" -noout -text > "$CHECKDIR/root.txt"
grep -q 'CA:TRUE' "$CHECKDIR/root.txt" || die "自检失败：根证书没有 CA:TRUE"
[ "$(openssl x509 -in "$(native_path "$ROOT_DIR/ca.crt")" -noout -pubkey | openssl pkey -pubin -outform DER | openssl dgst -sha256)" = \
  "$(openssl pkey -in "$(native_path "$ROOT_DIR/ca.key")" -pubout -outform DER | openssl dgst -sha256)" ] \
  || die "自检失败：根私钥与根证书不配对"
openssl verify -CAfile "$(native_path "$ROOT_DIR/ca.crt")" "$(native_path "$ROOT_DIR/ca.crt")" >/dev/null 2>&1 \
  || die "自检失败：根证书无法自验"

ROOT_PIN="$(pin_of_cert "$ROOT_DIR/ca.crt")" || die "自检失败：无法推导根 CA 的 SPKI pin"
printf '%s' "$ROOT_PIN" | grep -Eq '^[0-9a-f]{64}$' || die "自检失败：根 CA 的 SPKI pin 形状不对（'$ROOT_PIN'）"

info ""
info "== 根 CA 已建立 =="
info "  目录:    $ROOT_DIR"
info "  Subject: $(openssl x509 -in "$(native_path "$ROOT_DIR/ca.crt")" -noout -subject | sed 's/^subject=//')"
info "  有效期:  $(openssl x509 -in "$(native_path "$ROOT_DIR/ca.crt")" -noout -startdate | sed 's/^notBefore=//') → $(openssl x509 -in "$(native_path "$ROOT_DIR/ca.crt")" -noout -enddate | sed 's/^notAfter=//')"
info "  SHA-256: $(openssl x509 -in "$(native_path "$ROOT_DIR/ca.crt")" -noout -fingerprint -sha256 | sed 's/^.*=//')"
info "  SPKI pin: $ROOT_PIN   （根 pin 一般不下发给客户端，仅用于核对）"
info ""
info "下一步："
info "  1) 在同一台离网机器上签中间 CA： bash tools/pki/init-intermediate.sh --pki $PKI_DIR"
info "  2) 只把 <pki>/intermediate/ 与 <pki>/root/ca.crt 带到联网签发机；"
info "     **不要**带 root/ca.key。"
info "  3) 把 root/ca.key 写入两处物理隔离的离线副本，然后从本机删除它。"
