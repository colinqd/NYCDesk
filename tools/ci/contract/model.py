"""期望值模型与 TOML → Expected（唯一来源是 protocol/schema/*.toml）。"""

from __future__ import annotations

import tomllib
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class FieldSpec:
    """一个字段：名字 / TOML 类型原文 / 是否必填。

    `required` 只对两种字段有实际断言：
      * 标量 / list / enum：由生成物的 Validate/toJson/Decode 覆盖（既有行为）；
      * **结构体**（`DeviceInfo` 或 `list<Candidate>`）：由 `check_required_struct_fields`
        断言「生成物校验路径引用了该字段」且「`tests/contract/fixtures/<msg>.json`
        含该 wire 名」。C++ 解码器要求键存在并解出结构体；Go/Dart 的 `Validate()`
        调用结构体自己的 `Validate()`（缺键回落成零值结构体即失败），检查详情会逐语言
        列出覆盖情况。

    `allow_empty` 只用于 required 的 list 字段：键必须存在，但空表合法（schema_rev 35）。
    """

    name: str
    type: str
    required: bool
    allow_empty: bool = False
@dataclass(frozen=True)
class MessageSpec:
    """一条协议消息。"""

    id: int
    namespace: str
    name: str
    direction: str
    encoding: str
    fields: tuple[FieldSpec, ...]
@dataclass(frozen=True)
class EnumSpec:
    """一个枚举：取值按声明顺序。"""

    name: str
    values: tuple[str, ...]
@dataclass(frozen=True)
class ConstSpec:
    """一个常量：int 或 int 列表。"""

    key: str
    value: object
@dataclass(frozen=True)
class ErrorSpec:
    """一条错误码。"""

    name: str
    id: int
    retryable: bool
    added: bool
@dataclass(frozen=True)
class StructSpec:
    """一个公共结构体（`[struct.<Name>]`）。"""

    name: str
    fields: tuple[FieldSpec, ...]
@dataclass(frozen=True)
class Expected:
    """契约期望全集（唯一来源：protocol/schema/*.toml）。"""

    schema_rev: str
    messages: tuple[MessageSpec, ...]
    enums: tuple[EnumSpec, ...]
    constants: tuple[ConstSpec, ...]
    errors: tuple[ErrorSpec, ...]
    structs: tuple[StructSpec, ...] = ()

    @property
    def field_total(self) -> int:
        return sum(len(message.fields) for message in self.messages)
@dataclass(frozen=True)
class Check:
    """一条契约检查结果。"""

    name: str
    ok: bool
    detail: str
@dataclass(frozen=True)
class Artifacts:
    """九份生成物的绝对路径（selftest 会把其中一份指向临时副本）。"""

    go_consts: Path
    go_enums: Path
    go_errors: Path
    go_messages: Path
    cpp_protocol: Path
    cpp_errors: Path
    cpp_codec: Path
    dart_messages: Path
    dart_errors: Path
def default_artifacts(root: Path) -> Artifacts:
    """仓库内生成物的标准位置。"""
    return Artifacts(
        go_consts=root / "server/signaling/internal/protocol/consts_gen.go",
        go_enums=root / "server/signaling/internal/protocol/enums_gen.go",
        go_errors=root / "server/signaling/internal/protocol/errors_gen.go",
        go_messages=root / "server/signaling/internal/protocol/messages_gen.go",
        cpp_protocol=root / "native/common/include/nycdesk/protocol_gen.hpp",
        cpp_errors=root / "native/common/include/nycdesk/errors_gen.hpp",
        cpp_codec=root / "native/common/include/nycdesk/protocol_codec_gen.hpp",
        dart_messages=root / "apps/desktop_ui/lib/protocol/gen/messages_gen.dart",
        dart_errors=root / "apps/desktop_ui/lib/protocol/gen/errors_gen.dart",
    )
def load_expected(root: Path) -> Expected:
    """直读 TOML 构造期望值（不经过生成器代码）。"""
    with (root / "protocol/schema/protocol.toml").open("rb") as handle:
        protocol = tomllib.load(handle)
    with (root / "protocol/schema/errors.toml").open("rb") as handle:
        errors_toml = tomllib.load(handle)

    messages: list[MessageSpec] = []
    # 与 emit_wire 同口径：protocol.toml 里除元数据表以外的每个命名空间都是消息表。
    # 写死 session/signaling 会让「新增命名空间」的夹具生成、manifest 覆盖都照常，而这项
    # 检查静默不检 —— 那正是 R-05 要消灭的那类缺口。
    meta_tables = {"meta", "constants", "enums", "struct", "media"}
    for namespace, entries in protocol.items():
        if namespace in meta_tables or not isinstance(entries, dict):
            continue
        for name, entry in entries.items():
            raw_fields = entry.get("fields", {})
            fields = tuple(
                FieldSpec(
                    name=field_name,
                    type=str(spec["type"]),
                    required=bool(spec.get("required", False)),
                    allow_empty=bool(spec.get("allow_empty", False)),
                )
                for field_name, spec in raw_fields.items()
            )
            messages.append(
                MessageSpec(
                    id=int(entry["id"]),
                    namespace=namespace,
                    name=name,
                    direction=str(entry["direction"]),
                    encoding=str(entry["encoding"]),
                    fields=fields,
                )
            )
    messages.sort(key=lambda item: item.id)

    enums = tuple(
        EnumSpec(name=name, values=tuple(str(value) for value in values))
        for name, values in protocol.get("enums", {}).items()
    )
    constants = tuple(
        ConstSpec(key=key, value=value) for key, value in sorted(protocol.get("constants", {}).items())
    )
    errors = tuple(
        sorted(
            (
                ErrorSpec(
                    name=name,
                    id=int(entry["id"]),
                    retryable=bool(entry.get("retryable", False)),
                    added=bool(entry.get("added", False)),
                )
                for name, entry in errors_toml.get("error", {}).items()
            ),
            key=lambda item: item.id,
        )
    )
    structs = tuple(
        StructSpec(
            name=name,
            fields=tuple(
                FieldSpec(
                    name=field_name,
                    type=str(spec["type"]),
                    required=bool(spec.get("required", False)),
                    allow_empty=bool(spec.get("allow_empty", False)),
                )
                for field_name, spec in entry.get("fields", {}).items()
            ),
        )
        for name, entry in protocol.get("struct", {}).items()
    )
    return Expected(
        schema_rev=str(protocol["meta"]["schema_rev"]),
        messages=tuple(messages),
        enums=enums,
        constants=constants,
        errors=errors,
        structs=structs,
    )
