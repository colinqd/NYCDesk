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
# 配对表的下限**按类别**记在配对表自己的 `[floors]` 里，不在这里写一个总数常量。
#
# 为什么不是「总数 ≥ 44」：那种写法一次读懂就再没人看，而且挡不住「同一类别里复制粘贴凑数」。
# 为什么不是「总数 ≥ 8」（2026-12-13 之前的 MIN_PAIRS）：44 组能删到 8 组还不红 —— 删掉的
# 36 个事实没有东西在守。现在的判据是「每一类都不少于它自己的下限」，删掉任何一组都会让它
# 那一类低于下限，报错还点名是哪一类。
#
# 这些数字为什么是下限而不是快照：每类里的每一组钉的是**不同的事实**（不同符号、不同单位、
# 不同错误码、不同真值来源），不是同一事实的重复写法；所以「删掉一组」= 少钉一个事实，必须
# 有人解释；而「新增一组」是正常工作，不需要动下限。
FLOORS_KEY = "floors"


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


def load_document(root: Path) -> dict:
    """配对表的原始 TOML（`pair` 数组 + `[floors]` 下限表，同一个文件）。"""
    with (root / PAIRS_REL).open("rb") as handle:
        return tomllib.load(handle)


def load_pairs(root: Path) -> list[Pair]:
    document = load_document(root)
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


def load_floors(root: Path) -> dict[str, int]:
    """按类别的下限表。缺表返回空 dict —— `check` 把空表判红（没有下限就等于关门禁）。"""
    raw = load_document(root).get(FLOORS_KEY) or {}
    return {str(name): int(value) for name, value in raw.items()}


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


def check(root: Path, floors: dict[str, int] | None = None) -> dict:
    pairs = load_pairs(root)
    declared = load_floors(root) if floors is None else dict(floors)
    drifts: list[dict] = []
    counts: dict[str, int] = {}
    for pair in pairs:
        counts[pair.category] = counts.get(pair.category, 0) + 1
    if not declared:
        drifts.append(
            {
                "pair": "pair_table",
                "kind": "config",
                "side": "table",
                "detail": (
                    "配对表没有 [floors] 下限表：没有下限时删组不会被发现"
                    "（44 组删到 8 组也全绿是 2026-12-13 之前的真实缺陷）"
                ),
            }
        )
    for category, floor in sorted(declared.items()):
        actual = counts.get(category, 0)
        if actual < floor:
            drifts.append(
                {
                    "pair": f"category:{category}",
                    "kind": "config",
                    "side": "table",
                    "detail": (
                        f"类别 {category} 只剩 {actual} 组，少于下限 {floor}："
                        "每一组钉的是不同的事实，删组等于少钉一个（要删就同时改 [floors] 并写理由）"
                    ),
                }
            )
    for category in sorted(set(counts) - set(declared)):
        drifts.append(
            {
                "pair": f"category:{category}",
                "kind": "config",
                "side": "table",
                "detail": f"类别 {category} 没有下限：新类别必须在 [floors] 里写明它至少要有几组",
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
        "floors": dict(sorted(declared.items())),
        "floor_total": sum(declared.values()),
    }


# ---------------------------------------------------------------------------
# 自测：故意改一侧一个值，必须红并点名两侧 file:line；改回必须绿
# ---------------------------------------------------------------------------

_SELFTEST_PAIR = """[[pair]]
name = "selftest.value"
category = "selftest"
semantics = "自测用的同语义常量"
truth = "dart"
why = "自测脚手架"
dart = { file = "apps/desktop_ui/lib/selftest_value.dart", kind = "const", symbol = "kSelftestValue" }
kotlin = { file = "apps/android/app/src/main/SelftestValue.kt", kind = "const", symbol = "SELFTEST_VALUE" }
"""

_SELFTEST_PAIR_OTHER_CATEGORY = _SELFTEST_PAIR.replace('category = "selftest"', 'category = "unlisted"')

_SELFTEST_FLOORS = """
[floors]
selftest = 1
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
        (root / PAIRS_REL).write_text(_SELFTEST_PAIR + _SELFTEST_FLOORS, encoding="utf-8")
        dart = root / "apps/desktop_ui/lib/selftest_value.dart"
        kotlin = root / "apps/android/app/src/main/SelftestValue.kt"
        dart.write_text(_SELFTEST_DART, encoding="utf-8")
        kotlin.write_text(_SELFTEST_KOTLIN, encoding="utf-8")

        clean = check(root)
        if clean["status"] == "pass" and clean["pairs"] == 1:
            detected.append({"fixture": "semantic_clean_pass", "detail": "未改动的一侧取值相同 → 绿"})

        kotlin.write_text(_SELFTEST_KOTLIN.replace("= 7", "= 8"), encoding="utf-8")
        drifted = check(root)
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
        missing = check(root)
        detail = missing["drifts"][0]["detail"] if missing["drifts"] else ""
        if missing["status"] == "fail" and missing["drifts"][0]["kind"] == "missing" and "SELFTEST_VALUE" in detail:
            detected.append({"fixture": "semantic_symbol_renamed", "detail": detail})

        kotlin.write_text(_SELFTEST_KOTLIN, encoding="utf-8")

        # 删组（44 → 43 的最小复现）：下限还在，表里少了一组 → 必须点名类别判红。
        (root / PAIRS_REL).write_text(_SELFTEST_FLOORS, encoding="utf-8")
        deleted = check(root)
        deleted_detail = deleted["drifts"][0]["detail"] if deleted["drifts"] else ""
        if deleted["status"] == "fail" and "只剩 0 组，少于下限 1" in deleted_detail:
            detected.append({"fixture": "semantic_pair_deleted", "detail": deleted_detail})

        # 没登记下限的类别：新类别不许「自带下限缺失」地混进来。
        (root / PAIRS_REL).write_text(_SELFTEST_PAIR_OTHER_CATEGORY + _SELFTEST_FLOORS, encoding="utf-8")
        undeclared = check(root)
        undeclared_hits = [item["detail"] for item in undeclared["drifts"] if "没有下限" in item["detail"]]
        if undeclared["status"] == "fail" and undeclared_hits:
            detected.append({"fixture": "semantic_category_without_floor", "detail": undeclared_hits[0]})

        # 整张下限表被删：没有下限就等于关门禁。
        (root / PAIRS_REL).write_text(_SELFTEST_PAIR, encoding="utf-8")
        no_floors = check(root)
        no_floors_detail = no_floors["drifts"][0]["detail"] if no_floors["drifts"] else ""
        if no_floors["status"] == "fail" and "没有 [floors] 下限表" in no_floors_detail:
            detected.append({"fixture": "semantic_floors_missing", "detail": no_floors_detail})

        (root / PAIRS_REL).write_text(_SELFTEST_PAIR + _SELFTEST_FLOORS, encoding="utf-8")
        restored = check(root)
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
        # 七条：清绿 / 值漂移 / 符号改名 / 删组 / 类别没下限 / 整张下限表被删 / 改回变绿。
        expected = 7
        all_detected = len(detected) == expected
        if args.json:
            print(
                json.dumps(
                    {
                        "gate": "semantic",
                        "selftest": True,
                        "detected": detected,
                        "expected": expected,
                        "all_detected": all_detected,
                    },
                    ensure_ascii=False,
                )
            )
        else:
            for item in detected:
                print(f"SELFTEST {item['fixture']} DETECTED ({item['detail']})")
            print(f"SELFTEST {len(detected)}/{expected} DETECTED -> {'OK' if all_detected else 'FAIL'}")
        return 0 if all_detected else 1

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
