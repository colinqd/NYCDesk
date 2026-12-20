"""消息字段：全部消息 × 全部字段的名字/数量/顺序/类型逐项比对。"""

from __future__ import annotations

from .common import seq_problems, verdict
from .model import Artifacts, Check, Expected
from .parse import GO_META_RE, GO_MSGID_CONST_RE, parse_cpp_messages, parse_dart_messages, parse_go_messages, read_text
from .types import cpp_type, dart_type, go_type


def check_messages(artifacts: Artifacts, expected: Expected) -> list[Check]:
    """全部消息 × 全字段：名字 / 数量 / 顺序 / 类型逐项比对。"""
    checks: list[Check] = []

    go_path = artifacts.go_messages
    if not go_path.is_file():
        checks.append(Check("go_messages", False, f"缺少生成物 {go_path.name}"))
    else:
        go_text = read_text(go_path)
        table, problems = parse_go_messages(go_text)
        for message in expected.messages:
            actual = table.get(message.id)
            if actual is None:
                problems.append(f"id={message.id} {message.namespace}.{message.name} 缺少 Go 结构体")
                continue
            problems.extend(
                seq_problems(
                    f"id={message.id} 字段名",
                    [item[2] for item in actual],
                    [f.name for f in message.fields],
                )
            )
            problems.extend(
                seq_problems(
                    f"id={message.id} 字段类型",
                    [item[1] for item in actual],
                    [go_type(f.type) for f in message.fields],
                )
            )
        checks.append(
            verdict(
                "go_messages",
                problems,
                f"{len(expected.messages)} 条消息 × {expected.field_total} 字段，名字/顺序/类型全等",
            )
        )

        meta_problems: list[str] = []
        const_ids = {name: int(number) for name, number in GO_MSGID_CONST_RE.findall(go_text)}
        meta = {
            const_ids[const]: (name, namespace, direction, encoding)
            for const, name, namespace, direction, encoding in GO_META_RE.findall(go_text)
            if const in const_ids
        }
        for message in expected.messages:
            want = (message.name, message.namespace, message.direction, message.encoding)
            got = meta.get(message.id)
            if got is None:
                meta_problems.append(f"id={message.id} 缺少 meta 表条目")
            elif got != want:
                meta_problems.append(f"id={message.id} meta {got} != schema {want}")
        checks.append(
            verdict(
                "go_message_meta",
                meta_problems,
                f"{len(expected.messages)} 条 meta（名/命名空间/方向/编码）全等",
            )
        )

    cpp_path = artifacts.cpp_protocol
    if not cpp_path.is_file():
        checks.append(Check("cpp_messages", False, f"缺少生成物 {cpp_path.name}"))
    else:
        table, problems = parse_cpp_messages(read_text(cpp_path))
        for message in expected.messages:
            actual = table.get(message.id)
            if actual is None:
                problems.append(f"id={message.id} {message.namespace}.{message.name} 缺少 C++ 结构体")
                continue
            problems.extend(
                seq_problems(
                    f"id={message.id} 字段名",
                    [item[0] for item in actual],
                    [f.name for f in message.fields],
                )
            )
            problems.extend(
                seq_problems(
                    f"id={message.id} 字段类型",
                    [item[1] for item in actual],
                    [cpp_type(f.type) for f in message.fields],
                )
            )
        checks.append(
            verdict(
                "cpp_messages",
                problems,
                f"{len(expected.messages)} 条消息 × {expected.field_total} 字段，名字/顺序/类型全等",
            )
        )

    dart_path = artifacts.dart_messages
    if not dart_path.is_file():
        checks.append(Check("dart_messages", False, f"缺少生成物 {dart_path.name}"))
    else:
        table, problems = parse_dart_messages(read_text(dart_path))
        for message in expected.messages:
            actual = table.get(message.id)
            if actual is None:
                problems.append(f"id={message.id} {message.namespace}.{message.name} 缺少 Dart 类")
                continue
            wire_names, declared = actual
            problems.extend(seq_problems(f"id={message.id} wire 字段名", wire_names, [f.name for f in message.fields]))
            problems.extend(
                seq_problems(
                    f"id={message.id} 字段类型",
                    declared,
                    [dart_type(f.type) for f in message.fields],
                )
            )
        checks.append(
            verdict(
                "dart_messages",
                problems,
                f"{len(expected.messages)} 条消息 × {expected.field_total} 字段，wire 名/顺序/类型全等",
            )
        )
    return checks
