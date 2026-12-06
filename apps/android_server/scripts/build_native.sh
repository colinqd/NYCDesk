#!/usr/bin/env bash
# 交叉编译手机端服务器的四个 Go 二进制，两套 ABI 都出：
#   app/src/main/jniLibs/arm64-v8a/      （64 位，纯 Go 交叉编译）
#   app/src/main/jniLibs/armeabi-v7a/    （32 位，必须 NDK + cgo，见下）
#
# 平时不需要跑它：Gradle 的 `:app:buildGoBinaries`（preBuild 依赖）用同一组参数编一遍。
# 这里保留一份是因为排障时经常只想编二进制、不想起 Gradle：
#   ./scripts/build_native.sh
# 产物名必须是 lib<name>.so —— Android 只允许从 nativeLibraryDir exec，而那个目录里
# 只会出现 lib*.so（见 app/build.gradle.kts 里 packaging.jniLibs.useLegacyPackaging）。
#
# 32 位为什么必须 NDK：`GOOS=android GOARCH=arm` 在 CGO_ENABLED=0 下编不出来
# （"android/arm requires external (cgo) linking"）；而 GOOS=linux 的解释器是
# /lib/ld-linux-armhf.so.3，Android 上 exec 会 ENOENT。NDK 位置按
# ANDROID_NDK_HOME → $ANDROID_SDK_ROOT/ndk/<最大版本> 的顺序找。
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"              # apps/android_server
repo="$(cd "$root/../.." && pwd)"           # 仓库根
min_sdk=21

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) host_tag=windows-x86_64; exe_suffix=.cmd ;;
    Darwin)               host_tag=darwin-x86_64;  exe_suffix= ;;
    *)                    host_tag=linux-x86_64;   exe_suffix= ;;
esac

ndk="${ANDROID_NDK_HOME:-}"
if [ -z "$ndk" ]; then
    sdk="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-}}"
    if [ -n "$sdk" ] && [ -d "$sdk/ndk" ]; then
        ndk="$(ls -d "$sdk"/ndk/* | sort -V | tail -1)"
    fi
fi
if [ -z "$ndk" ] || [ ! -d "$ndk" ]; then
    echo "找不到 NDK：设 ANDROID_NDK_HOME，或把 NDK 放在 \$ANDROID_SDK_ROOT/ndk/<version>/" >&2
    exit 1
fi
cc="$ndk/toolchains/llvm/prebuilt/$host_tag/bin/armv7a-linux-androideabi${min_sdk}-clang${exe_suffix}"
if [ ! -f "$cc" ]; then
    echo "NDK 里没有 $cc：NDK 版本太旧或 host 后缀不对" >&2
    exit 1
fi

build_one() {
    local module="$1" pkg="$2" name="$3" goarch="$4" goarm="$5" use_cgo="$6" abi_dir="$7"
    local out="$root/app/src/main/jniLibs/$abi_dir"
    local -a env_vars=(GOOS=android GOARCH="$goarch")
    [ -n "$goarm" ] && env_vars+=(GOARM="$goarm")
    if [ "$use_cgo" = "1" ]; then
        env_vars+=(CGO_ENABLED=1 CC="$cc")
    else
        env_vars+=(CGO_ENABLED=0)
    fi
    echo "go build $pkg ($abi_dir) -> $name"
    ( cd "$repo/$module" && env "${env_vars[@]}"       go build -trimpath -buildvcs=false -ldflags '-s -w' -o "$out/$name" "$pkg" )
}

build_abi() {
    local abi_dir="$1" goarch="$2" goarm="$3" use_cgo="$4"
    mkdir -p "$root/app/src/main/jniLibs/$abi_dir"
    build_one server/signaling ./cmd/signaling-linux libnycdesk-signaling.so "$goarch" "$goarm" "$use_cgo" "$abi_dir"
    build_one server/signaling ./cmd/relay           libnycdesk-relay.so     "$goarch" "$goarm" "$use_cgo" "$abi_dir"
    build_one server/signaling ./cmd/devcert         libnycdesk-cert.so      "$goarch" "$goarm" "$use_cgo" "$abi_dir"
    build_one server/ingress   ./cmd/muxd            libnycdesk-muxd.so      "$goarch" "$goarm" "$use_cgo" "$abi_dir"
}

build_abi arm64-v8a   arm64 ""  0
build_abi armeabi-v7a arm   7   1

ls -l "$root/app/src/main/jniLibs/arm64-v8a" "$root/app/src/main/jniLibs/armeabi-v7a"
