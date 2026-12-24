#!/usr/bin/env bash
# 为信令服务生成一套**独立**的服务器证书（叶子 + 签发 CA）与客户端要用的 endpoint.json / manifest。
#
# 用法（在打包机上跑；需要 Go + openssl）：
#   bash tools/deploy/aws-ubuntu22/gen-server-cert.sh \
#        --hosts signal.example.com,203.0.113.10,127.0.0.1,localhost --port 8443
#   bash tools/deploy/aws-ubuntu22/gen-server-cert.sh --hosts 127.0.0.1,localhost --force
#
# 这套证书来自仓库里的 `cmd/devcert`（自签 CA + ECDSA P-256 叶子），定位是**没有域名与
# 企业 PKI 时的可交付方案**：客户端拿到 pin 就能校验身份，代价是 pin 必须带外分发。
# 有域名之后换成 Let's Encrypt / step-ca 的做法见 docs/signaling-pki.md。
#
# 重要事实（写在这里免得被误解）：
#   - 客户端钉的是**签发 CA**的 SPKI pin，不是叶子；
#   - devcert 不保存 CA 私钥，所以「只换叶子」做不到 —— 改 --hosts 就等于换一整套身份、
#     换 pin。改完必须把新的 endpoint.json / pin 一起下发，否则老客户端全部 TLS_PIN_MISMATCH；
#   - 因此本脚本**默认拒绝覆盖已有证书**，覆盖必须显式 --force（pin 变化是要人确认的事）。
#
# 产物：
#   <out>/tls/{ca.pem,server.pem,server.key,server.pin,server-leaf.pin}
#   <out>/endpoint.json                    客户端配置（未签名，host/port/pins 同源）
#   <out>/pki/manifest.unsigned.json       待签名 manifest（带 signing_key_id）
#   <out>/pki/manifest.json                已签名 manifest（验签通过）
#   <out>/pki/manifest-pub.pem             manifest 验签公钥（要内置进客户端）
#   <repo>/dist/signaling-secrets/<key>.key manifest 签名私钥（0600，**不得**进部署包/仓库）
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
SIGNALING_DIR="$REPO/server/signaling"

HOSTS="127.0.0.1,localhost"
HOST=""
PORT="8443"
OUT_DIR="$REPO/dist/signaling-deploy"
KEY_ID="nycd-prod-2026b"
FORCE=0
PUBLISH=0

while [ "$#" -gt 0 ]; do
  case "$1" in
    --hosts) HOSTS="${2:?--hosts 需要值}"; shift 2 ;;
    --host) HOST="${2:?--host 需要值}"; shift 2 ;;
    --port) PORT="${2:?--port 需要值}"; shift 2 ;;
    --out)
      OUT_ARG="${2:?--out 需要值}"
      mkdir -p "$(dirname "$OUT_ARG")"
      OUT_DIR="$(cd "$(dirname "$OUT_ARG")" && pwd)/$(basename "$OUT_ARG")"
      shift 2 ;;
    --key-id) KEY_ID="${2:?--key-id 需要值}"; shift 2 ;;
    --force) FORCE=1; shift ;;
    # 把签名 manifest 与验签公钥同步进仓库 pki/（客户端内置的公开物）。默认不动仓库。
    --publish-repo) PUBLISH=1; shift ;;
    -h|--help) sed -n '2,12p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2; exit 0 ;;
    *) echo "gen-server-cert: 未知选项 $1" >&2; exit 2 ;;
  esac
done

# --hosts/--host 会直接插值进 endpoint.json / manifest 的 JSON 字符串：只接受合法 DNS/IP，
# 含引号、反斜杠、换行或空格的输入会让生成的 JSON 非法（脚本以 root 跑，不能靠调用方自觉）。
valid_host() {
  local h="$1"
  [ -n "$h" ] || return 1
  if printf '%s' "$h" | grep -Eq '^([0-9]{1,3}\.){3}[0-9]{1,3}$'; then
    return 0
  fi
  if printf '%s' "$h" | grep -Eq '^[0-9A-Fa-f:]+$' && [[ "$h" == *:* ]]; then
    return 0
  fi
  printf '%s' "$h" | grep -Eq '^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?)*$'
}
case "$HOSTS" in
  *$'\n'*|*$'\r'*) echo "gen-server-cert: --hosts 不能含换行" >&2; exit 2 ;;
