#!/usr/bin/env python
"""F1 独立复验：reply 消息（id 108..112）的三语言字段表 vs schema 单一事实源。

刻意不复用 protocol/codegen/model.py —— 用 tomllib 直读 TOML、用正则解析三份生成物，
这样"生成器自己有 bug 所以三方一起错"这种情况才会被抓住（复用 model.py 就跟着一起错）。
"""

from __future__ import annotations

import pathlib
import re
import sys
import tomllib

ROOT = pathlib.Path(__file__).resolve().parents[3]
SCHEMA = ROOT / "protocol/schema/protocol.toml"
GO = ROOT / "server/signaling/internal/protocol/messages_gen.go"
HPP = ROOT / "native/common/include/nycdesk/protocol_gen.hpp"
DART = ROOT / "apps/desktop_ui/lib/protocol/gen/messages_gen.dart"

failures: list[str] = []
checks = 0


def check(cond: bool, msg: str) -> None:
    global checks
    checks += 1
    if not cond:
        failures.append(msg)


def snake_to_pascal(name: str) -> str:
    return "".join(part.capitalize() for part in name.split("_"))


def camel(name: str) -> str:
    parts = name.split("_")
    return parts[0] + "".join(p.capitalize() for p in parts[1:])


def main() -> int:
    schema = tomllib.loads(SCHEMA.read_text(encoding="utf-8"))
    signaling = schema["signaling"]

    replies = {name: spec for name, spec in signaling.items() if name.endswith("_reply")}
    check(len(replies) == 5, f"schema 里 reply 消息数 = {len(replies)}，期望 5（F1 成对约定）")

    go_text = GO.read_text(encoding="utf-8")
    hpp_text = HPP.read_text(encoding="utf-8")
    dart_text = DART.read_text(encoding="utf-8")

    for name, spec in sorted(replies.items(), key=lambda kv: kv[1]["id"]):
        fields = list(spec["fields"].keys())
        msg_id = spec["id"]
        struct_name = "Signaling" + snake_to_pascal(name)

        # 1) Go：struct 的 json tag 必须与 schema 字段逐字相同、顺序一致
        go_block = re.search(
            rf"type {struct_name} struct \{{(.*?)\n\}}", go_text, re.S
        )
        check(go_block is not None, f"Go 缺少 struct {struct_name}（id={msg_id}）")
        if go_block:
            go_fields = re.findall(r'`json:"([a-z0-9_]+)(?:,[a-z,]+)?"`', go_block.group(1))
            check(
                go_fields == fields,
                f"Go {struct_name} 字段 {go_fields} != schema {fields}",
            )

        # 2) Go 的消息 ID 常量
        check(
            re.search(rf"Msg{struct_name} MsgID = {msg_id}\b", go_text) is not None,
            f"Go 常量 Msg{struct_name} 不等于 {msg_id}",
        )

        # 3) C++：struct 成员名（snake_case）必须与 schema 相同且顺序一致
        cpp_block = re.search(
            rf"struct {struct_name} \{{(.*?)\n\}};", hpp_text, re.S
        )
        check(cpp_block is not None, f"C++ 缺少 struct {struct_name}")
        if cpp_block:
            cpp_fields = re.findall(r"^\s+\S+ ([a-z0-9_]+)\{\};", cpp_block.group(1), re.M)
            check(
                cpp_fields == fields,
                f"C++ {struct_name} 字段 {cpp_fields} != schema {fields}",
            )
        check(
            re.search(rf"{struct_name} = {msg_id}\b", hpp_text) is not None,
            f"C++ 枚举值 {struct_name} 不等于 {msg_id}",
        )

        # 4) Dart：toJson 的键必须与 schema 字段逐字相同、顺序一致
        dart_block = re.search(
            rf"class {struct_name} \{{(.*?)\n\}}", dart_text, re.S
        )
        check(dart_block is not None, f"Dart 缺少 class {struct_name}")
        if dart_block:
            body = dart_block.group(1)
            to_json = re.search(r"toJson\(\) => <String, dynamic>\{(.*?)\};", body, re.S)
            check(to_json is not None, f"Dart {struct_name} 缺 toJson")
            if to_json:
                dart_keys = re.findall(r"'([a-z0-9_]+)':", to_json.group(1))
                check(
                    dart_keys == fields,
                    f"Dart {struct_name}.toJson 键 {dart_keys} != schema {fields}",
                )
            check(
                f"static const int messageId = {msg_id};" in body,
                f"Dart {struct_name}.messageId 不等于 {msg_id}",
            )
            for field in fields:
                check(
                    f"this.{camel(field)}" in body,
                    f"Dart {struct_name} 构造参数缺 {camel(field)}",
                )

    print(f"reply 消息：{len(replies)} 条（id {min(r['id'] for r in replies.values())}"
          f"..{max(r['id'] for r in replies.values())}）")
    print(f"断言 {checks} 条，失败 {len(failures)} 条")
    for f in failures:
        print(f"  [FAIL] {f}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
