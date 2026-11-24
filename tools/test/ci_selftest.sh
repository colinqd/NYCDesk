#!/usr/bin/env bash
# NYCDesk CI 门禁自测 + 全量门禁
#
# 顺序（先证明门禁"能抓到违规"，再证明仓库"当前干净"）：
#   1) python tools/ci/runall.py --selftest   -> 10 个违规夹具/场景必须 10/10 DETECTED
#   2) python tools/ci/runall.py              -> dup / boundary / contract / secret / metrics 五行 PASS
#
# 用法：bash tools/test/ci_selftest.sh
# 退出码：0 = 自测与门禁全绿；1 = 任一环节失败（细看上面输出）

set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$REPO_ROOT" || { echo "无法进入仓库根：$REPO_ROOT" >&2; exit 1; }

PYTHON_BIN="${PYTHON:-python}"

echo "== 1/2 门禁自测（违规夹具反向断言） =="
"$PYTHON_BIN" tools/ci/runall.py --selftest
selftest_rc=$?

echo
echo "== 2/2 四道门禁（复制检测 / 模块边界 / 契约一致 / 规模复用率） =="
"$PYTHON_BIN" tools/ci/runall.py
gates_rc=$?

echo
echo "== 汇总 =="
echo "selftest exit=${selftest_rc} (期望 0，7/7 DETECTED)"
echo "gates    exit=${gates_rc} (期望 0，4 行 PASS)"

if [ "$selftest_rc" -ne 0 ] || [ "$gates_rc" -ne 0 ]; then
  echo "结果：FAIL"
  exit 1
fi
echo "结果：PASS"
exit 0
