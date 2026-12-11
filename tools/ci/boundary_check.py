#!/usr/bin/env python3
"""门禁：模块边界检查（平台层纪律，零容忍）。

五条规则（对应 DOC/plan/P0-implementation-tasks.md §1 A5 与评审结论 §3.4，规则 ⑤ 为 QA P2-② 补强）：
  ① 平台目录之间禁止互相引用（include/import 到另一个平台目录 = 违规）；
  ② 平台目录禁止 include 业务逻辑头（black_frame / capture_ladder / session_state /
     frame_assembler / display_map）——可复用逻辑必须在 native/common，不许下沉或复制；
  ③ 平台目录禁止 `if (cad|office)` 类 profile 代码分支（profile 是配置数据），
     并禁止出现 JSON 字样（平台层不做 JSON 编解码，等于第二套协议实现）；
  ④ 单个平台目录代码行（非空非注释）≤ 15000，超限需架构评审；
  ⑤ 平台目录禁止以任何形式消费 profile 参数表：
     (a) include `nycdesk/profiles_gen.hpp`；
     (b) 出现 `ProfileId::` / `Chroma::` / `InputMode::` / `ProfileParams` 等限定名；
     (c) 出现 profile 派生字面量（Yuv444 / Yuv420 / Relative / 1440 / 12000 …，清单在 rules.toml）。
     为什么需要 ⑤：QA 复现 `if (chroma == Chroma::Yuv444) { return 12000; }` —— 它既没有 `cad`
     字样也不是 JSON，规则 ③ 抓不到，但它等价于把 CAD profile 的码率/色度写死在平台层。

扫描范围 = rules.toml [boundary].platform_dirs 减去 [boundary].shared_dirs：
后者是「位于平台目录树内、但归属共享层」的目录（Android 的 protocol/ 与 Dart-shared 同性质）。

用法：
    python tools/ci/boundary_check.py [--json]
    python tools/ci/boundary_check.py --selftest [--json]
"""

from __future__ import annotations

import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

import gatelib
from gatelib import load_rules

FIXTURE_DIR = Path("tests/fixtures/violations")

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')
IMPORT_RE = re.compile(r"""^\s*(?:import|require)\s*\(?\s*['"]([^'"]+)['"]""")
PROFILE_BRANCH_RE = re.compile(r"\b(?:if|switch|case|while|for)\b", re.IGNORECASE)
PROFILE_WORD_RE = re.compile(r"\b(?:cad|office)[a-z0-9_]*", re.IGNORECASE)
# 注意用 json[a-z0-9_]*：`json_payload` 这类标识符里 json 后接 `_`，\bjson\b 匹配不到。
JSON_WORD_RE = re.compile(r"\bjson[a-z0-9_]*", re.IGNORECASE)


@dataclass(frozen=True)
class Issue:
    """一条边界违规。"""

    rule: str
    path: str
    line: int
    detail: str


@dataclass
class BoundaryReport:
    """一次边界扫描结果。"""

    files_scanned: int = 0
    issues: list[Issue] = field(default_factory=list)
    platform_loc: dict[str, int] = field(default_factory=dict)


def strip_comments(text: str) -> list[str]:
    """去掉 // 与 /* */ 注释（保留行结构），返回逐行文本。"""
    out: list[str] = []
    index = 0
    size = len(text)
    while index < size:
        char = text[index]
        nxt = text[index + 1] if index + 1 < size else ""
        if char == "/" and nxt == "/":
            while index < size and text[index] != "\n":
                index += 1
            continue
        if char == "/" and nxt == "*":
            index += 2
            while index < size and not (text[index] == "*" and index + 1 < size and text[index + 1] == "/"):
                out.append("\n" if text[index] == "\n" else " ")
                index += 1
            index += 2
            continue
        out.append(char)
        index += 1
    return "".join(out).splitlines()


def count_code_lines(text: str) -> int:
    """非空非注释行数（LOC 口径，注释与空行不计）。"""
    total = 0
    for line in strip_comments(text):
        stripped = line.strip()
        if not stripped:
            continue
        if stripped.startswith(("//", "/*", "*", "#")) and not stripped.startswith("#include"):
            continue
        total += 1
    return total


def _include_targets(line: str) -> list[str]:
    targets: list[str] = []
    for pattern in (INCLUDE_RE, IMPORT_RE):
        match = pattern.match(line)
        if match:
            targets.append(match.group(1))
    return targets


def _literal_pattern(literals: list[str]) -> re.Pattern[str] | None:
    """把 profile 派生字面量表编译成一个词边界正则（Yuv444 / 1440 / Relative …）。"""
    tokens = [re.escape(item) for item in literals if item]
    if not tokens:
        return None
    return re.compile(r"\b(?:" + "|".join(tokens) + r")\b")


