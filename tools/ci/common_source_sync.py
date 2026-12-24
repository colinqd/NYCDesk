#!/usr/bin/env python3
"""common 源清单对账：`native/common` 里编过的文件，`native/win_media` 必须表态。

为什么需要这道门（2026-11-29 的事故）：两份 `add_library(nycdesk_common STATIC ...)`
清单都是**手写**的，而只有 `native/common` 那份会被 MinGW 全量构建与 ctest 覆盖。
把 `ResolveTcpAddress` 搬进 `common/src/transport/net_bsd.cpp` 之后，win_media 那份没跟，
MinGW 46/46 全绿、门禁全绿，直到 MSVC 全量构建才炸出三个 LNK2019。
「MinGW 绿」在那一刻不是证据，因为它根本不编译 win_media。

判据：`native/common/CMakeLists.txt` 的 nycdesk_common 源集合 ⊆
（`native/win_media/CMakeLists.txt` 的 nycdesk_common 源集合 ∪ 排除表）。
排除表是 `native/win_media/common_sources_excluded.txt`，每行 `<路径>  # <理由>`，
理由必填——「不编它」和「忘了编它」在构建结果上完全一样，只有写下来的理由能分开。
排除表里的文件若已不存在也判失败：那条排除已经过期，留着会让下一个同名文件被静默放过。

反向（win 有、common 没有）不判失败：`signaling_client.cpp` / `relay*.cpp` 这类只进
MSVC 清单是既有决定，清单里的注释写了原因。
"""

from __future__ import annotations

import re
import tempfile
from pathlib import Path

import gatelib

COMMON_CMAKE = Path("native/common/CMakeLists.txt")
WIN_CMAKE = Path("native/win_media/CMakeLists.txt")
EXCLUDED_REL = Path("native/win_media/common_sources_excluded.txt")

_SOURCE_RE = re.compile(r"(?:src/)?((?:[A-Za-z0-9_]+/)*[A-Za-z0-9_]+\.cpp)")


def _common_sources(cmake_text: str) -> set[str]:
    """抽 `add_library(nycdesk_common STATIC ...)` 块里的 .cpp，统一成 src/ 相对路径。"""
    start = cmake_text.index("add_library(nycdesk_common STATIC")
    end = cmake_text.index(")", start)
    block = cmake_text[start:end]
    # 注释里也会出现文件名（例如「之前漏编 display_map.cpp」），只认带路径前缀的条目，
    # 否则一条说明性注释会被当成「已经编过了」——这正是漏编最难发现的地方。
    paths: set[str] = set()
    for line in block.splitlines():
        stripped = line.strip()
        if stripped.startswith("#"):
            continue
        # 行尾注释里也可能提到别的 .cpp（例如「之前漏编 display_map.cpp」），
        # 不剥掉就会把注释里的文件名当成必需源文件，报不存在的 missing。
        code = stripped.split("#", 1)[0]
        for match in _SOURCE_RE.finditer(code):
            paths.add(match.group(1))
    return paths


def _excluded(root: Path) -> tuple[dict[str, str], list[str]]:
    """读排除表，返回 ({路径: 理由}, [问题])。理由缺失算问题。"""
    path = root / EXCLUDED_REL
    if not path.is_file():
        return {}, []
    entries: dict[str, str] = {}
    problems: list[str] = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        source, _, reason = line.partition("#")
        name = source.strip()
        why = reason.strip()
        if not name:
            continue
        if not why:
            problems.append(f"{name}：排除必须写理由（没有理由的排除与漏编无法区分）")
            continue
        entries[name] = why
    return entries, problems


def scan(root: Path) -> dict:
    common = _common_sources((root / COMMON_CMAKE).read_text(encoding="utf-8"))
    win = _common_sources((root / WIN_CMAKE).read_text(encoding="utf-8"))
    excluded, problems = _excluded(root)

    missing = sorted(common - win - set(excluded))
    stale = sorted(set(excluded) - common)
    return {
        "common": len(common),
        "win": len(win),
        "excluded": len(excluded),
        "missing": missing,
        "stale_exclusions": stale,
        "problems": problems,
    }


def selftest(as_json: bool) -> int:
    """行尾注释里提到的 .cpp 不许被当成必需源文件。"""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / COMMON_CMAKE).parent.mkdir(parents=True, exist_ok=True)
        (root / WIN_CMAKE).parent.mkdir(parents=True, exist_ok=True)
        (root / COMMON_CMAKE).write_text(
            "add_library(nycdesk_common STATIC\n"
            "  src/a.cpp # 说明：src/b.cpp 只是注释\n"
            ")\n",
            encoding="utf-8",
        )
        (root / WIN_CMAKE).write_text(
            "add_library(nycdesk_common STATIC\n"
            "  src/a.cpp\n"
            ")\n",
            encoding="utf-8",
        )
        report = scan(root)
        ok = report["missing"] == [] and report["common"] == 1
        detail = f"common={report['common']} missing={report['missing']}"
    detected = [{"fixture": "common_sync_inline_comment", "detail": detail}] if ok else []
    notes = [] if ok else [detail]
    return gatelib.emit_selftest("common_sync", detected, 1, as_json, notes)


def main(argv: list[str]) -> int:
    args = gatelib.build_parser(
        "common_source_sync.py", "common 源清单对账（新增 common 源必须在 win_media 表态）"
    ).parse_args(argv)
    if args.selftest:
        return selftest(args.json)
    root = Path(args.root).resolve()
    report = scan(root)

    failed = bool(report["missing"] or report["stale_exclusions"] or report["problems"])
    payload = {
        "gate": "common_sync",
        "status": "fail" if failed else "pass",
        **report,
    }
    lines = [
        f"{'FAIL' if failed else 'PASS'} common_sync common={report['common']} "
        f"win={report['win']} excluded={report['excluded']} "
        f"missing={len(report['missing'])} stale={len(report['stale_exclusions'])}"
    ]
    for name in report["missing"]:
        lines.append(
            f"  missing {name}：加进 native/win_media/CMakeLists.txt 的 nycdesk_common，"
            f"或写进 common_sources_excluded.txt 并说明理由（漏编的表现是 MSVC 上的 LNK2019）"
        )
    for name in report["stale_exclusions"]:
        lines.append(f"  stale {name}：common/src 里已经没有这个文件，删掉这条排除")
    lines += [f"  problem {text}" for text in report["problems"]]
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    raise SystemExit(main(__import__("sys").argv[1:]))
