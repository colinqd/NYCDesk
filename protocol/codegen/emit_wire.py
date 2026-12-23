#!/usr/bin/env python3
"""wire 契约夹具生成器：`protocol/schema/*.toml` -> `tests/contract/fixtures/kotlin/<ns>.<msg>.json`。

为什么要有这一层（R-05 的根因）
-------------------------------
协议一族原本有四份各自实现的判别表（native `protocol_dispatch.hpp`、Kotlin
`FileMsg/FileBrowseMsg/FileOpsMsg`、`SessionClient` 前筛），而 Kotlin 的用例只对照
自己写死的期望值。于是「必填键少一个」这种漂移在一端能全绿通过，在真机上表现为超时
（#79）或状态消失（R-02）。夹具把「每条消息的 required 键集」变成两端都能读的**同一份
事实**：Kotlin 用例断言自己构造的 JSON 是它的超集，native 用例把它的最小合法实例喂给
`Decode<Msg>Ex`、把缺键反例断言为 InvalidArgument。

生成的是**数据**而不是代码：JSON 不能带 `// Code generated` 注释，所以夹具的生成标记由
manifest 的 sha256 与 `gen.py --check` 的字节级比对承担（手改任何一个字节都会红）。

内容（每条消息一份）：
  * `required`     —— schema `required = true` 的键，按声明顺序；
  * `enum_fields`  —— 本条消息涉及的枚举字段：枚举名、wire 取值表、最小合法实例用的值；
  * `valid`        —— 只含必填键的最小合法实例（枚举取首个 wire 名、bytes 取非空 base64）；
  * `empty_valid`  —— 含 `allow_empty` 字段时：与 `valid` 同键集，把 allow_empty 列表置 `[]`；
    没有 allow_empty 字段时为 null（空表合法这一半不能只靠 valid 的非空样例去猜）；
  * `missing`      —— 从 `valid` 删掉最后一个必填键的反例；无必填键的消息为 null；
  * `missing_key`  —— 被删掉的键名。
"""

from __future__ import annotations

import json
from pathlib import Path

import model  # noqa: E402

FIXTURE_DIR = Path("tests/contract/fixtures/kotlin")

# 最小合法实例里标量的占位值。字符串必须非空（解码器对 required string 判空即拒），
# bytes 必须是**非空**规范 base64（"AA==" = 单字节 0x00）。
_PLACEHOLDERS: dict[str, object] = {
    "string": "wire",
    "bytes": "AA==",
    "bool": False,
    "u8": 0,
    "u16": 0,
    "u32": 0,
    "u64": 0,
    "i16": 0,
    "i32": 0,
    "f32": 0.0,
}


def _minimal(type_text: str, schema: model.Schema) -> object:
    """按类型造一个能通过任一语言解码器的最小合法值（列表取非空样例）。"""
    kind, arg = model.parse_type(type_text)
    if kind == "scalar":
        return _PLACEHOLDERS[arg]
    if kind == "enum":
        return schema.enums[arg][0]
    if kind == "list":
        # required 且未标 allow_empty 的 list 在解码器里判「不得为空」，所以至少一个元素；
        # allow_empty 列表的空表形态由 _minimal_field(empty_allow_lists=True) 产出。
        return [_minimal(arg, schema)]
    if kind == "struct":
        struct = schema.structs[arg]
        return {
            field.name: _minimal_field(field, schema, empty_allow_lists=False)
            for field in struct.fields
            if field.required
        }
    raise model.SchemaError("<wire-fixture>", type_text, "无法识别的类型表达式")


def _minimal_field(field: model.Field, schema: model.Schema, *, empty_allow_lists: bool) -> object:
    """字段级最小合法值；empty_allow_lists=True 时把 allow_empty 列表置为空表。"""
    if empty_allow_lists and field.allow_empty:
        return []
    kind, arg = model.parse_type(field.type)
    if kind == "list":
        return [_minimal(arg, schema)]
    if kind == "struct":
        struct = schema.structs[arg]
        return {
            item.name: _minimal_field(item, schema, empty_allow_lists=empty_allow_lists)
            for item in struct.fields
            if item.required
        }
    return _minimal(field.type, schema)


def _enum_fields(message: model.Message, schema: model.Schema) -> dict[str, dict[str, object]]:
    """本条消息涉及的枚举字段（wire 取值表 + 最小实例用的值）。"""
    found: dict[str, dict[str, object]] = {}
    for field in message.fields:
        kind, arg = model.parse_type(field.type)
        if kind != "enum":
            continue
        values = list(schema.enums[arg])
        found[field.name] = {"enum": arg, "wire": values, "value": values[0]}
    return found


def fixture_payload(message: model.Message, schema: model.Schema) -> dict[str, object]:
    """一条消息的夹具文档（键顺序固定，便于逐字节比对与人工阅读）。"""
    required_fields = [field for field in message.fields if field.required]
    required = [field.name for field in required_fields]
    valid = {
        field.name: _minimal_field(field, schema, empty_allow_lists=False)
        for field in required_fields
    }
    empty_valid: dict[str, object] | None = None
    if any(field.allow_empty for field in required_fields):
        empty_valid = {
            field.name: _minimal_field(field, schema, empty_allow_lists=True)
            for field in required_fields
        }
    missing: dict[str, object] | None = None
    missing_key: str | None = None
    if required:
        missing_key = required[-1]
        missing = {key: value for key, value in valid.items() if key != missing_key}
    return {
        "message": message.name,
        "namespace": message.ns,
        "msg_id": message.id,
        "type": message.type_name,
        "required": required,
        "enum_fields": _enum_fields(message, schema),
        "valid": valid,
        "empty_valid": empty_valid,
        "missing": missing,
        "missing_key": missing_key,
    }


def fixture_path(message: model.Message) -> Path:
    """夹具路径：`<namespace>.<message>.json`。

    为什么要带命名空间：`session.error` 与 `signaling.error` 同名而 id 不同（10 / 107），
    只用 `<message>.json` 会互相覆盖——那正是本模块要防的「两条消息共用一份事实」。
    """
    return FIXTURE_DIR / f"{message.ns}.{message.name}.json"


def emit(schema: model.Schema) -> dict[Path, str]:
    """产出全部夹具文件（媒体包头是定长二进制，没有 JSON 夹具）。"""
    files: dict[Path, str] = {}
    for message in schema.messages:
        if message.ns == "media":
            continue
        payload = fixture_payload(message, schema)
        files[fixture_path(message)] = json.dumps(payload, indent=2, ensure_ascii=False) + "\n"
    return files
