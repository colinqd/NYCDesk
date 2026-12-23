"""夹具类断言：required 结构体字段、wire 夹具（R-05）、配对码共享向量。"""

from __future__ import annotations

import base64
import json
import re
from pathlib import Path

from .common import verdict
from .model import Artifacts, Check, Expected, FieldSpec, MessageSpec, StructSpec
from .parse import DART_CLASS_RE, read_text
from .types import split_type

CONTRACT_FIXTURE_DIR = Path("tests/contract/fixtures")
# R-05：wire 夹具（每条消息的 required 键集 + 最小合法实例 + 缺键反例），由 emit_wire 产出。
WIRE_FIXTURE_DIR = CONTRACT_FIXTURE_DIR / "kotlin"
def required_struct_fields(expected: Expected) -> list[tuple[MessageSpec, FieldSpec]]:
    """required=true 且类型为结构体（含 list<Struct>）的消息字段。"""
    grouped: list[tuple[MessageSpec, FieldSpec]] = []
    for message in expected.messages:
        for field in message.fields:
            if not field.required:
                continue
            kind, arg = split_type(field.type)
            if kind == "struct" or (kind == "list" and split_type(arg)[0] == "struct"):
                grouped.append((message, field))
    return grouped
def struct_name(message: MessageSpec) -> str:
    """schema 消息名 -> 三语言生成物的结构体/类名（lookup_reply -> SignalingLookupReply）。"""
    camel = "".join(part[:1].upper() + part[1:] for part in message.name.split("_"))
    return camel if message.namespace == "session" else "Signaling" + camel
def _function_body(text: str, signature: str, closing: str = "\n}") -> str:
    """从签名起截到第一个顶格闭合花括号（嵌套块都是缩进的，不会提前截断）。"""
    match = re.search(re.escape(signature) + r".*?" + re.escape(closing), text, re.S)
    return match.group(0) if match else ""
def _validation_bodies(artifacts: Artifacts, message: MessageSpec) -> dict[str, str]:
    """取该消息在三端生成物里的「校验路径」函数体（缺文件则空串）。"""
    name = struct_name(message)
    bodies: dict[str, str] = {}
    if artifacts.cpp_codec.is_file():
        bodies["cpp"] = _function_body(read_text(artifacts.cpp_codec), f"inline Status Decode{name}Ex(")
    if artifacts.go_messages.is_file():
        bodies["go"] = _function_body(read_text(artifacts.go_messages), f"func (m *{name}) Validate() error {{")
    if artifacts.dart_messages.is_file():
        classes = dict(DART_CLASS_RE.findall(read_text(artifacts.dart_messages)))
        class_body = classes.get(name, "")
        bodies["dart"] = _function_body(class_body, "String? validate() {", "\n  }") or class_body
    return bodies
def _mentions(body: str, wire: str) -> bool:
    """函数体是否引用了该 wire 名（或它的 PascalCase 字段名）。"""
    camel = "".join(part[:1].upper() + part[1:] for part in wire.split("_"))
    pattern = re.compile(
        rf"(?<![A-Za-z0-9_])(?:{re.escape(wire)}|{re.escape(camel)})(?![A-Za-z0-9_])", re.IGNORECASE
    )
    return bool(pattern.search(body))
def check_required_struct_fields(
    root: Path,
    expected: Expected,
    artifacts: Artifacts,
    fixture_override: dict[str, Path] | None = None,
) -> Check:
    """required 结构体字段：生成物校验路径必须引用，且同名 fixture 必须含该 wire 名。

    这就是把 FieldSpec.required 从「只解析」变成「可证伪断言」的地方：
      * 生成物侧：C++ `Decode<Msg>Ex` / Go `Validate` / Dart `validate` 至少要有一端
        引用该字段（当前 C++ 已生成结构体必填校验；Go/Dart 靠 fixture 与 e2e 兜底，
        详情里逐语言列出 ✓/✗，不靠「三端都很完美」这种不可验证的说法）；
      * fixture 侧：`tests/contract/fixtures/<message.name>.json` 必须真实带这个键，
        否则「Alice 的 fixture 自己都缺必填字段」就说明契约样例本身不可信。
    """
    overrides = fixture_override or {}
    fields = required_struct_fields(expected)
    if not fields:
        return Check("required_struct_fields", True, "schema 中没有 required=true 的结构体字段（空集，断言不适用）")

    problems: list[str] = []
    evidence: list[str] = []
    for message, field in fields:
        label = f"{message.namespace}.{message.name}.{field.name}"
        bodies = _validation_bodies(artifacts, message)
        langs = {lang: _mentions(body, field.name) for lang, body in bodies.items()}
        fixture = overrides.get(message.name) or (root / CONTRACT_FIXTURE_DIR / f"{message.name}.json")
        fixture_ok = False
        if not fixture.is_file():
            problems.append(f"{label} 缺少契约 fixture {fixture.name}")
        else:
            try:
                payload = json.loads(fixture.read_text(encoding="utf-8"))
            except ValueError:
                payload = None
            fixture_ok = isinstance(payload, dict) and field.name in payload
            if not fixture_ok:
                problems.append(f"{label} 的 fixture {fixture.name} 未包含必填 wire 名 {field.name!r}")
        if not any(langs.values()):
            problems.append(f"{label} 三端生成物的校验路径都未引用该字段（{langs}）")
        hits = ",".join(lang for lang, ok in langs.items() if ok) or "无"
        evidence.append(f"{label}: 校验路径={hits} fixture={'✓' if fixture_ok else '✗'}")
    return verdict("required_struct_fields", problems, "；".join(evidence))
