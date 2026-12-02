"""P2-0.2 门禁编码稳定性测试。

验证门禁脚本不依赖 Windows 当前代码页：在默认环境、GBK（PYTHONIOENCODING=gbk,
PYTHONUTF8=0）与 UTF-8 三种口径下，runall 的退出码、`--json` 输出与每道门禁的结果
必须完全一致；单个门禁在 GBK 口径下也必须产出可解析的 JSON。

门禁条数不写死：期望值直接取自 `runall.GATES`（唯一真源）。2026-12-02（NYCD-94）之前这里写死
`len(gates) == 5`，门禁长到 9 道后这条测试一直红，CI 的「门禁编码稳定性」步跟着整天红——
假红会让人学会无视 CI，和假绿一样有害。

用法：python tools/test/ci_encoding_test.py
"""

from __future__ import annotations

import importlib.util
import json
import os
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
CI_DIR = REPO_ROOT / "tools" / "ci"
RUNALL = CI_DIR / "runall.py"
CONTRACT = CI_DIR / "contract_check.py"

ENVIRONMENTS: dict[str, dict[str, str] | None] = {
    "default": None,
    "gbk": {"PYTHONIOENCODING": "gbk", "PYTHONUTF8": "0"},
    "utf-8": {"PYTHONIOENCODING": "utf-8", "PYTHONUTF8": "1"},
}

# 这几道是门禁从 5 道长到 9 道时新增的，也正是「写死条数」把它们的缺席藏住的地方。
# 单列一份是为了让「新门禁真的在跑」有一条不依赖数量的明文证据：改坏 runall 的注册表
# 却又让条数恰好对上时，这里仍然会红。
REQUIRED_GATES: tuple[str, ...] = ("authgate", "metrics")


def _registered_gates() -> tuple[str, ...]:
    """按路径加载 runall.py，取出它注册的门禁名（只读常量，不执行 main）。"""
    spec = importlib.util.spec_from_file_location("runall_under_test", RUNALL)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"无法加载 {RUNALL}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return tuple(name for name, _ in module.GATES)


REGISTERED_GATES = _registered_gates()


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


def _gate_list_problems(payload: dict | None) -> list[str]:
    """核对 runall 自报的门禁列表：字段齐、条数等于注册数、名单与注册顺序一致。"""
    if not isinstance(payload, dict):
        return ["--json 没有输出可解析的 JSON"]
    gates = payload.get("gates")
    if not isinstance(gates, list):
        return [f"gates 不是列表：{type(gates).__name__}"]

    problems: list[str] = []
    for index, gate in enumerate(gates):
        if not isinstance(gate, dict) or not isinstance(gate.get("gate"), str) or not gate["gate"]:
            problems.append(f"第 {index} 项缺 gate 名字：{gate!r}")
            continue
        if "ok" not in gate:
            problems.append(f"第 {index} 项缺 ok 字段：{gate!r}")

    names = [gate.get("gate") for gate in gates if isinstance(gate, dict)]
    if len(gates) != len(REGISTERED_GATES):
        problems.append(
            f"门禁条数 {len(gates)} != runall.GATES 的 {len(REGISTERED_GATES)}（注册：{list(REGISTERED_GATES)}）"
        )
    if names != list(REGISTERED_GATES):
        problems.append(f"门禁名单与注册不一致：自报 {names} / 注册 {list(REGISTERED_GATES)}")
    problems += [f"{name} 没出现在自报门禁里" for name in REQUIRED_GATES if name not in names]
    problems += [f"{gate['gate']} 未通过" for gate in gates if isinstance(gate, dict) and gate.get("ok") is not True]
    return problems


def main() -> int:
    failures = 0
    for name, extra_env in ENVIRONMENTS.items():
        code, stdout, stderr = _run([sys.executable, str(RUNALL), "--json"], extra_env)
        payload = _last_json_line(stdout)
        gates = payload.get("gates") if isinstance(payload, dict) else None
        count = len(gates) if isinstance(gates, list) else 0

        problems = _gate_list_problems(payload)
        if code != 0:
            problems.append(f"exit={code}")
        if isinstance(payload, dict) and payload.get("ok") is not True:
            problems.append("runall 自报 ok != true")
        if b"Traceback" in stderr:
            problems.append("stderr 里有 Traceback")

        ok = not problems
        print(f"[{'PASS' if ok else 'FAIL'}] runall --json env={name} exit={code} gates={count}/{len(REGISTERED_GATES)}")
        if not ok:
            failures += 1
            for problem in problems:
                print(f"       {problem}")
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
