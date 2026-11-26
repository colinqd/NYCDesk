#!/usr/bin/env bash
# 运维核对证书的**唯一入口**：SPKI pin、SAN、有效期、签发链，一条命令全给。
#
# 用法：
#   bash tools/pki/inspect.sh server.pem
#   bash tools/pki/inspect.sh server.pem --pki /srv/nycdesk-pki
#   bash tools/pki/inspect.sh server.pem --expect-dns signal.aisvr.asia --expect-ip 203.0.113.10
#   bash tools/pki/inspect.sh server.pem --min-days 14      # 有效期不足 14 天即退出非零
#
# 为什么不让运维直接背 openssl 命令：
#   抽查一次要四条命令（-pubkey | pkey -pubin -outform DER | dgst），中间任何一步抄错
#   都会得到一个「看起来像 pin」的串。这里的 pin 与 install-signaling.sh 里的推导逐字节相同，
#   所以「安装脚本打印的 pin」和「inspect.sh 打印的 pin」不一致就是真不一致。
#
# 退出码：0 全部断言通过；1 有断言失败或证书不可用；2 参数错误。

set -euo pipefail

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=tools/pki/lib.sh
. "$SELF_DIR/lib.sh"

usage() {
  cat >&2 <<'USAGE'
用法: bash tools/pki/inspect.sh <证书 PEM> [选项]
选项:
  --pki <dir>           用 <dir>/root/ca.crt 验证签发链（证书文件只含叶子时必需）
  --expect-dns <name>   断言 SAN 含 DNS:<name>（可重复；大小写不敏感）
  --expect-ip <addr>    断言 SAN 含 IP:<addr>（可重复）
  --min-days <n>        剩余有效期不足 n 天时退出非零，默认 0（只告警）
  -h | --help           显示本帮助
USAGE
}

CERT=""
PKI_DIR=""
MIN_DAYS=0
EXPECT_DNS=()
EXPECT_IP=()

while [ "$#" -gt 0 ]; do
  case "$1" in
    --pki)        PKI_DIR="${2:?--pki 需要一个目录}"; shift 2 ;;
    --expect-dns) EXPECT_DNS+=("$(printf '%s' "${2:?--expect-dns 需要一个名字}" | tr 'A-Z' 'a-z')"); shift 2 ;;
    --expect-ip)  EXPECT_IP+=("${2:?--expect-ip 需要一个地址}"); shift 2 ;;
    --min-days)   MIN_DAYS="${2:?--min-days 需要天数}"; shift 2 ;;
    -h|--help)    usage; exit 0 ;;
    -*) echo "FAIL: 未知选项 $1" >&2; usage; exit 2 ;;
    *) [ -z "$CERT" ] || { usage; die "只接受一个证书文件"; }; CERT="$1"; shift ;;
  esac
done

[ -n "$CERT" ] || { usage; exit 2; }
require_cmd openssl
printf '%s' "$MIN_DAYS" | grep -Eq '^[0-9]+$' || die "--min-days 必须是非负整数（收到 '$MIN_DAYS'）"
[ -s "$CERT" ] || die "证书文件不存在或为空：$CERT"
grep -q 'BEGIN CERTIFICATE' "$CERT" || die "$CERT 里没有 CERTIFICATE 块"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/nycdesk-inspect.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

COUNT="$(split_pem_certs "$CERT" "$WORK")"
[ "$COUNT" -ge 1 ] || die "$CERT 里解析不出证书"

FAILED=0
fail() { printf 'FAIL: %s\n' "$*" >&2; FAILED=1; }

LEAF="$WORK/cert1.pem"

echo "== 证书文件 =="
echo "  路径:     $CERT"
echo "  证书数量: $COUNT（#1 为叶子，其余为链）"
echo ""

NOT_BEFORE="$(x509_field "$LEAF" -startdate | sed 's/^notBefore=//')"
NOT_AFTER="$(x509_field "$LEAF" -enddate | sed 's/^notAfter=//')"
SERIAL="$(x509_field "$LEAF" -serial | sed 's/^serial=//')"
LEAF_PIN="$(pin_of_cert "$LEAF")" || die "无法从叶子证书推导 SPKI pin（文件是否可解析？）"

NOW_EPOCH="$(date -u +%s)"
END_EPOCH="$(not_after_epoch "$LEAF")"
BEGIN_EPOCH="$(date -u -d "$NOT_BEFORE" +%s)"
DAYS_LEFT=$(( (END_EPOCH - NOW_EPOCH) / 86400 ))

