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


def _is_word_char(char: str) -> bool:
    return char.isalnum() or char == "_"


def _cpp_raw_terminator(text: str, index: int) -> tuple[int, str] | None:
    """`R"delim( ... )delim"` 的起始位置 → (正文起点, 终止串)。

    C++ 原始字符串里 `//` 与 `/*` 都是字面内容；不认它就会把整段代码吞进注释。
    前缀要求 `R` 前面不是标识符字符（避免命中 `XR"` 这类标识符后缀）。
    """
    if index > 0 and _is_word_char(text[index - 1]):
        return None
    if not text.startswith('R"', index):
        return None
    cursor = index + 2
    limit = min(len(text), index + 18)
    while cursor < limit and text[cursor] != "(":
        if text[cursor] in ' \\\\)"\n':
            return None
        cursor += 1
    if cursor >= limit or text[cursor] != "(":
        return None
    delimiter = text[index + 2 : cursor]
    return cursor + 1, ")" + delimiter + '"'


def strip_comments(text: str) -> list[str]:
    """去掉 // 与 /* */ 注释（保留行结构），返回逐行文本。

    **字符串与字符字面量里的注释符不算注释**（2026-12-13 B4）。旧实现只认 `//` 与
    `/*`，于是 `MainActivity.kt` 里一行 `type = "*/*"` 就开了一个块注释，把它后面直到
    下一个 `*/` 的真实代码全变成空格 —— 那些行对规则 ③/⑤ 完全不可见，而门禁照常 PASS。
    认字符串之后，「不可见」只可能来自真注释。

    认的形态：`"..."`（含转义）、三个双引号包裹的 raw 串（Kotlin/Dart）、`'...'`（字符与单引号串）、
    `R"(...)"`（C++ raw）、`r"..."` / `r'...'`（Dart raw）、Kotlin/Dart 的 `${...}` 模板
    （模板里回到代码态，允许嵌套字符串与嵌套模板）。
    """
    out: list[str] = []
    # 栈里每层是 [模式, 额外状态]；`code` 是根。
    stack: list[list] = [["code", 0]]
    index = 0
    size = len(text)

    def emit(chunk: str) -> None:
        out.append(chunk)

    def emit_blank(count: int) -> None:
        out.append(" " * count)

    while index < size:
        mode = stack[-1][0]
        char = text[index]
        nxt = text[index + 1] if index + 1 < size else ""

        if mode in ("code", "template"):
            if char == "/" and nxt == "/":
                stack.append(["line", 0])
                emit_blank(2)
                index += 2
                continue
            if char == "/" and nxt == "*":
                stack.append(["block", 0])
                emit_blank(2)
                index += 2
                continue
            if mode == "template":
                if char == "{":
                    stack[-1][1] += 1
                elif char == "}":
                    if stack[-1][1] == 0:
                        stack.pop()
                        emit(char)
                        index += 1
                        continue
                    stack[-1][1] -= 1
            if char == '"':
                if text.startswith('"""', index):
                    stack.append(["raw", 3])
                    emit('"""')
                    index += 3
                    continue
                stack.append(["string", '"'])
                emit(char)
                index += 1
                continue
            if char == "'":
                stack.append(["string", "'"])
                emit(char)
                index += 1
                continue
            raw = _cpp_raw_terminator(text, index)
            if raw is not None:
                body_start, terminator = raw
                end = text.find(terminator, body_start)
                end = size if end < 0 else end + len(terminator)
                emit(text[index:end])
                index = end
                continue
            if char == "r" and nxt in ('"', "'") and (index == 0 or not _is_word_char(text[index - 1])):
                stack.append(["raw_string", nxt])
                emit(text[index : index + 2])
                index += 2
                continue
            if char == "`":
                # Go 的 raw 串（source_suffixes 里声明了 .go）：反引号里 `/*` 与 `//` 都是字面内容。
                # 当前平台目录里没有 .go 文件，但扫描范围写着它，就不能留一个「将来会静默吞代码」的口子。
                stack.append(["raw_string", "`"])
                emit(char)
                index += 1
                continue
            emit(char)
            index += 1
            continue

        if mode == "line":
            if char == "\n":
                stack.pop()
                emit("\n")
                index += 1
                continue
            emit_blank(1)
            index += 1
            continue

        if mode == "block":
            if char == "*" and nxt == "/":
                stack.pop()
                emit_blank(2)
                index += 2
                continue
            emit("\n" if char == "\n" else " ")
            index += 1
            continue

        # 字符串类：内容原样保留（规则要看得见字符串里的字面量），只处理结束与模板。
        delimiter = stack[-1][1]
        if char == "\\" and mode == "string":
            emit(char)
            if index + 1 < size:
                emit(text[index + 1])
            index += 2
            continue
        if char == "$" and nxt == "{":
            stack.append(["template", 0])
            emit("${")
            index += 2
            continue
        if mode == "raw":
            if text.startswith('"""', index):
                stack.pop()
                emit('"""')
                index += 3
                continue
        elif char == delimiter:
            stack.pop()
            emit(char)
            index += 1
            continue
        elif mode == "string" and char == "\n":  # 未闭合的字符串：不许把后面整段代码都当成字符串
            stack.pop()
            emit("\n")
            index += 1
            continue
        emit(char)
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

