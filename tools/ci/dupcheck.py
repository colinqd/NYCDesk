#!/usr/bin/env python3
"""门禁 1/4：token 级复制检测（纯 stdlib 替代 jscpd / PMD-CPD）。

判据（评审结论 §3.5）：重复 token 体积 / 总体积 > 3% -> 失败。

算法：
  1. 词法化前先「去噪」：注释与字符串内容用空格抹掉（保留换行），这样
     «注释抄一遍» 和 «字符串常量雷同» 都不算复制，只有真实代码结构才计入；
  2. 正则词法化出 token 流（标识符 / 数字 / 单字符符号），按行记录位置；
  3. 滑动窗口 N=40 token 哈希；同一哈希出现在 >=2 个文件即视为重复块
     —— 不设「出现次数上限」：出现越多说明越是复制，跳过它等于对大规摸粘贴更宽容，
     而那正是 2026-11-26 复核里 dup 的唯一假阴性来源；
  4. 重复 token 体积 = 各文件中被任一重复窗口覆盖的 token 位置数（两侧都计）。
     这个口径对「两份文件几乎一样」给出接近 100% 的比例，对正常代码给出 0。

排除规则见 rules.toml：生成物（协议只有一份源，生成物重复不算抄）、违规夹具（故意重复）。

用法：
    python tools/ci/dupcheck.py                      # 人读报告（PASS/FAIL + 前 N 块）
    python tools/ci/dupcheck.py --json               # 机读（runall.py 消费）
    python tools/ci/dupcheck.py --selftest [--json]  # 对 tests/fixtures/violations 断言必须命中
"""

from __future__ import annotations

import fnmatch
import re
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

import gatelib  # noqa: E402
from gatelib import load_rules  # noqa: E402

FIXTURE_DIR = Path("tests/fixtures/violations")
TOKEN_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*|[0-9]+|\S")
TRIPLE_QUOTE_SUFFIXES = frozenset({".py", ".dart", ".kt"})


@dataclass(frozen=True)


class Match:
    """一个重复块（file_a:line_a <-> file_b:line_b，共 tokens 个 token）。"""

    file_a: str
    line_a: int
    file_b: str
    line_b: int
    tokens: int


@dataclass


class Report:
    """一次扫描的结果。"""

    files: int = 0
    total_tokens: int = 0
    dup_tokens: int = 0
    ratio: float = 0.0
    matches: list[Match] = field(default_factory=list)
    files_with_dup: set[str] = field(default_factory=set)


def strip_noise(text: str, suffix: str) -> str:
    """把注释与字符串内容抹成空格（保留换行，行号不变）。"""
    out: list[str] = []
    index = 0
    size = len(text)
    hash_comment = suffix in (".py", ".sh")
    while index < size:
        char = text[index]
        nxt = text[index + 1] if index + 1 < size else ""
        if hash_comment and char == "#":
            while index < size and text[index] != "\n":
                out.append(" ")
                index += 1
            continue
        if char == "/" and nxt == "/":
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
        if char in "\"'":
            triple = text[index : index + 3]
            delimiter = triple if (triple in ('"""', "'''") and suffix in TRIPLE_QUOTE_SUFFIXES) else char
            out.append(" " * len(delimiter))
            index += len(delimiter)
            while index < size:
                if text[index] == "\\" and index + 1 < size:
                    out.append("  ")
                    index += 2
                    continue
                if text.startswith(delimiter, index):
                    out.append(" " * len(delimiter))
                    index += len(delimiter)
                    break
                out.append("\n" if text[index] == "\n" else " ")
                index += 1
            continue
        if char == "`" and suffix == ".go":
            out.append(" ")
            index += 1
            while index < size:
                if text[index] == "`":
                    out.append(" ")
                    index += 1
                    break
                out.append("\n" if text[index] == "\n" else " ")
                index += 1
            continue
        out.append(char)
        index += 1
    return "".join(out)


def tokenize(cleaned: str) -> list[tuple[int, str]]:
    """正则词法化，返回 [(行号, token)]。"""
    tokens: list[tuple[int, str]] = []
    line = 1
    cursor = 0
    for match in TOKEN_RE.finditer(cleaned):
        line += cleaned.count("\n", cursor, match.start())
        cursor = match.start()
        tokens.append((line, match.group(0)))
    return tokens


def read_tokens(path: Path) -> list[tuple[int, str]]:
    """读取文件并返回 token 流（编码问题按替换处理，不因单文件失败中断门禁）。"""
    text = path.read_text(encoding="utf-8", errors="replace")
    return tokenize(strip_noise(text, path.suffix.lower()))


def _is_excluded(relative: str, patterns: list[str]) -> bool:
    return any(fnmatch.fnmatch(relative, pattern) or fnmatch.fnmatch(Path(relative).name, pattern) for pattern in patterns)


