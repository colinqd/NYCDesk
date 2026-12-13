#!/usr/bin/env bash
# CI 门禁：CHANGELOG.md 与提交历史一致（tools/release/changelog.sh --check）。
#
# 为什么单独一层：git-cliff 是外部二进制，装不上时**必须显式跳过**（GATE changelog=SKIP），
# 不能静默通过，也不能让一个网络抖动把整条 CI 判红。判据是 `tools/release/changelog.sh`
# 里的 `CLIFF_PIN`（本仓库 2.14.2）——版本只钉那一处，这里读，不另写一份；版本不对
# （或根本没装）就走 SKIP，并把原因打给日志。
#
# 另一半判据是 tag：CHANGELOG.md 的最新一段是按「本版 tag」切出来的，干净检出里
# 没有这个 tag（发布前的 tag 只在本机，CI 的 ref 来自 origin）就无法复现那一段的边界。
# 这时**不退化成跳过整道门禁**，而是只比对已打 tag 的历史段（`changelog.sh --check-suffix`，
# 历史段被手改/被旧版本工具重生成照样红），并把「本版段不比对」打给日志。
#
# 安装源与 tools/release/changelog.sh 的文档一致（docs/release.md §2.1），sha256 来自
# GitHub 发布页的 digest；下载到 build/ci/tools/（构建产物目录，不入库）。
#
# 用法（CI 与本地同一条命令）：
#   bash tools/ci/changelog_gate.sh
# 退出码：0 = 通过或显式 SKIP；非 0 = changelog 与历史不一致（真红）。

set -uo pipefail

SELF_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$SELF_DIR/../.." && pwd)
# --root 是测试专用入口（tools/test/changelog_gate_test.py）：切到给定仓库，并且不再递归
# 跑自测。正常调用只跑自测 + 本仓库的校验。
SELFTEST=1
while [ $# -gt 0 ]; do
  case "$1" in
    --root) ROOT=$(cd "$2" && pwd); SELFTEST=0; shift 2 ;;
    --selftest) SELFTEST=1; shift ;;
    *) echo "changelog: 未知参数 $1" >&2; exit 2 ;;
  esac
done
cd "$ROOT"

# 两条回归必须在每次门禁里真实跑：tag 可达性（不是 HEAD 祖先的 tag 不参与分段）与
# 「手改历史段仍然红」。修复前前者会把任何从 main 切出的 PR 判红（2026-12-12 实测）。
if [ "$SELFTEST" -eq 1 ]; then
  python_bin=$(command -v python || command -v python3 || true)
  if [ -z "$python_bin" ]; then
    echo "CHANGELOG-SELFTEST SKIP reason=no-python"
  else
    # 断言：交给 python 的路径不许被解析成 `C:\c\Users\...`。
    # 2026-12-13 实测：本机 python 是**原生 Windows 构建**，直接传 MSYS 形态的
    # `/c/Users/.../changelog_gate_test.py` 时它按「当前盘符 + \c\Users」解析，于是自测
    # 每次都报「can't open file 'C:\c\Users\...'」，而门禁本身是好的 —— 一个只在 Windows
    # 出现的假红。判据两条：①由本脚本把解析结果打出来，出现 `X:\c\…` 就地判红；
    # ②调用形式固定为「cd 到目录 + 只传文件名」，这在 MSYS 与原生两种解释下都唯一。
    selftest_dir="$SELF_DIR/../test"
    selftest_script="changelog_gate_test.py"
    resolved_selftest=$(cd "$selftest_dir" && "$python_bin" -c \
      'import os, sys; print(os.path.abspath(sys.argv[1]))' "$selftest_script" 2>&1)
    case "$resolved_selftest" in
      ?:[\\/]c[\\/]*)
        echo "CHANGELOG-SELFTEST result=FAIL reason=doubled-drive path=$resolved_selftest" >&2
        exit 1
        ;;
    esac
    if ! ( cd "$selftest_dir" && "$python_bin" "$selftest_script" ); then
      echo "CHANGELOG-SELFTEST result=FAIL（tag 可达性 / 手改历史段 两条回归）" >&2
      exit 1
    fi
  fi
fi

PIN=$(sed -n 's/^CLIFF_PIN=\([0-9.]*\)$/\1/p' "$SELF_DIR/../release/changelog.sh" | head -n 1)
if [ -z "$PIN" ]; then
  echo "changelog: 在 tools/release/changelog.sh 里找不到 CLIFF_PIN" >&2
  echo "CHANGELOG-SKIP reason=no-cliff-pin"
  exit 0
fi
TOOL_DIR="$ROOT/build/ci/tools"
mkdir -p "$TOOL_DIR"

