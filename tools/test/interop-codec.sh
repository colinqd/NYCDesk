#!/usr/bin/env bash
# 三端协议互通门禁：Go 编码 → C++ 解码/重编码 → Go 校验（fixpoint 逐字节相等）。
#
# 为什么需要这条链（不能只靠各自的 round-trip）：
#   Go 的 round-trip 只证明 Go 和自己一致，C++ 同理。两端各自全绿、互通全错，
#   在分布式协议里是**最常见**的一类缺陷（字段名拼错、可选字段被丢、数字精度被截）。
#   这里用**同一份 fixture** 过对方一次编解码，回来必须与出发时逐字节相同。
#
# 三步（任何一步非 0 立即失败）：
#   1. go run ./cmd/protocol-interop emit  <fixtures> <a>   # Go 规范化后写成 <id><json>
#   2. nycdesk_interop <a> <b>                              # C++ 解码 + 重编码
#   3. go run ./cmd/protocol-interop check <a> <b>          # Go 再解再序列化，与 a 逐字节比
#
# 用法：bash tools/test/interop-codec.sh
# 退出码：0 = 互通成立；非 0 = 互通损坏（或工具链缺失，见下）

set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
FIXTURES="$ROOT/tests/contract/fixtures"
SIGNALING="$ROOT/server/signaling"
CPP_BIN="${NYCDESK_INTEROP_BIN:-$ROOT/build/native-werror/nycdesk_interop}"

step() { printf '\n== %s\n' "$1"; }
fail() { printf 'FAIL：%s\n' "$1" >&2; exit 1; }

command -v go >/dev/null 2>&1 || fail "找不到 go（互通门禁需要 Go 工具链）"
[ -d "$FIXTURES" ] || fail "找不到 fixture 目录 $FIXTURES"
# C++ 侧二进制缺失时先自动构建一次，避免"忘了 make 就以为门禁过了"。
if [ ! -x "$CPP_BIN" ] && [ ! -x "$CPP_BIN.exe" ]; then
  step "构建 C++ 互通工具（缺失时自动构建）"
  cmake -S "$ROOT/native" -B "$ROOT/build/native-werror" -G Ninja \
        -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON >/dev/null || fail "cmake 配置失败"
  cmake --build "$ROOT/build/native-werror" --target nycdesk_interop -j 4 || fail "nycdesk_interop 构建失败"
fi
[ -x "$CPP_BIN" ] || CPP_BIN="$CPP_BIN.exe"
[ -x "$CPP_BIN" ] || fail "找不到 $CPP_BIN"

# 工作目录必须在仓库内（build/ 下），不能用系统 %TEMP%：
# 本环境（Git Bash/Windows）下 mktemp -d 产出 C:\Users\...\Temp\... 路径，shell/Go 可写，
# 但原生 C++ 二进制（nycdesk_interop，MSVC/MinGW 产物）在该路径写 b/ 报 Permission denied，
# 导致门禁默认调用假红（QA qa-delta F-1）。仓库内路径三方都可写。保留随机后缀避免并发撞车。
mkdir -p "$ROOT/build"
WORK="$(mktemp -d "$ROOT/build/interop.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/a" "$WORK/b"

step "1/3 Go 编码（fixture → <msgid><json>）"
(cd "$SIGNALING" && go run ./cmd/protocol-interop emit "$FIXTURES" "$WORK/a") || fail "Go emit 失败"

step "2/3 C++ 解码并重编码"
"$CPP_BIN" "$WORK/a" "$WORK/b" || fail "C++ 侧解码/编码失败（互通已损坏）"

step "3/3 Go 校验（fixpoint 必须逐字节相等）"
(cd "$SIGNALING" && go run ./cmd/protocol-interop check "$WORK/a" "$WORK/b") || fail "fixpoint 不成立（互通已损坏）"

printf '\nPASS：Go ↔ C++ 协议互通成立（%s 份 fixture）\n' "$(ls -1 "$FIXTURES"/*.json | wc -l | tr -d ' ')"