esac
IFS=',' read -r -a HOST_TOKENS <<< "$HOSTS"
if [ "${#HOST_TOKENS[@]}" -eq 0 ]; then
  echo "gen-server-cert: --hosts 为空" >&2
  exit 2
fi
for h in "${HOST_TOKENS[@]}"; do
  if ! valid_host "$h"; then
    echo "gen-server-cert: --hosts 含非法主机名/IP：'$h'" >&2
    exit 2
  fi
done
[ -n "$HOST" ] || HOST="${HOSTS%%,*}"
case "$HOST" in
  *$'\n'*|*$'\r'*) echo "gen-server-cert: --host 不能含换行" >&2; exit 2 ;;
esac
if ! valid_host "$HOST"; then
  echo "gen-server-cert: --host 不是合法主机名/IP：'$HOST'" >&2
  exit 2
fi
if ! printf '%s' "$PORT" | grep -Eq '^[0-9]{1,5}$'; then
  echo "gen-server-cert: --port 必须是数字（收到 '$PORT'）" >&2; exit 2
fi
if ! printf '%s' "$KEY_ID" | grep -Eq '^[a-z0-9][a-z0-9._-]{0,63}$'; then
  echo "gen-server-cert: --key-id 只允许小写 ASCII a-z 0-9 . _ -" >&2; exit 2
fi
command -v go >/dev/null 2>&1 || { echo "gen-server-cert: 需要 go（devcert/manifesttool 是仓库里的 Go 命令）" >&2; exit 1; }
command -v openssl >/dev/null 2>&1 || { echo "gen-server-cert: 需要 openssl（pin 交叉核对）" >&2; exit 1; }

mkdir -p "$OUT_DIR/tls" "$OUT_DIR/pki"
SECRETS_DIR="${SECRETS_DIR:-$REPO/dist/signaling-secrets}"
mkdir -p "$SECRETS_DIR"
chmod 700 "$SECRETS_DIR" 2>/dev/null || true

CA_PIN_EXISTING=""
if [ -s "$OUT_DIR/tls/server.pem" ]; then
  CA_PIN_EXISTING="$(tr -d '[:space:]' < "$OUT_DIR/tls/server.pin" 2>/dev/null || true)"
  if [ "$FORCE" -ne 1 ]; then
    echo "FAIL: $OUT_DIR/tls/server.pem 已存在（pin=${CA_PIN_EXISTING:0:16}…）。" >&2
    echo "      换证书 = 换 pin = 所有客户端要更新 endpoint.json。确认要换就加 --force。" >&2
    exit 1
  fi
  echo "WARN: --force：重新签发会换 pin（旧 pin ${CA_PIN_EXISTING:0:16}… 作废）" >&2
fi

native_path() {
  if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi
}
pin_of() {
  openssl x509 -in "$(native_path "$1")" -noout -pubkey 2>/dev/null \
    | openssl pkey -pubin -outform DER 2>/dev/null \
    | openssl dgst -sha256 -hex 2>/dev/null | sed 's/^.*= *//' | tr 'A-F' 'a-f' | tr -d '[:space:]'
}

echo "== 生成服务器证书（devcert）=="
echo "  hosts=$HOSTS"
echo "  out=$OUT_DIR/tls"

GEN_LOG="$(mktemp)"
trap 'rm -f "$GEN_LOG"' EXIT
( cd "$SIGNALING_DIR" && go run ./cmd/devcert -out "$(native_path "$OUT_DIR/tls")" -hosts "$HOSTS" ) | tee "$GEN_LOG"
DEVCERT_PIN="$(sed -n 's/^pin=//p' "$GEN_LOG" | tr -d '[:space:]')"