def check_source(relative: str, own_platform: str, text: str, config: dict) -> list[Issue]:
    """对单个源文件跑规则 ①②③⑤。"""
    issues: list[Issue] = []
    platform_names = {Path(item).name for item in config.get("platform_dirs", [])}
    logic_headers = {item.lower() for item in config.get("logic_headers", [])}
    profile_headers = {item.lower() for item in config.get("profile_headers", [])}
    qualifiers = [item for item in config.get("profile_qualifiers", []) if item]
    derived_re = _literal_pattern(list(config.get("profile_derived_literals", [])))
    lines = strip_comments(text)

    for number, line in enumerate(lines, start=1):
        for target in _include_targets(line):
            normalized = target.replace("\\", "/")
            if "/" in normalized:
                segments = [segment for segment in normalized.split("/") if segment not in ("", ".", "..")]
                for name in platform_names:
                    if name != own_platform and name in segments:
                        issues.append(
                            Issue(
                                "rule1",
                                relative,
                                number,
                                f"平台目录互引：include/import 了 {target}"
                                f"（另一平台目录 {name}）",
                            )
                        )
            base = normalized.rsplit("/", 1)[-1].lower()
            if base in logic_headers:
                issues.append(
                    Issue(
                        "rule2",
                        relative,
                        number,
                        f"业务逻辑下沉：平台层 include 了 {base}"
                        f"（必须在 native/common 复用）",
                    )
                )
            if base in profile_headers:
                issues.append(
                    Issue(
                        "rule5",
                        relative,
                        number,
                        f"profile 参数表下沉：平台层 include 了 {base}"
                        f"（参数只能由 Session 注入）",
                    )
                )
        if PROFILE_BRANCH_RE.search(line) and PROFILE_WORD_RE.search(line):
            issues.append(
                Issue("rule3", relative, number, f"profile 代码分支：{line.strip()[:80]}（profile 必须是配置数据）")
            )
        if JSON_WORD_RE.search(line):
            issues.append(Issue("rule3", relative, number, f"平台层出现 JSON 字样：{line.strip()[:80]}"))
        for qualifier in qualifiers:
            if qualifier in line:
                issues.append(
                    Issue(
                        "rule5",
                        relative,
                        number,
                        f"profile 限定名 {qualifier}：{line.strip()[:80]}"
                        f"（平台层不得感知 profile）",
                    )
                )
                break
        if derived_re is not None:
            match = derived_re.search(line)
            if match:
                issues.append(
                    Issue(
                        "rule5",
                        relative,
                        number,
                        f"profile 派生字面量 {match.group(0)!r}：{line.strip()[:80]}（魔法值必须来自注入配置）",
                    )
                )
    return issues


def _in_shared_layer(relative: str, shared_dirs: list[str]) -> bool:
    """判断文件是否落在「平台目录树内、但归属共享层」的子目录里。

    这是层级判定而不是违规豁免：共享层目录（例如 Android 的 protocol/）本来就不受
    平台层纪律约束（它和 Dart 侧的协议绑定是同一性质），规则 ③ 对它报警是口径错，
    不是它有违规。口径集中写在 rules.toml [boundary].shared_dirs，脚本里不出现具体路径。
    """
    return any(relative == item or relative.startswith(item + "/") for item in shared_dirs)


def scan(root: Path, rules: dict, platform_dirs: list[str] | None = None) -> BoundaryReport:
    """扫描全部平台目录，返回报告。"""
    config = rules.get("boundary", {})
    directories = list(platform_dirs if platform_dirs is not None else config.get("platform_dirs", []))
    suffixes = set(config.get("source_suffixes", []))
    shared_dirs = list(config.get("shared_dirs", []))
    report = BoundaryReport()
    for directory in directories:
        base = root / directory
        loc_total = 0
        if base.is_dir():
            for candidate in sorted(base.rglob("*")):
                if not candidate.is_file() or candidate.suffix.lower() not in suffixes:
                    continue
                if _in_shared_layer(candidate.relative_to(root).as_posix(), shared_dirs):
                    continue
                text = candidate.read_text(encoding="utf-8", errors="replace")
                loc_total += count_code_lines(text)
                relative = candidate.relative_to(root).as_posix()
                report.files_scanned += 1
                report.issues.extend(check_source(relative, Path(directory).name, text, config))
        report.platform_loc[directory] = loc_total
    return report


def platform_loc_budget(rules: dict, directory: str) -> tuple[int, str]:
    """一个平台目录的 LOC 预算与它的来源（`目录登记` / `默认`）。

    为什么按目录登记而不是一个全局数字：这个上限同时管着「Windows 平台胶水」和「整个
    Android 应用」，两者的"该有多厚"本来就不一样；共享一个数字的结果是任何一个平台
    加一层 OS 绑定就顶破另一层的余量。表里没登记的目录仍用 platform_max_loc —— 新增
    平台目录不会因为忘了登记就变成无上限。
    """
    boundary = rules.get("boundary", {})
    registered = boundary.get("platform_loc_budget") or {}
    if directory in registered:
        return int(registered[directory]), "目录登记"
    return int(boundary.get("platform_max_loc", 15000)), "默认"


