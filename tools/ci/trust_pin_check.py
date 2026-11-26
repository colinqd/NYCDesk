#!/usr/bin/env python3
"""门禁 7/7：生产源码里不许出现硬编码的「可信身份」（pin / 内嵌 CA）。

研究
----
scan 三端**生产源码**，找两类东西：

  1. 64 位 hex 字面量（pin 的形式，与 `server/signaling/internal/secure.FingerprintSPKI` 同长）；
  2. 内嵌的 X.509 DER（PEM 头，或 `MII…` 开头的长 base64——`CA_DER_BASE64` 那种写法）；
  3. 被禁的常量名（`DEFAULT_PIN_HEX` / `CA_DER_BASE64` / …）：改名是最容易想到、也最容易
     在评审里浮过的一种绕过。

为什么要这道门禁
----------------
W1.5 把 pin 从源码搬进了签名 manifest（`docs/pin-manifest.md` §10）。搬完之后，
「源码里没有部署 pin」这条不变量**没有任何东西在守**：今天删干净了，三个月后有人为了
调一个现场的紧急问题，把一个 pin 写回常量里，测试全绿、代码评审也可能放过——
因为那段代码"看起来只是兜底"。而它一旦存在，pin 校验的意义就被绕开了：
攻击者不需要中间 CA 私钥，只需要让客户端走到那个常量。

与日志泄漏门禁同一个理由：**只在故障当天才失效的规则，必须在 CI 阶段拦住。**

实现细节
--------
* 扫描范围按端列白名单（`rules.toml [trustpin].scan_roots`），不是"整个仓库"：
  测试夹具、协议生成物本来就该有 pin 或长 hex。
* **开发专用文件按路径排除**（`dev_trust*.dart` / `devflags_dev*.go` / `**/src/debug/**`）：
  它们的存在是刻意的，三端都做到"生产不可达"（debug/release 源集、build tag、`kReleaseMode`）。
* **注释不参与判断，字符串参与**：注释里提到 pin 不是危险，能被执行到的常量才是。
  这一点与 `dupcheck.strip_noise`（连字符串内容一起抹）不同，所以这里自带一个只抹注释的
  扫描器——共享一份会得到"字符串里的 pin 全看不见"的假绿。
* `--selftest` 对 `tests/fixtures/violations/trustpin_*` 反向断言，并要求
  **开发专用文件不被误报**：排除规则错一次，门禁就会天天红，然后被人关掉。

用法：
    python tools/ci/trust_pin_check.py            # 人读 PASS/FAIL
    python tools/ci/trust_pin_check.py --json     # 机读（runall.py 消费）
    python tools/ci/trust_pin_check.py --selftest # 夹具反向断言 + 排除规则自检
"""

from __future__ import annotations

import fnmatch
import re
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

import gatelib
from gatelib import load_rules

FIXTURE_GLOB = "trustpin_*"

DEFAULT_SCAN_ROOTS = (
    "apps/android/app/src/main",
    "apps/android/app/src/release",
    "apps/desktop_ui/lib",
    "native",
    "server/signaling/internal",
    "server/signaling/cmd",
)
DEFAULT_SUFFIXES = (".kt", ".dart", ".go", ".cpp", ".hpp", ".h", ".cc")

# 开发专用文件名/目录：pin 常量只允许出现在这里（三端各自的"生产不可达"实现）。
DEFAULT_DEV_ALLOW = (
    "**/dev_trust*.dart",
    "**/devflags_dev*.go",
    "**/src/debug/**",
)

# 无论配不配都排掉的：生成物、构建产物、测试（测试夹具必须能写 pin）。
ALWAYS_EXCLUDE = (
    "**/*_gen.go",
    "**/*_gen.hpp",
    "**/*_gen.dart",
    "**/protocol/gen/**",
    "**/build/**",
    "**/tests/**",
    "**/test/**",
    "**/*_test.*",
)

PIN_LITERAL_RE = re.compile(r"(?<![0-9A-Fa-f])[0-9A-Fa-f]{64}(?![0-9A-Fa-f])")
PEM_RE = re.compile(r"-----BEGIN (?:TRUSTED )?CERTIFICATE-----")
# X.509 DER 的 base64 一定以 `MII` 开头（SEQUENCE + 长格式长度），而人们总是把它**按 64 字符
# 断行拼接**（`TlsPin.kt` 旧代码就是那样）。所以按"块"累积：从以 MII 开头的一块起，
# 连续若干块纯 base64 片段累计到 300 字符即判为内嵌证书。只看单行会漏掉这种最常见形态。
DER_BASE64_RE = re.compile(r"MII[A-Za-z0-9+/]{16,}={0,2}")
BASE64_CHUNK_RE = re.compile(r"""^[\s"'`+\\]*([A-Za-z0-9+/=]{16,})[\s"'`+\\]*$""")
DER_TOTAL_CHARS = 300
BANNED_IDENTIFIERS = ("DEFAULT_PIN_HEX", "CA_DER_BASE64", "BUILTIN_PIN_HEX", "kBundledPin")


