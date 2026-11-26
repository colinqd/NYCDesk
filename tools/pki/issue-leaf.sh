#!/usr/bin/env bash
# 用中间 CA 签发一张服务器叶子证书：**每次调用都生成新私钥**。
#
# 用法：
#   bash tools/pki/issue-leaf.sh signal.aisvr.asia 203.0.113.10 --pki /srv/nycdesk-pki
#   bash tools/pki/issue-leaf.sh signal.aisvr.asia --pki /srv/nycdesk-pki --days 90
#
# 产出（默认写到 <pki>/leaf/<域名>-<serial>/）：
#   server.pem   叶子 + 中间证书（喂给 install-signaling.sh --cert）
#   server.key   叶子私钥 0600（喂给 install-signaling.sh --key）
#   ca.pem       中间 + 根（喂给 install-signaling.sh --ca，仅用于装完的链路自检）
#   server.pin   叶子 SPKI pin（**现役客户端校验的就是这个**，等价于 server/tls/server.pin）
#   issuer.pin   中间 CA 的 SPKI pin（目标架构客户端应钉的值）
#   info.txt     签发明细，留给审计与事后核对
#
# 为什么私钥在这里生成、而不是在服务器实例上：
#   在实例上跑 openssl 意味着私钥进 shell 历史、进实例快照、进任何日志采集。
#   签发机是运维自己的机器，私钥只经 scp 单向送到实例，实例永远不需要签什么。
#
# 为什么每次都换私钥（而不是续期复用同一把）：
#   复用私钥等于「旧私钥泄露之后，你续期出来的新证书依然是攻击者的证书」。
#   90 天强制轮换 + 每次新私钥，把单把私钥的暴露窗口压到它的有效期以内。

set -euo pipefail

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=tools/pki/lib.sh
. "$SELF_DIR/lib.sh"

usage() {
  cat >&2 <<'USAGE'
用法: bash tools/pki/issue-leaf.sh <域名> [弹性IP] [选项]
选项:
  --pki <dir>     PKI 根目录（含 intermediate/<name>/ca.key 与 root/ca.crt）
  --name <id>     用哪张中间 CA，默认 I1（目录下只有一张时自动选它）
  --days <n>      叶子有效期，默认 90，允许 1..397
  --out <dir>     产出目录，默认 <pki>/leaf/<域名>-<serial>
  -h | --help     显示本帮助

SAN 由参数推导，规则与 install-signaling.sh 一致：
  DNS:<域名>  IP:<弹性IP>（给了才加）  IP:127.0.0.1  DNS:localhost
USAGE
}

POSITIONAL=()
PKI_DIR="${PKI_DIR:-}"
NAME=""
DAYS=90
OUT_DIR=""

while [ "$#" -gt 0 ]; do
  case "$1" in
    --pki)  PKI_DIR="${2:?--pki 需要一个目录}"; shift 2 ;;
    --name) NAME="${2:?--name 需要一个代号}"; shift 2 ;;
    --days) DAYS="${2:?--days 需要天数}"; shift 2 ;;
    --out)  OUT_DIR="${2:?--out 需要一个目录}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    -*) echo "FAIL: 未知选项 $1" >&2; usage; exit 2 ;;
    *) POSITIONAL+=("$1"); shift ;;
  esac
done

[ "${#POSITIONAL[@]}" -ge 1 ] && [ "${#POSITIONAL[@]}" -le 2 ] \
  || { usage; die "参数个数不对：需要 <域名> [弹性IP]"; }

DOMAIN="$(normalize_domain "${POSITIONAL[0]}")"
ELASTIC_IP=""
if [ "${#POSITIONAL[@]}" -eq 2 ]; then
  ELASTIC_IP="$(normalize_ip "${POSITIONAL[1]}")"
fi
[ -n "$PKI_DIR" ] || { usage; die "必须用 --pki 指定 PKI 目录"; }
require_cmd openssl
validate_days "$DAYS" 397 "叶子有效期"

PKI_DIR="$(abs_path "$PKI_DIR")"
ensure_outside_git "$PKI_DIR"
ROOT_CRT="$PKI_DIR/root/ca.crt"
INT_ROOT="$PKI_DIR/intermediate"

[ -s "$ROOT_CRT" ] || die "找不到根证书 $ROOT_CRT"

if [ -z "$NAME" ]; then
  CANDIDATES=()
  if [ -d "$INT_ROOT" ]; then
    for d in "$INT_ROOT"/*/; do
      [ -s "${d}ca.key" ] && CANDIDATES+=("$(basename "$d")")
    done
  fi
  [ "${#CANDIDATES[@]}" -gt 0 ] || die "找不到任何中间 CA（$INT_ROOT/*/ca.key）；先在离线机器上跑 init-intermediate.sh 再把中间 CA 拷过来"
  [ "${#CANDIDATES[@]}" -eq 1 ] || die "存在多张中间 CA（${CANDIDATES[*]}），必须用 --name 指定用哪张签发"
  NAME="${CANDIDATES[0]}"