def budget_issues(loc_by_dir: dict[str, int], rules: dict) -> list[Issue]:
    issues: list[Issue] = []
    for directory, loc in sorted(loc_by_dir.items()):
        limit, source = platform_loc_budget(rules, directory)
        if loc > limit:
            issues.append(Issue("rule4", directory, 0, f"平台目录 LOC {loc} 超过预算 {limit}（{source}）"))
    return issues


def _loc_issues(report: BoundaryReport, rules: dict) -> list[Issue]:
    return budget_issues(report.platform_loc, rules)


# 预算表的三条反证（不是磁盘夹具：它们验的是"查表"这一步本身）。
# 每条都必须能红：把 platform_loc_budget 的查表改坏（忽略登记值 / 未登记目录也按登记值判）
# 时，这里会少一条 DETECTED，selftest 立刻 MISS。
BUDGET_SELFTEST_NAMES = (
    "platform_budget_registered_under_limit",
    "platform_budget_registered_over_limit",
    "platform_budget_unregistered_uses_default",
)


def expected_fixture_count(root: Path) -> int:
    """boundary 夹具数量（runall.py 与 selftest 共用同一口径），含预算表的三条反证。"""
    return len(sorted((root / FIXTURE_DIR).glob("boundary_*.cpp"))) + len(BUDGET_SELFTEST_NAMES)


def _selftest_budget_checks() -> list[dict]:
    """登记目录按登记值判、未登记目录按默认值判。"""
    rules = {
        "boundary": {
            "platform_max_loc": 100,
            "platform_loc_budget": {"native/win_media": 200},
        }
    }
    detected: list[dict] = []
    # ① 150 行超过默认 100，但登记值是 200 → 按登记值判为合规
    if not budget_issues({"native/win_media": 150}, rules):
        detected.append(
            {
                "fixture": BUDGET_SELFTEST_NAMES[0],
                "detail": "登记 200 / 默认 100，150 行按登记值判 → 不判红",
            }
        )
    # ② 250 行超过登记值 200 → 判红，且文案点名来源是「目录登记」
    over = budget_issues({"native/win_media": 250}, rules)
    if over and "目录登记" in over[0].detail:
        detected.append({"fixture": BUDGET_SELFTEST_NAMES[1], "detail": over[0].detail})
    # ③ 未登记的目录 150 行超过默认 100 → 判红，且文案点名来源是「默认」
    default_over = budget_issues({"native/linux_media": 150}, rules)
    if default_over and "默认" in default_over[0].detail:
        detected.append({"fixture": BUDGET_SELFTEST_NAMES[2], "detail": default_over[0].detail})
    return detected


def _selftest(root: Path, rules: dict) -> tuple[list[dict], bool]:
    """把违规夹具目录当成"平台目录"扫描，断言每个夹具都被命中。"""
    fixtures = sorted((root / FIXTURE_DIR).glob("boundary_*.cpp"))
    report = scan(root, rules, platform_dirs=[FIXTURE_DIR.as_posix()])
    detected: list[dict] = []
    for fixture in fixtures:
        hits = [issue for issue in report.issues if issue.path.endswith(fixture.name)]
        if not hits:
            continue
        first = hits[0]
        detail = f"{len(hits)} 处违规，首条 {first.rule}: 第 {first.line} 行 {first.detail}"
        detected.append({"fixture": fixture.name, "detail": detail})
    detected.extend(_selftest_budget_checks())
    return detected, len(detected) >= expected_fixture_count(root) and bool(fixtures)


def main(argv: list[str]) -> int:
    args = gatelib.build_parser("boundary_check.py", "模块边界检查（平台层纪律，零容忍）").parse_args(argv)
    root = Path(args.root).resolve()
    rules = load_rules(root)

    if args.selftest:
        detected, _ok = _selftest(root, rules)
        return gatelib.emit_selftest("boundary", detected, expected_fixture_count(root), args.json)

    report = scan(root, rules)
    issues = report.issues + _loc_issues(report, rules)
    passed = not issues
    payload = {
        "gate": "boundary",
        "status": "pass" if passed else "fail",
        "files": report.files_scanned,
        "violations": [
            {"rule": issue.rule, "path": issue.path, "line": issue.line, "detail": issue.detail} for issue in issues
        ],
        "platform_loc": report.platform_loc,
        "limit": int(rules.get("boundary", {}).get("platform_max_loc", 15000)),
        "budgets": {
            directory: {"limit": platform_loc_budget(rules, directory)[0],
                        "source": platform_loc_budget(rules, directory)[1]}
            for directory in sorted(report.platform_loc)
        },
    }
    lines = [
        f"{'PASS' if passed else 'FAIL'} boundary files={report.files_scanned} "
        f"violations={len(issues)} platform_loc={report.platform_loc}"
    ]
    lines += [f"  {issue.rule} {issue.path}:{issue.line} {issue.detail}" for issue in issues]
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