@dataclass(frozen=True)
class Violation:
    """一处硬编码身份。"""

    path: str
    line: int
    detail: str


@dataclass
class Report:
    """一次扫描结果。"""

    files: int = 0
    violations: list[Violation] = field(default_factory=list)


def strip_comments(text: str, suffix: str) -> str:
    """抹掉注释、**保留字符串内容**，行号不变。

    为什么不用 dupcheck.strip_noise：它把字符串内容也抹成空格，于是
    `const val PIN = "c40867…"` 这种最典型的写法恰好被抹掉——门禁会天天绿。
    """
    out: list[str] = []
    index = 0
    size = len(text)
    hash_comments = suffix in (".py", ".sh")
    while index < size:
        char = text[index]
        nxt = text[index + 1] if index + 1 < size else ""
        if hash_comments and char == "#":
            while index < size and text[index] != "\n":
                out.append(" ")
                index += 1
            continue
        if (char == "/" and nxt == "/") or (char == "-" and text[index : index + 2] == "--" and hash_comments):
            while index < size and text[index] != "\n":
                out.append(" ")
                index += 1
            continue
        if char == "/" and nxt == "*":
            out.append("  ")
            index += 2
            while index < size and not (text[index] == "*" and index + 1 < size and text[index + 1] == "/"):
                out.append("\n" if text[index] == "\n" else " ")
                index += 1
            if index < size:
                out.append("  ")
                index += 2
            continue
        if char in "\"'`":
            delimiter = text[index : index + 3] if text[index : index + 3] in ('"""', "'''") else char
            out.append(delimiter)
            index += len(delimiter)
            while index < size:
                if text[index] == "\\" and index + 1 < size:
                    out.append(text[index : index + 2])
                    index += 2
                    continue
                if text.startswith(delimiter, index):
                    out.append(delimiter)
                    index += len(delimiter)
                    break
                if text[index] == "\n" and len(delimiter) == 1:
                    # 未闭合的单行字符串：按行结束处理，不把下一行当字符串。
                    out.append("\n")
                    index += 1
                    break
                out.append(text[index])
                index += 1
            continue
        out.append(char)
        index += 1
    return "".join(out)


def _collect(root: Path, rules: dict) -> list[Path]:
    """按白名单收集生产源文件。"""
    config = rules.get("trustpin", {})
    roots = tuple(config.get("scan_roots", DEFAULT_SCAN_ROOTS))
    suffixes = tuple(config.get("source_suffixes", DEFAULT_SUFFIXES))
    excludes = tuple(config.get("exclude_globs", ())) + ALWAYS_EXCLUDE
    dev_allow = tuple(config.get("dev_allow_globs", DEFAULT_DEV_ALLOW))

    targets: list[Path] = []
    for entry in roots:
        base = root / entry
        if base.is_file():
            candidates = [base]
        elif base.is_dir():
            candidates = [path for path in base.rglob("*") if path.is_file()]
        else:
            continue
        for path in candidates:
            if path.suffix.lower() not in suffixes:
                continue
            relative = path.relative_to(root).as_posix()
            if any(fnmatch.fnmatch(relative, pattern) for pattern in excludes):
                continue
            if any(fnmatch.fnmatch(relative, pattern) for pattern in dev_allow):
                continue
            targets.append(path)
    return sorted(set(targets))


