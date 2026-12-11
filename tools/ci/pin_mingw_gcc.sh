#!/usr/bin/env bash
# 把 MSYS2 UCRT64 的 **GCC 家族** 整体钉到一个确定的版本（COL-252）。
#
# 为什么要这么做：`msys2/setup-msys2` 的 `install: mingw-w64-ucrt-x86_64-gcc` 装的是滚动仓库里的
# **最新**版本。2026-12-11 同一天里 native-mingw 四次红，而本地用固定版本跑 88/88 全绿；
# 后来读 CI job 日志找到真因：runner 镜像的 UCRT64 家族已经升到 16.2.0-7，而早期脚本只换了 gcc、
# 没换同族的 libgcc / libstdc++ / cc-libs，pacman 直接拒绝事务（"in conflict / breaks dependency"），
# job 在装工具链阶段就死了 —— mingw.configure/build/ctest 一步都没跑。
# 也就是说：**只钉 gcc 等于把错误从「某个用例随机红」挪到「装不上」**，两者都不是我们要的红。
#
# 所以这里钉的是**整族同一个版本**，一次 pacman 事务装完，装完再自检家族一致性。
#
# 版本从哪里来：镜像当前家族版本（用 `pacman -Qi` 在 job 里读，见下方自检），不是「本机装了什么」。
# 仓库只保留每个包的最新版；旧版本还能按带版本号的文件名从 repo.msys2.org 取，所以按文件名取包
# 并用写死的 sha256 + 字节数校验 —— 包内容变了就拒绝安装。
#
# 升级流程（唯一正确的改法）：把 FAMILY 与 BINUTILS 改为镜像当前版本，重算下面每个包的
# sha256/字节数 → 同步 `tools/ci/steps.json` 里 `mingw-gcc` / `mingw-libstdcxx` 的 expect
# → 本地跑一遍 mingw 车道 → 一起提交。三处不一致时 `--check-versions` 会立刻红（这正是我们要的）。

set -euo pipefail

FAMILY=16.2.0-7
BINUTILS=2.47-5
BASE_URL="${NYCDESK_MSYS2_BASE:-https://repo.msys2.org/mingw/ucrt64}"

# 包名:版本:sha256:字节数
packages=(
  "cc-libs:${FAMILY}:bf7dea230d49527d4634cb959a9e500b0f15f44e8ccfc690b99cba2299f17797:2359"
  "libgcc:${FAMILY}:bc0ae31c582e0847964b4c8c4b55bb2404a9b7ddce7ebf0b176b6693b76e0c62:77135"
  "libstdc++:${FAMILY}:4dd4b216b0e92ffa160127dd50620372609e98cb219ff1c5dcb9b3fbfe153253:795665"
  "gcc-libs:${FAMILY}:6bbbd0cf94d8dbfae242d87f540d6a69623208cb1c63183cace0e9e1bb702786:2374"
  "gcc:${FAMILY}:c7c5ac5a7413e9a3b5afa367288568058dcecce8fdd690059c5bbfa07def01b9:48090750"
  "binutils:${BINUTILS}:5a7d1127df76c2a06e37659cee57b18a3e4a59b2714e71469aa90049831a667d:6625711"
)

# CI 的 actions/cache 用这个 key：家族版本一变 key 就换，缓存里不会留着别的版本的包。
if [ "${1:-}" = "--print-cache-key" ]; then
  printf 'mingw-gcc-%s-binutils-%s
' "$FAMILY" "$BINUTILS"
  exit 0
fi

# 包留在稳定目录而不是 mktemp：CI 用 actions/cache 缓存这一份（六包合计 55MB），
# 命中就不再打 repo.msys2.org —— 2026-12-11 的教训是这种下载一被 429/5xx 撞上，
# job 就死在「装工具链」，日志里却看不到任何编译错误。
CACHE_DIR="${NYCDESK_MINGW_CACHE:-$HOME/.cache/nycdesk-mingw}"
# CI 传进来的是 Windows 路径（${{ github.workspace }}/build/ci/mingw-cache），msys2 里得换成 POSIX。
if command -v cygpath >/dev/null 2>&1; then
  CACHE_DIR="$(cygpath -u "$CACHE_DIR")"
fi
mkdir -p "$CACHE_DIR"

files=()
for spec in "${packages[@]}"; do
  name="$(cut -d: -f1 <<<"$spec")"
  version="$(cut -d: -f2 <<<"$spec")"
  expect="$(cut -d: -f3 <<<"$spec")"
  size="$(cut -d: -f4 <<<"$spec")"
  file="mingw-w64-ucrt-x86_64-${name}-${version}-any.pkg.tar.zst"
  echo "== 取 ${file}"
  # 下载 + 退避 + sha256/字节数校验都在 fetch_pinned.sh；包被换过、被截断、地址过期，
  # 三种都在那一步就停住，不会有半个包装进去。
  if ! bash "$(dirname "${BASH_SOURCE[0]}")/fetch_pinned.sh" --url "${BASE_URL}/${file}"       --sha256 "$expect" --size "$size" --out "$CACHE_DIR/$file" --name "$file"; then
    echo "::error::TOOLCHAIN-INFRA ${file} 取不到或校验不过（${BASE_URL}/${file}）"
    echo "工具链没准备好：基础设施故障，不是代码问题，重跑本 job 即可。排查见 docs/ci.md §10。" >&2
    exit 2
  fi
  files+=("$CACHE_DIR/$file")
done

# 一次事务装完整族。`--overwrite '*'` 是必要的：镜像里的同名文件由 16.2.0-7 自己的包占有，
# 换成同一版本的包时 pacman 会因「文件已存在且不属于本次事务」而拒绝（同版本重装是常态）。
pacman -U --noconfirm --noprogressbar --overwrite '*' "${files[@]}"

# ---------------------------------------------------------------------------
# 装完自检：家族一致性必须在这里红，而不是在某个用例上红
# ---------------------------------------------------------------------------
echo "== 编译器"
g++ --version | head -n 1
echo "== 家族版本（pacman -Qi）"
# 先建目录再截断：干净检出时 build/ci 还不存在，先重定向会被 set -e 当场打死。
mkdir -p build/ci
: >build/ci/mingw-toolchain.txt
problems=0
for name in cc-libs libgcc libstdc++ gcc-libs gcc binutils; do
  version="$(pacman -Qi "mingw-w64-ucrt-x86_64-${name}" | sed -n 's/^Version[[:space:]]*: //p')"
  echo "  mingw-w64-ucrt-x86_64-${name}=${version:-MISSING}"
  echo "${name}=${version}" >>build/ci/mingw-toolchain.txt
  case "$name" in
    binutils) want="$BINUTILS" ;;
    *) want="$FAMILY" ;;
  esac
  if [ "$version" != "$want" ]; then
    echo "ERROR: ${name} 版本 ${version:-缺失} != 钉住的 ${want}" >&2
    problems=1
  fi
done

if [ "$problems" != "0" ]; then
  echo "ERROR: 工具链家族不一致（上面逐行列了实际版本）。不许带着这个状态跑构建 ——" >&2
  echo "       那正是「同一棵树换个 SHA 就红」的来源。修 pin 值或修镜像，不要跳过。" >&2
  exit 1
fi
echo "== 家族一致：${FAMILY}（binutils ${BINUTILS}）"