def wire_fixture_relative(message: MessageSpec) -> Path:
    """wire 夹具路径：`<namespace>.<message>.json`（`session.error` 与 `signaling.error` 同名）。"""
    return WIRE_FIXTURE_DIR / f"{message.namespace}.{message.name}.json"
def camel_ident(text: str) -> str:
    """snake_case -> PascalCase（与 schema 命名规则一致；本文件独立实现，不 import 生成器）。"""
    return "".join(part[:1].upper() + part[1:] for part in text.split("_") if part)
def message_type_name(namespace: str, name: str) -> str:
    """生成物里的类型名：signaling 前缀是为了不与会话消息撞名（见 model.Message.type_name）。"""
    base = camel_ident(name)
    return f"Signaling{base}" if namespace == "signaling" else base
WIRE_INT_RANGES: dict[str, tuple[int, int]] = {
    "u8": (0, 2**8 - 1),
    "u16": (0, 2**16 - 1),
    "u32": (0, 2**32 - 1),
    "u64": (0, 2**64 - 1),
    "i16": (-2**15, 2**15 - 1),
    "i32": (-2**31, 2**31 - 1),
}
def _wire_value_problems(
    type_text: str,
    value: object,
    structs: dict[str, StructSpec],
    enums: dict[str, tuple[str, ...]],
    path: str,
    *,
    allow_empty: bool = False,
) -> list[str]:
    """最小合法实例里的**值**是否与 schema 类型相符（不只比键集）。

    为什么必须比值：夹具由生成器产出，只比键集的话把 `sources` 手改成 `[]`（required list
    却为空）或把枚举值换成不存在的 wire 名仍然 PASS——那正是「夹具自己不自洽」。
    `allow_empty` 只放宽 list 的空表检查（schema 标了 allow_empty 的 required 字段）。
    """
    if type_text in WIRE_INT_RANGES:
        low, high = WIRE_INT_RANGES[type_text]
        if isinstance(value, bool) or not isinstance(value, int) or value < low or value > high:
            return [f"{path}={value!r} 不是 {type_text} 范围内的整数"]
        return []
    if type_text == "f32":
        if isinstance(value, bool) or not isinstance(value, (int, float)):
            return [f"{path}={value!r} 不是数字（f32）"]
        return []
    if type_text == "bool":
        return [] if isinstance(value, bool) else [f"{path}={value!r} 不是 bool"]
    if type_text == "string":
        if not isinstance(value, str) or not value:
            return [f"{path}={value!r} 不是非空字符串"]
        return []
    if type_text == "bytes":
        if not isinstance(value, str):
            return [f"{path}={value!r} 不是 base64 字符串"]
        try:
            decoded = base64.b64decode(value, validate=True)
        except (ValueError, TypeError):
            return [f"{path}={value!r} 不是规范 base64"]
        return [] if decoded else [f"{path} 的 bytes 不得为空"]
    if type_text.startswith("enum:"):
        name = type_text[len("enum:") :]
        if name not in enums:
            return [f"{path} 引用了未声明的枚举 {name}"]
        return [] if value in enums[name] else [f"{path}={value!r} 不在 {name} 的 wire 取值里"]
    if type_text.startswith("list<") and type_text.endswith(">"):
        if not isinstance(value, list):
            return [f"{path}={value!r} 不是数组"]
        if not value and not allow_empty:
            return [f"{path} 是 required 列表，不得为空"]
        problems: list[str] = []
        for index, item in enumerate(value):
            problems.extend(
                _wire_value_problems(inner_type(type_text), item, structs, enums, f"{path}[{index}]")
            )
        return problems
    struct = structs.get(type_text)
    if struct is None:
        return [f"{path} 引用了未声明的结构体 {type_text}"]
    if not isinstance(value, dict):
        return [f"{path}={value!r} 不是对象（{type_text}）"]
    problems: list[str] = []
    for field in struct.fields:
        if not field.required:
            continue
        if field.name not in value:
            problems.append(f"{path}.{field.name} 缺失（结构体 required 字段）")
            continue
        problems.extend(
            _wire_value_problems(
                field.type,
                value[field.name],
                structs,
                enums,
                f"{path}.{field.name}",
                allow_empty=field.allow_empty,
            )
        )
    return problems
