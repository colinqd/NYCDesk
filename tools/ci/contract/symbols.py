"""枚举与常量：三语言的名字、顺序、wire 值逐项比对。"""

from __future__ import annotations

from .common import seq_problems, verdict
from .model import Artifacts, Check, Expected
from .parse import (
    parse_cpp_constants,
    parse_cpp_enums,
    parse_dart_constants,
    parse_dart_enums,
    parse_go_constants,
    parse_go_enums,
    read_text,
)
from .types import normalise_ident


def check_constants(artifacts: Artifacts, expected: Expected) -> list[Check]:
    """全部常量：名字（归一化）与值，三语言逐一比对。"""
    checks: list[Check] = []
    languages = (
        ("go", artifacts.go_consts, parse_go_constants),
        ("cpp", artifacts.cpp_protocol, parse_cpp_constants),
        ("dart", artifacts.dart_messages, parse_dart_constants),
    )
    for language, path, parser in languages:
        name = f"{language}_constants"
        if not path.is_file():
            checks.append(Check(name, False, f"缺少生成物 {path.name}"))
            continue
        table = parser(read_text(path))
        problems: list[str] = []
        for constant in expected.constants:
            if isinstance(constant.value, list) and any(isinstance(item, str) for item in constant.value):
                continue  # 字符串列表常量由 check_capability_prefixes 单独断言
            key = normalise_ident(constant.key)
            if key not in table:
                problems.append(f"缺少常量 {constant.key}")
                continue
            want = constant.value if isinstance(constant.value, list) else [constant.value]
            got = table[key]
            if got != [int(item) for item in want]:
                problems.append(f"{constant.key} 值 {got} != schema {want}")
        checks.append(verdict(name, problems, f"{len(expected.constants)} 个常量名与值全等"))
    return checks
def check_enums(artifacts: Artifacts, expected: Expected) -> list[Check]:
    """全部枚举：取值名 + 顺序 + wire 值（C++ 另校验数值 == 下标）。"""
    checks: list[Check] = []
    languages = (
        ("go", artifacts.go_enums, "go"),
        ("cpp", artifacts.cpp_protocol, "cpp"),
        ("dart", artifacts.dart_messages, "dart"),
    )
    for language, path, kind in languages:
        name = f"{language}_enums"
        if not path.is_file():
            checks.append(Check(name, False, f"缺少生成物 {path.name}"))
            continue
        text = read_text(path)
        problems: list[str] = []
        if kind == "go":
            table = {key: list(value) for key, value in parse_go_enums(text).items()}
        elif kind == "cpp":
            table = {key: [entry for entry, _number in value] for key, value in parse_cpp_enums(text).items()}
            numbers = {key: [number for _entry, number in value] for key, value in parse_cpp_enums(text).items()}
        else:
            table = {key: list(value) for key, value in parse_dart_enums(text).items()}
        for enum in expected.enums:
            if enum.name not in table:
                problems.append(f"缺少枚举 {enum.name}")
                continue
            problems.extend(seq_problems(f"{enum.name}", table[enum.name], list(enum.values)))
            if kind == "cpp" and numbers.get(enum.name) != list(range(len(enum.values))):
                problems.append(f"{enum.name} 数值 {numbers.get(enum.name)} != 0..{len(enum.values) - 1}")
        total = sum(len(enum.values) for enum in expected.enums)
        checks.append(verdict(name, problems, f"{len(expected.enums)} 个枚举 × {total} 个取值，顺序与 wire 值全等"))
    return checks
