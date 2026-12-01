#!/usr/bin/env bash
# ASAN 专用构建（临时排查用）：同一套 MSVC 环境，额外加 /fsanitize=address /Zi。
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD_DIR="$REPO_ROOT/build/asan"
MSVC_DIR="/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC/14.44.35207"
SDK_ROOT="/c/Program Files (x86)/Windows Kits/10"
SDK_VERSION="$(ls "$SDK_ROOT/Include" | sort -V | tail -n 1)"
SDK_INC="$SDK_ROOT/Include/$SDK_VERSION"
SDK_LIB="$SDK_ROOT/Lib/$SDK_VERSION"
export INCLUDE="$(cygpath -w "$MSVC_DIR/include");$(cygpath -w "$SDK_INC/ucrt");$(cygpath -w "$SDK_INC/shared");$(cygpath -w "$SDK_INC/um");$(cygpath -w "$SDK_INC/winrt");$(cygpath -w "$SDK_INC/cppwinrt")"
export LIB="$(cygpath -w "$MSVC_DIR/lib/x64");$(cygpath -w "$SDK_LIB/ucrt/x64");$(cygpath -w "$SDK_LIB/um/x64")"
export PATH="$MSVC_DIR/bin/Hostx64/x64:$SDK_ROOT/bin/$SDK_VERSION/x64:$PATH"
mkdir -p "$BUILD_DIR"
cmake -S "$(cygpath -w "$REPO_ROOT/native/win_media")" -B "$(cygpath -w "$BUILD_DIR")" -G Ninja \
  -DNYCDESK_WIN_MEDIA=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_FLAGS="/fsanitize=address /Zi /EHsc" \
  -DCMAKE_EXE_LINKER_FLAGS="/DEBUG" 2>&1 | tail -5
cmake --build "$(cygpath -w "$BUILD_DIR")" --parallel 1 2>&1 | tail -8
# ASAN 运行时 DLL 必须与 exe 同目录
for dll in clang_rt.asan_dynamic-x86_64.dll clang_rt.asan_dbg_dynamic-x86_64.dll; do
  [[ -f "$MSVC_DIR/bin/Hostx64/x64/$dll" ]] && cp -f "$MSVC_DIR/bin/Hostx64/x64/$dll" "$BUILD_DIR/" || true
done
ls -la "$BUILD_DIR"/nycdesk_client.exe "$BUILD_DIR"/nycdesk_host.exe 2>/dev/null