# changelog.sh 按 `上一个 tag..本 tag` 切段，至少要两个版本 tag 才谈得上「与历史一致」。
# tag 没推到 origin（CI 是干净检出）时显式 SKIP，并让原因出现在 GATE 行里，而不是报一句
# 与代码无关的红。
tag_count=$(git tag --merged HEAD -l 'v[0-9]*.[0-9]*.[0-9]*' | wc -l)
if [ "$tag_count" -lt 2 ]; then
  echo "changelog: 版本 tag 只有 $tag_count 个（需要 ≥2；CI 检出里 tag 来自 origin）"
  echo "CHANGELOG-SKIP reason=no-version-tags"
  exit 0
fi

# 本版 tag 在检出里有没有，决定能不能复现 CHANGELOG.md 的最新一段：
#   有  → 全文件比对（发布后自检就是这一支）
#   没有 → 只比历史段（后缀），本版段不打 tag 之前谁也算不出来
# 判据是「它是不是 HEAD 的祖先」，不是「origin 上有没有这个 ref」：一个先打在别的分支上的
# 同名 tag 不构成这段历史的边界，拿它切段会要求本分支收录那段 CHANGELOG（2026-12-12 实测）。
product=$(tr -d '\r\n' < VERSION)
if git rev-parse -q --verify "refs/tags/v$product" >/dev/null \
  && git merge-base --is-ancestor "refs/tags/v$product" HEAD 2>/dev/null; then
  check_mode=--check
else
  echo "changelog: 检出里没有 v$product 的 tag（干净检出按 origin 的 ref 算），只比对已打 tag 的历史段"
  check_mode=--check-suffix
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
if [ -n "${GIT_CLIFF:-}" ] && [ -x "${GIT_CLIFF}" ] && [ "$(version_of "$GIT_CLIFF")" = "$PIN" ]; then
  cliff="$GIT_CLIFF"
elif command -v git-cliff >/dev/null 2>&1 && [ "$(version_of "$(command -v git-cliff)")" = "$PIN" ]; then
  cliff="$(command -v git-cliff)"
fi

if [ -z "$cliff" ]; then
  case "$(uname -s)" in
    Linux)
      asset="git-cliff-$PIN-x86_64-unknown-linux-gnu.tar.gz"
      want="24f397c733add5390fdceee3a2088588ab0d5f944ce00d34cb7029b888cf2db4"
      ;;
    MINGW*|MSYS*|CYGWIN*)
      asset="git-cliff-$PIN-x86_64-pc-windows-msvc.zip"
      want="6ece2112b3f4af462190ecbea4aeb1315fff6af415629b597f84319073c31131"
      ;;
    *)
      echo "CHANGELOG-SKIP reason=unsupported-platform-$(uname -s)"
      exit 0
      ;;
  esac
  url="https://github.com/orhun/git-cliff/releases/download/v$PIN/$asset"
  archive="$TOOL_DIR/$asset"
  # 下载/缓存命中/退避/校验都在 fetch_pinned.sh。这里失败仍然是 SKIP 而不是红：
  # 这条门禁守的是 CHANGELOG 内容，工具取不到时「跳过并写明原因」比「报一条与代码无关的红」诚实。
  if ! bash "$SELF_DIR/fetch_pinned.sh" --url "$url" --sha256 "$want" --out "$archive" --name "$asset"; then
    echo "changelog: 下载失败 $url"
    echo "CHANGELOG-SKIP reason=no-git-cliff"
    exit 0
  fi
  rm -rf "$TOOL_DIR/git-cliff-$PIN"
  mkdir -p "$TOOL_DIR/git-cliff-$PIN"
  case "$asset" in
    *.tar.gz) tar -xzf "$archive" -C "$TOOL_DIR/git-cliff-$PIN" || { echo "CHANGELOG-SKIP reason=no-git-cliff"; exit 0; } ;;
    *.zip)
      python - "$(native_path "$archive")" "$(native_path "$TOOL_DIR/git-cliff-$PIN")" <<'PY' || { echo "CHANGELOG-SKIP reason=no-git-cliff"; exit 0; }
import sys, zipfile
zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])
PY
      ;;
  esac
  candidate="$(find "$TOOL_DIR/git-cliff-$PIN" -type f \( -name 'git-cliff' -o -name 'git-cliff.exe' \) | head -n 1)"
  if [ -z "$candidate" ] || [ "$(version_of "$candidate")" != "$PIN" ]; then
    echo "changelog: 解包后找不到 $PIN 的 git-cliff"
    echo "CHANGELOG-SKIP reason=no-git-cliff"
    exit 0
  fi
  chmod +x "$candidate" 2>/dev/null || true
  cliff="$candidate"
fi

echo "changelog: git-cliff=$("$cliff" --version 2>/dev/null | head -n 1)"
GIT_CLIFF="$cliff" bash "$SELF_DIR/../release/changelog.sh" "$check_mode"
rc=$?
echo "changelog: changelog.sh $check_mode exit=$rc"
exit "$rc"