# 去注释器的三条反证（同样不是磁盘夹具：它们验的是「什么算注释」这一步本身）。
# 为什么必须有：`MainActivity.kt` 里一行 `type = "*/*"` 曾开了一个块注释，把它后面 34 行
# 真实代码变成空格 —— 规则 ③/⑤ 对那 34 行完全失效，而门禁照常 PASS。三条各验一个方向：
#   ① 字符串里的注释符不许吞掉后面的代码（旧实现必红）；
#   ② 真注释必须仍然被忽略（别为了修 ① 把注释也当成代码）；
#   ③ raw 串与 `${...}` 模板（含嵌套）之后代码仍可见。
STRIP_SELFTEST_NAMES = (
    "boundary_strip_string_hides_nothing",
    "boundary_strip_real_comments_ignored",
    "boundary_strip_raw_and_template",
    "boundary_strip_go_raw_string",
)


def expected_fixture_count(root: Path) -> int:
    """boundary 夹具数量（runall.py 与 selftest 共用同一口径），含预算表与去注释器的反证。"""
    return (
        len(sorted((root / FIXTURE_DIR).glob("boundary_*.cpp")))
        + len(BUDGET_SELFTEST_NAMES)
        + len(STRIP_SELFTEST_NAMES)
    )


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


def _selftest_strip_checks(config: dict) -> list[dict]:
    """字符串 / 注释 / raw / 模板各验一次「规则到底看得见什么」。

    判据用的是 `check_source` 本身（不是 `strip_comments` 的返回值），所以它验的是
    「门禁的判断」而不是「某个函数的输出格式」。
    """
    detected: list[dict] = []
    # ① 字符串里的注释符不许吞掉后面的代码：`"*/*"` 之后那行的 JSON 字样必须仍被抓到。
    source = 'val type = "*/*"\nval json_payload = 1\n'
    if any(issue.rule == "rule3" and issue.line == 2 for issue in check_source("probe.kt", "main", source, config)):
        detected.append(
            {
                "fixture": STRIP_SELFTEST_NAMES[0],
                "detail": '字符串 "*/*" 之后第 2 行的 json 字样仍被规则 ③ 抓到（旧去注释器会让它消失）',
            }
        )
    # ② 真注释必须仍然被忽略 —— 包括注释里出现引号（不许把后面的代码拖进"字符串"）。
    commented = '// val json_hidden = 1\n/* val json_hidden2 = "x\n*/\nval ok = 2\n'
    if not check_source("probe.kt", "main", commented, config):
        detected.append(
            {
                "fixture": STRIP_SELFTEST_NAMES[1],
                "detail": "两行注释（含注释里的引号）里的 json 字样都没被当成代码",
            }
        )
    # ③ raw 串与 `${...}` 模板（含嵌套）之后，代码仍然可见。
    # raw 串占两行（`"""` 可以跨行），所以 json_after 落在第 4 行。
    templated = 'val a = """x /* y\nz"""\nval b = "p${ "q${ "r//s" }t" }u"\nval json_after = 3\n'
    if any(issue.rule == "rule3" and issue.line == 4 for issue in check_source("probe.kt", "main", templated, config)):
        detected.append(
            {
                "fixture": STRIP_SELFTEST_NAMES[2],
                "detail": 'raw 串 + 嵌套 ${...} 模板之后第 4 行的 json 字样仍被抓到',
            }
        )
    # ④ Go 反引号 raw 串（`.go` 在 source_suffixes 里，平台目录暂时没有这类文件）。
    go_source = "var s = `a /* b // c`" + chr(10) + "var json_go = 4" + chr(10)
    if any(issue.rule == "rule3" and issue.line == 2 for issue in check_source("probe.go", "main", go_source, config)):
        detected.append(
            {
                "fixture": STRIP_SELFTEST_NAMES[3],
                "detail": "Go 反引号 raw 串里的 /* 与 // 没被当注释，第 2 行的 json 字样仍被抓到",
            }
        )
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
    detected.extend(_selftest_strip_checks(rules.get("boundary", {})))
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
