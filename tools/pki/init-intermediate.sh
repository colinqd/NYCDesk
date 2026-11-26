#!/usr/bin/env bash
# 用离线根 CA 签发中间 CA。根私钥在场时才能跑（即离线机器上）。
#
# 用法：
#   bash tools/pki/init-intermediate.sh --pki /srv/nycdesk-pki [--name I1] [--days 730]
#
# 为什么要中间 CA（而不是根直接签叶子）：
#   客户端钉的是**中间 CA 的 SPKI**。中间 CA 泄露时，换一张中间 CA 即可恢复，
#   根 CA 与全网客户端的信任锚都不动；根直接签叶子的话，一次叶子泄露就得重建整条信任链。
#
# 为什么 pathlen:0：
#   中间 CA 只能签叶子、不能再签下级 CA。这样「签发机被拿走后伪造一张二级 CA」这条路被证书本身封死。
#
# 轮换：中间 CA 2 年有效期，续期方式是**并行签发一张新的**（--name I2），
# 两端点同时有效一段时间再切 pin——具体步骤见 docs/cert-rotation.md。

set -euo pipefail

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=tools/pki/lib.sh
. "$SELF_DIR/lib.sh"

usage() {
  cat >&2 <<'USAGE'
用法: bash tools/pki/init-intermediate.sh --pki <目录> [选项]
选项:
  --pki <dir>    PKI 根目录（必须已有 root/ca.key 与 root/ca.crt）
  --name <id>   中间 CA 代号，默认 I1（轮换时用 I2、I3…，便于两张并存）
  --days <n>    有效期，默认 730（2 年），允许 90..3650
  -h | --help   显示本帮助
USAGE
}

PKI_DIR="${PKI_DIR:-}"
NAME="I1"
DAYS=730

while [ "$#" -gt 0 ]; do
  case "$1" in
    --pki)  PKI_DIR="${2:?--pki 需要一个目录}"; shift 2 ;;
    --name) NAME="${2:?--name 需要一个代号}"; shift 2 ;;
    --days) DAYS="${2:?--days 需要天数}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "FAIL: 未知参数 $1" >&2; usage; exit 2 ;;
  esac
done

[ -n "$PKI_DIR" ] || { usage; die "必须用 --pki 指定 PKI 目录"; }
printf '%s' "$NAME" | grep -Eq '^[A-Za-z0-9]{1,8}$' || die "中间 CA 代号只允许 1..8 位字母数字（收到 '$NAME'）"
require_cmd openssl
validate_days "$DAYS" 3650 "中间 CA 有效期"

PKI_DIR="$(abs_path "$PKI_DIR")"
ensure_outside_git "$PKI_DIR"
ROOT_DIR="$PKI_DIR/root"
INT_DIR="$PKI_DIR/intermediate/$NAME"

[ -s "$ROOT_DIR/ca.crt" ] || die "找不到根证书 $ROOT_DIR/ca.crt（先在离线机器上跑 init-root.sh）"
[ -s "$ROOT_DIR/ca.key" ] || die "找不到根私钥 $ROOT_DIR/ca.key；它应当在离线机器上（签完中间 CA 后应被移走并删除）"
[ -s "$ROOT_DIR/openssl.cnf" ] || die "找不到根 CA 配置 $ROOT_DIR/openssl.cnf"
[ ! -e "$INT_DIR/ca.key" ] || die "中间 CA '$NAME' 已存在：$INT_DIR/ca.key（轮换请用 --name I2）"

mkdir -p "$INT_DIR/newcerts" "$INT_DIR/crl"
: > "$INT_DIR/index.txt"
printf '1000\n' > "$INT_DIR/serial"
printf '1000\n' > "$INT_DIR/crlnumber"

INT_NATIVE="$(native_path "$INT_DIR")"
cat > "$INT_DIR/openssl.cnf" <<EOF
# NYCDesk 中间 CA 配置（由 tools/pki/init-intermediate.sh 生成）。
[ ca ]
default_ca = CA_intermediate

[ CA_intermediate ]
dir               = $INT_NATIVE
database          = \$dir/index.txt
serial            = \$dir/serial
crlnumber         = \$dir/crlnumber
new_certs_dir     = \$dir/newcerts
certificate       = \$dir/ca.crt
private_key       = \$dir/ca.key
default_days      = 90
default_md        = sha256
default_crl_days  = 90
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
EOF