chmod 600 "$OUT_DIR/tls/server.key"
chmod 644 "$OUT_DIR/tls/ca.pem" "$OUT_DIR/tls/server.pem"

CA_PIN="$(pin_of "$OUT_DIR/tls/ca.pem")"
LEAF_PIN="$(pin_of "$OUT_DIR/tls/server.pem")"
for pair in "CA:$CA_PIN" "leaf:$LEAF_PIN"; do
  if ! printf '%s' "${pair#*:}" | grep -Eq '^[0-9a-f]{64}$'; then
    echo "FAIL: 无法从证书推导 ${pair%%:*} pin（证书是否可解析？）" >&2
    exit 1
  fi
done
# 两套实现算同一个 pin（Go 的 devcert 与 openssl 的 SPKI 摘要）：对不上说明哪一边的对象选错了。
if [ "$DEVCERT_PIN" != "$CA_PIN" ]; then
  echo "FAIL: devcert 打印的 pin（${DEVCERT_PIN:0:16}…）与 openssl 从 ca.pem 推出的（${CA_PIN:0:16}…）不一致" >&2
  exit 1
fi
printf '%s\n' "$CA_PIN" > "$OUT_DIR/tls/server.pin"
printf '%s\n' "$LEAF_PIN" > "$OUT_DIR/tls/server-leaf.pin"
echo "  pin(签发 CA)=$CA_PIN"
echo "  pin(叶子)    =$LEAF_PIN"

NOT_AFTER_RAW="$(openssl x509 -in "$(native_path "$OUT_DIR/tls/server.pem")" -noout -enddate | cut -d= -f2)"
NOT_AFTER="$(date -u -d "$NOT_AFTER_RAW" +%Y-%m-%dT%H:%M:%SZ)"
NOT_BEFORE_RAW="$(openssl x509 -in "$(native_path "$OUT_DIR/tls/server.pem")" -noout -startdate | cut -d= -f2)"
NOT_BEFORE="$(date -u -d "$NOT_BEFORE_RAW" +%Y-%m-%dT%H:%M:%SZ)"
NOW="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
VERSION="$(date -u +%Y%m%d)"

# endpoint.json：host / port / pins 是同一个对象，整体替换（docs/endpoint-config.md §1）。
cat > "$OUT_DIR/endpoint.json" <<EOF
{
  "schema": 1,
  "version": $VERSION,
  "endpoints": [
    { "host": "$HOST", "port": $PORT, "pins": ["$CA_PIN"] }
  ],
  "valid_from": "$NOW",
  "valid_until": "$NOT_AFTER"
}
EOF

# manifest：同一份配置 + signing_key_id，交给 manifesttool 签名。
cat > "$OUT_DIR/pki/manifest.unsigned.json" <<EOF
{
  "schema": 1,
  "version": $VERSION,
  "endpoints": [
    { "host": "$HOST", "port": $PORT, "pins": ["$CA_PIN"] }
  ],
  "valid_from": "$NOW",
  "valid_until": "$NOT_AFTER",
  "signing_key_id": "$KEY_ID"
}
EOF

echo
echo "== manifest 签名（私钥留在 $SECRETS_DIR，不进部署包）=="
MANIFEST_KEY="$SECRETS_DIR/$KEY_ID.key"
SPKI_HEX=""
if [ ! -s "$MANIFEST_KEY" ]; then
  ( cd "$SIGNALING_DIR" && go run ./cmd/manifesttool gen-key --out "$(native_path "$MANIFEST_KEY")" --key-id "$KEY_ID" ) | tee "$GEN_LOG"
  SPKI_HEX="$(sed -n 's/^public_key_spki_hex=//p' "$GEN_LOG" | tr -d '[:space:]')"
  chmod 600 "$MANIFEST_KEY" 2>/dev/null || true
