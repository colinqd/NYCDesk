#!/usr/bin/env bash
# 构建 native/win_media（MSVC + Windows SDK 10），不依赖 vcvars64.bat。
#
# 为什么不用 vcvars：它内部会调 reg.exe 去读注册表定位 VS 安装，而本机的安全策略把
# reg.exe 拉黑了 —— 直接调 vcvars64.bat 会中途失败，且失败信息看起来像「没装 VS」。
# 这里改为：自己扫目录找到 MSVC 与 SDK，手动导出 INCLUDE / LIB / PATH。
# 这三者就是 vcvars 唯一真正做的事（其余是给 IDE 用的环境变量），所以手写完全等价。
#
# Git Bash 的两个坑：
#   1. PATH 必须是 `/c/...` 形式：写成 `C:/...` 会被 bash 按冒号切开（盘符的冒号），
#      结果就是 cl 找不到 —— 报错却是 `cl: command not found`；
#   2. INCLUDE / LIB 必须是 `C:\...;C:\...` 形式：它们由 cl.exe 自己解析，用分号分隔。
#      用 cygpath -w 转换一次，别手拼。
#
# 用法：
#   bash tools/build/build_win_media.sh              # 增量构建
#   bash tools/build/build_win_media.sh --clean      # 删掉构建目录重来
#   NYCDESK_WIN_MEDIA_BUILD_DIR=/tmp/wm bash tools/build/build_win_media.sh
#
# 退出码：0 = 构建成功（/W4 /WX 下零告警）；非 0 = 配置或编译失败。

set -u
set -o pipefail

REPO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD_DIR="${NYCDESK_WIN_MEDIA_BUILD_DIR:-$REPO_ROOT/build/win_media}"
CONFIG="${NYCDESK_WIN_MEDIA_CONFIG:-Release}"
CLEAN=0

for arg in "$@"; do
  case "$arg" in
    --clean) CLEAN=1 ;;
    -h|--help)
      sed -n '2,26p' "${BASH_SOURCE[0]}"
      exit 0
      ;;
    *)
      echo "未知参数：$arg（支持 --clean / --help）" >&2
      exit 2
      ;;
  esac
done

die() {
  echo "ERROR: $*" >&2
  exit 1
}

pick_latest_dir() {
  # 逐行喂给 sort -V 取最大版本；路径里有空格，所以全程不做词分割。
  ls -d "$@" 2>/dev/null | sort -V | tail -n 1
}

# ---------------------------------------------------------------------------
# 1) 定位 MSVC 与 Windows SDK
# ---------------------------------------------------------------------------
if [[ -n "${NYCDESK_MSVC_ROOT:-}" ]]; then
  MSVC_DIR="$NYCDESK_MSVC_ROOT"
