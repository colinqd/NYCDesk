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
#   bash tools/release/changelog.sh --check     # 重生成到临时文件，与入库的 CHANGELOG.md 全文件比对
#   bash tools/release/changelog.sh --check-suffix
#                                 # 干净检出里没有「本版 tag」时用：只比对已打 tag 的历史段
#                                 # （它是 CHANGELOG.md 的后缀；比对不到历史段说明手改过或忘了重生成）
#
# git-cliff 的安装见 docs/release.md §2；也可用 GIT_CLIFF=<可执行文件路径> 指定。
set -euo pipefail

# git-cliff 的版本本身就是判据：同一棵树用别的版本生成出来的段落布局/空行不同，`--check`
# 会把它报成「CHANGELOG 被手改过」（2026-12-12 实测）。版本钉在这里一处，
# `tools/ci/changelog_gate.sh` 从这里读，不许各写一份。
CLIFF_PIN=2.14.2

root=$(git rev-parse --show-toplevel)
cd "$root"
cliff=${GIT_CLIFF:-git-cliff}
command -v "$cliff" >/dev/null 2>&1 || { echo "找不到 git-cliff（见 docs/release.md §2）" >&2; exit 2; }
got=$("$cliff" --version 2>/dev/null | head -n 1 | awk '{print $2}')
if [ "$got" != "$CLIFF_PIN" ]; then
  echo "git-cliff 版本不符：需要 $CLIFF_PIN，实际 ${got:-未知}（$cliff）" >&2
  exit 2
fi

mode=write
new=
case "${1:-}" in
  --check) mode=check ;;
  --check-suffix) mode=check_suffix ;;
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

# 只枚举 HEAD 可达的 tag：不可达的 tag（别的分支/整合线上先打的版本）不属于这段历史，
# 把它算进来会生成本分支根本没有的版本段，`--check` 就会把一份正确的 CHANGELOG 判红
# （2026-12-12 实测：v0.6.1 的 tag 先推到 origin，main 上每个 PR 的 checks 都红）。
mapfile -t tags < <(git tag --merged HEAD -l 'v[0-9]*' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V)
if [ "${#tags[@]}" -lt 2 ]; then
  echo "版本 tag 少于两个：至少要有一个区间锚点（v0.4.1）和一个已交付版本" >&2
  exit 2
fi
if [ -n "$new" ]; then
  tags+=("v$new")
fi

tmp=$(mktemp)
sec=$(mktemp)
suffix=$(mktemp)
trap 'rm -f "$tmp" "$sec" "$sec.merged" "$suffix"' EXIT

newest=$(( ${#tags[@]} - 1 ))
for ((i = newest; i >= 1; i--)); do
  cur=${tags[i]}
  prev=${tags[i-1]}
  end=$cur
  if [ -n "$new" ] && [ "$i" -eq "$newest" ]; then
    end=HEAD
  fi
  if [ "$i" -eq "$newest" ] && [ "$mode" != check_suffix ]; then
    "$cliff" --config cliff.toml --tag "$cur" "$prev..$end" >"$sec"
  else
    "$cliff" --config cliff.toml --tag "$cur" --strip header "$prev..$end" >"$sec"
  fi

  # 交付要点：用户视角的「这版最该知道的三件事」在提交主行里盛不下（前后对比的数字、跨版本的
  # 口径都在别处）。每个版本可选配一份 docs/release-notes/<版本>.md，生成时插在标题之后。
  notes="docs/release-notes/${cur#v}.md"
  if [ -f "$notes" ]; then
    awk -v f="$notes" '
      /^## \[/ && !done {
        print; print ""; print "### 交付要点"
        while ((getline line < f) > 0) print line
        print ""; done = 1; blank = 1; next
      }
      blank && /^$/ { blank = 0; next }
      { print }
    ' "$sec" >"$sec.merged"
    mv "$sec.merged" "$sec"
  fi

  if [ "$i" -eq "$newest" ]; then
    cp "$sec" "$tmp"
  else
    echo >>"$tmp"
    cat "$sec" >>"$tmp"
  fi
done

if [ "$mode" = check ]; then
  if ! diff -u CHANGELOG.md "$tmp"; then
    echo "CHANGELOG.md 与生成结果不一致：要么被手改过，要么忘了重生成（bash tools/release/changelog.sh）" >&2
    exit 1
  fi
  echo "CHANGELOG.md 与 cliff.toml + 提交历史一致"
elif [ "$mode" = check_suffix ]; then
  # 干净检出里没有本版 tag（发布前 tag 只在本机/CI 按 origin 的 ref 算），这一版的段落
  # 按 `上一个 tag..HEAD` 生成才对，和本地按 `上一个 tag..本 tag` 生成的不是同一个边界。
  # 所以只把「已打 tag 的历史段」当作 CHANGELOG.md 的后缀逐字节比对：历史段被手改、
  # 或被旧版本工具重生成过，照样红。
  size=$(wc -c <"$tmp")
  if [ "$size" -gt "$(wc -c <CHANGELOG.md)" ] || ! tail -c "$size" CHANGELOG.md >"$suffix" || ! cmp -s "$suffix" "$tmp"; then
    echo "CHANGELOG.md 的历史段与生成结果不一致：要么被手改过，要么忘了重生成（bash tools/release/changelog.sh）" >&2
    exit 1
  fi
  echo "CHANGELOG.md 的历史段与 cliff.toml + 提交历史一致（v$(tr -d '\r\n' <VERSION) 在检出里没有 tag，本版段不比对）"
else
  cp "$tmp" CHANGELOG.md
  echo "已生成 CHANGELOG.md（$(( ${#tags[@]} - 1 )) 个版本段）"
fi
