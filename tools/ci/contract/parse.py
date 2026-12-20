"""生成物解析：针对实际排版的正则与 parse_* 函数（格式一变就报红，不静默通过）。"""

from __future__ import annotations

import re
from pathlib import Path

from .types import int_tokens, normalise_ident

GO_CONST_BLOCK_RE = re.compile(r"(?ms)^const \((.*?)^\)$")
GO_CONST_LINE_RE = re.compile(r"^\t([A-Za-z0-9_]+) = (.+)$")
# list 型常量在 Go 里是 var（`var ReconnectBackoffMs = [2]uint32{500, 5000}`），const 块放不下
GO_CONST_VAR_RE = re.compile(r"(?m)^var ([A-Za-z0-9_]+) = (\[.*)$")
GO_STRUCT_RE = re.compile(r"(?ms)^type ([A-Za-z0-9_]+) struct \{\n(.*?)^\}$")
GO_FIELD_RE = re.compile(r'^\t([A-Za-z0-9_]+)\s+(\S+)\s+`json:"([^"]*)"`$')
GO_MSGID_CONST_RE = re.compile(r"(?m)^\tMsg([A-Za-z0-9_]+) MsgID = (\d+)$")
GO_MSGID_METHOD_RE = re.compile(
    r"(?m)^func \(m \*([A-Za-z0-9_]+)\) MessageID\(\) MsgID \{ return Msg([A-Za-z0-9_]+) \}$"
)
GO_META_RE = re.compile(
    r'(?m)^\tMsg([A-Za-z0-9_]+):\s+\{ID: Msg[A-Za-z0-9_]+, Name: "([^"]+)", '
    r'Namespace: "([^"]+)", Direction: "([^"]+)", Encoding: "([^"]+)"'
)
GO_ENUM_DECL_RE = re.compile(r"(?ms)^type ([A-Za-z0-9_]+) string\n\nconst \(\n(.*?)^\)$")
GO_ENUM_ENTRY_RE = re.compile(r'(?m)^\t([A-Za-z0-9_]+) ([A-Za-z0-9_]+) = "([^"]+)"$')
GO_ERR_CONST_RE = re.compile(r'(?m)^\t(Error[A-Za-z0-9_]+) ErrorCode = "([A-Z0-9_]+)"$')
GO_ERR_ORDER_RE = re.compile(r"(?ms)^var ErrorCodes = \[\.\.\.\][A-Za-z0-9_]+\{\n(.*?)^\}$")
GO_ERR_BOOL_MAP_RE = re.compile(r"(?ms)^var (errorRetryable|errorAdded) = map\[ErrorCode\]bool\{\n(.*?)^\}$")
GO_ERR_MAP_ENTRY_RE = re.compile(r"(?m)^\t(Error[A-Za-z0-9_]+):\s+(true|false),$")
CPP_ENUM_RE = re.compile(r"(?ms)^enum class ([A-Za-z0-9_]+) : std::uint\d+_t \{\n(.*?)^\};$")
CPP_ENUM_ENTRY_RE = re.compile(r"(?m)^  ([A-Za-z0-9_]+) = (\d+),$")
CPP_STRUCT_RE = re.compile(r"(?ms)^struct ([A-Za-z0-9_]+) \{\n(.*?)^\};$")
CPP_MEMBER_RE = re.compile(r"^  ([A-Za-z0-9_:<>, ]+?) ([A-Za-z0-9_]+)\{\};")
CPP_MSGID_REF_RE = re.compile(r"(?m)^  static constexpr MsgID kMessageId = MsgID::([A-Za-z0-9_]+);$")
CPP_CONST_LINE_RE = re.compile(r"(?m)^inline constexpr .*? (k[A-Za-z0-9_]+)(?: =|\{)(.*)$")
CPP_ERR_WIRE_RE = re.compile(r'case ErrorCode::([A-Za-z0-9_]+):\n      return "([A-Z0-9_]+)";')
CPP_SWITCH_FUNC_RE = re.compile(
    r"(?ms)^inline constexpr bool (IsRetryable|IsAddedError)\(ErrorCode code\) noexcept \{(.*?)^\}$"
)
CPP_SWITCH_CASE_RE = re.compile(r"(?m)^    case ErrorCode::([A-Za-z0-9_]+):$")
DART_CLASS_RE = re.compile(r"(?ms)^class ([A-Za-z0-9_]+) \{\n(.*?)^\}$")
DART_FIELD_RE = re.compile(r"(?m)^  final (.+?) ([A-Za-z0-9_]+);$")
DART_MSGID_RE = re.compile(r"(?m)^  static const int messageId = (\d+);$")
DART_JSON_KEY_RE = re.compile(r"(?m)^        '([A-Za-z0-9_]+)': ")
DART_CONST_RE = re.compile(r"(?m)^  static const .*? ([a-z][A-Za-z0-9_]*) = (.+);$")
DART_ENUM_RE = re.compile(r"(?ms)^enum ([A-Za-z0-9_]+) \{\n(.*?)^\}$")
DART_ENUM_ENTRY_RE = re.compile(r"(?m)^  ([a-z][A-Za-z0-9_]*)\((?:'([^']*)'|(\d+))\)[,;]$")
DART_ERR_RE = re.compile(
    r"(?m)^  ([a-z][A-Za-z0-9_]*)\(\s*'([A-Z0-9_]+)',\s*retryable: (true|false), added: (true|false)\)[,;]$"
)
def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")
def parse_go_constants(text: str) -> dict[str, list[int]]:
    """Go const 块 + list 型 var -> {归一化名: [整数...]}。"""
    table: dict[str, list[int]] = {}
    for block in GO_CONST_BLOCK_RE.finditer(text):
        for line in block.group(1).splitlines():
            match = GO_CONST_LINE_RE.match(line)
            if match is not None:
                table[normalise_ident(match.group(1))] = int_tokens(match.group(2))
    for name, value in GO_CONST_VAR_RE.findall(text):
        table[normalise_ident(name)] = int_tokens(value)
    return table
