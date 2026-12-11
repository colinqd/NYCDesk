#!/usr/bin/env bash
# 把 MSYS2 UCRT64 的 gcc 钉到一个确定的版本（COL-252）。
#
# 为什么要这么做：`msys2/setup-msys2` 的 `install: mingw-w64-ucrt-x86_64-gcc` 装的是滚动仓库里的
# **最新**版本。2026-12-11 同一天里 native-mingw 三次「同一棵树换个 SHA 就红」，本地用固定版本跑
# 88/88 全绿 —— 差异只可能来自 runner 上那份编译器。一次红要花掉一轮 CI + 一次人工判断，
# 所以宁可把版本钉死，并在版本对不上时红在「工具链 pin」这一条，而不是某个随机用例上。
#
# 仓库里只有最新版：旧版本还在 repo.msys2.org 的目录里（带版本号的文件名），所以直接按文件名取包，
# 并用写死在这里的 sha256 校验 —— 包内容变了就拒绝安装，而不是悄悄换一版编译器继续跑。
#
# 升级流程（唯一正确的改法）：改下面的 VERSION + 两个 SHA256 → 本地 `bash tools/ci/pin_mingw_gcc.sh`
# → 跑一遍 mingw 车道 → 一起提交。改 `steps.json` 里 `mingw-gcc` 的 expect 与这里必须同步，
# 不同步的话 `--check-versions mingw-gcc` 会立刻红（这正是我们要的）。

set -euo pipefail

VERSION=15.2.0-14
GCC_SHA256=1bd3d0a1e53f56c1bf2b3a1b58c8b27f254b0fc892bd575384f9e93c08154503
LIBS_SHA256=0d5492221473ff2456941572a6c03358798161e7ddc8239850a3922027253ef4
BASE_URL="${NYCDESK_MSYS2_BASE:-https://repo.msys2.org/mingw/ucrt64}"

# gcc 与 gcc-libs 的版本必须严格相等（pacman 的依赖里写死了），所以两个一起装。
# 文件名:sha256:字节数 —— 字节数是最便宜的一道「下载被截断」检测（sha256 也能抓，但截断会先撞上它）。
packages=(
  "mingw-w64-ucrt-x86_64-gcc-libs-${VERSION}-any.pkg.tar.zst:${LIBS_SHA256}:1074642"
  "mingw-w64-ucrt-x86_64-gcc-${VERSION}-any.pkg.tar.zst:${GCC_SHA256}:48909721"
)

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

for spec in "${packages[@]}"; do
  file="$(cut -d: -f1 <<<"$spec")"
  expect="$(cut -d: -f2 <<<"$spec")"
  size="$(cut -d: -f3 <<<"$spec")"
  url="${BASE_URL}/${file}"
  echo "== 取 ${file}"
  curl -fsSL --retry 3 --retry-delay 2 -o "$work/$file" "$url"
  actual_size="$(wc -c <"$work/$file" | tr -d ' ')"
  if [ "$actual_size" != "$size" ]; then
    echo "ERROR: ${file} 的大小不符：期望 ${size}，实际 ${actual_size}（下载被截断？）" >&2
    exit 1
  fi
  actual="$(sha256sum "$work/$file" | cut -d' ' -f1)"
  if [ "$actual" != "$expect" ]; then
    echo "ERROR: ${file} 的 sha256 不符：期望 ${expect}，实际 ${actual}" >&2
    echo "       包被换过 / 下载被篡改 / 上面的 SHA256 过期，三种都不许继续装。" >&2
    exit 1
  fi
done

# 先装 gcc-libs 再装 gcc：反过来的话 pacman 会先尝试解决一个还不存在的依赖。
pacman -U --noconfirm --noprogressbar "$work/mingw-w64-ucrt-x86_64-gcc-libs-${VERSION}-any.pkg.tar.zst"
pacman -U --noconfirm --noprogressbar "$work/mingw-w64-ucrt-x86_64-gcc-${VERSION}-any.pkg.tar.zst"

echo "== 装好之后的版本"
gcc --version | head -n 1
