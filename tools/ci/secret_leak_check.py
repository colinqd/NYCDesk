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

DEFAULT_SUFFIXES = (".cpp", ".hpp", ".go", ".dart", ".kt", ".java")
DEFAULT_KEYWORDS = ("pairing", "pair", "proof", "psk", "password", "token", "secret", "pin")
DEFAULT_SCAN_ROOTS = ("native", "apps", "server", "protocol", "tests")

# 日志调用形态（大小写不敏感：LOG / Log / log、Print / printf、OutputDebugString …）。
# Kotlin/Android 的 `Log.d(...)`、`Timber.e(...)`、Java 的 `System.out.println(...)` 各自成形：
# 早先只认 `log(` 前缀，`.kt` 即使进了扫描范围也一行都抓不到。
LOG_CALL_RE = re.compile(
    r"\b(?:log|print|printf)\w*\s*\("
    r"|\b(?:log|timber)\.[a-z]\w*\s*\("
    r"|\bsystem\.(?:out|err)\b"
    r"|\bfmt\.print\w*"
    r"|\bstd::(?:cout|cerr)\b"
    r"|\boutputdebugstring\w*",
    re.IGNORECASE,
)

# 字符串插值：`"code=$pairingCode"` / `"${reply.pairCode}"`。字符串内容会被 strip_noise 抹掉，
# 但插值表达式是**被打印的值**，必须单独取出来参与匹配（否则 Kotlin 最典型的写法全漏）。
INTERPOLATION_RE = re.compile(r"\$\{([^{}]*)\}|(?<![\w$])\$([A-Za-z_][A-Za-z0-9_.]*)")

# 整对象转储：`%+v` / `%#v` 是显式「把整个结构体打出来」。
DETAIL_FORMAT_RE = re.compile(r"%(?:\+v|#v)")
# 「像一整条消息」的变量名：这类变量被转储时一定带着 pub_key / 配对码等字段。
WHOLE_OBJECT_NAME_RE = re.compile(
    r"^(?:reply|response|resp|device|session|request|req|grant|msg|message|payload|body|record|entry|state|result)$",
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
    """敏感标识符：词根后允许接 snake_case 段、驼峰段或数字（token / tokenValue / PairCode …）。

    为什么不只认 snake_case：产品里真实的字段名是 Go 的 `PairCode`、Kotlin/Dart 的 `pairCode` /
    `pairingCode` / `tokenValue`。原来的 `(?:_[A-Za-z0-9]+)*` 遇到大写字母就断判，于是这道门禁
    对产品实际命名几乎无效（2026-11-26 复核：8 种泄漏写法只抓到 1 种，而那恰好是唯一一个
    snake_case 的）。

    边界仍然两侧收紧，避免变成「见 pin 就报」：
      * 词根前不能紧贴字母数字（socketpair 里的 pair 不算）；
      * 词根后接**小写**字母视为另一个词（pinpoint / tokenizer 不算），
        只有 `_`、大写字母（驼峰段）或数字才算同一个标识符的后缀。
    词根本身大小写不敏感（PAIRING_CODE / Pairing_Code 都算），`(?i:…)` 只作用于词根，
    驼峰段的大小写规则因此不会被 IGNORECASE 抹平。
    """
    parts = sorted((re.escape(item) for item in keywords if item), key=len, reverse=True)
    suffix = "(?:_[A-Za-z0-9]+|[A-Z][A-Za-z0-9]*|[0-9]+)*"
    return re.compile(rf"(?<![A-Za-z0-9_])(?i:{'|'.join(parts)}){suffix}(?![A-Za-z0-9_])")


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


TEST_LOGGER_PREFIX_RE = re.compile(r"(?<![A-Za-z0-9_])t\.\s*$")


def _is_test_logger(statement: str, match: re.Match[str]) -> bool:
    """`t.Logf(...)` 是 go test 的诊断通道，不进产品运行时。

    为什么不整目录排除 tests/：tests/native 的 C++ 用例用的是 LOG 宏，那里的泄漏照样要拦；
    只有 testing.T 自己的 Log/Logf 属于「测试框架输出」。
    """
    return TEST_LOGGER_PREFIX_RE.search(statement[max(0, match.start() - 4) : match.start()]) is not None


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


def _call_arguments(statement: str) -> list[str]:
    """取日志调用的顶层实参（按逗号切分，忽略括号与引号内部的逗号）。"""
    match = LOG_CALL_RE.search(statement)
    if match is None:
        return []
    open_at = statement.find("(", match.start())
    if open_at < 0:
        return []
    depth = 0
    quote = ""
    arguments: list[str] = []
    current: list[str] = []
    for index in range(open_at, len(statement)):
        char = statement[index]
        if quote:
            current.append(char)
            if char == quote:
                quote = ""
            continue
        if char in "\"'":
            quote = char
            current.append(char)
            continue
        if char in "([{":
            depth += 1
            if depth > 1:
                current.append(char)
            continue
        if char in ")]}":
            depth -= 1
            if depth == 0:
                arguments.append("".join(current).strip())
                return [item for item in arguments if item]
            current.append(char)
            continue
        if char == "," and depth == 1:
            arguments.append("".join(current).strip())
            current = []
            continue
        if depth >= 1:
            current.append(char)
    return []


def _interpolated_expressions(raw_statement: str) -> str:
    """把字符串插值里的表达式拼成一段可匹配文本（空格分隔）。"""
    expressions = ["".join(group) for group in INTERPOLATION_RE.findall(raw_statement)]
    return " ".join(item for item in expressions if item)


def _whole_object_dump(raw_statement: str) -> str | None:
    """整对象转储启发式：`log.Printf("reply = %+v", reply)`。

    这类写法里一个敏感字段名都看不见（字段名藏在 %+v 里），但打出来的是整条消息，含
    pub_key / 配对码 —— `log.Printf("pubkey = %v", reply)` 同理（连 "pubkey" 都在字符串里，
    被 strip_noise 抹掉了）。判据刻意保守：必须有 `%+v`/`%#v` 的显式整对象动词，或者
    `%v`/`%s` 的参数是一个「像整条消息」的裸标识符（reply/response/device/session…）。
    """
    arguments = _call_arguments(raw_statement)
    if len(arguments) < 2:
        return None
    fmt = arguments[0]
    for argument in arguments[1:]:
        name = argument.strip()
        if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name) is None:
            continue  # 字段访问（reply.PubKey）是标量，不在本启发式范围内
        if DETAIL_FORMAT_RE.search(fmt) is not None:
            return f"%+v 转储 {name}"
        if WHOLE_OBJECT_NAME_RE.match(name) and re.search(r"%[-+ #0-9.]*[vs]", fmt) is not None:
            return f"%v 转储整条消息 {name}"
    return None