def parse_cpp_constants(text: str) -> dict[str, list[int]]:
    table: dict[str, list[int]] = {}
    for match in CPP_CONST_LINE_RE.finditer(text):
        table[normalise_ident(match.group(1))] = int_tokens(match.group(2))
    return table
def parse_dart_constants(text: str) -> dict[str, list[int]]:
    table: dict[str, list[int]] = {}
    for match in DART_CONST_RE.finditer(text):
        name = match.group(1)
        if name in ("protocolVersion", "messageCount", "errorCount"):
            continue  # 数量类常量由消息/错误检查负责
        table[normalise_ident(name)] = int_tokens(match.group(2))
    return table
def parse_go_enums(text: str) -> dict[str, list[str]]:
    """Go 字符串枚举 -> {枚举名: [wire 值...]}（文件内声明顺序）。"""
    table: dict[str, list[str]] = {}
    for match in GO_ENUM_DECL_RE.finditer(text):
        table[match.group(1)] = [wire for _const, _enum, wire in GO_ENUM_ENTRY_RE.findall(match.group(2))]
    return table
def parse_cpp_enums(text: str) -> dict[str, list[tuple[str, int]]]:
    """C++ enum class -> {枚举名: [(取值名, 数值)...]}。"""
    table: dict[str, list[tuple[str, int]]] = {}
    for match in CPP_ENUM_RE.finditer(text):
        table[match.group(1)] = [(name, int(number)) for name, number in CPP_ENUM_ENTRY_RE.findall(match.group(2))]
    return table
def parse_dart_enums(text: str) -> dict[str, list[str]]:
    """Dart 枚举 -> {枚举名: [wire 值...]}。"""
    table: dict[str, list[str]] = {}
    for match in DART_ENUM_RE.finditer(text):
        values: list[str] = []
        for _ident, wire, number in DART_ENUM_ENTRY_RE.findall(match.group(2)):
            values.append(wire if wire else number)
        table[match.group(1)] = values
    return table
def parse_go_messages(text: str) -> tuple[dict[int, list[tuple[str, str, str]]], list[str]]:
    """Go 消息结构体 -> {消息 id: [(字段名, Go 类型, json 名)...]}，附解析问题。"""
    problems: list[str] = []
    const_ids = {name: int(number) for name, number in GO_MSGID_CONST_RE.findall(text)}
    struct_to_const = dict(GO_MSGID_METHOD_RE.findall(text))
    structs = {name: body for name, body in GO_STRUCT_RE.findall(text)}
    table: dict[int, list[tuple[str, str, str]]] = {}
    for struct, const in struct_to_const.items():
        message_id = const_ids.get(const)
        if message_id is None:
            problems.append(f"结构体 {struct} 的 MessageID() 返回未知常量 Msg{const}")
            continue
        if struct not in structs:
            problems.append(f"MessageID() 引用了不存在的结构体 {struct}")
            continue
        fields: list[tuple[str, str, str]] = []
        for line in structs[struct].splitlines():
            match = GO_FIELD_RE.match(line)
            if match is not None:
                json_name = match.group(3).split(",")[0]
                fields.append((match.group(1), match.group(2), json_name))
        table[message_id] = fields
    return table, problems
