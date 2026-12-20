"""错误码：名字 / id / retryable / added 三语言逐一比对。"""

from __future__ import annotations

from .common import seq_problems, verdict
from .model import Artifacts, Check, Expected
from .parse import parse_cpp_errors, parse_dart_errors, parse_go_errors, read_text


def check_errors(artifacts: Artifacts, expected: Expected) -> list[Check]:
    """全部错误码：名字 / id / retryable / added，三语言逐一比对。"""
    checks: list[Check] = []
    want_names = [error.name for error in expected.errors]
    want_flags = {error.name: (error.retryable, error.added) for error in expected.errors}

    if not artifacts.go_errors.is_file():
        checks.append(Check("go_errors", False, "缺少 errors_gen.go"))
    else:
        parsed = parse_go_errors(read_text(artifacts.go_errors))
        const_to_wire: dict[str, str] = parsed["const_to_wire"]  # type: ignore[assignment]
        problems: list[str] = []
        problems.extend(seq_problems("wire 名", sorted(set(const_to_wire.values())), sorted(want_names)))
        order_wires = [const_to_wire.get(item, f"<未知 {item}>") for item in parsed["order"]]  # type: ignore[union-attr]
        problems.extend(seq_problems("声明顺序", order_wires, want_names))
        wire_to_const = {wire: const for const, wire in const_to_wire.items()}
        for error_name, (retryable, added) in want_flags.items():
            const = wire_to_const.get(error_name)
            if const is None:
                continue
            # errorAdded 是稀疏表（只列真值，缺省即 false），因此必须按「缺失=False」解释
            if bool(parsed["retryable"].get(const, False)) != retryable:  # type: ignore[union-attr]
                problems.append(f"{error_name} retryable={parsed['retryable'].get(const)} != {retryable}")  # type: ignore[union-attr]
            if bool(parsed["added"].get(const, False)) != added:  # type: ignore[union-attr]
                problems.append(f"{error_name} added={parsed['added'].get(const)} != {added}")  # type: ignore[union-attr]
        checks.append(verdict("go_errors", problems, f"{len(want_names)} 条错误码名/顺序/retryable/added 全等"))

    if not artifacts.cpp_errors.is_file():
        checks.append(Check("cpp_errors", False, "缺少 errors_gen.hpp"))
    else:
        parsed = parse_cpp_errors(read_text(artifacts.cpp_errors))
        problems = []
        wire_by_name: dict[str, str] = parsed["wire_by_name"]  # type: ignore[assignment]
        id_by_name: dict[str, int] = parsed["id_by_name"]  # type: ignore[assignment]
        problems.extend(seq_problems("wire 名", sorted(set(wire_by_name.values())), sorted(want_names)))
        problems.extend(
            seq_problems(
                "声明顺序",
                [wire_by_name.get(item, f"<未知 {item}>") for item in parsed["order"]],  # type: ignore[union-attr]
                want_names,
            )
        )
        enum_name_by_wire = {wire: name for name, wire in wire_by_name.items()}
        for error in expected.errors:
            enum_name = enum_name_by_wire.get(error.name)
            if enum_name is None:
                problems.append(f"{error.name} 缺少 ErrorCodeName 分支")
                continue
            if id_by_name.get(enum_name) != error.id:
                problems.append(f"{error.name} id={id_by_name.get(enum_name)} != {error.id}")
            if (enum_name in parsed["retryable"]) != error.retryable:  # type: ignore[operator]
                problems.append(f"{error.name} retryable 不符")
            if (enum_name in parsed["added"]) != error.added:  # type: ignore[operator]
                problems.append(f"{error.name} added 不符")
        checks.append(verdict("cpp_errors", problems, f"{len(want_names)} 条错误码名/id/retryable/added 全等"))

    if not artifacts.dart_errors.is_file():
        checks.append(Check("dart_errors", False, "缺少 errors_gen.dart"))
    else:
        rows = parse_dart_errors(read_text(artifacts.dart_errors))
        problems = []
        problems.extend(seq_problems("wire 名", [row[1] for row in rows], want_names))
        for _ident, wire, retryable, added in rows:
            want = want_flags.get(wire)
            if want is None:
                problems.append(f"多出错误码 {wire}")
            elif (retryable, added) != want:
                problems.append(f"{wire} 标志 {retryable}/{added} != {want[0]}/{want[1]}")
        checks.append(verdict("dart_errors", problems, f"{len(want_names)} 条错误码名/顺序/retryable/added 全等"))
    return checks