fi

INT_DIR="$INT_ROOT/$NAME"
[ -s "$INT_DIR/ca.crt" ] || die "找不到中间 CA 证书 $INT_DIR/ca.crt"
[ -s "$INT_DIR/ca.key" ] || die "找不到中间 CA 私钥 $INT_DIR/ca.key（签发机需要它；根私钥不需要）"
[ -s "$INT_DIR/openssl.cnf" ] || die "找不到中间 CA 配置 $INT_DIR/openssl.cnf"

SAN="$(build_san "$DOMAIN" "$ELASTIC_IP")"

mkdir -p "$PKI_DIR/state" "$PKI_DIR/leaf"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nycdesk-issue.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# 叶子扩展：basicConstraints 必须 CA:false，否则这张「服务器证书」能签下级证书。
# 段名固定 v3_leaf：`openssl ca -extfile ... -extensions v3_leaf` 要求段真的存在，
# 缺了会报 "variable lookup failed"，而那行错误信息看不出是扩展文件写错了。
cat > "$WORK/leaf.ext" <<EOF
[ v3_leaf ]
basicConstraints       = critical, CA:false
keyUsage               = critical, digitalSignature
extendedKeyUsage       = serverAuth
subjectKeyIdentifier   = hash
authorityKeyIdentifier = keyid, issuer
subjectAltName         = $SAN
EOF

info "生成新的叶子私钥（ECDSA P-256；不复用上一次的私钥）…"
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$(native_path "$WORK/leaf.key")" 2>/dev/null
[ -s "$WORK/leaf.key" ] || die "生成叶子私钥失败（openssl genpkey 没有产出文件）"

openssl req -new -key "$(native_path "$WORK/leaf.key")" -sha256 \
  -config "$(native_path "$INT_DIR/openssl.cnf")" \
  -subj "/O=NYCDesk/OU=Signaling/CN=$DOMAIN" \
  -out "$(native_path "$WORK/leaf.csr")" 2>/dev/null
[ -s "$WORK/leaf.csr" ] || die "生成叶子 CSR 失败"

info "由中间 CA $NAME 签发（$DAYS 天）…"
# openssl ca 会把整份「Using configuration…/Database updated」打到 stdout；失败时再吐出来，
# 成功时只留一行摘要，免得运维在几十行噪声里找 pin。
if ! openssl ca -batch -notext \
  -config "$(native_path "$INT_DIR/openssl.cnf")" \
  -extfile "$(native_path "$WORK/leaf.ext")" -extensions v3_leaf \
  -days "$DAYS" -md sha256 \
  -in "$(native_path "$WORK/leaf.csr")" -out "$(native_path "$WORK/leaf.crt")" \
  > "$WORK/ca.log" 2>&1; then
  cat "$WORK/ca.log" >&2
  die "签发失败（见上方 openssl ca 输出）"
fi
[ -s "$WORK/leaf.crt" ] || die "签发失败：openssl ca 没有产出证书"

# ---- 自检（做完再落盘：半张证书比没证书更危险） ------------------------------
x509_field "$WORK/leaf.crt" -text > "$WORK/leaf.txt"
grep -q 'CA:FALSE' "$WORK/leaf.txt" || die "自检失败：叶子证书的 basicConstraints 不是 CA:FALSE"

[ "$(openssl x509 -in "$(native_path "$WORK/leaf.crt")" -noout -pubkey | openssl dgst -sha256)" = \
  "$(openssl pkey -in "$(native_path "$WORK/leaf.key")" -pubout | openssl dgst -sha256)" ] \
  || die "自检失败：叶子私钥与证书不配对"

openssl verify -CAfile "$(native_path "$ROOT_CRT")" -untrusted "$(native_path "$INT_DIR/ca.crt")" \
  "$(native_path "$WORK/leaf.crt")" >/dev/null 2>&1 \
  || die "自检失败：叶子证书无法由中间 CA 验通到根"

# SAN 完整性：逐个断言，缺一个都不落盘。少了 127.0.0.1 时「本机自检连不上、公网正常」，
# 少了弹性 IP 时「域名能用、直连 IP 用不了」——两种都是要等到故障当天才发现的半通状态。
SAN_ACTUAL="$(san_lines "$WORK/leaf.crt")"
REQUIRED=("DNS:$DOMAIN" "IP:127.0.0.1" "DNS:localhost")
if [ -n "$ELASTIC_IP" ]; then REQUIRED+=("IP:$ELASTIC_IP"); fi
for want in "${REQUIRED[@]}"; do
  printf '%s\n' "$SAN_ACTUAL" | grep -qixF "$want" \
    || die "自检失败：叶子证书缺少 SAN '$want'（实际：$(printf '%s' "$SAN_ACTUAL" | tr '\n' ' ')）"
done

