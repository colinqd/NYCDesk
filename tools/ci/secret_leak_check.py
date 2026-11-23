#!/usr/bin/env python3
"""门禁 5/5：日志泄漏探测（敏感标识符不得进日志）。

判据
----
扫 `*.cpp / *.hpp / *.go / *.dart` 产品源码，找到「日志调用」所在行/语句：
  `log|LOG…(`、`print/printf/Printf(`、`fmt.Print…`、`std::cout|std::cerr`、`OutputDebugString…`；
若**同一条语句**（跨行 `<<` 链、printf 参数也算同一语句）里还出现敏感标识符
  `pairing | proof | psk | password | token | secret | pin`（含 `token_value` / `pairing_code`
  这类 snake_case 变体），即判定为「把敏感值打进日志」→ FAIL，打印 file:line。

为什么要这道门禁
----------------
日志会进控制台、崩溃转储、用户可提交的 issue 附件。配对码、PAKE proof、PSK、口令、令牌
一旦出现在日志里，等于把认证材料写进了「用户可见的通道」——这类泄漏不会让测试变红，
只会在发布后变成安全事故，所以必须用门禁在 CI 阶段拦。

实现细节
--------
* 注释与字符串内容用 `dupcheck.strip_noise` 抹成空格（行号不变）：注释里提到 `token` 不算违规，
  但 `printf("psk=%s", psk)` 的参数 `psk` 仍会被看见；
* 「同一语句」按跨行合并判定：行尾是 `<<` / `,` / `(` / `+` / `\\` 或括号未闭合时继续拼下一行；
* 排除规则刻意收窄（`tools/ci/rules.toml [secret].exclude_globs`）：只排除故意违规的夹具目录
  与 README；`secret_leak_check.py` 自身是 `.py`，不在扫描后缀内。

用法：
    python tools/ci/secret_leak_check.py             # 人读 PASS/FAIL
    python tools/ci/secret_leak_check.py --json      # 机读（runall.py 消费）
    python tools/ci/secret_leak_check.py --selftest  # 夹具命中 + 干净样本不误报
"""

from __future__ import annotations

import fnmatch
import re
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

import dupcheck  # 复用「注释/字符串抹白、行号不变」的实现，避免第二套口径
import gatelib  # noqa: E402
from gatelib import load_rules  # noqa: E402

FIXTURE_DIR = Path("tests/fixtures/violations")
FIXTURE_NAME = "secret_in_log.cpp"

DEFAULT_SUFFIXES = (".cpp", ".hpp", ".go", ".dart")
DEFAULT_KEYWORDS = ("pairing", "proof", "psk", "password", "token", "secret", "pin")
DEFAULT_SCAN_ROOTS = ("native", "apps", "server", "protocol", "tests")

# 日志调用形态（大小写不敏感：LOG / Log / log、Print / printf、OutputDebugString …）
LOG_CALL_RE = re.compile(
    r"\b(?:log|print|printf)\w*\s*\("
    r"|\bfmt\.print\w*"
    r"|\bstd::(?:cout|cerr)\b"
    r"|\boutputdebugstring\w*",
    re.IGNORECASE,
)


@dataclass(frozen=True)
class Leak:
    """一处日志泄漏。"""

    path: str
    line: int
    detail: str


@dataclass
class Report:
    """一次扫描结果。"""

    files: int = 0
    leaks: list[Leak] = field(default_factory=list)


def sensitive_re(keywords: tuple[str, ...]) -> re.Pattern[str]:
    """敏感标识符：词根 + 可选 snake_case 后缀（token / token_value / pairing_code …）。"""
    parts = sorted((re.escape(item) for item in keywords if item), key=len, reverse=True)
    return re.compile(
        rf"(?<![A-Za-z0-9_])(?:{'|'.join(parts)})(?:_[A-Za-z0-9]+)*(?![A-Za-z0-9_])",
        re.IGNORECASE,
    )


def _continues(text: str) -> bool:
    """判断这条语句是否还没结束（跨行 << 链 / printf 参数列表）。"""
    stripped = text.rstrip()
    if not stripped:
        return False
    if stripped.endswith(("<<", "+", ",", "(", "\\")):
        return True
    return stripped.count("(") > stripped.count(")")


def logical_lines(text: str) -> list[tuple[int, str]]:
    """把跨行语句合并成 [(起始行号, 语句文本)]，行号取语句首行。"""
    merged: list[tuple[int, str]] = []
    buffer: list[str] = []
    start = 0
    for number, line in enumerate(text.splitlines(), start=1):
        if not buffer:
            start = number
        buffer.append(line)
        if not _continues("\n".join(buffer)):
            merged.append((start, "\n".join(buffer)))
            buffer = []
    if buffer:
        merged.append((start, "\n".join(buffer)))
    return merged