x509_field "$LEAF" -text > "$WORK/leaf.txt"
KEY_DESC="$(sed -n 's/^ *Public Key Algorithm: *//p' "$WORK/leaf.txt" | head -n 1)"
CURVE="$(sed -n 's/^ *ASN1 OID: *//p' "$WORK/leaf.txt" | head -n 1)"

echo "== 叶子证书 =="
echo "  subject=    $(x509_field "$LEAF" -subject | sed 's/^subject=//')"
echo "  issuer=     $(x509_field "$LEAF" -issuer | sed 's/^issuer=//')"
echo "  serial=     $SERIAL"
echo "  公钥=       ${KEY_DESC}${CURVE:+ ($CURVE)}"
echo "  not_before= $NOT_BEFORE"
echo "  not_after=  $NOT_AFTER"
echo "  days_left=  $DAYS_LEFT"
echo ""

# ---- SAN ---------------------------------------------------------------
SAN_ACTUAL="$(san_lines "$LEAF")"
echo "== SAN =="
if [ -z "$SAN_ACTUAL" ]; then
  echo "  （无）"
else
  printf '%s\n' "$SAN_ACTUAL" | sed 's/^/  /'
fi
echo ""
[ -n "$SAN_ACTUAL" ] || fail "证书没有 subjectAltName（现代 TLS 客户端不看 CN，等于没有可用名字）"

san_has() { printf '%s\n' "$SAN_ACTUAL" | grep -qixF "$1"; }

for want in ${EXPECT_DNS+"${EXPECT_DNS[@]}"}; do
  san_has "DNS:$want" || fail "SAN 缺少 DNS:$want"
done
for want in ${EXPECT_IP+"${EXPECT_IP[@]}"}; do
  san_has "IP:$want" || fail "SAN 缺少 IP:$want"
done

# ---- pin ---------------------------------------------------------------
echo "== SPKI pin（SHA-256，小写 hex）=="
echo "  leaf_spki_pin=$LEAF_PIN"
if [ "$COUNT" -ge 2 ]; then
  ISSUER_PIN="$(pin_of_cert "$WORK/cert2.pem")" || die "无法从链上第 2 张证书推导 SPKI pin"
  echo "  issuer_spki_pin=$ISSUER_PIN"
  echo "  （issuer = 链上第 2 张。目标架构客户端钉的就是它；现役客户端钉 leaf_spki_pin。）"
fi
echo ""

# ---- 链 ----------------------------------------------------------------
echo "== 签发链 =="
i=1
while [ "$i" -le "$COUNT" ]; do
  C="$WORK/cert$i.pem"
  x509_field "$C" -text > "$WORK/c$i.txt"
  if grep -q 'CA:TRUE' "$WORK/c$i.txt"; then ROLE="CA  "; else ROLE="叶子"; fi
  echo "  #$i [$ROLE] $(x509_field "$C" -subject | sed 's/^subject=//')"
  echo "      serial=$(x509_field "$C" -serial | sed 's/^serial=//') spki=$(pin_of_cert "$C")"
  i=$((i + 1))
done
echo ""

# ---- 链校验 -------------------------------------------------------------
# 三种情形，结论等级不同（"验到根" 与 "只验到中间 CA" 不能混为一谈）：
#   1. 文件里含自签证书  → 以它为锚验到根，硬断言；
#   2. 给了 --pki        → 以 <pki>/root/ca.crt 为锚验到根，硬断言；
#   3. 只有叶子+中间     → 只能验「叶子确实由这张中间 CA 签的」，锚是中间 CA 自己，
#                          根没参与。这是 PARTIAL：能抓出「证书与中间 CA 不配套」，
#                          抓不出「中间 CA 本身是伪造的」，所以只能告警不能当通过。
ROOT_ANCHOR=""
i=1
while [ "$i" -le "$COUNT" ]; do
  S="$(x509_field "$WORK/cert$i.pem" -subject | sed 's/^subject=//')"
  I="$(x509_field "$WORK/cert$i.pem" -issuer | sed 's/^issuer=//')"
  if [ "$S" = "$I" ]; then ROOT_ANCHOR="$i"; break; fi
  i=$((i + 1))
done

VERIFY_LEVEL=""
TRUST_DESC=""
UNTRUSTED="$WORK/untrusted.pem"
: > "$UNTRUSTED"

