#!/usr/bin/env bash
# 重新生成仓库根的 CHANGELOG.md（生成物，不要手改）。
#
# 为什么不直接 `git-cliff -o CHANGELOG.md`：git-cliff 按 tag 切版本，而本仓库
# 从 0.5.x 才开始打版本 tag。只要最老的 tag 是 v0.4.1 这类锚点，一条命令就会把
# 它之前的全部历史算进 0.5.0 那一段（上千条，里面全是 0.4.x 的东西）。
# 所以这里按 `上一个 tag..本 tag` 逐段生成再拼起来，段序从新到旧。
#
# 用法：
#   bash tools/release/changelog.sh             # 按已有 tag 全量重生成（发布后自检）
#   bash tools/release/changelog.sh 0.5.4       # 出一版还没打 tag 的（下界=最新 tag，上界=HEAD）
#   bash tools/release/changelog.sh --check     # 重生成到临时文件，与入库的 CHANGELOG.md 比对
#
# git-cliff 的安装见 docs/release.md §2；也可用 GIT_CLIFF=<可执行文件路径> 指定。
set -euo pipefail

root=$(git rev-parse --show-toplevel)
cd "$root"
cliff=${GIT_CLIFF:-git-cliff}
command -v "$cliff" >/dev/null 2>&1 || { echo "找不到 git-cliff（见 docs/release.md §2）" >&2; exit 2; }

mode=write
new=
case "${1:-}" in
  --check) mode=check ;;
  '') ;;
  -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
  *) new=${1#v} ;;
esac

if [ -n "$new" ]; then
  case "$new" in
    [0-9]*.[0-9]*.[0-9]*) ;;
    *) echo "版本号要写成 MAJOR.MINOR.PATCH：$new" >&2; exit 2 ;;
  esac
  if git rev-parse -q --verify "refs/tags/v$new" >/dev/null; then
    echo "v$new 已经有 tag 了：打 tag 之后直接跑 bash tools/release/changelog.sh（不带参数）" >&2
    exit 2
  fi
fi

mapfile -t tags < <(git tag -l 'v[0-9]*' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V)
if [ "${#tags[@]}" -lt 2 ]; then
  echo "版本 tag 少于两个：至少要有一个区间锚点（v0.4.1）和一个已交付版本" >&2
  exit 2
fi
if [ -n "$new" ]; then
  tags+=("v$new")
fi

tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT

newest=$(( ${#tags[@]} - 1 ))
for ((i = newest; i >= 1; i--)); do
  cur=${tags[i]}
  prev=${tags[i-1]}
  end=$cur
  if [ -n "$new" ] && [ "$i" -eq "$newest" ]; then
    end=HEAD
  fi
  if [ "$i" -eq "$newest" ]; then
    "$cliff" --config cliff.toml --tag "$cur" "$prev..$end" >"$tmp"
  else
    echo >>"$tmp"
    "$cliff" --config cliff.toml --tag "$cur" --strip header "$prev..$end" >>"$tmp"
  fi
done

if [ "$mode" = check ]; then
  if ! diff -u CHANGELOG.md "$tmp"; then
    echo "CHANGELOG.md 与生成结果不一致：要么被手改过，要么忘了重生成（bash tools/release/changelog.sh）" >&2
    exit 1
  fi
  echo "CHANGELOG.md 与 cliff.toml + 提交历史一致"
else
  cp "$tmp" CHANGELOG.md
  echo "已生成 CHANGELOG.md（$(( ${#tags[@]} - 1 )) 个版本段）"
fi
