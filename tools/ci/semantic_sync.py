#!/usr/bin/env python3
"""门禁：跨端同一业务语义的两份实现必须同值（桌面 Dart ↔ Android Kotlin）。

为什么需要这道门
----------------
`dup` 只数 token 重复，`contract` 只对**同一棵生成树**（Go/C++/Dart）做字段级比对。
`apps/desktop_ui/lib` 与 `apps/android` 之间还有一类东西它俩都管不到：**手写的同语义镜像**。
实例（本门禁上线时抓到的第一条真漂移）：Dart `kAndroidCapability` 仍写着「Android 只能主控 +
信令」，而 Kotlin `ConnectScreen.Capability.ANDROID` 早在 NYCD-163/191/193 就把直连与被控端打开了；
Dart 那份表自己的注释还写着「与 ConnectScreen.Capability.ANDROID 同一份」。
两份值都在源码里、都能编译、单测各测各的——没有任何东西看它们是否还相等。

做法
----
1. 配对只在 `tools/ci/semantic_pairs.toml` 里**显式声明**：每组写清语义、两侧符号、哪一侧是真值。
   不做名字启发式：`kPairCodeMinLength` 与 `MIN_LENGTH` 名字不同，靠猜必然配错。
2. 按两侧**实际语法**取值：Dart `const` / `enum`，Kotlin `const val` / `enum class` /
   具名对象字面量字段 / 缺省参数。符号被改名或删除视为**缺失**（红），不允许静默退化成「零配对」。
3. 比对**值**：数字、字符串、JSON 常量里的字段；不比对行数、token 数或文本相似度。
4. 真值有三种：
   * `dart` / `kotlin`：另一侧跟随这一侧；
   * `fixture`：两侧都必须等于 `tests/fixtures/` 里的唯一取值来源（如配对码向量）；
   * `file`：两侧都必须等于某个单源文件（如 `VERSION`）。
   真值写错（fixture 缺 key、文件不存在）同样判红——判据的输入也要有东西看着。

用法：
    python tools/ci/semantic_sync.py                 # 全量比对
    python tools/ci/semantic_sync.py --json          # 单行 JSON（runall.py 消费）
    python tools/ci/semantic_sync.py --selftest      # 故意改一侧一个值：必须红且点名两侧 file:line
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import tempfile
import tomllib
from dataclasses import dataclass
from pathlib import Path

import gatelib

PAIRS_REL = Path("tools/ci/semantic_pairs.toml")
# 配对表本身也要有下限：写成 `[]` 或删到只剩几组，等于把门禁关掉。
MIN_PAIRS = 8


@dataclass(frozen=True)
class Hit:
    """一侧的取值与来源行。"""

    path: str
    line: int
    value: object


@dataclass(frozen=True)
class Pair:
    name: str
    category: str
    semantics: str
    truth: str
    why: str
    dart: dict
    kotlin: dict
    truth_file: str | None = None
    truth_key: str | None = None


# ---------------------------------------------------------------------------
# 词法小工具：两侧源码里的字符串都有转义与拼接，直接正则抓 `= value` 会抓错
# ---------------------------------------------------------------------------


def _match_paren(text: str, open_index: int) -> int:
    """返回与 `open_index` 处左括号配对的右括号位置；不配对返回 -1。"""
    depth = 0
    quote: str | None = None
    i = open_index
    while i < len(text):
        ch = text[i]
        if quote is not None:
            if ch == "\\":
                i += 2
                continue
            if ch == quote:
                quote = None
            i += 1
            continue
        if ch in "'\"":
            quote = ch
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def _split_top_level(text: str, separator: str = ",") -> list[str]:
    """按顶层分隔符切分：字符串、圆括号/方括号/花括号里的分隔符不切。"""
    parts: list[str] = []
    start = 0
    depth = 0
    quote: str | None = None
    i = 0
    while i < len(text):
        ch = text[i]
        if quote is not None:
            if ch == "\\":
                i += 2
                continue
            if ch == quote:
                quote = None
            i += 1
            continue
        if ch in "'\"":
            quote = ch
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == separator and depth == 0:
            parts.append(text[start:i])
            start = i + 1
        i += 1
    parts.append(text[start:])
    return parts


_DART_ESCAPES = {
    "n": "\n",
    "r": "\r",
    "t": "\t",
    "b": "\b",
    "f": "\f",
    "v": "\v",
    "\\": "\\",
    "'": "'",
    '"': '"',
    "$": "$",
}


def _unescape(raw: str) -> str:
    """解 `\\n` / `\\uXXXX` / `\\xXX` 这一组两种语言共有的转义。"""
    out: list[str] = []
    i = 0
    while i < len(raw):
        ch = raw[i]
        if ch != "\\":
            out.append(ch)
            i += 1
            continue
        if i + 1 >= len(raw):
            out.append("\\")
            break
        nxt = raw[i + 1]
        if nxt == "u" and i + 2 + 4 <= len(raw):
            out.append(chr(int(raw[i + 2 : i + 6], 16)))
            i += 6
            continue
        if nxt == "x" and i + 2 + 2 <= len(raw):
            out.append(chr(int(raw[i + 2 : i + 4], 16)))
            i += 4
            continue
        out.append(_DART_ESCAPES.get(nxt, nxt))
        i += 2
    return "".join(out)


def _string_literals(expression: str, quote: str) -> list[str]:
    """抓表达式里的字符串字面量内容（不含引号），按出现顺序。"""
    pattern = re.compile(rf"{quote}((?:\\.|[^{quote}\\])*){quote}", re.DOTALL)
    return [_unescape(match.group(1)) for match in pattern.finditer(expression)]


def _parse_scalar(expression: str, language: str) -> object | None:
    """把一个标量表达式解析成 Python 值；认不出来返回 None（调用方判缺失）。"""
    text = expression.strip()
    if not text:
        return None
    if language == "dart":
        if text.startswith(("'", '"')):
            parts = _string_literals(text, text[0])
            return "".join(parts)
    else:
        if text.startswith('"'):
            return "".join(_string_literals(text, '"'))
    lowered = text.lower()
    if lowered in ("true", "false"):
        return lowered == "true"
    number = text.replace("_", "").rstrip("LlFfDd")
    try:
        if number.lower().startswith("0x") or number.lower().startswith("-0x"):
            return int(number, 16)
        return int(number, 10)
    except ValueError:
        pass
    try:
        return float(number)
    except ValueError:
        return None


def _line_of(text: str, index: int) -> int:
    return text.count("\n", 0, index) + 1


# ---------------------------------------------------------------------------
# Dart 侧：const 声明、const 对象字面量字段、enum 成员实参
# ---------------------------------------------------------------------------

_DART_CONST_RE = re.compile(r"(?m)^[ \t]*(?:static\s+)?const\s+([^=\n]+?)=\s*")


def _dart_const_expression(text: str, symbol: str) -> tuple[int, str] | None:
    for match in _DART_CONST_RE.finditer(text):
        declaration = match.group(1).strip()
        names = re.findall(r"[A-Za-z_]\w*", declaration)
        if not names or names[-1] != symbol:
            continue
        start = match.end()
        end = _match_statement(text, start)
        return _line_of(text, start), text[start:end]
    return None


def _match_statement(text: str, start: int) -> int:
    """表达式结束位置：顶层分号；Dart/Kotlin 的 const 声明都以分号或行尾结束。"""
    i = start
    depth = 0
    quote: str | None = None
    while i < len(text):
        ch = text[i]
        if quote is not None:
            if ch == "\\":
                i += 2
                continue
            if ch == quote:
                quote = None
            i += 1
            continue
        if ch in "'\"":
            quote = ch
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == ";" and depth == 0:
            return i
        i += 1
    return len(text)


def _dart_object_field(text: str, symbol: str, field: str) -> tuple[int, object] | None:
    declaration = _dart_const_expression(text, symbol)
    if declaration is None:
        return None
    line, expression = declaration
    open_index = expression.find("(")
    if open_index < 0:
        return None
    close_index = _match_paren(expression, open_index)
    if close_index < 0:
        return None
    for part in _split_top_level(expression[open_index + 1 : close_index]):
        named = re.match(r"\s*([A-Za-z_]\w*)\s*:\s*(.*)$", part, re.DOTALL)
        if named is None or named.group(1) != field:
            continue
        value = _parse_scalar(named.group(2), "dart")
        if value is None:
            return None
        offset = expression.find(part)
        return line + _line_of(expression, offset) - 1, value
    return None


_DART_ENUM_RE = re.compile(r"(?m)^\s*enum\s+([A-Za-z_]\w*)\s*\{")


def _dart_enum_arg(text: str, enum_name: str, member: str, index: int) -> tuple[int, object] | None:
    for match in _DART_ENUM_RE.finditer(text):
        if match.group(1) != enum_name:
            continue
        open_index = text.find("{", match.start())
        close_index = _match_paren(text, open_index)
        if close_index < 0:
            return None
        body = text[open_index + 1 : close_index]
        member_match = re.search(rf"(?m)^\s*{re.escape(member)}\s*\(", body)
        if member_match is None:
            return None
        args_open = body.find("(", member_match.start())
        args_close = _match_paren(body, args_open)
        if args_close < 0:
            return None
        args = _split_top_level(body[args_open + 1 : args_close])
        if index >= len(args):
            return None
        value = _parse_scalar(args[index], "dart")
        if value is None:
            return None
        return _line_of(text, open_index + 1 + member_match.start()), value
    return None


# ---------------------------------------------------------------------------
# Kotlin 侧：const val、具名对象字面量字段、缺省参数、enum 成员实参
# ---------------------------------------------------------------------------

_KOTLIN_CONST_RE = re.compile(
    r"(?m)^[ \t]*(?:(?:private|internal|public|protected)\s+)?const\s+val\s+([A-Za-z_]\w*)"
    r"\s*(?::\s*[^=\n]+)?=\s*"
)


def _kotlin_const_expression(text: str, symbol: str) -> tuple[int, str] | None:
    for match in _KOTLIN_CONST_RE.finditer(text):
        if match.group(1) != symbol:
            continue
        start = match.end()
        end = _match_kotlin_expression(text, start)
        return _line_of(text, start), text[start:end]
    return None


def _match_kotlin_expression(text: str, start: int) -> int:
    """Kotlin 常量表达式的结束位置：顶层换行结束，但以 `+` 续行时继续。"""
    i = start
    depth = 0
    quote: str | None = None
    while i < len(text):
        ch = text[i]
        if quote is not None:
            if ch == "\\":
                i += 2
                continue
            if ch == quote:
                quote = None
            i += 1
            continue
        if ch in "\"'":
            quote = ch
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "\n" and depth == 0:
            current = text[start:i].rstrip()
            rest = text[i + 1 :]
            next_line = rest.lstrip(" \t")
            if current.endswith("+") or next_line.startswith("+"):
                i += 1
                continue
            return i
        i += 1
    return len(text)


def _kotlin_object_field(text: str, symbol: str, field: str) -> tuple[int, object] | None:
    pattern = re.compile(
        rf"(?m)^[ \t]*(?:(?:private|internal|public)\s+)?val\s+{re.escape(symbol)}\s*=\s*"
        r"[A-Za-z_][\w.]*\s*\("
    )
    match = pattern.search(text)
    if match is None:
        return None
    open_index = match.end() - 1
    close_index = _match_paren(text, open_index)
    if close_index < 0:
        return None
    body = text[open_index + 1 : close_index]
    for part in _split_top_level(body):
        named = re.match(r"\s*([A-Za-z_]\w*)\s*=\s*(.*)$", part, re.DOTALL)
        if named is None or named.group(1) != field:
            continue
        value = _parse_scalar(named.group(2), "kotlin")
        if value is None:
            return None
        offset = body.find(part)
        return _line_of(text, open_index + 1 + offset), value
    return None


_KOTLIN_PARAM_RE = re.compile(r"(?m)^[ \t]*val\s+([A-Za-z_]\w*)\s*:\s*[^=\n]+=\s*([^,\n]+)")


def _kotlin_param(text: str, symbol: str) -> tuple[int, object] | None:
    for match in _KOTLIN_PARAM_RE.finditer(text):
        if match.group(1) != symbol:
            continue
        value = _parse_scalar(match.group(2), "kotlin")
        if value is None:
            return None
        return _line_of(text, match.start()), value
    return None


_KOTLIN_ENUM_RE = re.compile(r"(?m)^\s*enum\s+class\s+([A-Za-z_]\w*)\s*(?:\([^)]*\))?\s*\{")


def _kotlin_enum_arg(text: str, enum_name: str, member: str, index: int) -> tuple[int, object] | None:
    for match in _KOTLIN_ENUM_RE.finditer(text):
        if match.group(1) != enum_name:
            continue
        open_index = text.find("{", match.start())
        close_index = _match_paren(text, open_index)
        if close_index < 0:
            return None
        body = text[open_index + 1 : close_index]
        member_match = re.search(rf"(?m)^\s*{re.escape(member)}\s*\(", body)
        if member_match is None:
            return None
        args_open = body.find("(", member_match.start())
        args_close = _match_paren(body, args_open)
        if args_close < 0:
            return None
        args = _split_top_level(body[args_open + 1 : args_close])
        if index >= len(args):
            return None
        value = _parse_scalar(args[index], "kotlin")
        if value is None:
            return None
        return _line_of(text, open_index + 1 + member_match.start()), value
    return None


# ---------------------------------------------------------------------------
# 配对与解析
# ---------------------------------------------------------------------------


def _locate(root: Path, spec: dict, language: str) -> Hit | None:
    relative = str(spec["file"])
    path = root / relative
    if not path.is_file():
        return None
    text = path.read_text(encoding="utf-8")
    kind = str(spec["kind"])
    symbol = str(spec.get("symbol", ""))
    if kind == "const":
        found = _dart_const_expression(text, symbol) if language == "dart" else _kotlin_const_expression(text, symbol)
        if found is None:
            return None
        line, expression = found
        value = _parse_scalar(expression, language)
        return None if value is None else Hit(relative, line, value)
    if kind == "object_field":
        found = (
            _dart_object_field(text, symbol, str(spec["field"]))
            if language == "dart"
            else _kotlin_object_field(text, symbol, str(spec["field"]))
        )
        return None if found is None else Hit(relative, found[0], found[1])
    if kind == "enum_arg":
        found = (
            _dart_enum_arg(text, str(spec["enum"]), str(spec["member"]), int(spec.get("index", 0)))
            if language == "dart"
            else _kotlin_enum_arg(text, str(spec["enum"]), str(spec["member"]), int(spec.get("index", 0)))
        )
        return None if found is None else Hit(relative, found[0], found[1])
    if kind == "param":
        if language != "kotlin":
            return None
        found = _kotlin_param(text, symbol)
        return None if found is None else Hit(relative, found[0], found[1])
    if kind == "json_field":
        found = _dart_const_expression(text, symbol) if language == "dart" else _kotlin_const_expression(text, symbol)
        if found is None:
            return None
        line, expression = found
        raw = "".join(_string_literals(expression, "'") if language == "dart" else _string_literals(expression, '"'))
        try:
            document = json.loads(raw)
        except ValueError:
            return None
        value: object = document
        for segment in str(spec["field"]).split("."):
            if isinstance(value, list):
                if not segment.isdigit() or int(segment) >= len(value):
                    return None
                value = value[int(segment)]
            elif isinstance(value, dict):
                if segment not in value:
                    return None
                value = value[segment]
            else:
                return None
        return Hit(relative, line, value)
    return None


def load_pairs(root: Path) -> list[Pair]:
    path = root / PAIRS_REL
    with path.open("rb") as handle:
        document = tomllib.load(handle)
    pairs: list[Pair] = []
    for entry in document.get("pair", []):
        pairs.append(
            Pair(
                name=str(entry["name"]),
                category=str(entry["category"]),
                semantics=str(entry["semantics"]),
                truth=str(entry["truth"]),
                why=str(entry.get("why", "")),
                dart=dict(entry["dart"]),
                kotlin=dict(entry["kotlin"]),
                truth_file=entry.get("truth_file"),
                truth_key=entry.get("truth_key"),
            )
        )
    return pairs


def _truth_value(root: Path, pair: Pair) -> tuple[object | None, str]:
    if pair.truth == "fixture":
        if not pair.truth_file or not pair.truth_key:
            return None, "fixture 真值必须同时声明 truth_file 与 truth_key"
        path = root / pair.truth_file
        if not path.is_file():
            return None, f"真值文件不存在：{pair.truth_file}"
        try:
            document = json.loads(path.read_text(encoding="utf-8"))
        except ValueError as error:
            return None, f"真值文件不是合法 JSON：{pair.truth_file}（{error}）"
        if pair.truth_key not in document:
            return None, f"真值文件缺 key：{pair.truth_file}#{pair.truth_key}"
        return document[pair.truth_key], ""
    if pair.truth == "file":
        if not pair.truth_file:
            return None, "file 真值必须声明 truth_file"
        path = root / pair.truth_file
        if not path.is_file():
            return None, f"真值文件不存在：{pair.truth_file}"
        return path.read_text(encoding="utf-8").strip(), ""
    return None, ""


def check(root: Path, min_pairs: int = MIN_PAIRS) -> dict:
    pairs = load_pairs(root)
    drifts: list[dict] = []
    if len(pairs) < min_pairs:
        drifts.append(
            {
                "pair": "pair_table",
                "kind": "config",
                "side": "table",
                "detail": f"配对表只有 {len(pairs)} 组，少于下限 {min_pairs}（写成空表/删组等于关门禁）",
            }
        )
    for pair in pairs:
        if not pair.why.strip():
            drifts.append(
                {
                    "pair": pair.name,
                    "kind": "config",
                    "side": "truth",
                    "detail": f"{pair.name} 缺少 why：每组必须写清哪一侧是真值以及为什么",
                }
            )
            continue
        dart = _locate(root, pair.dart, "dart")
        kotlin = _locate(root, pair.kotlin, "kotlin")
        if dart is None:
            drifts.append(
                {
                    "pair": pair.name,
                    "kind": "missing",
                    "side": "dart",
                    "detail": f"Dart 侧找不到符号 {pair.dart.get('symbol')}（{pair.dart.get('file')}）",
                }
            )
            continue
        if kotlin is None:
            drifts.append(
                {
                    "pair": pair.name,
                    "kind": "missing",
                    "side": "kotlin",
                    "detail": f"Kotlin 侧找不到符号 {pair.kotlin.get('symbol')}（{pair.kotlin.get('file')}）",
                }
            )
            continue
        truth, problem = _truth_value(root, pair)
        if problem:
            drifts.append({"pair": pair.name, "kind": "truth", "side": "truth", "detail": problem})
            continue
        mismatched = dart.value != kotlin.value
        truth_mismatched = truth is not None and (dart.value != truth or kotlin.value != truth)
        if mismatched or truth_mismatched:
            drifts.append(
                {
                    "pair": pair.name,
                    "kind": "value",
                    "side": pair.truth if pair.truth in ("dart", "kotlin") else "truth",
                    "detail": (
                        f"dart {dart.path}:{dart.line}={dart.value!r} != "
                        f"kotlin {kotlin.path}:{kotlin.line}={kotlin.value!r}"
                        + ("" if truth is None else f"；真值 {truth!r}")
                    ),
                    "dart": {"path": dart.path, "line": dart.line, "value": dart.value},
                    "kotlin": {"path": kotlin.path, "line": kotlin.line, "value": kotlin.value},
                    "truth": {"side": pair.truth, "value": truth},
                    "semantics": pair.semantics,
                    "why": pair.why,
                }
            )
    return {
        "gate": "semantic",
        "status": "fail" if drifts else "pass",
        "pairs": len(pairs),
        "drifts": drifts,
        "categories": sorted({pair.category for pair in pairs}),
    }


# ---------------------------------------------------------------------------
# 自测：故意改一侧一个值，必须红并点名两侧 file:line；改回必须绿
# ---------------------------------------------------------------------------

_SELFTEST_TOML = """[[pair]]
name = "selftest.value"
category = "selftest"
semantics = "自测用的同语义常量"
truth = "dart"
why = "自测脚手架"
dart = { file = "apps/desktop_ui/lib/selftest_value.dart", kind = "const", symbol = "kSelftestValue" }
kotlin = { file = "apps/android/app/src/main/SelftestValue.kt", kind = "const", symbol = "SELFTEST_VALUE" }
"""

_SELFTEST_DART = "const int kSelftestValue = 7;\n"
_SELFTEST_KOTLIN = "object SelftestValue {\n    const val SELFTEST_VALUE: Int = 7\n}\n"


def selftest() -> list[dict]:
    detected: list[dict] = []
    with tempfile.TemporaryDirectory(prefix="nycdesk-semantic-") as directory:
        root = Path(directory)
        (root / "tools/ci").mkdir(parents=True)
        (root / "apps/desktop_ui/lib").mkdir(parents=True)
        (root / "apps/android/app/src/main").mkdir(parents=True)
        (root / PAIRS_REL).write_text(_SELFTEST_TOML, encoding="utf-8")
        dart = root / "apps/desktop_ui/lib/selftest_value.dart"
        kotlin = root / "apps/android/app/src/main/SelftestValue.kt"
        dart.write_text(_SELFTEST_DART, encoding="utf-8")
        kotlin.write_text(_SELFTEST_KOTLIN, encoding="utf-8")

        clean = check(root, min_pairs=1)
        if clean["status"] == "pass" and clean["pairs"] == 1:
            detected.append({"fixture": "semantic_clean_pass", "detail": "未改动的一侧取值相同 → 绿"})

        kotlin.write_text(_SELFTEST_KOTLIN.replace("= 7", "= 8"), encoding="utf-8")
        drifted = check(root, min_pairs=1)
        drift = drifted["drifts"][0]["detail"] if drifted["drifts"] else ""
        if (
            drifted["status"] == "fail"
            and "apps/desktop_ui/lib/selftest_value.dart:1" in drift
            and "apps/android/app/src/main/SelftestValue.kt" in drift
            and "7" in drift
            and "8" in drift
        ):
            detected.append({"fixture": "semantic_value_drift", "detail": f"改一侧 7→8 被抓到：{drift}"})

        kotlin.write_text(_SELFTEST_KOTLIN.replace("SELFTEST_VALUE", "RENAMED_VALUE"), encoding="utf-8")
        missing = check(root, min_pairs=1)
        detail = missing["drifts"][0]["detail"] if missing["drifts"] else ""
        if missing["status"] == "fail" and missing["drifts"][0]["kind"] == "missing" and "SELFTEST_VALUE" in detail:
            detected.append({"fixture": "semantic_symbol_renamed", "detail": detail})

        too_small = check(root, min_pairs=8)
        small_detail = too_small["drifts"][0]["detail"] if too_small["drifts"] else ""
        if too_small["status"] == "fail" and "少于下限 8" in small_detail:
            detected.append({"fixture": "semantic_pair_table_too_small", "detail": small_detail})

        kotlin.write_text(_SELFTEST_KOTLIN, encoding="utf-8")
        restored = check(root, min_pairs=1)
        if restored["status"] == "pass":
            detected.append({"fixture": "semantic_restored_green", "detail": "改回原值 → 绿"})
    return detected


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="semantic_sync.py", description="跨端同语义常量一致性门禁")
    parser.add_argument("--root", default=str(gatelib.REPO_ROOT_DEFAULT), help="仓库根目录")
    parser.add_argument("--json", action="store_true", help="输出单行 JSON")
    parser.add_argument("--selftest", action="store_true", help="故意改一侧一个值：必须红并点名两侧 file:line")
    args = parser.parse_args(argv)
    root = Path(args.root).resolve()

    if args.selftest:
        detected = selftest()
        expected = 5
        if args.json:
            print(json.dumps({"gate": "semantic", "detected": detected, "expected": expected}, ensure_ascii=False))
        else:
            for item in detected:
                print(f"SELFTEST {item['fixture']} DETECTED ({item['detail']})")
            print(f"SELFTEST {len(detected)}/{expected} DETECTED -> {'OK' if len(detected) == expected else 'FAIL'}")
        return 0 if len(detected) == expected else 1

    if not (root / PAIRS_REL).is_file():
        print(f"semantic_sync: 缺少配对表 {PAIRS_REL}")
        return 1
    report = check(root)
    if args.json:
        print(json.dumps(report, ensure_ascii=False))
    else:
        print(f"semantic_sync: {report['pairs']} pairs / {len(report['drifts'])} drifts")
        for drift in report["drifts"]:
            print(f"  DRIFT {drift['pair']} [{drift['kind']}] {drift['detail']}")
            if drift.get("semantics"):
                print(f"        语义：{drift['semantics']}")
            if drift.get("why"):
                print(f"        真值：{drift['why']}")
        print(f"{'FAIL' if report['drifts'] else 'PASS'} semantic {report['pairs']} pairs")
    return 1 if report["drifts"] else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
