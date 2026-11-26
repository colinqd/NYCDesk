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
#   NYCDESK_XVFB_DISPLAY    指定的 display 号（默认在 :97/:98/:99 里挑第一个能起来的）
#   NYCDESK_XVFB_GEOMETRY   Xvfb 的屏尺寸（默认 1280x800x24）
#   NYCDESK_XVFB_CHECK      1 = 额外打印 xdpyinfo 摘要（环境证据，不是能力证据）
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

# ---------------------------------------------------------------------------
# Xvfb：capture 级的 x11_display / x11_capture 用例要一块活的 X server。
# ---------------------------------------------------------------------------
# 为什么默认就起（而不是只在 NYCDESK_XVFB_CHECK=1 时起）：W3.3 之后这两个套件断的是
# 真实 RandR 屏表与真实抓帧像素。没有 DISPLAY 时它们会**跳过**，而跳过和通过长得一样 ——
# 那正是「绿但没跑」。所以这里既起 Xvfb，又用 NYCDESK_REQUIRE_X11 把「跳过」变成失败：
# 起不来 Xvfb 的镜像会让 CI 红，而不是悄悄少跑两个套件。
xvfb_pid=""
if [ "$capture" = "ON" ]; then
  if ! command -v Xvfb >/dev/null 2>&1; then
    echo "== 没有 Xvfb：X 用例会因 NYCDESK_REQUIRE_X11 失败（这是有意的，不许跳过 = 通过）=="
  else
    for candidate in ${NYCDESK_XVFB_DISPLAY:-:97 :98 :99}; do
      Xvfb "$candidate" -screen 0 "${NYCDESK_XVFB_GEOMETRY:-1280x800x24}" >/tmp/nycdesk-xvfb.log 2>&1 &
      xvfb_pid=$!
      ready=0
      for _ in $(seq 1 50); do
        if DISPLAY="$candidate" xdpyinfo >/tmp/nycdesk-xdpyinfo.txt 2>/dev/null; then
          ready=1
          break
        fi
        sleep 0.2
      done
      if [ "$ready" = "1" ]; then
        export DISPLAY="$candidate"
        echo "== Xvfb 就绪：DISPLAY=$DISPLAY geometry=${NYCDESK_XVFB_GEOMETRY:-1280x800x24} =="
        break
      fi
      kill "$xvfb_pid" 2>/dev/null || true
      xvfb_pid=""
    done
    trap 'if [ -n "$xvfb_pid" ]; then kill "$xvfb_pid" 2>/dev/null || true; fi' EXIT
  fi
  export NYCDESK_REQUIRE_X11=1
  if [ "${NYCDESK_XVFB_CHECK:-0}" = "1" ]; then
    echo "== xdpyinfo 摘要（环境证据：只证明 X server 的尺寸与扩展，不证明捕获正确性）=="
    sed -n '1,6p' /tmp/nycdesk-xdpyinfo.txt 2>/dev/null || true
  fi
else
  echo "== capture=OFF：不启动 Xvfb（transport 级不需要 X）=="
fi

echo "== ctest -V（用例名必须出现在输出里）=="
ctest --test-dir "$build" --output-on-failure -V

echo "BUILD-OK capture=$capture build=$build"