def inner_type(type_text: str) -> str:
    """`list<T>` -> `T`（只解一层；schema 禁止嵌套 list）。"""
    return type_text[len("list<") : -1]
def _fixture_problems(
    message: MessageSpec,
    payload: object,
    enums: dict[str, tuple[str, ...]],
    structs: dict[str, StructSpec],
) -> list[str]:
    """单份夹具与 schema 的逐字段比对（期望值全部来自 tomllib 直读，不经过生成器）。"""
    label = f"{message.namespace}.{message.name}"
    if not isinstance(payload, dict):
        return [f"{label} 夹具顶层必须是对象"]
    problems: list[str] = []
    if payload.get("message") != message.name or payload.get("namespace") != message.namespace:
        problems.append(f"{label} 夹具头 {payload.get('namespace')}.{payload.get('message')} 与 schema 不符")
    if payload.get("msg_id") != message.id:
        problems.append(f"{label} msg_id={payload.get('msg_id')!r} != {message.id}")
    want_type = message_type_name(message.namespace, message.name)
    if payload.get("type") != want_type:
        problems.append(f"{label} type={payload.get('type')!r} != {want_type}")

    required = [field.name for field in message.fields if field.required]
    if payload.get("required") != required:
        problems.append(f"{label} required={payload.get('required')!r} != schema {required!r}")
    by_name = {field.name: field for field in message.fields}
    allow_empty_fields = [field.name for field in message.fields if field.required and field.allow_empty]

    valid = payload.get("valid")
    valid_keys = sorted(valid) if isinstance(valid, dict) else valid
    if not isinstance(valid, dict) or valid_keys != sorted(required):
        problems.append(f"{label} valid 的键集 {valid_keys!r} != required {sorted(required)!r}")

    empty_valid = payload.get("empty_valid")
    if allow_empty_fields:
        if not isinstance(empty_valid, dict):
            problems.append(f"{label} 有 allow_empty 字段却缺少对象形态的 empty_valid")
        else:
            empty_keys = sorted(empty_valid)
            if empty_keys != sorted(required):
                problems.append(f"{label} empty_valid 的键集 {empty_keys!r} != required {sorted(required)!r}")
            elif isinstance(valid, dict):
                for key in required:
                    field = by_name[key]
                    want = [] if field.allow_empty else valid.get(key)
                    if empty_valid.get(key) != want:
                        problems.append(
                            f"{label} empty_valid.{key}={empty_valid.get(key)!r} != {want!r}"
                        )
    elif empty_valid is not None:
        problems.append(f"{label} 没有 allow_empty 字段时 empty_valid 必须为 null")

    missing = payload.get("missing")
    missing_key = payload.get("missing_key")
    if required:
        want_key = required[-1]
        if missing_key != want_key:
            problems.append(f"{label} missing_key={missing_key!r} != 最后一个必填键 {want_key!r}")
        missing_keys = sorted(missing) if isinstance(missing, dict) else missing
        if not isinstance(missing, dict) or missing_keys != sorted(required[:-1]):
            problems.append(f"{label} missing 反例的键集 {missing_keys!r} != required-{{{want_key}}}")
        elif isinstance(valid, dict):
            for key, value in missing.items():
                if valid.get(key) != value:
                    problems.append(f"{label} missing.{key} 与 valid 的值不同（反例只该少一个键）")
    elif missing is not None or missing_key is not None:
        problems.append(f"{label} 没有必填键时 missing/missing_key 必须为 null")

    if isinstance(valid, dict) and valid_keys == sorted(required):
        for key, value in valid.items():
            field = by_name[key]
            if field.allow_empty and isinstance(value, list) and not value:
                problems.append(f"{label}.valid.{key} 应保留非空样例（空表由 empty_valid 覆盖）")
            problems.extend(
                _wire_value_problems(
                    field.type,
                    value,
                    structs,
                    enums,
                    f"{label}.valid.{key}",
                    allow_empty=field.allow_empty,
                )
            )
    if isinstance(empty_valid, dict) and sorted(empty_valid) == sorted(required):
        for key in required:
            field = by_name[key]
            problems.extend(
                _wire_value_problems(
                    field.type,
                    empty_valid[key],
                    structs,
                    enums,
                    f"{label}.empty_valid.{key}",
                    allow_empty=field.allow_empty,
                )
            )

    enum_fields = payload.get("enum_fields")
    wanted = {
        field.name: field.type[len("enum:") :] for field in message.fields if field.type.startswith("enum:")
    }
    enum_keys = sorted(enum_fields) if isinstance(enum_fields, dict) else enum_fields
    if not isinstance(enum_fields, dict) or enum_keys != sorted(wanted):
        problems.append(f"{label} enum_fields 的键集 {enum_keys!r} != schema 枚举字段 {sorted(wanted)!r}")
    else:
        for field_name, enum_name in wanted.items():
            entry = enum_fields[field_name]
            values = enums.get(enum_name)
            if values is None:
                problems.append(f"{label} 引用了未声明的枚举 {enum_name}")
                continue
            if not isinstance(entry, dict):
                problems.append(f"{label} enum_fields.{field_name} 必须是对象")
                continue
            if entry.get("enum") != enum_name or list(entry.get("wire", [])) != list(values):
                problems.append(f"{label} enum_fields.{field_name} 的枚举名/取值表与 schema 不符")
            elif entry.get("value") not in values:
                problems.append(
                    f"{label} enum_fields.{field_name}.value={entry.get('value')!r} 不在 {enum_name} 的 wire 取值里"
                )
            elif isinstance(valid, dict) and field_name in valid and valid[field_name] != entry.get("value"):
                problems.append(
                    f"{label} valid.{field_name}={valid[field_name]!r} "
                    f"!= enum_fields 声明的最小值 {entry.get('value')!r}"
                )
    return problems