else
  echo "  复用已有签名私钥: $MANIFEST_KEY"
  # 与 gen-key 的输出同口径：SPKI DER 的 hex（不是它的 SHA-256）。
  SPKI_HEX="$(openssl pkey -in "$(native_path "$MANIFEST_KEY")" -pubout -outform DER 2>/dev/null | od -An -tx1 | tr -d ' \n' || true)"
fi
openssl pkey -in "$(native_path "$MANIFEST_KEY")" -pubout -out "$(native_path "$OUT_DIR/pki/manifest-pub.pem")"
( cd "$SIGNALING_DIR" && go run ./cmd/manifesttool sign \
    --key "$(native_path "$MANIFEST_KEY")" \
    --in "$(native_path "$OUT_DIR/pki/manifest.unsigned.json")" \
    --out "$(native_path "$OUT_DIR/pki/manifest.json")" )
( cd "$SIGNALING_DIR" && go run ./cmd/manifesttool verify \
    --manifest "$(native_path "$OUT_DIR/pki/manifest.json")" \
    --key-id "$KEY_ID" \
    --pub "$(native_path "$OUT_DIR/pki/manifest-pub.pem")" >/dev/null )
echo "  manifest 验签通过: $OUT_DIR/pki/manifest.json"

# 部署包里不留私钥：这里再兜一次底，防止有人把 secrets 目录指到包里。
find "$OUT_DIR" -name '*.key' -type f -print0 2>/dev/null | while IFS= read -r -d '' k; do
  case "$k" in
    "$OUT_DIR/tls/server.key") ;;
    *) echo "FAIL: 部署包里出现了不该有的私钥：$k" >&2; exit 1 ;;
  esac
done

# 包里有 SHA256SUMS 就刷新一遍：证书是打包之后生成的，不刷新的话"校验和"只覆盖了
# 一半文件，而 predeploy 会把这种包判成"传输中被改过"。
if [ -f "$OUT_DIR/SHA256SUMS" ]; then
  ( cd "$OUT_DIR" && find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS )
  echo "已刷新 SHA256SUMS（$OUT_DIR/SHA256SUMS）"
fi

echo
if [ "$PUBLISH" -eq 1 ]; then
  mkdir -p "$REPO/pki"
  install -m 0644 "$OUT_DIR/pki/manifest.json" "$REPO/pki/manifest.json"
  install -m 0644 "$OUT_DIR/pki/manifest-pub.pem" "$REPO/pki/manifest-pub.pem"
  echo "已同步到仓库：$REPO/pki/manifest.json、manifest-pub.pem（记得提交）"
fi

echo "== 完成 =="
echo "  证书:        $OUT_DIR/tls/server.pem（叶子 + 签发 CA）, server.key(0600)"
echo "  客户端 pin:  $CA_PIN      <- 写进 endpoint.json 的 pins"
echo "  叶子 pin:    $LEAF_PIN（切换期旧客户端口径）"
echo "  有效期:      $NOT_BEFORE .. $NOT_AFTER"
echo "  endpoint:    $OUT_DIR/endpoint.json（host=$HOST port=$PORT）"
echo "  manifest:    $OUT_DIR/pki/manifest.json（key_id=$KEY_ID）"
echo "  验签公钥:    $OUT_DIR/pki/manifest-pub.pem"
echo "  签名私钥:    $MANIFEST_KEY（0600，离线保管；丢了就用新 key_id 重签并内置新公钥）"
if [ -n "$SPKI_HEX" ]; then echo "  验签公钥(SPKI hex，内置进客户端用): ${SPKI_HEX:0:32}…"; fi
echo
echo "  注意：三端内置公钥表当前是 key_id=nycd-prod-2026b（pki/manifest-pub.pem）。"
echo "        换 --key-id 就等于换信任锚：必须先把新公钥内置进三端并发版，否则新 manifest 会被拒。"
echo "        在那之前，客户端用 endpoint.json 的 pins（未签名配置）即可。"