LEAF_PIN="$(pin_of_cert "$WORK/leaf.crt")" || die "自检失败：无法推导叶子 SPKI pin"
printf '%s' "$LEAF_PIN" | grep -Eq '^[0-9a-f]{64}$' || die "自检失败：叶子 SPKI pin 形状不对（'$LEAF_PIN'）"
INT_PIN="$(pin_of_cert "$INT_DIR/ca.crt")" || die "自检失败：无法推导中间 CA 的 SPKI pin"

# 私钥复用守卫：同域名上一次的 pin 与本次相同，说明私钥没换（genpkey 被跳过、或被替换成旧 key）。
STATE_FILE="$PKI_DIR/state/$DOMAIN.pin"
PREV_PIN=""
if [ -s "$STATE_FILE" ]; then
  PREV_PIN="$(tr -d '[:space:]' < "$STATE_FILE")"
  [ "$PREV_PIN" != "$LEAF_PIN" ] \
    || die "自检失败：本次叶子 SPKI 与上次相同（$LEAF_PIN）——私钥被复用了，违反「每次续期换新私钥」"
fi

# ---- 落盘 ---------------------------------------------------------------
SERIAL="$(x509_field "$WORK/leaf.crt" -serial | sed 's/^serial=//')"
if [ -z "$OUT_DIR" ]; then
  OUT_DIR="$PKI_DIR/leaf/${DOMAIN}-${SERIAL}"
fi
ensure_outside_git "$OUT_DIR"
mkdir -p "$OUT_DIR"
OUT_DIR="$(abs_path "$OUT_DIR")"
ensure_outside_git "$OUT_DIR"

cat "$WORK/leaf.crt" "$INT_DIR/ca.crt" > "$OUT_DIR/server.pem"
chmod 644 "$OUT_DIR/server.pem"
cat "$INT_DIR/ca.crt" "$ROOT_CRT" > "$OUT_DIR/ca.pem"
chmod 644 "$OUT_DIR/ca.pem"
cp "$WORK/leaf.key" "$OUT_DIR/server.key"
chmod 600 "$OUT_DIR/server.key"
printf '%s\n' "$LEAF_PIN" > "$OUT_DIR/server.pin"
chmod 644 "$OUT_DIR/server.pin"
printf '%s\n' "$INT_PIN" > "$OUT_DIR/issuer.pin"
chmod 644 "$OUT_DIR/issuer.pin"
printf '%s\n' "$LEAF_PIN" > "$STATE_FILE"
chmod 644 "$STATE_FILE"

{
  echo "domain=$DOMAIN"
  echo "elastic_ip=${ELASTIC_IP:-<none>}"
  echo "san=$SAN"
  echo "intermediate=$NAME"
  echo "serial=$SERIAL"
  echo "days=$DAYS"
  echo "not_before=$(x509_field "$OUT_DIR/server.pem" -startdate | sed 's/^notBefore=//')"
  echo "not_after=$(x509_field "$OUT_DIR/server.pem" -enddate | sed 's/^notAfter=//')"
  echo "leaf_spki_pin=$LEAF_PIN"
  echo "intermediate_spki_pin=$INT_PIN"
  echo "issued_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$OUT_DIR/info.txt"
chmod 644 "$OUT_DIR/info.txt"

# 向上取整：签完当天显示 90 天而不是「89 天」，否则运维会以为少给了一天。
DAYS_LEFT=$(( ( $(not_after_epoch "$OUT_DIR/server.pem") - $(date -u +%s) + 86399 ) / 86400 ))

info ""
info "== 叶子证书已签发 =="
info "  目录:      $OUT_DIR"
info "  Subject:   $(x509_field "$OUT_DIR/server.pem" -subject | sed 's/^subject=//')"
info "  Issuer:    $(x509_field "$OUT_DIR/server.pem" -issuer | sed 's/^issuer=//')"
info "  有效期:    $(x509_field "$OUT_DIR/server.pem" -enddate | sed 's/^notAfter=//')（$DAYS_LEFT 天）"
info "  SAN:       $SAN"
info "  叶子 pin:  $LEAF_PIN"
info "  中间 pin:  $INT_PIN"
if [ -n "$PREV_PIN" ]; then info "  上次 pin:  $PREV_PIN（本次已换新私钥）"; fi
info ""
info "  部署（在服务器上用 root 跑）："
info "    scp $OUT_DIR/server.pem $OUT_DIR/server.key $OUT_DIR/ca.pem root@<主机>:/root/"
info "    sudo bash install-signaling.sh $DOMAIN 3000 ${ELASTIC_IP:-} --production \\"
info "         --cert /root/server.pem --key /root/server.key --ca /root/ca.pem"
info ""
info "  客户端 endpoint.json 的 pins：现役客户端校验叶子，填 $LEAF_PIN"
info "  目标架构（钉中间 CA）填 $INT_PIN——前提是客户端已改为校验链上第 2 张证书，见 docs/cert-rotation.md §6。"