def parse_cpp_messages(text: str) -> tuple[dict[int, list[tuple[str, str]]], list[str]]:
    """C++ 消息结构体 -> {消息 id: [(字段名, C++ 类型)...]}，附解析问题。"""
    problems: list[str] = []
    enum_values = {name: number for name, number in parse_cpp_enums(text).get("MsgID", [])}
    table: dict[int, list[tuple[str, str]]] = {}
    for struct, body in CPP_STRUCT_RE.findall(text):
        ref = CPP_MSGID_REF_RE.search(body)
        if ref is None:
            continue  # 非消息结构体（如 Candidate / MediaHeader）
        message_id = enum_values.get(ref.group(1))
        if message_id is None:
            problems.append(f"结构体 {struct} 的 kMessageId 引用了未知 MsgID::{ref.group(1)}")
            continue
        fields: list[tuple[str, str]] = []
        for line in body.splitlines():
            match = CPP_MEMBER_RE.match(line)
            if match is not None:
                fields.append((match.group(2), match.group(1).strip()))
        table[message_id] = fields
    return table, problems
def parse_dart_messages(text: str) -> tuple[dict[int, tuple[list[str], list[str]]], list[str]]:
    """Dart 消息类 -> {消息 id: ([wire 字段名...], [Dart 声明类型...])}，附解析问题。"""
    problems: list[str] = []
    table: dict[int, tuple[list[str], list[str]]] = {}
    for class_name, body in DART_CLASS_RE.findall(text):
        id_match = DART_MSGID_RE.search(body)
        if id_match is None:
            continue
        message_id = int(id_match.group(1))
        wire_names = DART_JSON_KEY_RE.findall(body)
        declared = [field_type for field_type, _name in DART_FIELD_RE.findall(body)]
        if not wire_names:
            problems.append(f"类 {class_name} 缺少 toJson 字段表（无法校验 wire 字段名）")
            continue
        table[message_id] = (wire_names, declared)
    return table, problems
def parse_go_errors(text: str) -> dict[str, object]:
    """Go 错误码：const 名 -> wire、声明顺序、retryable/added 映射。"""
    const_to_wire = dict(GO_ERR_CONST_RE.findall(text))
    order_block = GO_ERR_ORDER_RE.search(text)
    order = (
        [item.strip().rstrip(",") for item in order_block.group(1).splitlines() if item.strip()]
        if order_block
        else []
    )
    flags: dict[str, dict[str, bool]] = {"errorRetryable": {}, "errorAdded": {}}
    for name, body in GO_ERR_BOOL_MAP_RE.findall(text):
        for entry, value in GO_ERR_MAP_ENTRY_RE.findall(body):
            flags[name][entry] = value == "true"
    return {
        "const_to_wire": const_to_wire,
        "order": order,
        "retryable": flags["errorRetryable"],
        "added": flags["errorAdded"],
    }
def parse_cpp_errors(text: str) -> dict[str, object]:
    """C++ 错误码：取值名 -> id、取值名 -> wire、retryable/added 集合。"""
    entries = parse_cpp_enums(text).get("ErrorCode", [])
    id_by_name = {name: number for name, number in entries}
    wire_by_name = dict(CPP_ERR_WIRE_RE.findall(text))
    switches: dict[str, set[str]] = {"IsRetryable": set(), "IsAddedError": set()}
    for function, body in CPP_SWITCH_FUNC_RE.findall(text):
        switches[function] = set(CPP_SWITCH_CASE_RE.findall(body))
    return {
        "order": [name for name, _number in entries],
        "id_by_name": id_by_name,
        "wire_by_name": wire_by_name,
        "retryable": switches["IsRetryable"],
        "added": switches["IsAddedError"],
    }
def parse_dart_errors(text: str) -> list[tuple[str, str, bool, bool]]:
    """Dart 错误码 -> [(标识, wire, retryable, added)...]（声明顺序）。"""
    return [
        (ident, wire, retryable == "true", added == "true")
        for ident, wire, retryable, added in DART_ERR_RE.findall(text)
    ]