else
  MSVC_DIR=$(pick_latest_dir \
    /c/Program\ Files/Microsoft\ Visual\ Studio/*/*/VC/Tools/MSVC/* \
    "/c/Program Files (x86)/Microsoft Visual Studio"/*/*/VC/Tools/MSVC/*)
fi
[[ -n "$MSVC_DIR" && -x "$MSVC_DIR/bin/Hostx64/x64/cl.exe" ]] || \
  die "找不到 MSVC（cl.exe）。用 NYCDESK_MSVC_ROOT=<.../VC/Tools/MSVC/<ver>> 指定。"

if [[ -n "${NYCDESK_WINSDK_ROOT:-}" ]]; then
  SDK_ROOT="$NYCDESK_WINSDK_ROOT"
else
  SDK_ROOT="/c/Program Files (x86)/Windows Kits/10"
fi
SDK_VERSION=$(pick_latest_dir "$SDK_ROOT/Include"/*)
SDK_VERSION=$(basename "$SDK_VERSION")
[[ -n "$SDK_VERSION" ]] || die "找不到 Windows SDK 的 Include 目录（$SDK_ROOT/Include）"
[[ -d "$SDK_ROOT/Include/$SDK_VERSION/winrt" ]] || \
  die "Windows SDK $SDK_VERSION 缺少 winrt/ 头目录（WGC 的 ABI 头就在这里）"
[[ -f "$SDK_ROOT/Include/$SDK_VERSION/um/Windows.Graphics.Capture.Interop.h" ]] || \
  die "Windows SDK $SDK_VERSION 缺少 Windows.Graphics.Capture.Interop.h（WGC 无法编译）"

SDK_INC="$SDK_ROOT/Include/$SDK_VERSION"
SDK_LIB="$SDK_ROOT/Lib/$SDK_VERSION"

# ---------------------------------------------------------------------------
# 2) 导出编译环境（等价于 vcvars64.bat，但不碰注册表）
# ---------------------------------------------------------------------------
export INCLUDE="$(cygpath -w "$MSVC_DIR/include");$(cygpath -w "$SDK_INC/ucrt");$(cygpath -w "$SDK_INC/shared");$(cygpath -w "$SDK_INC/um");$(cygpath -w "$SDK_INC/winrt");$(cygpath -w "$SDK_INC/cppwinrt")"
export LIB="$(cygpath -w "$MSVC_DIR/lib/x64");$(cygpath -w "$SDK_LIB/ucrt/x64");$(cygpath -w "$SDK_LIB/um/x64")"
export PATH="$MSVC_DIR/bin/Hostx64/x64:$SDK_ROOT/bin/$SDK_VERSION/x64:$PATH"

command -v cl >/dev/null 2>&1 || die "导出 PATH 后仍然找不到 cl（PATH 必须是 /c/... 形式，不能用 C:/...）"
command -v cmake >/dev/null 2>&1 || die "找不到 cmake"
command -v ninja >/dev/null 2>&1 || die "找不到 ninja（cmake -G Ninja 需要它）"

echo "== 环境 =="
echo "MSVC   : $MSVC_DIR"
echo "SDK    : $SDK_VERSION ($SDK_ROOT)"
echo "cmake  : $(cmake --version | head -n 1)"
echo "ninja  : $(ninja --version)"
echo "cl     : $("$MSVC_DIR/bin/Hostx64/x64/cl.exe" 2>&1 | grep -m1 -i 'Version' | sed 's/^ *//')"
echo

# ---------------------------------------------------------------------------
# 3) 配置 + 构建
# ---------------------------------------------------------------------------
if [[ "$CLEAN" == "1" ]]; then
  echo "== 清理 $BUILD_DIR =="
  rm -rf "$BUILD_DIR"
fi
mkdir -p "$BUILD_DIR"
LOG="$BUILD_DIR/build.log"

echo "== 配置 =="
# 本机已知偶发（QA 也撞到过）：ninja 的 `.ninja_deps` 重压实（recompaction）撞上文件锁，
# 报 `ninja: error: failed recompaction: Permission denied`，cmake generate 直接失败。
# 这不是代码问题，**原样重试一次**就好；为了稳，重试前先删掉 `.ninja_deps`。
# 不把这条写进注释的话，下一个人会以为是自己把代码改坏了。
configure() {
  cmake -S "$REPO_ROOT/native/win_media" -B "$BUILD_DIR" -G Ninja \
        -DNYCDESK_WIN_MEDIA=ON -DCMAKE_BUILD_TYPE="$CONFIG" 2>&1 | tee "$LOG"
}
if ! configure; then
  echo "配置失败：若日志里是 ninja 'failed recompaction: Permission denied'，属于已知的文件锁抖动，重试一次…"
  rm -f "$BUILD_DIR/.ninja_deps"
  configure || die "cmake 配置失败（重试后仍失败，日志：$LOG）"
fi
echo

echo "== 构建（/W4 /WX：任何告警都是错误）=="
if ! cmake --build "$BUILD_DIR" --parallel 2>&1 | tee -a "$LOG"; then
  die "编译失败（日志：$LOG）"
fi
echo

# ---------------------------------------------------------------------------
# 4) 结果自检：告警数必须为 0（/WX 下能构建成功本身就等价于零告警，这里是显式证据）
# ---------------------------------------------------------------------------
WARNINGS=$(grep -c -i "warning" "$LOG" || true)
# MSVC + Ninja 产出 .lib（不要硬写 .a：名字错了会让人以为库没生成）
LIB_FILE=$(ls "$BUILD_DIR"/nycdesk_win_media.lib "$BUILD_DIR"/libnycdesk_win_media.a 2>/dev/null | head -n 1)
echo "== 结果 =="
echo "告警行数        : ${WARNINGS:-0}（/WX 生效时非 0 就不可能构建成功）"
echo "平台静态库      : $(cygpath -w "${LIB_FILE:-$BUILD_DIR}")"
echo "探针可执行文件  : $(cygpath -w "$BUILD_DIR/win_capture_probe.exe" 2>/dev/null || echo '(缺失)')"
echo "构建日志        : $(cygpath -w "$LOG")"

if [[ "${WARNINGS:-0}" != "0" ]]; then
  # 防御性检查：如果 /WX 没生效（例如有人改了 CMakeLists 把 /WX 去掉），这里要红。
  die "构建日志里出现 $WARNINGS 处告警，违反零告警要求"
fi
[[ -f "$BUILD_DIR/win_capture_probe.exe" ]] || die "没有产出 win_capture_probe.exe"

echo "PASS：win_media 构建成功，零告警"