def scan(root: Path, rules: dict, files: list[Path] | None = None) -> Report:
    """扫描给定文件（或全部生产源码），返回报告。"""
    targets = files if files is not None else _collect(root, rules)
    report = Report()
    for path in targets:
        report.files += 1
        text = path.read_text(encoding="utf-8", errors="replace")
        try:
            relative = path.resolve().relative_to(root.resolve()).as_posix()
        except ValueError:  # 仓库外文件（自测用的临时样本）：退化为文件名
            relative = path.name
        cleaned = strip_comments(text, path.suffix.lower())
        # 跨行累积的 base64 片段（见 DER_BASE64_RE 的说明）。
        run_start = 0
        run_chars = 0
        for number, line in enumerate(cleaned.splitlines(), start=1):
            banned = next((name for name in BANNED_IDENTIFIERS if name in line), None)
            if banned is not None:
                report.violations.append(
                    Violation(relative, number, f"出现被禁的信任值常量名 {banned}")
                )
                continue
            if PIN_LITERAL_RE.search(line) is not None:
                report.violations.append(
                    Violation(relative, number, "出现 64 位 hex 字面量（pin 的形态）")
                )
                continue
            if PEM_RE.search(line) is not None:
                report.violations.append(
                    Violation(relative, number, "内嵌了 X.509 证书（PEM 头）")
                )
                continue
            chunk = BASE64_CHUNK_RE.match(line)
            if chunk is None:
                run_start = 0
                run_chars = 0
                continue
            piece = chunk.group(1)
            if run_chars == 0:
                if not piece.startswith("MII") and DER_BASE64_RE.match(piece) is None:
                    continue
                run_start = number
            run_chars += len(piece)
            if run_chars >= DER_TOTAL_CHARS:
                report.violations.append(
                    Violation(relative, run_start, "内嵌了 X.509 证书（MII 开头的 base64 跨行拼接）")
                )
                run_start = 0
                run_chars = 0
    return report


def _selftest(root: Path, rules: dict) -> tuple[list[dict], list[str], bool]:
    """夹具必须命中；开发专用文件必须不被误报。"""
    fixtures = sorted(
        path
        for path in (root / "tests/fixtures/violations").glob(FIXTURE_GLOB)
        if path.is_file()
    )
    if not fixtures:
        return [], [f"夹具目录下没有 {FIXTURE_GLOB} 夹具"], False
    detected: list[dict] = []
    missing: list[str] = []
    for fixture in fixtures:
        report = scan(root, rules, [fixture])
        if not report.violations:
            missing.append(fixture.name)
            continue
        first = report.violations[0]
        detected.append(
            {
                "fixture": fixture.name,
                "detail": f"{len(report.violations)} 处，首条第 {first.line} 行 {first.detail}",
            }
        )
    notes = [f"{FIXTURE_GLOB} 夹具命中 {len(detected)}/{len(fixtures)}"]
    if missing:
        notes.append("未命中：" + "、".join(missing))

    # 排除规则自检：开发专用文件里的 pin 不该被报，注释里的 pin 也不该被报。
    with tempfile.TemporaryDirectory(prefix="nycdesk-trustpin-") as tmp:
        dev_dir = Path(tmp) / "app" / "src" / "debug" / "net"
        dev_dir.mkdir(parents=True)
        (dev_dir / "DevTrust.kt").write_text(
            "object DevTrust {\n"
            '    const val DEV_DOCUMENT = "{\\"pins\\":[\\"' + "a" * 64 + '\\"]}"\n'
            "}\n",
            encoding="utf-8",
        )
        commented = Path(tmp) / "src" / "main" / "Comment.kt"
        commented.parent.mkdir(parents=True)
        commented.write_text(
            "// 这里绝不能写回 " + "b" * 64 + " 这种开发 pin\n"
            "object Comment { const val NOTE = \"详见 docs/pin-manifest.md\" }\n",
            encoding="utf-8",
        )
        probe_rules = dict(rules)
        probe_config = dict(rules.get("trustpin", {}))
        probe_config["scan_roots"] = ["app", "src"]
        probe_rules["trustpin"] = probe_config
        probe = scan(Path(tmp), probe_rules)
    if probe.violations:
        notes.append("排除/注释处理失效（开发专用文件或注释被误报）：" + probe.violations[0].detail)
        return detected, notes, False
    notes.append("开发专用文件与注释里的 pin 未被误报 PASS")
    return detected, notes, not missing


def main(argv: list[str]) -> int:
    args = gatelib.build_parser(
        "trust_pin_check.py", "硬编码信任值探测（pin / 内嵌 CA 不得进生产源码）"
    ).parse_args(argv)
    root = Path(args.root).resolve()
    rules = load_rules(root)

    if args.selftest:
        detected, notes, ok = _selftest(root, rules)
        code = gatelib.emit_selftest(
            "trustpin", detected, len(detected) if ok else len(detected) + 1, args.json, notes
        )
        return code if ok else 1

    report = scan(root, rules)
    passed = not report.violations
    payload = {
        "gate": "trustpin",
        "status": "pass" if passed else "fail",
        "files": report.files,
        "violations": len(report.violations),
        "findings": [
            {"path": item.path, "line": item.line, "detail": item.detail}
            for item in report.violations
        ],
    }
    lines = [
        f"{'PASS' if passed else 'FAIL'} trustpin files={report.files} "
        f"violations={len(report.violations)}"
    ]
    lines += [f"  {item.path}:{item.line} {item.detail}" for item in report.violations]
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
