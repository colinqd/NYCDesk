#!/usr/bin/env python3
"""status_probe：读 DOC/STATUS.md 里的数字，逐个到它声称的证据里 grep，报三态。

为什么需要它（CREW 2026-12-03 断言纪律第 4 条）：STATUS.md 号称「每个数字必须有
当轮证据」，但「数字必须能对上证据」以前没人机械地查过——的的确确出现过
STATUS 写了 `0.9961 / 47 ms / 1.00 颗 IDR / 8/8` 而全仓根本没有 bench 产物的
例子（DOC/plan/review-quality-trust.md §264 就是这么发现的）。这道探针把
「每个数字都得能在证据文件里 grep 到」从一句口号变成一条可执行的检查。

输出三态（只报告，不改 STATUS、不改证据）：
  ok       数字能在该行声称的证据文件里 grep 到（字面或等价写法）；
  无证据   该行解析不出任何存在的证据文件，或证据全是源码/脚本（不是测量产物）；
  数字不符  证据文件存在、且包含同一指标的邻近关键词，但没有这个数字——
           这通常是「证据是旧的一轮，STATUS 里的数字是新的」。
退出码：有「数字不符」则 1（这种必须处理），否则 0（无证据是待补，不是冲突）。

本探针刻意不做的事：不猜测数字「应该」是多少；不把代码文件里的同名数字当成
证据（源码里的常量不是测量）；不跑任何 bench 去补证据——补证据是批次 4 的活。

用法：
    python tools/ci/status_probe.py             # 人读报告
    python tools/ci/status_probe.py --json      # 机读
    python tools/ci/status_probe.py --row 视口   # 只看含关键词的行
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path

import gatelib

STATUS_REL = Path("DOC/STATUS.md")
# 一个行的证据候选最多读这么多文件，防止超长行把探针拖慢。
MAX_CANDIDATES = 12
# 测量产物的形态：出 evidence 报告、或挂在 reports/ 下。源码与脚本不算。
EVIDENCE_SUFFIXES = {".out", ".log", ".json", ".tsv", ".txt", ".md", ".csv"}

# 数字的三类形态：
#   fraction : 9/9、61/61、8/8（token 化「N/M 通过」这类汇总口径）
#   decimal  : 0.9961、1.42%、0.6974（测量值 / 占比）
#   unit     : 47 ms、1.00 颗、8.32 MB/s、15000 行（带量纲的计数）
# 再补三个上下文形态：通过 / 跳过 对（flutter 的口径）、余量 / cap（dup 口径）。
_RE_FRACTION = re.compile(r"(?<![\w./])(\d{1,4})\s*/\s*(\d{1,4})(?![\w./])")
_RE_DECIMAL = re.compile(r"(?<![\w./])(\d+\.\d+)\b")
_RE_UNIT = re.compile(r"\b(\d+(?:\.\d+)?)\s*(ms|MB/s|MiB|fps|dB|%|颗|条|项|行|方块|字节|ms\b|s\b)")
_RE_THROUGH = re.compile(r"(\d{1,4})\s*通过")
_RE_SKIP = re.compile(r"(\d{1,4})\s*跳过")
_RE_IPV4 = re.compile(r"\b\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b")
_RE_HEADROOM = re.compile(r"余量\s*(\d{1,6})")
_RE_CAP = re.compile(r"\bcap\s*(\d{4,6})\b")

# 这些数字不是「测量结果」，验了只会制造噪音：
_LINK_TARGET = re.compile(r"\[[^\]]*\]\(([^)]+)\)")
_EVIDENCE_PATH = re.compile(r"(?:reports/evidence|reports|docs)/[A-Za-z0-9_\-./]+\.[A-Za-z0-9]{2,4}")
_LINE_REF = re.compile(r"[A-Za-z_.]+\.(?:py|cpp|hpp|toml|json|md|sh|kt|dart|go|txt)?:\d+")
_HEX = re.compile(r"\b0x[0-9A-Fa-f]+\b")
_DATE = re.compile(r"\b\d{4}-\d{2}-\d{2}\b")
_SCHEMA_REF = re.compile(r"schema_rev\s*[=＝]?\s*\d+|版本?号?\s*[=＝]\s*\d+|id\s*[=＝]\s*\d+|\bid\s+\d+")


def _strip_noise_spans(text: str) -> list[tuple[int, int]]:
    """这些区间里的数字不当待验数字：链接目标、日期、行号引用、hex、schema/id。"""
    spans: list[tuple[int, int]] = []
    for pattern in (_LINK_TARGET, _DATE, _LINE_REF, _HEX, _SCHEMA_REF, _RE_THROUGH, _RE_SKIP, _RE_IPV4):
        spans.extend((m.start(), m.end()) for m in pattern.finditer(text))
    return spans


def _covered(spans: list[tuple[int, int]], start: int, end: int) -> bool:
    return any(s <= start and end <= e for s, e in spans)


def _collect_numbers(text: str, line_no: int, row_label: str) -> list[dict]:
    """从一行文本抽待验证的数字，去重（同一行同一个数字只查一次）。"""
    spans = _strip_noise_spans(text)
    found: dict[str, dict] = {}

    def add(literal: str, kind: str, display: str) -> None:
        if literal in ("0", "1", "2", "3") and kind == "plain":  # 占位符级别的小整数噪音太大，不验
            return
        item = found.setdefault(literal, {"literal": literal, "kind": kind, "display": display, "line": line_no})
        item.setdefault("contexts", []).append(display)

    for match in _RE_FRACTION.finditer(text):
        if _covered(spans, *match.span()):
            continue
        add(f"{match.group(1)}/{match.group(2)}", "fraction", match.group(0))
    for match in _RE_DECIMAL.finditer(text):
        if _covered(spans, *match.span()):
            continue
        after = text[match.end() : match.end() + 1]
        if after == "-":  # 1.2-legacy 这类版本段，不是测量值
            continue
        add(match.group(1), "decimal", match.group(0))
    for match in _RE_UNIT.finditer(text):
        if _covered(spans, *match.span()):
            continue
        add(f"{match.group(1)} {match.group(2)}", "unit", match.group(0))
    for match in _RE_THROUGH.finditer(text):
        if _covered(spans, *match.span()):
            continue
        add(f"{match.group(1)} 通过", "unit", match.group(0))
    for match in _RE_SKIP.finditer(text):
        if _covered(spans, *match.span()):
            continue
        add(f"{match.group(1)} 跳过", "unit", match.group(0))
    for match in _RE_HEADROOM.finditer(text):
        if _covered(spans, *match.span()):
            continue
        add(f"余量 {match.group(1)}", "unit", match.group(0))
    for match in _RE_CAP.finditer(text):
        if _covered(spans, *match.span()):
            continue
        add(f"cap {match.group(1)}", "unit", match.group(0))

    rows = []
    for item in found.values():
        rows.append(
            {
                "line": line_no,
                "row": row_label,
                "literal": item["literal"],
                "kind": item["kind"],
                "display": item["display"],
            }
        )
    return rows


def _resolve_targets(line_text: str, doc_dir: Path, root: Path) -> tuple[list[Path], list[Path]]:
    """一行里声称的证据：markdown 链接目标 + 正文提到的 reports/docs 路径。

    返回 (候选文件列表, 其中看起来像测量产物的子集)。
    """
    raw_targets: list[str] = []
    for target in _LINK_TARGET.findall(line_text):
        raw_targets.append(target.split("#", 1)[0])
    raw_targets.extend(_EVIDENCE_PATH.findall(line_text))

    candidates: list[Path] = []
    for target in raw_targets:
        candidate = (doc_dir / target).resolve()
        try:
            candidate.relative_to(root)
        except ValueError:
            continue
        if candidate.is_file() and candidate not in candidates:
            candidates.append(candidate)
    evidence_like = [
        item
        for item in candidates
        if item.suffix.lower() in EVIDENCE_SUFFIXES and "reports" in item.parts
    ]
    return candidates[:MAX_CANDIDATES], evidence_like[:MAX_CANDIDATES]


def _number_variants(literal: str, kind: str) -> list[str]:
    """grep 时接受的等价写法：47 ms / 47ms、9/9 / 9 / 9、548 通过。"""
    if kind == "fraction":
        left, right = literal.split("/", 1)
        return [f"{left}/{right}", f"{left} / {right}"]
    if kind == "unit" or kind == "decimal":
        if " " in literal:
            value, unit = literal.split(" ", 1)
            return [f"{value} {unit}", f"{value}{unit}"]
        return [literal]
    return [literal]


def _contains(text: str, needle: str) -> bool:
    return needle in text


def _metric_keys(cell_text: str) -> list[str]:
    """数字附近的指标关键词（用于「证据在但数字对不上」的判定），两三个词就够。"""
    words = re.findall(r"[\w\u4e00-\u9fff]{2,}", cell_text)
    keywords = ("SSIM", "p95", "IDR", "命中", "余量", "cap", "通过", "跳过", "泄露", "违规", "复用")
    return [w for w in words if w in keywords]


def probe(root: Path) -> dict:
    doc = root / STATUS_REL
    text = doc.read_text(encoding="utf-8")
    lines = text.splitlines()
    doc_dir = doc.parent

    findings: list[dict] = []
    rows_scanned = 0
    for line_no, line_text in enumerate(lines, start=1):
        cells = [cell.strip() for cell in line_text.split("|")]
        if len(cells) < 3 or not line_text.lstrip().startswith("|"):
            continue
        row_label = (cells[1] if len(cells) > 1 else "")[:40]
        numbers = _collect_numbers(line_text, line_no, row_label)
        if not numbers:
            continue
        rows_scanned += 1
        candidates, evidence_like = _resolve_targets(line_text, doc_dir, root)
        existing_texts: list[tuple[Path, str]] = []
        for candidate in (candidates + evidence_like):
            if candidate in [p for p, _ in existing_texts]:
                continue
            try:
                existing_texts.append((candidate, candidate.read_text(encoding="utf-8", errors="replace")))
            except OSError:
                continue

        for item in numbers:
            variants = _number_variants(item["literal"], item["kind"])
            hit = next(
                (
                    str(candidate.relative_to(root))
                    for candidate, content in existing_texts
                    if any(_contains(content, variant) for variant in variants)
                ),
                None,
            )
            if hit:
                findings.append({**item, "verdict": "ok", "evidence": hit})
                continue
            if evidence_like:
                keywords = list(dict.fromkeys(_metric_keys(line_text)))
                with_metric = [
                    str(candidate.relative_to(root))
                    for candidate in evidence_like
                    if keywords
                    and any(
                        _contains(content, keyword)
                        for keyword in keywords
                        for stored, content in existing_texts
                        if stored == candidate
                    )
                ]
                if with_metric:
                    findings.append(
                        {
                            **item,
                            "verdict": "数字不符",
                            "evidence": (
                                f"{with_metric[0]}（有该指标 {'/'.join(keywords)}，无此数字）"
                            ),
                        }
                    )
                    continue
            note = "该行没有链到任何存在的 evidence 文件" if not evidence_like else "链到的证据里没有这个数字"
            findings.append({**item, "verdict": "无证据", "evidence": note})

    summary = {
        "gate": "status_probe",
        "status_file": STATUS_REL.as_posix(),
        "rows_scanned": rows_scanned,
        "total": len(findings),
        "counts": {
            "ok": sum(1 for f in findings if f["verdict"] == "ok"),
            "no_evidence": sum(1 for f in findings if f["verdict"] == "无证据"),
            "mismatch": sum(1 for f in findings if f["verdict"] == "数字不符"),
        },
        "findings": findings,
    }
    return summary


def render(summary: dict) -> list[str]:
    counts = summary["counts"]
    lines = [
        f"status_probe {summary['status_file']}：{summary['rows_scanned']} 行 / {summary['total']} 个数字 "
        f"→ ok {counts['ok']}、无证据 {counts['no_evidence']}、数字不符 {counts['mismatch']}",
        "  （无证据 = 待补证据，不是冲突；数字不符 = 证据与 STATUS 抄不上，需处理）",
    ]
    for item in summary["findings"]:
        if item["verdict"] == "ok":
            continue
        lines.append(
            f"  L{item['line']:>4} {item['verdict']:<4} {item['display']:<20} {item['evidence']}（{item['row']}）"
        )
    ok_preview = [
        f"L{item['line']} {item['display']} → {item['evidence']}"
        for item in summary["findings"]
        if item["verdict"] == "ok"
    ]
    lines.append(f"  ok 明细（前 {min(20, len(ok_preview))} 条）：")
    lines.extend(f"    {text}" for text in ok_preview[:20])
    return lines


def main(argv: list[str]) -> int:
    parser = gatelib.build_parser("status_probe.py", "DOC/STATUS.md 数字 ↔ 证据对探（只报告，不改动）")
    parser.add_argument("--row", default="", help="只输出包含该关键词的行的明细（ ok 明细同样过滤）")
    args = parser.parse_args(argv)
    root = Path(args.root).resolve()
    summary = probe(root)
    if args.row:
        needle = args.row
        summary["findings"] = [
            item for item in summary["findings"] if needle in item["row"] or needle in item["display"]
        ]
    if args.json:
        print(json.dumps(summary, ensure_ascii=False))
        mismatch = summary["counts"]["mismatch"]
        return 1 if mismatch else 0
    for line in render(summary):
        print(line)
    return 1 if summary["counts"]["mismatch"] else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