def scan(root: Path, rules: dict, files: list[Path] | None = None) -> Report:
    """扫描给定文件（或整个仓库），返回报告。"""
    config = rules.get("secret", {})
    keywords = tuple(config.get("keywords", DEFAULT_KEYWORDS))
    matcher = sensitive_re(keywords)
    targets = files if files is not None else collect_files(root, rules)
    report = Report()
    for path in targets:
        suffix = path.suffix.lower()
        text = path.read_text(encoding="utf-8", errors="replace")
        cleaned = dupcheck.strip_noise(text, suffix)
        # 行号与分组都以**原始文本**为准：strip_noise 抹掉字符串内容会改变括号计数，
        # 两边的「跨行语句」分组因此可能不一致。清洗后的语句按起始行号回查。
        cleaned_by_line = {number: statement for number, statement in logical_lines(cleaned)}
        report.files += 1
        try:
            relative = path.resolve().relative_to(root.resolve()).as_posix()
        except ValueError:  # 传入仓库外文件（自测干净样本）时退化为文件名
            relative = path.name
        for line_number, raw_statement in logical_lines(text):
            statement = cleaned_by_line.get(line_number)
            if statement is None:
                statement = dupcheck.strip_noise(raw_statement, suffix)
            call = LOG_CALL_RE.search(statement)
            if call is None or _is_definition(statement) or _is_test_logger(statement, call):
                continue
            snippet = " ".join(raw_statement.split())[:120]
            hit = matcher.search(f"{statement} {_interpolated_expressions(raw_statement)}")
            if hit is not None:
                report.leaks.append(
                    Leak(
                        path=relative,
                        line=line_number,
                        detail=f"日志语句出现敏感标识符 {hit.group(0)!r}：{snippet}",
                    )
                )
                continue
            dump = _whole_object_dump(raw_statement)
            if dump is not None:
                report.leaks.append(
                    Leak(
                        path=relative,
                        line=line_number,
                        detail=f"日志语句整对象转储（{dump}，消息体内含敏感字段）：{snippet}",
                    )
                )
    return report


def _selftest(root: Path, rules: dict) -> tuple[list[dict], list[str], bool]:
    """夹具必须命中；干净样本必须不被误报。

    夹具按 `secret_*` 全量枚举而不是只查一个文件：2026-11-26 复核列出的 8 种泄漏写法
    （snake_case / pairCode / pairingCode / 别名 / %+v 整对象 / %v 整条消息 / Kotlin Log.d /
    Kotlin println）每一种都留一个文件，漏任何一种这条自测就红。
    """
    fixtures = sorted(path for path in (root / FIXTURE_DIR).glob("secret_*") if path.is_file())
    if not fixtures:
        return [], [f"夹具目录 {FIXTURE_DIR.as_posix()} 下没有 secret_* 夹具"], False
    notes: list[str] = []
    detected: list[dict] = []
    missing: list[str] = []
    for fixture in fixtures:
        report = scan(root, rules, [fixture])
        if not report.leaks:
            missing.append(fixture.name)
            continue
        first = report.leaks[0]
        detected.append(
            {
                "fixture": fixture.name,
                "detail": f"{len(report.leaks)} 处泄漏，首条第 {first.line} 行 {first.detail}",
            }
        )
    notes.append(f"secret_* 夹具命中 {len(detected)}/{len(fixtures)}")
    if missing:
        notes.append("未命中：" + "、".join(missing))

    with tempfile.TemporaryDirectory(prefix="nycdesk-secret-") as tmp:
        clean = Path(tmp) / "clean_sample.cpp"
        clean.write_text(
            "void Clean(int frame_id, const char* device_id) {\n"
            '  LOG(DEBUG) << "frame " << frame_id;\n'
            '  printf("device=%s\\n", device_id);\n'
            "  const char* pinpoint = device_id;\n"
            '  printf("pinpoint=%s\\n", pinpoint);\n'
            "}\n",
            encoding="utf-8",
        )
        clean_report = scan(root, rules, [clean])
    if clean_report.leaks:
        notes.append(f"干净样本被误报：{clean_report.leaks[0].detail}")
        return detected, notes, False
    notes.append("干净样本（日志只打 frame_id / device_id / pinpoint）PASS")
    return detected, notes, not missing


def main(argv: list[str]) -> int:
    args = gatelib.build_parser("secret_leak_check.py", "日志泄漏探测（敏感标识符不得进日志）").parse_args(argv)
    root = Path(args.root).resolve()
    rules = load_rules(root)

    if args.selftest:
        detected, notes, ok = _selftest(root, rules)
        code = gatelib.emit_selftest("secret", detected, len(detected) if ok else len(detected) + 1, args.json, notes)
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