if [ -n "$ROOT_ANCHOR" ]; then
  TRUST="$WORK/cert$ROOT_ANCHOR.pem"
  TRUST_DESC="文件内的自签证书（#$ROOT_ANCHOR）"
  i=2
  while [ "$i" -le "$COUNT" ]; do
    [ "$i" -ne "$ROOT_ANCHOR" ] && cat "$WORK/cert$i.pem" >> "$UNTRUSTED"
    i=$((i + 1))
  done
  VERIFY_LEVEL="ROOT"
elif [ -n "$PKI_DIR" ]; then
  TRUST="$PKI_DIR/root/ca.crt"
  [ -s "$TRUST" ] || die "找不到信任锚 $TRUST"
  TRUST_DESC="$TRUST"
  i=2
  while [ "$i" -le "$COUNT" ]; do cat "$WORK/cert$i.pem" >> "$UNTRUSTED"; i=$((i + 1)); done
  for f in "$PKI_DIR"/intermediate/*/ca.crt; do [ -s "$f" ] && cat "$f" >> "$UNTRUSTED"; done
  VERIFY_LEVEL="ROOT"
elif [ "$COUNT" -ge 2 ]; then
  TRUST="$WORK/cert$COUNT.pem"
  TRUST_DESC="文件内最末一张（#$COUNT，中间 CA）"
  i=2
  while [ "$i" -lt "$COUNT" ]; do cat "$WORK/cert$i.pem" >> "$UNTRUSTED"; i=$((i + 1)); done
  VERIFY_LEVEL="ISSUER"
fi

VERIFY_OK=0
# ISSUER 档要 -partial_chain：否则 OpenSSL 会坚持把链走到自签根，而这里的信任锚
# 恰恰是一张非自签的中间 CA，于是「叶子确实由它签发」这种情况会被判失败。
partial_flag=""
[ "$VERIFY_LEVEL" = "ISSUER" ] && partial_flag="-partial_chain"
if [ -n "$VERIFY_LEVEL" ]; then
  if [ -s "$UNTRUSTED" ]; then
    openssl verify $partial_flag -CAfile "$(native_path "$TRUST")" -untrusted "$(native_path "$UNTRUSTED")" \
      "$(native_path "$LEAF")" >/dev/null 2>&1 && VERIFY_OK=1
  else
    openssl verify $partial_flag -CAfile "$(native_path "$TRUST")" "$(native_path "$LEAF")" >/dev/null 2>&1 \
      && VERIFY_OK=1
  fi
fi

echo "== 链校验 =="
case "$VERIFY_LEVEL" in
  ROOT)
    echo "  信任锚：$TRUST_DESC → $([ "$VERIFY_OK" -eq 1 ] && echo OK || echo FAILED)"
    [ "$VERIFY_OK" -eq 1 ] || fail "证书链校验失败"
    ;;
  ISSUER)
    echo "  信任锚：$TRUST_DESC → $([ "$VERIFY_OK" -eq 1 ] && echo OK || echo FAILED)（仅验到中间 CA）"
    if [ "$VERIFY_OK" -eq 1 ]; then
      warn "只验证了「叶子由这张中间 CA 签发」；根没参与，中间 CA 本身的真伪请用 --pki 复验"
    else
      fail "叶子证书不是这张中间 CA 签的（或链顺序不对）"
    fi
    ;;
  *)
    echo "  无：文件里只有叶子证书且没给 --pki"
    fail "缺少签发链，无法验证（给完整 server.pem，或加 --pki）"
    ;;
esac
echo ""

# ---- 有效期断言 ---------------------------------------------------------
if [ "$BEGIN_EPOCH" -gt "$NOW_EPOCH" ]; then
  fail "证书尚未生效（notBefore=$NOT_BEFORE）"
fi
if [ "$DAYS_LEFT" -lt 0 ]; then
  fail "证书已过期（notAfter=$NOT_AFTER）"
elif [ "$DAYS_LEFT" -lt 14 ]; then
  warn "证书将在 $DAYS_LEFT 天内过期，安排续期（见 docs/cert-rotation.md §2）"
fi
if [ "$DAYS_LEFT" -lt "$MIN_DAYS" ]; then
  fail "剩余有效期 $DAYS_LEFT 天，低于 --min-days $MIN_DAYS"
fi

echo "== 结论 =="
if [ "$FAILED" -eq 0 ]; then
  echo "  OK。部署后 install-signaling.sh --production 打印的 pin 必须是：$LEAF_PIN"
  exit 0
fi
echo "  FAILED：上面有断言未通过，不要部署这张证书。" >&2
exit 1
