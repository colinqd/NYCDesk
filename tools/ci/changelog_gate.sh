#!/usr/bin/env bash
# CI 门禁：CHANGELOG.md 与提交历史一致（tools/release/changelog.sh --check）。
#
# 为什么单独一层：git-cliff 是外部二进制，装不上时**必须显式跳过**（GATE changelog=SKIP），
# 不能静默通过，也不能让一个网络抖动把整条 CI 判红。判据是版本号：只有 2.14.2 的产物才算数，
# 版本不对（或根本没装）就走 SKIP，并把原因打给日志。
#
# 安装源与 tools/release/changelog.sh 的文档一致（docs/release.md §2.1），sha256 来自
# GitHub 发布页的 digest；下载到 build/ci/tools/（构建产物目录，不入库）。
#
# 用法（CI 与本地同一条命令）：
#   bash tools/ci/changelog_gate.sh
# 退出码：0 = 通过或显式 SKIP；非 0 = changelog 与历史不一致（真红）。

set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$ROOT"

VERSION=2.14.2
TOOL_DIR="$ROOT/build/ci/tools"
mkdir -p "$TOOL_DIR"

# changelog.sh 按 `上一个 tag..本 tag` 切段，至少要两个版本 tag 才谈得上「与历史一致」。
# tag 没推到 origin（CI 是干净检出）时显式 SKIP，并让原因出现在 GATE 行里，而不是报一句
# 与代码无关的红。
tag_count=$(git tag -l 'v[0-9]*.[0-9]*.[0-9]*' | wc -l)
if [ "$tag_count" -lt 2 ]; then
  echo "changelog: 版本 tag 只有 $tag_count 个（需要 ≥2；CI 检出里 tag 来自 origin）"
  echo "CHANGELOG-SKIP reason=no-version-tags"
  exit 0
fi

# 原生程序（python / curl）不认 MSYS 的 /d/... 路径：不换的话 python 会去开
# `C:\d\...` 然后 FileNotFoundError —— 这条门禁因此在 Windows 本地一直是 SKIP，
# 看起来「跳过」其实「从没跑过」。与 §9.1 记的 curl -o 是同一个病。
native_path() {
  if command -v cygpath >/dev/null 2>&1; then
    cygpath -w "$1"
  else
    printf '%s' "$1"
  fi
}

version_of() {
  "$1" --version 2>/dev/null | head -n 1 | awk '{print $2}'
}

cliff=""
if [ -n "${GIT_CLIFF:-}" ] && [ -x "${GIT_CLIFF}" ] && [ "$(version_of "$GIT_CLIFF")" = "$VERSION" ]; then
  cliff="$GIT_CLIFF"
elif command -v git-cliff >/dev/null 2>&1 && [ "$(version_of "$(command -v git-cliff)")" = "$VERSION" ]; then
  cliff="$(command -v git-cliff)"
fi

if [ -z "$cliff" ]; then
  case "$(uname -s)" in
    Linux)
      asset="git-cliff-$VERSION-x86_64-unknown-linux-gnu.tar.gz"
      want="24f397c733add5390fdceee3a2088588ab0d5f944ce00d34cb7029b888cf2db4"
      ;;
    MINGW*|MSYS*|CYGWIN*)
      asset="git-cliff-$VERSION-x86_64-pc-windows-msvc.zip"
      want="6ece2112b3f4af462190ecbea4aeb1315fff6af415629b597f84319073c31131"
      ;;
    *)
      echo "CHANGELOG-SKIP reason=unsupported-platform-$(uname -s)"
      exit 0
      ;;
  esac
  url="https://github.com/orhun/git-cliff/releases/download/v$VERSION/$asset"
  archive="$TOOL_DIR/$asset"
  # 下载/缓存命中/退避/校验都在 fetch_pinned.sh。这里失败仍然是 SKIP 而不是红：
  # 这条门禁守的是 CHANGELOG 内容，工具取不到时「跳过并写明原因」比「报一条与代码无关的红」诚实。
  if ! bash "$ROOT/tools/ci/fetch_pinned.sh" --url "$url" --sha256 "$want" --out "$archive" --name "$asset"; then
    echo "changelog: 下载失败 $url"
    echo "CHANGELOG-SKIP reason=no-git-cliff"
    exit 0
  fi
  rm -rf "$TOOL_DIR/git-cliff-$VERSION"
  mkdir -p "$TOOL_DIR/git-cliff-$VERSION"
  case "$asset" in
    *.tar.gz) tar -xzf "$archive" -C "$TOOL_DIR/git-cliff-$VERSION" || { echo "CHANGELOG-SKIP reason=no-git-cliff"; exit 0; } ;;
    *.zip)
      python - "$(native_path "$archive")" "$(native_path "$TOOL_DIR/git-cliff-$VERSION")" <<'PY' || { echo "CHANGELOG-SKIP reason=no-git-cliff"; exit 0; }
import sys, zipfile
zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])
PY
      ;;
  esac
  candidate="$(find "$TOOL_DIR/git-cliff-$VERSION" -type f \( -name 'git-cliff' -o -name 'git-cliff.exe' \) | head -n 1)"
  if [ -z "$candidate" ] || [ "$(version_of "$candidate")" != "$VERSION" ]; then
    echo "changelog: 解包后找不到 $VERSION 的 git-cliff"
    echo "CHANGELOG-SKIP reason=no-git-cliff"
    exit 0
  fi
  chmod +x "$candidate" 2>/dev/null || true
  cliff="$candidate"
fi

echo "changelog: git-cliff=$("$cliff" --version 2>/dev/null | head -n 1)"
GIT_CLIFF="$cliff" bash tools/release/changelog.sh --check
rc=$?
echo "changelog: changelog.sh --check exit=$rc"
exit "$rc"