def _is_definition(statement: str) -> bool:
    """函数定义头（`void LogProof(const std::string& proof) {`）不是日志调用，跳过。

    否则「函数名里带 Log、参数名叫 proof」的定义行会被误判成「把 proof 打进日志」。
    """
    stripped = statement.strip()
    return stripped.endswith("{") and ";" not in stripped and "(" in stripped


def _excluded(relative: str, name: str, patterns: list[str]) -> bool:
    return any(fnmatch.fnmatch(relative, pattern) or fnmatch.fnmatch(name, pattern) for pattern in patterns)


def collect_files(root: Path, rules: dict) -> list[Path]:
    """按 [secret] 配置收集参与扫描的源文件。"""
    config = rules.get("secret", {})
    suffixes = tuple(config.get("source_suffixes", DEFAULT_SUFFIXES))
    patterns = list(config.get("exclude_globs", []))
    files: list[Path] = []
    for scan_root in config.get("scan_roots", DEFAULT_SCAN_ROOTS):
        base = root / scan_root
        if not base.is_dir():
            continue
        for candidate in sorted(base.rglob("*")):
            if not candidate.is_file() or candidate.suffix.lower() not in suffixes:
                continue
            if candidate.name == Path(__file__).name:
                continue
            relative = candidate.relative_to(root).as_posix()
            if _excluded(relative, candidate.name, patterns):
                continue
            files.append(candidate)
    return files


def scan(root: Path, rules: dict, files: list[Path] | None = None) -> Report:
    """扫描给定文件（或整个仓库），返回报告。"""
    config = rules.get("secret", {})
    keywords = tuple(config.get("keywords", DEFAULT_KEYWORDS))
    matcher = sensitive_re(keywords)
    targets = files if files is not None else collect_files(root, rules)
    report = Report()
    for path in targets:
        text = path.read_text(encoding="utf-8", errors="replace")
        cleaned = dupcheck.strip_noise(text, path.suffix.lower())
        report.files += 1
        try:
            relative = path.resolve().relative_to(root.resolve()).as_posix()
        except ValueError:  # 传入仓库外文件（自测干净样本）时退化为文件名
            relative = path.name
        for line_number, statement in logical_lines(cleaned):
            if not LOG_CALL_RE.search(statement) or _is_definition(statement):
                continue
            hit = matcher.search(statement)
            if hit is None:
                continue
            snippet = " ".join(statement.split())[:120]
            report.leaks.append(
                Leak(
                    path=relative,
                    line=line_number,
                    detail=f"日志语句出现敏感标识符 {hit.group(0)!r}：{snippet}",
                )
            )
    return report


def _selftest(root: Path, rules: dict) -> tuple[list[dict], list[str], bool]:
    """夹具必须命中；干净样本必须不被误报。"""
    notes: list[str] = []
    fixture = root / FIXTURE_DIR / FIXTURE_NAME
    if not fixture.is_file():
        return [], [f"夹具 {FIXTURE_DIR.as_posix()}/{FIXTURE_NAME} 缺失"], False
    report = scan(root, rules, [fixture])
    if not report.leaks:
        return [], [f"{FIXTURE_NAME} 未被检出（门禁失效）"], False
    first = report.leaks[0]
    detected = [
        {
            "fixture": FIXTURE_NAME,
            "detail": f"{len(report.leaks)} 处泄漏，首条第 {first.line} 行 {first.detail}",
        }
    ]

    with tempfile.TemporaryDirectory(prefix="nycdesk-secret-") as tmp:
        clean = Path(tmp) / "clean_sample.cpp"
        clean.write_text(
            "void Clean(int frame_id, const char* device_id) {\n"
            '  LOG(DEBUG) << "frame " << frame_id;\n'
            '  printf("device=%s\\n", device_id);\n'
            "}\n",
            encoding="utf-8",
        )
        clean_report = scan(root, rules, [clean])
    if clean_report.leaks:
        notes.append(f"干净样本被误报：{clean_report.leaks[0].detail}")
        return detected, notes, False
    notes.append("干净样本（日志只打 frame_id / device_id）PASS")
    return detected, notes, True


def main(argv: list[str]) -> int:
    args = gatelib.build_parser("secret_leak_check.py", "日志泄漏探测（敏感标识符不得进日志）").parse_args(argv)
    root = Path(args.root).resolve()
    rules = load_rules(root)

    if args.selftest:
        detected, notes, ok = _selftest(root, rules)
        code = gatelib.emit_selftest("secret", detected, 1, args.json, notes)
        return code if ok else 1

    report = scan(root, rules)
    passed = not report.leaks
    payload = {
        "gate": "secret",
        "status": "pass" if passed else "fail",
        "files": report.files,
        "leaks": len(report.leaks),
        "violations": [
            {"path": leak.path, "line": leak.line, "detail": leak.detail} for leak in report.leaks
        ],
    }
    lines = [f"{'PASS' if passed else 'FAIL'} secret files={report.files} leaks={len(report.leaks)}"]
    lines += [f"  {leak.path}:{leak.line} {leak.detail}" for leak in report.leaks]
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
