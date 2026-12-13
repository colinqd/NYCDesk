#!/usr/bin/env bash
# native/linux_media 的 **TLS 级**构建 + 用例入口（NYCD-254 的后续）。
#
# 为什么单独一个入口：`tls_openssl.cpp` 原来只在 capture 级编译（要 X11/libva/openh264），
# 而 CI 唯一的 Linux 车道是 transport 级 —— 也就是说这个文件**不在任何车道里被编译**。
# NYCD-254（钉中间 CA 只比 SPKI、不验签发）能活下来正是因为这一条。本脚本的依赖只有
# libssl-dev，任何容器/裸机都能跑。
#
# 用法：
#   容器：docker run --rm -v "$PWD":/src nycdesk-linux-tls
#   本机：NYCDESK_SRC=$PWD native/linux_media/container/run-tls-ci.sh
#
# 环境变量：
#   NYCDESK_SRC        源码根（默认 /src）
#   NYCDESK_BUILD_DIR  构建目录（默认 /tmp/nycdesk-linux-media-tls；刻意不在源码树里）
#
# 退出码：0 全绿；其余为 cmake/ctest/用例核对的失败码。最后一行 TLS-LANE-OK 是给日志/CI 的标记。

set -euo pipefail

src="${NYCDESK_SRC:-/src}"
build="${NYCDESK_BUILD_DIR:-/tmp/nycdesk-linux-media-tls}"

echo "== 环境 =="
echo "src=$src build=$build"
g++ --version | head -1
cmake --version | head -1
if command -v ninja >/dev/null 2>&1; then
  generator=(-G Ninja)
  ninja --version
else
  generator=()
  echo "没有 ninja，退回 Makefiles"
fi
# OpenSSL 头必须真的在：缺了就在 configure 期 FATAL（find_package 的 REQUIRED），
# 而不是等到链接期报一串 undefined —— 那会被误读成代码问题。
pkg-config --modversion openssl 2>/dev/null || echo "pkg-config 没报 openssl 版本（不是致命，configure 会再判）"

# 刻意不缓存 configure 结果：这条命令的用途是「从零可复现」，带旧缓存会掩盖依赖缺失。
rm -rf "$build"

echo "== configure（TLS 级；MEDIA/CAPTURE 都 OFF，X11/libva 一个都不需要）=="
cmake -S "$src/native/linux_media" -B "$build" "${generator[@]+"${generator[@]}"}" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DNYCDESK_LINUX_MEDIA=OFF \
  -DNYCDESK_LINUX_CAPTURE=OFF \
  -DNYCDESK_LINUX_TLS=ON

echo "== build =="
cmake --build "$build"

echo "== 证明 tls_openssl.cpp 真的被编译了（NYCD-254 的教训：这个文件曾经不在任何车道里被编译）=="
# 有人把它从 CMake 目标里摘掉时，configure/build 照样成功、ctest 照样「全绿」（只是少了一组），
# 所以这里直接问构建目录：编出来的对象在不在、绝对路径是什么、里面有没有 TLS 符号。
tls_object="$(find "$build" -name 'tls_openssl.cpp.o' -print -quit 2>/dev/null)"
if [ -z "$tls_object" ]; then
  echo "FATAL: 构建目录 $build 里没有 tls_openssl.cpp.o —— 这一级没有把 TLS 代码编进来" >&2
  exit 3
fi
echo "TLS-OBJECT $(cd "$(dirname "$tls_object")" && pwd)/$(basename "$tls_object")"
tls_symbols="$(nm -C "$tls_object" 2>/dev/null | grep -c 'nycdesk::transport::CreateTlsProvider' || true)"
echo "TLS-SYMBOL create_tls_provider=$tls_symbols"
if [ "${tls_symbols:-0}" -lt 1 ]; then
  echo "FATAL: tls_openssl.cpp.o 里找不到 CreateTlsProvider —— 编进来的可能是个空壳" >&2
  exit 3
fi

echo "== ctest -V（用例名必须出现在输出里）=="
ctest --test-dir "$build" --output-on-failure -V -R 'tls'

# 只报 "N tests passed" 是不够的：用例被摘掉时 N 会变小，而 ctest 仍然 100% 通过。
# 所以逐条核对**必须存在的用例名**（含三条坏输入用例），并在核对前先证明核对器自己会红。
# CI 上 actions/setup-python 会提供 `python`；裸 Linux（本机 WSL、容器）上通常只有 `python3`。
py="$(command -v python || command -v python3 || true)"
if [ -z "$py" ]; then
  echo "找不到 python/python3：核对器跑不了。车道不许降级成「跳过核对」——直接红。" >&2
  exit 2
fi

echo "== 核对器自检（坏输入必须让它红，否则它没在检查东西）=="
"$py" "$src/tools/ci/tls_cases.py" --selftest

echo "== 用例名逐条核对 =="
"$py" "$src/tools/ci/tls_cases.py" --binary "$build/linux_media_tls_tests"

echo "TLS-LANE-OK build=$build"