info "生成中间 CA 私钥（ECDSA P-256）…"
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$(native_path "$INT_DIR/ca.key")" 2>/dev/null
[ -s "$INT_DIR/ca.key" ] || die "生成中间 CA 私钥失败（openssl genpkey 没有产出文件）"
chmod 600 "$INT_DIR/ca.key"

CSR="$INT_DIR/ca.csr"
openssl req -new -key "$(native_path "$INT_DIR/ca.key")" -sha256 \
  -config "$(native_path "$INT_DIR/openssl.cnf")" \
  -subj "/O=NYCDesk/OU=PKI/CN=NYCDesk Signaling Intermediate CA $NAME" \
  -out "$(native_path "$CSR")" 2>/dev/null
[ -s "$CSR" ] || die "生成中间 CA CSR 失败"

info "由根 CA 签发（$DAYS 天，pathlen:0）…"
openssl ca -batch -notext \
  -config "$(native_path "$ROOT_DIR/openssl.cnf")" \
  -extensions v3_intermediate_ca \
  -days "$DAYS" -md sha256 \
  -in "$(native_path "$CSR")" -out "$(native_path "$INT_DIR/ca.crt")"
chmod 644 "$INT_DIR/ca.crt"
rm -f "$CSR"

# chain.pem = 中间 + 根：中间 CA 的完整链，交给 inspect.sh 或 signtool 的 --tls-ca 用。
cat "$INT_DIR/ca.crt" "$ROOT_DIR/ca.crt" > "$INT_DIR/chain.pem"
chmod 644 "$INT_DIR/chain.pem"

# ---- 自检：链能验通、pathlen 生效、私钥配对 --------------------------------
openssl verify -CAfile "$(native_path "$ROOT_DIR/ca.crt")" "$(native_path "$INT_DIR/ca.crt")" >/dev/null 2>&1 \
  || die "自检失败：中间证书无法由根 CA 验通"

# 先落到文件再 grep：`openssl ... | grep -q` 里 grep 提前退出会给 openssl 送 SIGPIPE，
# 在 pipefail 下会让这条自检随机报错。
x509_field "$INT_DIR/ca.crt" -text > "$INT_DIR/.selfcheck.txt"
grep -q 'CA:TRUE, pathlen:0' "$INT_DIR/.selfcheck.txt" \
  || die "自检失败：中间证书缺少 pathlen:0"
rm -f "$INT_DIR/.selfcheck.txt"

[ "$(openssl x509 -in "$(native_path "$INT_DIR/ca.crt")" -noout -pubkey | openssl dgst -sha256)" = \
  "$(openssl pkey -in "$(native_path "$INT_DIR/ca.key")" -pubout | openssl dgst -sha256)" ] \
  || die "自检失败：中间私钥与证书不配对"

INT_PIN="$(pin_of_cert "$INT_DIR/ca.crt")" || die "自检失败：无法推导中间 CA 的 SPKI pin"
printf '%s' "$INT_PIN" | grep -Eq '^[0-9a-f]{64}$' || die "自检失败：中间 CA 的 SPKI pin 形状不对（'$INT_PIN'）"

info ""
info "== 中间 CA $NAME 已签发 =="
info "  目录:    $INT_DIR"
info "  Subject: $(x509_field "$INT_DIR/ca.crt" -subject | sed 's/^subject=//')"
info "  Issuer:  $(x509_field "$INT_DIR/ca.crt" -issuer | sed 's/^issuer=//')"
info "  有效期:  $(x509_field "$INT_DIR/ca.crt" -startdate | sed 's/^notBefore=//') → $(x509_field "$INT_DIR/ca.crt" -enddate | sed 's/^notAfter=//')"
info "  Serial:  $(x509_field "$INT_DIR/ca.crt" -serial | sed 's/^serial=//')"
info "  中间 CA 的 SPKI pin: $INT_PIN"
info "      ↑ 这是客户端**应当钉**的值（钉中间 CA：叶子 90 天换私钥时客户端零动作）。"
info "        但要先确认客户端代码校验的是链上第 2 张证书而不是叶子——见 docs/cert-rotation.md §6。"
info ""
info "下一步："
info "  1) 把 $INT_DIR/（含 ca.key 0600）与 $ROOT_DIR/ca.crt 拷到联网签发机，"
info "     目标布局保持一致：<pki>/intermediate/$NAME/、<pki>/root/ca.crt。"
info "  2) **根私钥留在离线机器**：签发机上有 ca.key 就等于根 CA 在线，本活的安全前提就废了。"
info "  3) 签发机跑： bash tools/pki/issue-leaf.sh signal.aisvr.asia <弹性IP> --pki <pki>"
