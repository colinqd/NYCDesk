"""P2-0.2 门禁编码稳定性测试。

验证门禁脚本不依赖 Windows 当前代码页：在默认环境、GBK（PYTHONIOENCODING=gbk,
PYTHONUTF8=0）与 UTF-8 三种口径下，runall 的退出码、`--json` 输出与 5 道门禁结果
必须完全一致；单个门禁在 GBK 口径下也必须产出可解析的 JSON。

用法：python tools/test/ci_encoding_test.py
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
RUNALL = REPO_ROOT / "tools" / "ci" / "runall.py"
CONTRACT = REPO_ROOT / "tools" / "ci" / "contract_check.py"

ENVIRONMENTS: dict[str, dict[str, str] | None] = {
    "default": None,
    "gbk": {"PYTHONIOENCODING": "gbk", "PYTHONUTF8": "0"},
    "utf-8": {"PYTHONIOENCODING": "utf-8", "PYTHONUTF8": "1"},
}


def _run(command: list[str], extra_env: dict[str, str] | None) -> tuple[int, bytes, bytes]:
    env = os.environ.copy()
    if extra_env:
        env.update(extra_env)
    result = subprocess.run(command, cwd=REPO_ROOT, capture_output=True, env=env, check=False)
    return result.returncode, result.stdout, result.stderr


def _last_json_line(stdout: bytes) -> dict | None:
    for raw in reversed(stdout.decode("utf-8", errors="replace").splitlines()):
        line = raw.strip()
        if line.startswith("{") and line.endswith("}"):
            try:
                return json.loads(line)
            except ValueError:
                return None
    return None


def main() -> int:
    failures = 0
    for name, extra_env in ENVIRONMENTS.items():
        code, stdout, stderr = _run([sys.executable, str(RUNALL), "--json"], extra_env)
        payload = _last_json_line(stdout)
        gates = payload.get("gates") if isinstance(payload, dict) else None
        ok = (
            code == 0
            and isinstance(payload, dict)
            and payload.get("ok") is True
            and isinstance(gates, list)
            and len(gates) == 5
            and all(gate.get("ok") is True for gate in gates)
            and b"Traceback" not in stderr
        )
        print(f"[{'PASS' if ok else 'FAIL'}] runall --json env={name} exit={code} gates={len(gates or [])}")
        if not ok:
            failures += 1
            print(stderr.decode("utf-8", errors="replace")[-800:])

    code, stdout, stderr = _run([sys.executable, str(CONTRACT), "--json"], ENVIRONMENTS["gbk"])
    payload = _last_json_line(stdout)
    checks = payload.get("checks") if isinstance(payload, dict) else None
    ok = (
        code == 0
        and isinstance(payload, dict)
        and payload.get("status") == "pass"
        and isinstance(checks, list)
        and all(check.get("ok") is True for check in checks)
        and b"Traceback" not in stderr
    )
    print(f"[{'PASS' if ok else 'FAIL'}] contract --json env=gbk exit={code}")
    if not ok:
        failures += 1
        print(stderr.decode("utf-8", errors="replace")[-800:])

    print(f"summary: {'PASS' if failures == 0 else 'FAIL'} ({failures} failure(s))")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
