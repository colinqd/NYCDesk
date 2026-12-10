#!/usr/bin/env bash
# 产出某一版的交付说明（markdown 段），交付时直接贴给用户。
#
# 输出只由两处事实拼成：入库的 CHANGELOG.md（该版本的分组条目）与 tag 指向的树（VERSION）。
# 任何一处对不上就退出 1 —— 「升版本 + CHANGELOG 段 + 注解 tag」三件缺一件时，
# 要在这里当场喊停，而不是产出一段漂亮但不实的说明。
#
# 用法：bash tools/release/notes.sh 0.5.3
set -euo pipefail

root=$(git rev-parse --show-toplevel)
cd "$root"

ver=${1:-}
[ -n "$ver" ] || { echo "用法: bash tools/release/notes.sh <版本号，如 0.5.3>" >&2; exit 2; }
ver=${ver#v}
case "$ver" in
  [0-9]*.[0-9]*.[0-9]*) ;;
  *) echo "版本号要写成 MAJOR.MINOR.PATCH：$ver" >&2; exit 2 ;;
esac
tag="v$ver"

die() { echo "$*" >&2; exit 1; }

# 三件之一：注解 tag。轻量 tag 不算交付 —— 它没有作者、日期与说明，事后分不清谁在哪个树上打的。
git rev-parse -q --verify "refs/tags/$tag" >/dev/null || die "没有 $tag 这个 tag：交付三件里的 tag 还没打"
[ "$(git cat-file -t "$tag")" = tag ] || die "$tag 是轻量 tag；交付要注解 tag：git tag -a $tag -m 'NYCDesk $ver'"

# 三件之二：VERSION 与参数一致（tag 树的版本才是这一版真正发出去的版本）。
tree_ver=$(git show "$tag:VERSION" | tr -d '[:space:]')
[ "$tree_ver" = "$ver" ] || die "$tag 的 VERSION 是 $tree_ver，与参数 $ver 不一致"

# versionCode 由 VERSION 推导（规则见 apps/android/app/build.gradle.kts 文件头）。
IFS=. read -r major minor patch <<<"$ver"
code=$(( 10#$major * 10000 + 10#$minor * 100 + 10#$patch ))

# 三件之三：CHANGELOG 里有这一版的条目（不是只有标题）。
section=$(awk -v h="## [$ver]" '
  index($0, "## [") == 1 { if (started) exit; if (index($0, h) == 1) started = 1 }
  started { print }
' CHANGELOG.md)
[ -n "$section" ] || die "CHANGELOG.md 里没有 [$ver] 这一段：先跑 bash tools/release/changelog.sh $ver"
bullets=$(printf '%s\n' "$section" | grep -c '^- ' || true)
[ "$bullets" -ge 1 ] || die "CHANGELOG.md 的 [$ver] 段只有标题没有条目：交付说明不能写「各种改进」"

# 条目必须真的属于这一版：每条尾巴上的短 sha 都要落在「上一个版本 tag..本 tag」里。
mapfile -t tags < <(git tag -l 'v[0-9]*' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V)
prev=
for i in "${!tags[@]}"; do
  if [ "${tags[i]}" = "$tag" ] && [ "$i" -gt 0 ]; then prev=${tags[i-1]}; break; fi
done
[ -n "$prev" ] || die "找不到 $tag 之前更老的版本 tag，无法核对条目归属"
range=$(git rev-list "$prev..$tag")
for sha in $(printf '%s\n' "$section" | grep -oE '\([0-9a-f]{7}\)$' | tr -d '()'); do
  printf '%s\n' "$range" | grep -q "^$sha" || die "条目 $sha 不在 $prev..$tag 区间里：CHANGELOG 段与提交历史对不上"
done

printf '%s\n\n' "$section"
printf -- '---\nversionCode %d · VERSION %s · tag %s\n' "$code" "$ver" "$tag"
