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
ARCHS_EXPLICIT=0   # --arch 显式给了吗？显式给了就按它要，缺产物报错而不是悄悄缩水
PLATFORMS=""   # 额外登记的平台（给 --apk 用）

die() { echo "build-upgrade-bundle: $*" >&2; exit 2; }

# tar 是原生程序：`-f /c/...` 会被它当成「远程主机 c」，报 Cannot connect to C:。
# 与 build-deploy.sh 的 native_path 同一条规矩。
native_path() {
  if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi
}

# openssl / go 是**原生**程序（不是 MSYS 的 sh），它们不认识 `/d/...` 这种 MSYS 路径：
# 传进去的 --key / --in / --out 会变成"文件不存在"，而报错还得靠人眼分辨到底是路径问题
# 还是密钥问题。交给它们的路径一律先转成 Windows 形式。
native_exe_path() {
  if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s' "$1"; fi
}

# GNU tar 把输出路径里的 `C:` 当远程主机（"Cannot connect to C:"），即使路径来自 cygpath。
# --force-local 关掉这个解析；非 GNU tar 不认这个参数，所以按版本决定加不加。
TAR_FLAGS=""
if tar --version | grep -q "GNU tar"; then TAR_FLAGS="--force-local"; fi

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
    --arch) ARCHS="${2:?--arch 需要 amd64|arm64|both}"; ARCHS_EXPLICIT=1; shift 2 ;;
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
# 一个架构算"打得了"的唯一判据是三个二进制都在：缺一个就打一个不完整的包，
# 装上去之后 --apply 会在替换阶段才发现少件，那时已经重启过服务了。
arch_complete() {
  local arch="$1" binary
  for binary in "signaling-linux-$arch" "muxd-linux-$arch" "nycdesk-relay-linux-$arch"; do
    [ -f "$PKG/bin/$binary" ] || return 1
  done
}

missing_binaries() {
  local arch="$1" binary out=""
  for binary in "signaling-linux-$arch" "muxd-linux-$arch" "nycdesk-relay-linux-$arch"; do
    [ -f "$PKG/bin/$binary" ] || out="$out $binary"
  done
  printf '%s' "${out# }"
}

available_archs() {
  local arch out=""
  for arch in amd64 arm64; do
    if arch_complete "$arch"; then out="$out $arch"; fi
  done
  printf '%s' "${out# }"
}

case "$ARCHS" in
  both|all) ARCHS="amd64 arm64" ;;
  amd64|arm64|"amd64 arm64"|"arm64 amd64") ;;
  *) die "--arch 只接受 amd64|arm64|both，收到 \"$ARCHS\"" ;;
esac

if [ "$ARCHS_EXPLICIT" -eq 0 ]; then
  # 默认：只打**打得了**的架构。Windows 打包机上通常只有本机架构的二进制，
  # 默认硬要两个会让"我只是想出一个包"直接失败。
  ARCHS="$(available_archs)"
  if [ -z "$ARCHS" ]; then
    die "部署包里没有任何架构的完整二进制（$PKG/bin）：$(ls -1 "$PKG/bin" 2>&1 | tr '\n' ' ')"
  fi
  echo "  arch=$ARCHS（自动：$PKG/bin 里三个二进制齐的架构）"
else
  for arch in $ARCHS; do
    if ! arch_complete "$arch"; then
      die "--arch $arch 缺产物：$PKG/bin 里没有 $(missing_binaries "$arch")；已有的完整架构：$(available_archs)"
    fi
  done
fi

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
ARTIFACTS=""   # 逗号分隔的 JSON 片段

add_artifact() {  # <platform> <path> <public-name>
  local platform="$1" path="$2" name="$3"
  local digest size
  digest="$(sha256sum "$(native_path "$path")" | awk '{print $1}')"
  # stat 的两种写法互不兼容（GNU -c / BSD -f）。只探测一次能力，真正取值时不再吞 stderr：
  # 静默重定向会把"文件其实是 0 字节"和"stat 根本不认这个参数"变成同一句话。
  if stat -c %s "$(native_path "$path")" >/dev/null 2>&1; then
    size="$(stat -c %s "$(native_path "$path")")"
  else
    size="$(stat -f %z "$(native_path "$path")")"
  fi
  [ -n "$size" ] || die "取不到 $path 的大小（stat 两种写法都失败）"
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
openssl pkey -in "$(native_exe_path "$KEY")" -pubout -out "$(native_exe_path "$OUT_DIR/upgrade-pub.pem")"   || die "从私钥导出公钥失败（私钥路径 $(native_exe_path "$KEY")；openssl 是原生程序，给它的必须是 Windows 路径）"
cat > "$OUT_DIR/manifest.unsigned.json" <<JSON
{"schema":1,"channel":"$CHANNEL","version":"$VERSION","released_at":"$(date -u +%Y-%m-%dT%H:%M:%SZ)","min_from_version":"$MIN_FROM","signing_key_id":"$KEY_ID","artifacts":[$ARTIFACTS]}
JSON

cd "$REPO/server/signaling"
go run ./cmd/manifesttool upgrade-sign \
  --key "$(native_exe_path "$KEY")" --in "$(native_exe_path "$OUT_DIR/manifest.unsigned.json")" \
  --out "$(native_exe_path "$OUT_DIR/manifest.json")" --key-id "$KEY_ID" 2>&1 | sed 's/^/  /'

# 每个平台都按"从 min_from 升"的口径复核一遍：签出来的清单必须能得出"可升级"。
for platform in $(printf '%s' "$ARTIFACTS" | tr ',' '\n' | sed -n 's/.*"platform":"\([^"]*\)".*/\1/p'); do
  go run ./cmd/manifesttool upgrade-verify \
    --manifest "$(native_exe_path "$OUT_DIR/manifest.json")" --key-id "$KEY_ID" \
    --pub "$(native_exe_path "$OUT_DIR/upgrade-pub.pem")" \
    --platform "$platform" --version "$MIN_FROM" --channel "$CHANNEL" | sed 's/^/  /'
done

echo
echo "== 产物 =="
( cd "$OUT_DIR" && find . -maxdepth 1 -type f | sort | sed 's/^/  /' )
echo
echo "下一步：把 manifest.json 与 tar.gz（以及 apk）放进**信令**机的 /var/lib/nycdesk/upgrade/（755 root:nycdesk），"
echo "        由信令进程以 https 托管（-upgrade-dir；入口 muxd 不托管，它不终止 TLS）；"
echo "        upgrade-pub.pem 装到 /opt/nycdesk/signaling/pki/，CA 在 /opt/nycdesk/signaling/tls/ca.pem（--check --ca）。"
