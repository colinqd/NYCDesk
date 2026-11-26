#!/usr/bin/env bash
# native/linux_media 的构建 + ctest 入口（W3.1）。容器里的 ENTRYPOINT 就是它，
# 在 WSL/Linux 主机上直接跑同一份脚本得到的是同一条流程 —— 只有一个真正跑过的入口。
#
# 用法：
#   容器：docker run --rm -v "$PWD":/src nycdesk-linux-media
#   本机：NYCDESK_SRC=$PWD native/linux_media/container/run-ci.sh
#
# 环境变量：
#   NYCDESK_SRC             源码根（默认 /src）
#   NYCDESK_BUILD_DIR       构建目录（默认 /tmp/nycdesk-linux-media；刻意不在源码树里）
#   NYCDESK_LINUX_CAPTURE   ON（默认，X11+libva 级一并建）/ OFF（只建 transport 级）
#   NYCDESK_XVFB_CHECK      1 = 额外记录一条「容器能起 X server」的环境证据
#
# 退出码：0 全绿；其余为 cmake/ctest 的失败码。最后一行 BUILD-OK 是给日志/CI 的显式标记。

set -euo pipefail

src="${NYCDESK_SRC:-/src}"
build="${NYCDESK_BUILD_DIR:-/tmp/nycdesk-linux-media}"
capture="${NYCDESK_LINUX_CAPTURE:-ON}"

echo "== 环境 =="
echo "src=$src build=$build capture=$capture"
g++ --version | head -1
cmake --version | head -1
ninja --version

# 刻意不缓存 configure 结果：这条命令的用途是「从零可复现」，带着旧缓存跑会掩盖依赖缺失。
rm -rf "$build"

echo "== configure =="
cmake -S "$src/native/linux_media" -B "$build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DNYCDESK_LINUX_MEDIA=ON \
  -DNYCDESK_LINUX_CAPTURE="$capture"

echo "== build =="
cmake --build "$build"

# Xvfb 只在显式要求时启动：capture 级目前只有探测骨架，没有任何 X 调用，
# 起虚拟屏跑不出关于捕获能力的结论。这里只证明「容器能承载 X server」这条
# 环境前提，日志里明写是环境证据，避免被当成能力证据。
if [ "${NYCDESK_XVFB_CHECK:-0}" = "1" ]; then
  echo "== Xvfb 环境证据（不是能力证据：仅证明容器能起 X server，不涉及捕获/编码/注入）=="
  Xvfb :99 -screen 0 1280x800x24 >/tmp/xvfb.log 2>&1 &
  xvfb_pid=$!
  trap 'kill "$xvfb_pid" 2>/dev/null || true' EXIT
  for _ in $(seq 1 50); do
    if DISPLAY=:99 xdpyinfo >/tmp/xdpyinfo.txt 2>/dev/null; then
      break
    fi
    sleep 0.2
  done
  sed -n '1,6p' /tmp/xdpyinfo.txt
fi

echo "== ctest -V（用例名必须出现在输出里）=="
ctest --test-dir "$build" --output-on-failure -V

echo "BUILD-OK capture=$capture build=$build"
