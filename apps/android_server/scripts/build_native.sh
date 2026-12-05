#!/usr/bin/env bash
# 交叉编译手机端服务器的四个 Go 二进制，放进 app/src/main/jniLibs/arm64-v8a/。
#
# 平时不需要跑它：Gradle 的 `:app:buildGoBinaries`（preBuild 依赖）会用同一组参数编一遍。
# 这里保留一份是因为排障时经常只想编二进制、不想起 Gradle：
#   ./scripts/build_native.sh
# 产物名必须是 lib<name>.so —— Android 只允许从 nativeLibraryDir exec，而那个目录里
# 只会出现 lib*.so（见 app/build.gradle.kts 里 packaging.jniLibs.useLegacyPackaging）。
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"           # apps/android_server
repo="$(cd "$root/../.." && pwd)"           # 仓库根
out="$root/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$out"

build() {
    local module="$1" pkg="$2" name="$3"
    echo "go build $pkg -> $name"
    ( cd "$repo/$module" && \
      CGO_ENABLED=0 GOOS=android GOARCH=arm64 \
      go build -trimpath -buildvcs=false -ldflags '-s -w' -o "$out/$name" "$pkg" )
}

build server/signaling ./cmd/signaling-linux libnycdesk-signaling.so
build server/signaling ./cmd/relay           libnycdesk-relay.so
build server/signaling ./cmd/devcert         libnycdesk-cert.so
build server/ingress   ./cmd/muxd            libnycdesk-muxd.so

ls -l "$out"
