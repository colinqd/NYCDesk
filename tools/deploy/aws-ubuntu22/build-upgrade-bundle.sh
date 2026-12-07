#!/usr/bin/env bash
# 打「远程升级包」：每个架构一个 tar.gz + 一份签名的升级清单。
#
# 用法（打包机上跑，需要 go / openssl / tar / sha256sum）：
#   bash tools/deploy/aws-ubuntu22/build-upgrade-bundle.sh \
#        --package dist/signaling-deploy --version 0.5.0 \
#        --base-url https://signal.example.com/upgrade \
#        --min-from 0.4.0 --channel prod \
#        --key /secure/nycd-upgrade-2026a.key --key-id nycd-upgrade-2026a
#
# 可选：--apk app-release.apk（universal APK：同一份产物登记 android-arm64 与 android-armv7）
#       --out dist/upgrade（默认）
#
# 产物布局（OUT_DIR/）：
#   nycdesk-server-<ver>-linux-<arch>.tar.gz   bin/ 三个二进制 + SHA256SUMS + VERSION
#   app-<ver>.apk                              （给了 --apk 才有，原样复制）
#   manifest.unsigned.json                     待签清单
#   manifest.json                              签名并自验过的清单
#   upgrade-pub.pem                            验签公钥（随部署包安装）
#
# 纪律：私钥只读不打印；签完立刻用 upgrade-verify 复核，不把"签了"当成"签对了"。
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
PKG="$REPO/dist/signaling-deploy"
OUT_DIR="$REPO/dist/upgrade"
VERSION=""
BASE_URL=""
MIN_FROM=""
CHANNEL="prod"
KEY=""
KEY_ID=""
APK=""
ARCHS="amd64 arm64"
PLATFORMS=""   # 额外登记的平台（给 --apk 用）

die() { echo "build-upgrade-bundle: $*" >&2; exit 2; }

# tar 是原生程序：`-f /c/...` 会被它当成「远程主机 c」，报 Cannot connect to C:。
# 与 build-deploy.sh 的 native_path 同一条规矩。
native_path() {
  if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi
}

# GNU tar 把输出路径里的 `C:` 当远程主机（"Cannot connect to C:"），即使路径来自 cygpath。
# --force-local 关掉这个解析；非 GNU tar 不认这个参数，所以按版本决定加不加。
TAR_FLAGS=""
if tar --version 2>/dev/null | grep -q "GNU tar"; then TAR_FLAGS="--force-local"; fi

while [ "$#" -gt 0 ]; do
  case "$1" in
    --package) PKG="${2:?--package 需要目录}"; shift 2 ;;
    --out) OUT_DIR="${2:?--out 需要目录}"; shift 2 ;;
    --version) VERSION="${2:?--version 需要值}"; shift 2 ;;
    --base-url) BASE_URL="${2:?--base-url 需要值}"; shift 2 ;;
    --min-from) MIN_FROM="${2:?--min-from 需要值}"; shift 2 ;;
    --channel) CHANNEL="${2:?--channel 需要值}"; shift 2 ;;
    --key) KEY="${2:?--key 需要路径}"; shift 2 ;;
    --key-id) KEY_ID="${2:?--key-id 需要值}"; shift 2 ;;
    --apk) APK="${2:?--apk 需要路径}"; shift 2 ;;
    --arch) ARCHS="${2:?--arch 需要 amd64|arm64|both}"; shift 2 ;;
    -h|--help) sed -n '2,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2; exit 0 ;;
    *) die "未知选项 $1" ;;
  esac
done

[ -n "$VERSION" ] || die "必须给 --version（semver）"
printf '%s' "$VERSION" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+([-+][0-9A-Za-z.+-]+)?$' || die "--version 必须是 semver"
[ -n "$BASE_URL" ] || die "必须给 --base-url（https）"
printf '%s' "$BASE_URL" | grep -Eq '^https://' || die "--base-url 必须是 https"
[ -n "$MIN_FROM" ] || die "必须给 --min-from（低于它的部署要先重装）"
[ -f "$KEY" ] || die "找不到签名私钥 $KEY"
[ -n "$KEY_ID" ] || die "必须给 --key-id"
[ -d "$PKG/bin" ] || die "$PKG/bin 不存在（先跑 build-deploy.sh）"
case "$ARCHS" in both|all) ARCHS="amd64 arm64" ;; esac

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
ARTIFACTS=""   # 逗号分隔的 JSON 片段