def collect_sources(root: Path, rules: dict, include_tooling: bool = False) -> list[Path]:
    """按规则收集参与检测的源文件（include_tooling 时额外纳入 .py/.sh）。"""
    config = rules.get("dup", {})
    suffixes = set(config.get("source_suffixes", []))
    if include_tooling:
        suffixes |= set(config.get("tooling_suffixes", []))
    patterns = list(config.get("exclude_globs", []))
    files: list[Path] = []
    for scan_root in config.get("scan_roots", []):
        base = root / scan_root
        if not base.is_dir():
            continue
        for candidate in sorted(base.rglob("*")):
            if not candidate.is_file():
                continue
            if candidate.suffix.lower() not in suffixes:
                continue
            relative = candidate.relative_to(root).as_posix()
            if _is_excluded(relative, patterns):
                continue
            files.append(candidate)
    return files


def _cluster(starts: list[tuple[int, int]]) -> list[tuple[int, int, int]]:
    """把相邻窗口起点合并成连续块：[(start_a, start_b, window_count)]。"""
    clusters: list[list[int]] = []
    for start_a, start_b in sorted(set(starts)):
        if clusters and start_a == clusters[-1][0] + clusters[-1][2] and start_b == clusters[-1][1] + clusters[-1][2]:
            clusters[-1][2] += 1
        else:
            clusters.append([start_a, start_b, 1])
    return [(item[0], item[1], item[2]) for item in clusters]


def analyse(tokens_by_file: dict[str, list[tuple[int, str]]], window: int, max_blocks: int) -> Report:
    """核心算法：窗口哈希 -> 重复块 -> 比例。"""
    report = Report(files=len(tokens_by_file))
    report.total_tokens = sum(len(tokens) for tokens in tokens_by_file.values())
    if window <= 0 or report.total_tokens == 0:
        return report

    index: dict[tuple[str, ...], list[tuple[str, int]]] = {}
    for path, tokens in tokens_by_file.items():
        if len(tokens) < window:
            continue
        keywords = [token for _, token in tokens]
        for start in range(len(tokens) - window + 1):
            key = tuple(keywords[start : start + window])
            index.setdefault(key, []).append((path, start))

    covered: dict[str, set[int]] = {path: set() for path in tokens_by_file}
    pair_starts: dict[tuple[str, str], list[tuple[int, int]]] = {}
    for occurrences in index.values():
        paths = {path for path, _ in occurrences}
        if len(paths) < 2:
            continue
        # 这里不放「出现次数超过 N 就跳过」的上限：同一个窗口出现得越多，越是复制，
        # 越该计入重复体积。早先的 `len(occurrences) > 64: continue` 正好把「65 份
        # 逐字节相同的文件」整段排除在统计之外，重复 token 不动、比值反降 —— 门禁于是
        # 对「大规模粘贴」比对「两份文件抄一遍」更宽容（P0-9 的第一处假阴性）。
        first_start: dict[str, int] = {}
        for path, start in occurrences:
            covered[path].update(range(start, start + window))
            first_start.setdefault(path, start)
        names = sorted(first_start)
        for left in range(len(names)):
            for right in range(left + 1, len(names)):
                pair = (names[left], names[right])
                pair_starts.setdefault(pair, []).append((first_start[names[left]], first_start[names[right]]))

    matches: list[Match] = []
    for (file_a, file_b), starts in pair_starts.items():
        for start_a, start_b, windows in _cluster(starts):
            tokens = tokens_by_file[file_a]
            line_a = tokens[start_a][0] if start_a < len(tokens) else 0
            tokens_b = tokens_by_file[file_b]
            line_b = tokens_b[start_b][0] if start_b < len(tokens_b) else 0
            matches.append(
                Match(
                    file_a=file_a,
                    line_a=line_a,
                    file_b=file_b,
                    line_b=line_b,
                    tokens=windows + window - 1,
                )
            )
            report.files_with_dup.update({file_a, file_b})

    matches.sort(key=lambda item: (-item.tokens, item.file_a, item.line_a, item.file_b, item.line_b))
    report.matches = matches[:max_blocks]
    report.dup_tokens = sum(len(positions) for positions in covered.values())
    report.ratio = report.dup_tokens / report.total_tokens if report.total_tokens else 0.0
    return report


def scan(root: Path, rules: dict, files: list[Path] | None = None, include_tooling: bool = False) -> Report:
    """扫描仓库（或给定文件列表），返回 Report。"""
    config = rules.get("dup", {})
    window = int(config.get("window_tokens", 40))
    min_tokens = int(config.get("min_tokens_per_file", 120))
    max_blocks = int(config.get("max_blocks", 10))
    targets = files if files is not None else collect_sources(root, rules, include_tooling)
    tokens_by_file: dict[str, list[tuple[int, str]]] = {}
    for path in targets:
        tokens = read_tokens(path)
        if len(tokens) < min_tokens:
            continue
        try:
            relative = path.resolve().relative_to(root.resolve()).as_posix()
        except ValueError:  # pragma: no cover - 传入仓库外文件时退化为文件名
            relative = path.name
        tokens_by_file[relative] = tokens
    return analyse(tokens_by_file, window, max_blocks)


