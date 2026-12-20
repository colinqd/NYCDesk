"""TOML 类型 → 各语言类型的**独立**映射（刻意不复用生成器的表，防止生成器自证）。"""

from __future__ import annotations

import re

_GO_SCALARS = {
    "u8": "uint8",
    "u16": "uint16",
    "u32": "uint32",
    "u64": "uint64",
    "i16": "int16",
    "i32": "int32",
    "f32": "float32",
    "bool": "bool",
    "string": "string",
    "bytes": "[]byte",
}
_CPP_SCALARS = {
    "u8": "std::uint8_t",
    "u16": "std::uint16_t",
    "u32": "std::uint32_t",
    "u64": "std::uint64_t",
    "i16": "std::int16_t",
    "i32": "std::int32_t",
    "f32": "float",
    "bool": "bool",
    "string": "std::string",
    "bytes": "std::vector<std::uint8_t>",
}
_DART_SCALARS = {
    "u8": "int",
    "u16": "int",
    "u32": "int",
    "u64": "int",
    "i16": "int",
    "i32": "int",
    "f32": "double",
    "bool": "bool",
    "string": "String",
    "bytes": "List<int>",
}
def split_type(type_text: str) -> tuple[str, str]:
    """`list<u8>` -> ("list","u8")；`enum:Role` -> ("enum","Role")；`Candidate` -> ("struct","Candidate")。

    结构体类型（TOML 里手写 `list<Candidate>`）在三语言里都保持原名，因此单独归为 struct 一类。
    """
    if type_text.startswith("list<") and type_text.endswith(">"):
        return "list", type_text[len("list<") : -1]
    if type_text.startswith("enum:"):
        return "enum", type_text[len("enum:") :]
    if type_text[:1].isupper():
        return "struct", type_text
    return type_text, ""
def go_type(type_text: str) -> str:
    kind, arg = split_type(type_text)
    if kind == "list":
        return "[]" + go_type(arg)
    if kind in ("enum", "struct"):
        return arg
    return _GO_SCALARS[kind]
def cpp_type(type_text: str) -> str:
    kind, arg = split_type(type_text)
    if kind == "list":
        return "std::vector<" + cpp_type(arg) + ">"
    if kind in ("enum", "struct"):
        return arg
    return _CPP_SCALARS[kind]
def dart_type(type_text: str) -> str:
    kind, arg = split_type(type_text)
    if kind == "list":
        return "List<" + dart_type(arg) + ">"
    if kind in ("enum", "struct"):
        return arg
    return _DART_SCALARS[kind]
def normalise_ident(name: str) -> str:
    """常量名归一：`control_port_tcp` / `ControlPortTCP` / `kControlPortTcp` / `controlPortTcp` 全等。"""
    if len(name) > 1 and name[0] == "k" and name[1].isupper():
        name = name[1:]
    return re.sub(r"[^a-z0-9]", "", name.lower())
def int_tokens(text: str) -> list[int]:
    """抽取一串整数（忽略 `uint32`、`2u` 之类的类型/后缀噪声）。"""
    cleaned = re.sub(r"^\[\d+\][A-Za-z0-9_]*", "", text.strip())
    return [int(item) for item in re.findall(r"-?\d+", cleaned)]