add_artifact() {  # <platform> <path> <public-name>
  local platform="$1" path="$2" name="$3"
  local digest size
  digest="$(sha256sum "$(native_path "$path")" | awk '{print $1}')"
  size="$(stat -c %s "$path" 2>/dev/null || stat -f %z "$path")"
  [ "$size" -gt 0 ] || die "$path 是空文件"
  local entry
  entry="{\"platform\":\"$platform\",\"url\":\"$BASE_URL/$name\",\"sha256\":\"$digest\",\"size\":$size}"
  ARTIFACTS="${ARTIFACTS:+$ARTIFACTS,}$entry"
}

echo "== 打升级包 =="
echo "  version=$VERSION channel=$CHANNEL min_from=$MIN_FROM"
echo "  base=$BASE_URL"
for arch in $ARCHS; do
  stage="$WORK/linux-$arch"
  mkdir -p "$stage/bin"
  for binary in "signaling-linux-$arch" "muxd-linux-$arch" "nycdesk-relay-linux-$arch"; do
    [ -f "$PKG/bin/$binary" ] || die "部署包里缺 $binary（build-deploy.sh 没打这个架构？）"
    cp "$PKG/bin/$binary" "$stage/bin/$binary"
    chmod 0755 "$stage/bin/$binary"
  done
  echo "app_version=$VERSION" > "$stage/VERSION"
  ( cd "$stage" && sha256sum bin/* > SHA256SUMS )
  name="nycdesk-server-$VERSION-linux-$arch.tar.gz"
  tar $TAR_FLAGS -czf "$(native_path "$OUT_DIR/$name")" -C "$stage" bin SHA256SUMS VERSION
  add_artifact "linux-$arch" "$OUT_DIR/$name" "$name"
  echo "  $name"
done

if [ -n "$APK" ]; then
  [ -f "$APK" ] || die "找不到 APK：$APK"
  cp "$APK" "$OUT_DIR/app-$VERSION.apk"
  # universal APK：同一份产物同时满足两个 ABI，清单里就登记两条同 url 的条目。
  add_artifact "android-arm64" "$OUT_DIR/app-$VERSION.apk" "app-$VERSION.apk"
  add_artifact "android-armv7" "$OUT_DIR/app-$VERSION.apk" "app-$VERSION.apk"
  echo "  app-$VERSION.apk（登记 android-arm64 + android-armv7）"
fi

# 公钥与待签清单：openssl 只从私钥推导公钥，私钥内容不进任何产物。
openssl pkey -in "$KEY" -pubout -out "$OUT_DIR/upgrade-pub.pem" 2>/dev/null || die "从私钥导出公钥失败"
cat > "$OUT_DIR/manifest.unsigned.json" <<JSON
{"schema":1,"channel":"$CHANNEL","version":"$VERSION","released_at":"$(date -u +%Y-%m-%dT%H:%M:%SZ)","min_from_version":"$MIN_FROM","signing_key_id":"$KEY_ID","artifacts":[$ARTIFACTS]}
JSON

cd "$REPO/server/signaling"
go run ./cmd/manifesttool upgrade-sign \
  --key "$KEY" --in "$OUT_DIR/manifest.unsigned.json" --out "$OUT_DIR/manifest.json" --key-id "$KEY_ID" 2>&1 | sed 's/^/  /'

# 每个平台都按"从 min_from 升"的口径复核一遍：签出来的清单必须能得出"可升级"。
for platform in $(printf '%s' "$ARTIFACTS" | tr ',' '\n' | sed -n 's/.*"platform":"\([^"]*\)".*/\1/p'); do
  go run ./cmd/manifesttool upgrade-verify \
    --manifest "$OUT_DIR/manifest.json" --key-id "$KEY_ID" --pub "$OUT_DIR/upgrade-pub.pem" \
    --platform "$platform" --version "$MIN_FROM" --channel "$CHANNEL" | sed 's/^/  /'
done

echo
echo "== 产物 =="
( cd "$OUT_DIR" && find . -maxdepth 1 -type f | sort | sed 's/^/  /' )
echo
echo "下一步：把 manifest.json / upgrade-pub.pem 与 tar.gz（以及 apk）放到 $BASE_URL/ 对应的静态目录，"
echo "        服务器上装 upgrade-pub.pem 到 /opt/nycdesk/signaling/pki/，然后先跑 --check。"
