#!/usr/bin/env python3
"""TLS 用例的**逐条核对**（linux-media-tls 车道的最后一道闸，只读）。

为什么需要它：车道的其余部分只能给出「N 条通过」。用例被从源代码里摘掉、或者被从
CMake 目标里摘掉时，N 会变小而 ctest 仍然 100% 通过 —— 那正是本仓库记录过的
「绿但没跑」（`go test -run` 拼错、`ctest -R` 拼错都是同一形状）。NYCD-254 的 P0
之所以活了很久，也是因为 `tls_openssl.cpp` 不在任何车道里被编译：**没有输出被当成通过**。

做法：把「必须有」的用例名写成常量，跑一遍二进制，逐个确认它在输出里以
`[       OK ] <name>` 出现过；同时要求没有任何 `[  FAILED  ]`、退出码为 0。
被摘掉一条 → MISSING → 红。

`--selftest` 用合成输出证明核对器自己会红（缺一条 / 有一条失败 / 正常），
避免出现「核对器写错了、永远绿」的假绿。

用法：
    python tools/ci/tls_cases.py --binary /tmp/build/linux_media_tls_tests
    python tools/ci/tls_cases.py --selftest
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys

# 必须存在的用例：三条是 NYCD-254 的身份判据（含两条坏输入），其余是这条链路上
# 「一旦被摘掉就等于没人守」的既有断言。加用例时往这里补名字，删用例必须同时改这里
# —— 那一步是故意的：删断言要留下痕迹。
REQUIRED_CASES = (
    # 钉中间 CA：合法链必须过（且不能只看 chain[1]）、自签叶子/外来叶子必须被身份类拒掉
    "tls_openssl_pinned_ca_accepts_leaf_signed_by_its_ca",
    "tls_openssl_tofu_probe_observes_the_presented_issuer_ca",
    "tls_openssl_tofu_probe_rejects_missing_issuer_chain",
    "tls_openssl_pinned_ca_rejects_self_signed_leaf",
    "tls_openssl_pinned_ca_rejects_foreign_leaf",
    # pin 口径的两条既有断言：错 pin 是 PinMismatch、只发叶子是 ChainIncomplete
    "tls_openssl_pin_mismatch_is_reported_as_pin_mismatch",
    "tls_openssl_ca_pin_without_chain_is_chain_incomplete",
    # 跨平台要求：服务端不许发握后 NewSessionTicket（否则 Windows 主控连不上）
    "tls_server_sends_no_post_handshake_session_ticket",
    # 宿主**发链**（NYCD-254 第二半）：PFX 带中间 CA 时，钉中间 CA 的客户端必须能连上。
    # 少了这一条，`LoadPfxIdentity` 丢掉 extra 证书的回归会一路绿到产品里（改前就是这样）。
    "tls_openssl_pinned_ca_accepts_pfx_identity_with_chain",
)

OK_LINE = re.compile(r"^\[\s+OK\s+\]\s+(?P<name>\S+)\s*$")
FAILED_LINE = re.compile(r"^\[\s+FAILED\s+\]\s+(?P<name>\S+)")


def evaluate(output: str, exit_code: int, required=REQUIRED_CASES) -> tuple[bool, list[str], list[str]]:
    """返回 (是否通过, 缺失的用例名, 跑失败的用例名)。纯函数，--selftest 直接喂它。"""
    passed = set()
    failed = []
    for line in output.splitlines():
        match = OK_LINE.match(line.strip())
        if match:
            passed.add(match.group("name"))
            continue
        match = FAILED_LINE.match(line.strip())
        if match:
            failed.append(match.group("name"))
    missing = [name for name in required if name not in passed]
    ok = exit_code == 0 and not failed and not missing
    return ok, missing, failed


def run_binary(binary: str) -> tuple[int, str]:
    try:
        completed = subprocess.run([binary, "--filter=tls_"], capture_output=True, text=True, check=False)
    except OSError as error:
        # 二进制不存在时**不要**抛 traceback：那在 CI 日志里会被当成本脚本自己坏了，
        # 而真实含义是「这一级没被建出来」（用例被摘掉/目标被删）—— 必须是红灯 + 一句话。
        return 127, f"无法执行 {binary}：{error}"
    return completed.returncode, completed.stdout + completed.stderr


def selftest() -> int:
    """核对器自检：三种合成输出，判定必须分别落在 FAIL / FAIL / PASS 上。"""
    good_output = "".join(f"[       OK ] {name}\n" for name in REQUIRED_CASES)
    cases = [
        # (说明, 合成输出, 退出码, 期望通过?)
        ("缺一条用例", good_output.replace(f"[       OK ] {REQUIRED_CASES[1]}\n", ""), 0, False),
        ("有一条失败", good_output.replace(f"[       OK ] {REQUIRED_CASES[0]}\n",
                                            f"[  FAILED  ] {REQUIRED_CASES[0]}（1 处断言失败）\n"), 1, False),
        ("退出码非 0 但用例全 OK", good_output, 3, False),
        ("正常", good_output, 0, True),
    ]
    detected = 0
    for label, output, exit_code, expected_ok in cases:
        ok, _missing, _failed = evaluate(output, exit_code)
        if ok == expected_ok:
            detected += 1
        else:
            print(f"  SELFTEST 失败：{label} 期望 ok={expected_ok}，实际 ok={ok}", file=sys.stderr)
    verdict = "OK" if detected == len(cases) else "FAIL"
    print(f"TLS-SELFTEST {detected}/{len(cases)} DETECTED -> {verdict}")
    return 0 if verdict == "OK" else 1


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="tls_cases.py")
    parser.add_argument("--binary", default="", help="linux_media_tls_tests 的路径")
    parser.add_argument("--selftest", action="store_true", help="用合成输出证明核对器会红")
    args = parser.parse_args(argv)

    if args.selftest:
        return selftest()
    if not args.binary:
        parser.error("给了 --selftest 之外还缺 --binary")

    exit_code, output = run_binary(args.binary)
    ok, missing, failed = evaluate(output, exit_code)
    found = sum(1 for name in REQUIRED_CASES if name not in missing)
    if missing:
        print("  缺少必需用例（被摘掉的金丝雀）：")
        for name in missing:
            print(f"    - {name}")
    if failed:
        print("  跑失败的用例：")
        for name in failed:
            print(f"    - {name}")
    if not ok:
        print(f"  被测二进制：{args.binary}")
        print("  —— 输出节选 ——")
        print("\n".join(output.splitlines()[-30:]))
    verdict = "PASS" if ok else "FAIL"
    print(f"TLS-CASES {found}/{len(REQUIRED_CASES)} required cases present -> {verdict}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
