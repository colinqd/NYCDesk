#!/usr/bin/env bash
# 本地 CI 镜像：跑与远端 .github/workflows/ci.yml 逐字相同的命令。
#
# 为什么要有它：远端 CI 红了却在本机复现不出来，CI 就只是第二套谜团。这里不重复写命令，
# 而是读 tools/ci/steps.json —— 与 ci.yml 同一份清单、同一套 GATE 输出，所以
# 「CI 红 = 本地同一条命令红」；反过来本地全绿也不作为放行依据，放行只看远端 CI。
#
# 用法：
#   bash tools/ci/ci_local.sh              # 本机平台可跑的全部 job
#   bash tools/ci/ci_local.sh --wsl        # 追加 Linux 专属步骤（经默认 WSL 发行版执行）
#   bash tools/ci/ci_local.sh --job go     # 只跑一个 job（可重复）
#   bash tools/ci/ci_local.sh --list       # 列出 job / step
#
# 每个步骤打一行 GATE <名字>=PASS|FAIL|SKIP detail=…，日志在 build/ci/logs/<step-id>.log。
# 缺工具链（Linux job 没有 WSL、没有 git-cliff）一律显示 SKIP 与原因，不冒充通过。

set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$ROOT"

USE_WSL=0
JOB_ARGS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --wsl) USE_WSL=1; shift ;;
    --job)
      [ $# -ge 2 ] || { echo "--job 需要一个 job id" >&2; exit 2; }
      JOB_ARGS+=("--job" "$2"); shift 2 ;;
    --list) exec python tools/ci/ci_step.py --list ;;
    -h|--help) sed -n '2,20p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "未知参数：$1" >&2; exit 2 ;;
  esac
done

echo "== CI-LOCAL root=$ROOT =="
python tools/ci/ci_step.py --verify-workflow .github/workflows/ci.yml || exit 1

# 上一轮 flutter 构建留下的符号链接会让 Python 门禁以 WinError 1920 崩掉（CREW 2026-12-01），
# 看起来像「门禁坏了」。远端每次是干净检出，本地要先清掉这份生成物。
for d in apps/desktop_ui/windows/flutter/ephemeral apps/desktop_ui/linux/flutter/ephemeral; do
  if [ -d "$d" ]; then
    echo "CI-LOCAL: 清理 $d（flutter 生成物，含绝对路径符号链接）"
    rm -rf "$d"
  fi
done

rc=0
python tools/ci/ci_step.py --platform host --keep-going ${JOB_ARGS[@]+"${JOB_ARGS[@]}"} || rc=1
if [ "$USE_WSL" = "1" ]; then
  if command -v wsl.exe >/dev/null 2>&1; then
    python tools/ci/ci_step.py --platform wsl --keep-going ${JOB_ARGS[@]+"${JOB_ARGS[@]}"} || rc=1
  else
    echo "CI-LOCAL: 本机没有 wsl.exe，Linux 专属步骤未执行（远端 CI 仍会跑）"
  fi
fi

if [ "$rc" = "0" ]; then
  echo "CI-LOCAL: PASS（远端 CI 仍是唯一放行依据）"
else
  echo "CI-LOCAL: FAIL（与远端 CI 同一条命令，按上面的 GATE 行定位）"
fi
exit "$rc"