def check_wire_fixtures(root: Path, expected: Expected) -> Check:
    """wire 夹具一致性（R-05）：required 键集 / 枚举 wire 名 / 最小合法实例 / 缺键反例。

    夹具由 `protocol/codegen/emit_wire.py` 产出，`gen.py --check` 已做字节级比对；这里再
    **独立**用 tomllib 重算一遍，防止「生成器写错了夹具，再由同一张表把自己判成 ok」。
    消费侧：Kotlin `WireContractTest` 断言构造的 JSON 键集 ⊇ required，native
    `protocol_codec_wire_fixtures` 喂 `Decode<Msg>Ex`（缺键反例必须 InvalidArgument）。
    """
    if not expected.messages:
        return Check("wire_fixtures", True, "schema 中没有消息（空集，断言不适用）")
    enums = {spec.name: spec.values for spec in expected.enums}
    structs = {spec.name: spec for spec in expected.structs}
    problems: list[str] = []
    for message in expected.messages:
        relative = wire_fixture_relative(message)
        path = root / relative
        if not path.is_file():
            problems.append(f"缺少夹具 {relative.as_posix()}")
            continue
        try:
            payload = json.loads(path.read_text(encoding="utf-8"))
        except ValueError as exc:
            problems.append(f"{relative.as_posix()} 不是合法 JSON：{exc}")
            continue
        problems.extend(_fixture_problems(message, payload, enums, structs))
    detail = f"{len(expected.messages)} 条消息的 required 键集/枚举/最小实例/空表样例/缺键反例与 schema 一致"
    return verdict("wire_fixtures", problems, detail)
def check_pair_code_vectors_shared(root: Path) -> Check:
    """四端测试必须**直接读**同一份配对码向量文件。

    为什么这条要进门禁：2026-12-09 那版「统一配对码」只把规则抄到了四个实现里，测试却各写
    一份硬编码清单 —— 任一端回到自己的副本，四条测试照样全绿，而用户看到的是「同一个码在
    连接页能过、在设置页过不去」。向量文件是唯一来源，四个测试必须都引用它。
    """
    vector_rel = Path("tests/fixtures/paircode_vectors.json")
    if not (root / vector_rel).is_file():
        return Check("pair_code_vectors", False, f"缺少共享向量文件 {vector_rel}")
    readers = {
        "C++": Path("tests/native/pair_code_test.cpp"),
        "Go": Path("server/signaling/internal/registry/paircode_test.go"),
        "Kotlin": Path("apps/android/app/src/test/java/com/nycdesk/app/net/ConnectCodeTest.kt"),
        "Dart": Path("apps/desktop_ui/test/connect_string_test.dart"),
    }
    missing: list[str] = []
    for language, rel in readers.items():
        path = root / rel
        if not path.is_file():
            missing.append(f"{language}（{rel} 不存在）")
            continue
        if vector_rel.name not in path.read_text(encoding="utf-8", errors="replace"):
            missing.append(f"{language}（{rel} 没引用 {vector_rel.name}）")
    if missing:
        return Check("pair_code_vectors", False, "没有读共享向量的测试：" + "、".join(missing))
    return Check("pair_code_vectors", True, f"四端测试都引用 {vector_rel}（{len(readers)} 个）")
