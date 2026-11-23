#!/usr/bin/env bash
# 编译 P1-4 spike 的 demo（MSVC /W4 /WX，不依赖 vcvars、不依赖 cmake）。
#
# 为什么不用 cmake：spike 只有 1~2 个 .cpp，进 CMake 反而要维护一套 CMakeLists，
# 而且它**不该**被产品构建系统收录（team-lead 明确：不进产品构建、不进 CI）。
# INCLUDE/LIB 的拼法与 tools/build/build_win_media.sh 完全一致（本机 vcvars 不可用，
# 因为它内部要调被拉黑的 reg.exe）：
#   - PATH 必须是 /c/... 形式（写 C:/... 会被 bash 按盘符冒号切开）
#   - INCLUDE / LIB 必须是 C:\...;C:\... 形式（由 cl.exe 自己解析），用 cygpath -w 转换
#
# 用法：bash tests/spike/tls_lib/build_spike.sh
# 产物：build/spike/tls_lib/*.exe
# 退出码：0 = 两个 demo 都零告警编译成功。

set -u
set -o pipefail

# Git Bash（MSYS）会把所有以 `/` 开头的参数当 Unix 路径翻译成 `C:/Users/.../nologo`，
# cl 于是收到一堆"源文件"。必须先关掉这层转换，否则 /W4 /WX /utf-8 全部失效
# （失效的表现极具误导性：报的是 C4819 + 一堆语法错，看不出是旗标丢了）。
export MSYS_NO_PATHCONV=1
export MSYS2_ARG_CONV_EXCL="*"

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/../../.." && pwd)
OUT_DIR="${NYCDESK_SPIKE_OUT:-$REPO_ROOT/build/spike/tls_lib}"

die() {
  echo "ERROR: $*" >&2
  exit 1
}

pick_latest_dir() {
  ls -d "$@" 2>/dev/null | sort -V | tail -n 1
}

# --- 定位 MSVC 与 Windows SDK（与 tools/build/build_win_media.sh 同源） ---
if [[ -n "${NYCDESK_MSVC_ROOT:-}" ]]; then
  MSVC_DIR="$NYCDESK_MSVC_ROOT"
else
  MSVC_DIR=$(pick_latest_dir \
    /c/Program\ Files/Microsoft\ Visual\ Studio/*/*/VC/Tools/MSVC/* \
    "/c/Program Files (x86)/Microsoft Visual Studio"/*/*/VC/Tools/MSVC/*)
fi
[[ -n "$MSVC_DIR" && -x "$MSVC_DIR/bin/Hostx64/x64/cl.exe" ]] || \
  die "找不到 MSVC（cl.exe）。用 NYCDESK_MSVC_ROOT=<.../VC/Tools/MSVC/<ver>> 指定。"

SDK_ROOT="${NYCDESK_WINSDK_ROOT:-/c/Program Files (x86)/Windows Kits/10}"
SDK_VERSION=$(pick_latest_dir "$SDK_ROOT/Include"/*)
SDK_VERSION=$(basename "$SDK_VERSION")
[[ -n "$SDK_VERSION" ]] || die "找不到 Windows SDK Include 目录"
SDK_INC="$SDK_ROOT/Include/$SDK_VERSION"
SDK_LIB="$SDK_ROOT/Lib/$SDK_VERSION"

export INCLUDE="$(cygpath -w "$MSVC_DIR/include");$(cygpath -w "$SDK_INC/ucrt");$(cygpath -w "$SDK_INC/shared");$(cygpath -w "$SDK_INC/um")"
export LIB="$(cygpath -w "$MSVC_DIR/lib/x64");$(cygpath -w "$SDK_LIB/ucrt/x64");$(cygpath -w "$SDK_LIB/um/x64")"
export PATH="$MSVC_DIR/bin/Hostx64/x64:$SDK_ROOT/bin/$SDK_VERSION/x64:$PATH"

command -v cl >/dev/null 2>&1 || die "导出 PATH 后仍找不到 cl"

mkdir -p "$OUT_DIR"
cd "$OUT_DIR" || die "无法进入 $OUT_DIR"

echo "== spike 构建环境 =="
echo "MSVC : $MSVC_DIR"
echo "SDK  : $SDK_VERSION"
echo "输出 : $OUT_DIR"
echo

# /W4 /WX：与产品构建同一档告警纪律 —— spike 也不许留告警，
# 否则"能不能上产品"这个问题就白问了。
# /utf-8：源码是 UTF-8（含中文注释），不加这个 cl 会按系统 ACP（本机 GBK）解码，
# 多字节序列会被拆成"半个汉字 + 一个字节"，报错行号随之与源文件错位（这个坑踩过）。
COMMON_FLAGS=("/nologo" "/W4" "/WX" "/std:c++17" "/EHsc" "/O2" "/MD" "/utf-8")

build_one() {
  local source="$1"
  local output="$2"
  shift 2
  echo "== 编译 $source =="
  # 关掉 MSYS 路径转换后，喂给 cl 的路径必须自己转成 Windows 形式（cl 不认 /d/... 这种 MSYS 路径）。
  local source_win output_win
  source_win=$(cygpath -w "$SCRIPT_DIR/$source")
  output_win=$(cygpath -w "$OUT_DIR/$output")
  # shellcheck disable=SC2086
  if ! cl "${COMMON_FLAGS[@]}" "$source_win" /link "$@" "/out:$output_win"; then
    die "编译 $source 失败（/W4 /WX 下任何告警都是错误）"
  fi
  [[ -f "$output" ]] || die "没有产出 $output"
  echo "PASS: $output"
  echo
}

build_one schannel_client_tls13.cpp "schannel_client_tls13.exe" secur32.lib crypt32.lib ws2_32.lib
if [[ -f "$SCRIPT_DIR/bcrypt_srp_modexp.cpp" ]]; then
  build_one bcrypt_srp_modexp.cpp "bcrypt_srp_modexp.exe" bcrypt.lib
fi

echo "PASS：spike demo 全部零告警编译成功"