def _selftest(root: Path, rules: dict) -> tuple[list[dict], bool]:
    """断言违规夹具被检出：返回 (detected 列表, 是否全部命中)。"""
    fixtures = sorted((root / FIXTURE_DIR).glob("dup_block_*.cpp"))
    if len(fixtures) < 2:
        return [], False
    report = scan(root, rules, fixtures)
    detected: list[dict] = []
    for fixture in fixtures:
        name = fixture.name
        if name not in scan_name_set(report):
            continue
        detail = "未出现在重复块中"
        for match in report.matches:
            if match.file_a.endswith(name) or match.file_b.endswith(name):
                counterpart = match.file_b if match.file_a.endswith(name) else match.file_a
                line = match.line_a if match.file_a.endswith(name) else match.line_b
                detail = f"与 {Path(counterpart).name} 重复 {match.tokens} token（本文件第 {line} 行起）"
                break
        detected.append({"fixture": name, "detail": detail})
    detected.extend(_selftest_massive_copy(root, rules))
    return detected, len(detected) > len(fixtures)


def _selftest_massive_copy(root: Path, rules: dict) -> list[dict]:
    """65 份逐字节相同的文件必须计入重复体积（P0-9 的第一处假阴性）。

    原来 `len(occurrences) > 64: continue` 会让「出现次数越多」的窗口整段跳过：
    65 份完全相同的大文件（纯复制 1 万 token）反而判 PASS。出现越多越该判红，
    所以这里直接断言这条路径复燃即自测失败。

    为什么用临时目录生成而不是入库 65 个夹具文件：要覆盖的是「同一窗口被大量重复」
    这条分支，入库 65 份会把仓库撑大，临时文件对同一条分支的证明力完全一样。
    """
    body = "\n".join(f"int sample_value_{index} = {index};" for index in range(90))
    with tempfile.TemporaryDirectory(prefix="nycdesk-dup-copy-") as tmp:
        base = Path(tmp)
        copies = []
        for index in range(65):
            candidate = base / f"copy_{index:02d}.cpp"
            candidate.write_text(body + "\n", encoding="utf-8")
            copies.append(candidate)
        report = scan(root, rules, sorted(copies))
    if report.dup_tokens <= 0:
        return []
    return [
        {
            "fixture": "massive_copy_65x.cpp",
            "detail": f"65 份逐字节相同的文件 → dup_tokens={report.dup_tokens}（旧实现因出现次数上限记 0）",
        }
    ]


def scan_name_set(report: Report) -> set[str]:
    """把 files_with_dup 里的相对路径归一成文件名集合（夹具目录是扁平结构）。"""
    return {Path(path).name for path in report.files_with_dup}


def main(argv: list[str]) -> int:
    parser = gatelib.build_parser("dupcheck.py", "token 级复制检测（阈值见 rules.toml [dup].ratio_max）")
    parser.add_argument(
        "--include-tooling",
        action="store_true",
        help="额外扫描 Python/shell 工具链（诊断用，不属于 A5 的 3%% 门禁口径）",
    )
    args = parser.parse_args(argv)
    root = Path(args.root).resolve()
    rules = load_rules(root)
    config = rules.get("dup", {})
    threshold = float(config.get("ratio_max", 0.03))
    abs_max = int(config.get("abs_max_tokens", 0))  # 0 = 未配置（向后兼容），不参与判定

    if args.selftest:
        detected, ok = _selftest(root, rules)
        return gatelib.emit_selftest("dup", detected, len(detected) if ok else len(detected) + 1, args.json)

    report = scan(root, rules, include_tooling=args.include_tooling)
    # 双判据：比值 + 绝对 token 上限。比值管"占比"，绝对上限管"分母膨胀稀释"。
    # 任一不满足即失败；分母增长不得成为通过理由。
    abs_ok = abs_max == 0 or report.dup_tokens <= abs_max
    passed = report.ratio <= threshold and abs_ok
    payload = {
        "gate": "dup",
        "status": "pass" if passed else "fail",
        "ratio": round(report.ratio, 6),
        "threshold": threshold,
        "abs_max_tokens": abs_max,
        "abs_headroom": (abs_max - report.dup_tokens) if abs_max else None,
        "files": report.files,
        "tooling": bool(args.include_tooling),
        "total_tokens": report.total_tokens,
        "dup_tokens": report.dup_tokens,
        "matches": [
            {"a": f"{m.file_a}:{m.line_a}", "b": f"{m.file_b}:{m.line_b}", "tokens": m.tokens}
            for m in report.matches
        ],
    }
    lines = [
        f"{'PASS' if passed else 'FAIL'} dup ratio={report.ratio:.4%} "
        f"(dup {report.dup_tokens}/{report.total_tokens} tokens, {report.files} files, threshold {threshold:.2%}, "
        f"abs {report.dup_tokens}/{abs_max}" + (f" headroom={abs_max - report.dup_tokens}" if abs_max else "") + ")"
    ]
    lines += [f"  {m.file_a}:{m.line_a} <-> {m.file_b}:{m.line_b} ({m.tokens} tokens)" for m in report.matches]
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
