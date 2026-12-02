#!/usr/bin/env python3
"""门禁 9/9：认证模式必须显式，而且「显式不认证」的每一处都得有理由。

研究
----
2026-12-01（NYCD-82）之前的病是**隐式**的：被控端不给配对码就默默不认证，主控端没有会话 pin
就默默降级明文。两边都不报错、都不打日志，用户看到的是「连上了」。
修法是把默认反过来（空码 → 拒绝，exit 3；空 pin → `SESSION_PIN_MISSING` 不拨号），并加上
`auth mode=` 审计行。但**默认反过来之后，不认证仍然是合法用法**——只要有人显式写一句
`allow_unauthenticated = true`，会话照样是无身份的。这条门禁守的就是那句话。

两道断言，缺一不可
------------------
1. **声明点白名单**：生产源码、测试夹具、脚本、文档里每一处「不认证」的声明
   （`allow_unauthenticated = true` / `allowInsecurePlaintext: true` / `--allow-unauthenticated`）
   都必须命中 `rules.toml [authgate].allow` 里的一条，且那条要写清**为什么非开不可**。
   顺手也卡**白名单过期**：登记过的声明点被删掉/改名后条目必须跟着删，否则名单会越长越像
   「历史垃圾堆」，新加一条也就没人看了。
2. **审计证据存在**：`auth mode=srp|unauthenticated|refused` 这几行是「这条会话有没有身份」的
   唯一可查证据。它们被删掉时，上面那条白名单会全绿——因为没人再声明什么，也就没什么要审的。
   所以这里独立断言锚点仍在（三端 + FFI 导出面）。

为什么不做成「出现即失败」
--------------------------
`--allow-unauthenticated` 是**产品功能**：广播、现场排查、无码演示都要能起一个不认证的宿主。
把它禁掉只会让人绕过门禁（改个名字、走配置文件）。所以判据是「有理由的显式」，不是「不许有」。

口径说明
--------
* **注释与字符串都参与判断**（与 `trust_pin_check.py` 相反）：这里出现这个旗标就是在教别人怎么
  关认证，文档/帮助文本同样要过白名单。
* 生成物、构建目录、测试夹具目录不进常规扫描（夹具本身要被门禁报出来）；`.py` 不在后缀里，
  门禁脚本自己写的正则字面量不会被自己扫到。

用法：
    python tools/ci/auth_gate.py            # 人读 PASS/FAIL
    python tools/ci/auth_gate.py --json     # 机读（runall.py 消费）
    python tools/ci/auth_gate.py --selftest # 夹具反向断言 + 白名单/证据两条分支自检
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

FIXTURE_GLOB = "authgate_*"
MIN_WHY_CHARS = 12

DEFAULT_SCAN_ROOTS = ("apps", "docs", "native", "server", "tests", "tools")
DEFAULT_SUFFIXES = (".cpp", ".hpp", ".h", ".cc", ".dart", ".kt", ".go", ".ps1", ".sh", ".md")

# 生成物由源头生成、构建目录不是源码；夹具目录留给 --selftest 直接扫描。
ALWAYS_EXCLUDE = (
    "**/build/**",
    "**/.dart_tool/**",
    "**/ephemeral/**",
    "**/*_gen.*",
    "**/protocol/gen/**",
    "tests/fixtures/**",
)

# 三类「不认证」声明。id 进白名单匹配与诊断输出，正则只用于定位。
DECLARATION_PATTERNS = (
    ("allow_unauthenticated", re.compile(r"\ballow_unauthenticated\s*=\s*true\b")),
    ("allow_insecure_plaintext", re.compile(r"\ballowInsecurePlaintext\s*[:=]\s*true\b")),
    ("allow_unauthenticated_flag", re.compile(r"--allow-unauthenticated\b")),
)


@dataclass(frozen=True)
class Declaration:
    """一处显式的不认证声明。"""

    path: str
    line: int
    kind: str


@dataclass(frozen=True)
class AllowEntry:
    """白名单条目：一个路径 + 该文件里应当有几处声明 + 一句为什么。"""

    path: str
    count: int
    why: str
    index: int


@dataclass(frozen=True)
class Evidence:
    """审计证据锚点：某个文件里必须还在的那几行。"""

    path: str
    anchors: tuple[str, ...]


@dataclass
class Report:
    files: int = 0
    declarations: list[Declaration] = field(default_factory=list)
    unlisted: list[Declaration] = field(default_factory=list)
    stale: list[AllowEntry] = field(default_factory=list)
    mismatched: list[str] = field(default_factory=list)
    invalid_entries: list[str] = field(default_factory=list)
    evidence_missing: list[str] = field(default_factory=list)
    evidence_total: int = 0
    evidence_ok: int = 0
    config_error: str = ""


def _relative(root: Path, path: Path) -> str:
    try:
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:  # 仓库外样本（自测临时树）：退化为文件名
        return path.name


def _collect(root: Path, rules: dict) -> list[Path]:
    """按白名单收集要扫的文件。"""
    config = rules.get("authgate", {})
    suffixes = tuple(config.get("source_suffixes", DEFAULT_SUFFIXES))
    excludes = tuple(config.get("exclude_globs", ())) + ALWAYS_EXCLUDE
    targets: list[Path] = []
    for entry in tuple(config.get("scan_roots", DEFAULT_SCAN_ROOTS)):
        base = root / entry
        if not base.exists():
            continue
        candidates = [base] if base.is_file() else [p for p in base.rglob("*") if p.is_file()]
        for path in candidates:
            relative = _relative(root, path)
            if path.suffix.lower() not in suffixes and not any(
                fnmatch.fnmatch(relative, pattern) for pattern in config.get("include_globs", ())
            ):
                continue
            if any(fnmatch.fnmatch(relative, pattern) for pattern in excludes):
                continue
            targets.append(path)
    return sorted(set(targets))


def scan(root: Path, files: list[Path]) -> list[Declaration]:
    """在给定文件里找不认证声明。"""
    found: list[Declaration] = []
    for path in files:
        relative = _relative(root, path)
        text = path.read_text(encoding="utf-8", errors="replace")
        for number, line in enumerate(text.splitlines(), start=1):
            for kind, pattern in DECLARATION_PATTERNS:
                if pattern.search(line) is not None:
                    found.append(Declaration(relative, number, kind))
    return found


def _allow_entries(rules: dict) -> tuple[list[AllowEntry], list[str]]:
    """读白名单；没有理由的条目单独列出来当配置错误。"""
    entries: list[AllowEntry] = []
    invalid: list[str] = []
    for index, raw in enumerate(rules.get("authgate", {}).get("allow", ())):
        path = str(raw.get("path", "")).strip()
        why = str(raw.get("why", "")).strip()
        count = raw.get("count")
        if not path:
            invalid.append(f"第 {index + 1} 条没有 path")
            continue
        if len(why) < MIN_WHY_CHARS:
            invalid.append(f"{path} 的 why 太短（少于 {MIN_WHY_CHARS} 字），等于没写理由")
            continue
        if not isinstance(count, int) or isinstance(count, bool) or count < 1:
            invalid.append(f"{path} 缺 count（该文件里有几处声明；只写路径会让新加的一处搭便车）")
            continue
        entries.append(AllowEntry(path, count, why, index))
    return entries, invalid


def _evidence(rules: dict) -> list[Evidence]:
    """读证据锚点配置。"""
    entries: list[Evidence] = []
    for raw in rules.get("authgate", {}).get("evidence", ()):
        path = str(raw.get("path", "")).strip()
        anchors = tuple(str(item) for item in raw.get("must_contain", ()) if str(item))
        if path and anchors:
            entries.append(Evidence(path, anchors))
    return entries


def check_evidence(root: Path, entries: list[Evidence]) -> tuple[list[str], int, int]:
    """返回 (缺失明细, 命中锚点数, 锚点总数)。"""
    missing: list[str] = []
    ok = 0
    total = 0
    for entry in entries:
        target = root / entry.path
        if not target.is_file():
            missing.append(f"{entry.path} 不存在（审计证据无主）")
            total += len(entry.anchors)
            continue
        text = target.read_text(encoding="utf-8", errors="replace")
        for anchor in entry.anchors:
            total += 1
            if anchor in text:
                ok += 1
            else:
                missing.append(f"{entry.path} 里没有 `{anchor}`")
    return missing, ok, total


def assess(root: Path, rules: dict, files: list[Path] | None = None) -> Report:
    """跑完两道断言，返回报告。"""
    report = Report()
    targets = files if files is not None else _collect(root, rules)
    report.files = len(targets)
    report.declarations = scan(root, targets)

    entries, report.invalid_entries = _allow_entries(rules)
    # 按条目分组：**路径放行不等于这一处放行**。只登记路径时，往已放行的文件里再塞一处声明
    # 是免审的（实测过：在 host/main.cpp 尾巴上加一行 allow_unauthenticated = true，门禁照样绿）。
    # 所以条目要带 count，实际多于登记数就是新增的未审声明；少于登记数说明理由已经过期。
    per_entry: dict[int, list[Declaration]] = {}
    for declaration in report.declarations:
        match = next(
            (entry for entry in entries if fnmatch.fnmatch(declaration.path, entry.path)), None
        )
        if match is None:
            report.unlisted.append(declaration)
        else:
            per_entry.setdefault(match.index, []).append(declaration)
    for entry in entries:
        found = per_entry.get(entry.index, [])
        if not found:
            report.stale.append(entry)
        elif len(found) != entry.count:
            report.mismatched.append(
                f"{entry.path} 登记 {entry.count} 处、实际 {len(found)} 处"
                "（新增的声明要补理由，删掉的声明要把 count 改对）"
            )
            report.unlisted.extend(found[entry.count :])

    evidence = _evidence(rules)
    if not evidence:
        report.config_error = (
            "rules.toml [authgate] 没有 evidence 段：审计行没人守，等于没做（先补锚点再跑门禁）"
        )
    else:
        missing, ok, total = check_evidence(root, evidence)
        report.evidence_missing = missing
        report.evidence_ok = ok
        report.evidence_total = total
    return report


def _passed(report: Report) -> bool:
    return (
        not report.unlisted
        and not report.stale
        and not report.mismatched
        and not report.invalid_entries
        and not report.evidence_missing
        and not report.config_error
    )


def _selftest(root: Path, rules: dict) -> tuple[list[dict], list[str], bool]:
    """夹具必须命中；白名单必须真能压住；证据锚点缺一个必须报。"""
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
        found = scan(root, [fixture])
        if not found:
            missing.append(fixture.name)
            continue
        detected.append(
            {
                "fixture": fixture.name,
                "detail": f"{len(found)} 处，首条第 {found[0].line} 行 {found[0].kind}",
            }
        )
    notes = [f"{FIXTURE_GLOB} 夹具命中 {len(detected)}/{len(fixtures)}"]
    if missing:
        notes.append("未命中：" + "、".join(missing))
    ok = not missing

    # 白名单分支自检：给夹具路径登记一条合成的白名单，它就不该再被报。
    synthetic = {
        "authgate": {
            **rules.get("authgate", {}),
            "allow": [
                {
                    "path": f"tests/fixtures/violations/{fixtures[0].name}",
                    "count": len(scan(root, [fixtures[0]])),
                    "why": "自检用的合成条目：只为证明白名单确实能压住已登记的声明点",
                }
            ],
            "evidence": rules.get("authgate", {}).get("evidence", ()),
        }
    }
    probe = assess(root, synthetic, [fixtures[0]])
    if probe.unlisted:
        notes.append("白名单没有压住已登记的声明点：" + probe.unlisted[0].path)
        ok = False
    else:
        notes.append("已登记的声明点被白名单压住 PASS")

    # 证据分支自检：一条锚点缺失必须被发现（否则「审计行还在」是被空扫描蒙过去的）。
    with tempfile.TemporaryDirectory(prefix="nycdesk-authgate-") as tmp:
        probe_root = Path(tmp)
        (probe_root / "src").mkdir(parents=True)
        (probe_root / "src" / "runner.cpp").write_text(
            'std::printf("auth mode=srp peer=%s\\n", peer.c_str());\n', encoding="utf-8"
        )
        missing_evidence, _, _ = check_evidence(
            probe_root, [Evidence("src/runner.cpp", ("auth mode=srp", "auth mode=refused"))]
        )
    if not missing_evidence:
        notes.append("证据断言失效：缺 `auth mode=refused` 的树没有被报出来")
        ok = False
    else:
        notes.append("缺锚点的树被报出来 PASS")

    # 真树上的审计证据必须完整（删掉一行 `auth mode=` 时这里和常规模式都会红）。
    real_missing, real_ok, real_total = check_evidence(root, _evidence(rules))
    if real_missing:
        notes.append("真树审计证据缺失：" + "；".join(real_missing[:3]))
        ok = False
    else:
        notes.append(f"真树审计证据 {real_ok}/{real_total} 锚点齐全 PASS")
    return detected, notes, ok


def main(argv: list[str]) -> int:
    args = gatelib.build_parser(
        "auth_gate.py", "认证模式门禁（不认证声明必须有理由 + auth mode 审计行必须在）"
    ).parse_args(argv)
    root = Path(args.root).resolve()
    rules = load_rules(root)

    if args.selftest:
        detected, notes, ok = _selftest(root, rules)
        code = gatelib.emit_selftest(
            "authgate", detected, len(detected) if ok else len(detected) + 1, args.json, notes
        )
        return code if ok else 1

    report = assess(root, rules)
    passed = _passed(report)
    payload = {
        "gate": "authgate",
        "status": "pass" if passed else "fail",
        "files": report.files,
        "declarations": len(report.declarations),
        "allowlisted": len(report.declarations) - len(report.unlisted),
        "unlisted": [
            {"path": item.path, "line": item.line, "kind": item.kind} for item in report.unlisted
        ],
        "stale": [{"path": entry.path, "why": entry.why} for entry in report.stale],
        "mismatched": report.mismatched,
        "invalid_entries": report.invalid_entries,
        "evidence_ok": report.evidence_ok,
        "evidence_total": report.evidence_total,
        "evidence_missing": report.evidence_missing,
        "config_error": report.config_error,
    }
    lines = [
        f"{'PASS' if passed else 'FAIL'} authgate files={report.files} "
        f"declarations={len(report.declarations)} "
        f"allowlisted={payload['allowlisted']} unlisted={len(report.unlisted)} "
        f"stale={len(report.stale)} evidence={report.evidence_ok}/{report.evidence_total}"
    ]
    if report.config_error:
        lines.append(f"  配置：{report.config_error}")
    for item in report.invalid_entries:
        lines.append(f"  白名单条目不合格：{item}")
    for item in report.unlisted:
        lines.append(f"  未登记：{item.path}:{item.line} {item.kind}（要么改回认证，要么登记理由）")
    for entry in report.stale:
        lines.append(f"  过期条目：{entry.path}（已不再命中，删掉它）")
    for item in report.mismatched:
        lines.append(f"  声明点数量对不上：{item}")
    for item in report.evidence_missing:
        lines.append(f"  审计证据缺失：{item}")
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
