#!/usr/bin/env python3
"""Dart 生成器：`apps/desktop_ui/lib/protocol/gen/{messages,errors}_gen.dart`。

约束（本机无 Dart SDK，只能做文本级保证）：
  * 只生成 Dart 2.17+ 可编译的语法（enhanced enum、const 构造、可空类型），不用 Dart 3 的
    `switch` 表达式 / `abstract final class`，避免 P1 首次 `dart analyze` 大面积返工；
  * 类名避开 `dart:core`（`Error` -> `ProtocolError`，见 model.Message.dart_type_name）；
  * 每个消息类都有 `static const int messageId`，供 `contract_check.py` 断言条数（17）；
  * 生成 JSON 绑定（Dart 有 `dart:convert`，不存在 D3 的「第二套协议实现」问题）。
"""

from __future__ import annotations

from pathlib import Path

import model  # noqa: E402

DART_DIR = Path("apps/desktop_ui/lib/protocol/gen")


def dart_ident(text: str) -> str:
    """字段名 / 枚举值名 -> Dart lowerCamelCase。"""
    return model.dart_ident(text)


dart_type = model.dart_type  # 类型映射唯一实现在 model.py


def _default_value(type_text: str) -> str:
    """const 构造的默认值（必须写成 const 表达式）。"""
    kind, arg = model.parse_type(type_text)
    if kind == "scalar":
        if arg == "string":
            return "''"
        if arg == "bool":
            return "false"
        if arg == "f32":
            return "0"
        if arg == "bytes":
            return "const <int>[]"
        return "0"
    if kind == "enum":
        return f"{arg}.{_first_enum_value(arg)}"
    if kind == "struct":
        return f"const {arg}()"
    if kind == "list":
        return f"const <{dart_type(arg)}>[]"
    raise model.SchemaError("<dart-default>", type_text, "无法生成默认值")


def _first_enum_value(enum_name: str) -> str:
    # 由调用方保证枚举存在；这里通过全局 schema 注入，见 _set_schema。
    values = _ENUMS.get(enum_name, ())
    if not values:
        raise model.SchemaError("<dart-enum>", enum_name, "未知枚举")
    return dart_ident(values[0])


_ENUMS: dict[str, tuple[str, ...]] = {}


def _set_schema(schema: model.Schema) -> None:
    _ENUMS.clear()
    _ENUMS.update(schema.enums)


def _file_header(schema: model.Schema, source: str) -> list[str]:
    return model.banner_lines(schema, source)


def _emit_enums(schema: model.Schema) -> list[str]:
    out: list[str] = []
    for enum_name in sorted(schema.enums):
        values = schema.enums[enum_name]
        out.append(f"/// {enum_name} 协议枚举（wire 值为枚举名，与 Go/C++ 完全一致）。")
        out.append(f"enum {enum_name} {{")
        for index, value in enumerate(values):
            suffix = ";" if index == len(values) - 1 else ","
            out.append(f"  {dart_ident(value)}('{value}'){suffix}")
        out.append("")
        out.append(f"  const {enum_name}(this.wire);")
        out.append("")
        out.append("  /// wire 值（JSON 上的字符串）。")
        out.append("  final String wire;")
        out.append("")
        out.append(f"  /// parse 解析 wire 值；未知取值返回 null（调用方决定报错或回落）。")
        out.append(f"  static {enum_name}? parse(String? value) {{")
        out.append(f"    for (final {enum_name} item in {enum_name}.values) {{")
        out.append("      if (item.wire == value) {")
        out.append("        return item;")
        out.append("      }")
        out.append("    }")
        out.append("    return null;")
        out.append("  }")
        out.append("}")
        out.append("")
    return out


def _emit_constants(schema: model.Schema) -> list[str]:
    out: list[str] = [
        "/// ProtocolConstants 协议常量（源 protocol.toml [constants] / [meta]）。",
        "class ProtocolConstants {",
        "  const ProtocolConstants._();",
        "",
        f"  /// 协议版本（HELLO 协商用）。",
        f"  static const int protocolVersion = {int(schema.meta['protocol_version'])};",
        "",
        "  /// schema 修订号。",
        f"  static const String schemaRev = '{schema.meta['schema_rev']}';",
        "",
        "  /// 生成器版本。",
        f"  static const String generatorVersion = '{schema.meta['generator_version']}';",
        "",
        "  /// 消息总数（" + model.message_count_text(schema) + "）。",
        f"  static const int messageCount = {len(schema.messages)};",
        "",
        "  /// 错误码总数。",
        f"  static const int errorCount = {len(schema.errors)};",
        "",
    ]
    for key in sorted(schema.constants):
        value = schema.constants[key]
        if isinstance(value, list):
            if all(isinstance(item, str) for item in value):
                items = ", ".join(f"'{item}'" for item in value)
                out.append(f"  /// {key}（字符串列表常量）。")
                out.append(f"  static const List<String> {dart_ident(key)} = <String>[{items}];")
            else:
                items = ", ".join(str(int(item)) for item in value)
                out.append(f"  /// {key}（列表型常量）。")
                out.append(f"  static const List<int> {dart_ident(key)} = <int>[{items}];")
        else:
            out.append(f"  /// {key}。")
            out.append(f"  static const int {dart_ident(key)} = {int(value)};")
        out.append("")
    out.append("}")
    out.append("")
    return out


def _json_decode_expr(type_text: str, key: str) -> str:
    """JSON -> 字段的表达式（缺省/类型不符时回落到默认值）。"""
    kind, arg = model.parse_type(type_text)
    if kind == "scalar":
        if arg == "string":
            return f"json['{key}'] as String? ?? ''"
        if arg == "bool":
            return f"json['{key}'] as bool? ?? false"
        if arg == "f32":
            return f"(json['{key}'] as num?)?.toDouble() ?? 0"
        if arg == "bytes":
            return f"json['{key}'] == null ? const <int>[] : base64Decode(json['{key}'] as String)"
        return f"(json['{key}'] as num?)?.toInt() ?? 0"
    if kind == "enum":
        return f"{arg}.parse(json['{key}'] as String?) ?? {arg}.{_first_enum_value(arg)}"
    if kind == "struct":
        return (
            f"json['{key}'] == null ? {arg}() : "
            f"{arg}.fromJson(json['{key}'] as Map<String, dynamic>)"
        )
    if kind == "list":
        inner_kind, inner_arg = model.parse_type(arg)
        if inner_kind == "scalar":
            if inner_arg == "string":
                element = "e as String"
            elif inner_arg == "bool":
                element = "e as bool"
            elif inner_arg == "f32":
                element = "(e as num).toDouble()"
            elif inner_arg == "bytes":
                element = "base64Decode(e as String)"
            else:
                element = "(e as num).toInt()"
            return (
                f"(json['{key}'] as List<dynamic>?)?.map((dynamic e) => {element}).toList() "
                f"?? const <{dart_type(arg)}>[]"
            )
        if inner_kind == "enum":
            return (
                f"(json['{key}'] as List<dynamic>?)?.map((dynamic e) => "
                f"{inner_arg}.parse(e as String) ?? {inner_arg}.{_first_enum_value(inner_arg)}).toList() "
                f"?? const <{inner_arg}>[]"
            )
        return (
            f"(json['{key}'] as List<dynamic>?)?.map((dynamic e) => "
            f"{inner_arg}.fromJson(e as Map<String, dynamic>)).toList() ?? const <{inner_arg}>[]"
        )
    raise model.SchemaError("<dart-json>", type_text, "无法生成 JSON 解码表达式")


def _json_encode_expr(type_text: str, accessor: str) -> str:
    """字段 -> JSON 的表达式。"""
    kind, arg = model.parse_type(type_text)
    if kind == "scalar":
        if arg == "bytes":
            return f"base64Encode({accessor})"
        return accessor
    if kind == "enum":
        return f"{accessor}.wire"
    if kind == "struct":
        return f"{accessor}.toJson()"
    if kind == "list":
        inner_kind, inner_arg = model.parse_type(arg)
        if inner_kind == "scalar":
            return accessor
        # 元素类型必须用 parse_type 剥出来的**名字**，不能用 list<...> 里的原文：
        # 原文是 `enum:ClipboardFormat`，直接当 Dart 类型写出来就是
        # `(enum:ClipboardFormat e)` —— 一个语法错误，而报错位置在生成物里、离 schema 很远。
        if inner_kind == "enum":
            return f"{accessor}.map(({inner_arg} e) => e.wire).toList()"
        return f"{accessor}.map(({inner_arg} e) => e.toJson()).toList()"
    raise model.SchemaError("<dart-json>", type_text, "无法生成 JSON 编码表达式")


def _validate_body(fields: tuple[model.Field, ...]) -> list[str]:
    """必填字段校验（判据来自 model.required_fields，三语言一致；allow_empty 列表跳过）。"""
    body: list[str] = []
    for field, kind, arg in model.required_fields(model.Message("", "", 0, "", "", fields)):
        accessor = dart_ident(field.name)
        if kind == "enum":
            continue  # Dart 枚举无非法值，必填性由 fromJson 的回落策略体现
        if kind == "struct":
            # 结构体必填：缺键时 fromJson 回落成默认实例，由结构体自己的 validate() 判失败（S-13）。
            body += [
                f"    if ({accessor}.validate() != null) {{",
                f"      return 'field {field.name} is required';",
                "    }",
            ]
            continue
        test = f"{accessor}.isEmpty"
        body += [f"    if ({test}) {{", f"      return 'field {field.name} is required';", "    }"]
    return body


def _emit_class(
    schema: model.Schema,
    name: str,
    fields: tuple[model.Field, ...],
    doc: str,
    message_id: int | None,
) -> list[str]:
    out: list[str] = [f"/// {doc}"]
    out.append(f"class {name} {{")
    out.append(f"  const {name}({{")
    for field in fields:
        out.append(f"    this.{dart_ident(field.name)} = {_default_value(field.type)},")
    out.append("  });")
    out.append("")
    if message_id is not None:
        out.append(f"  /// 消息 ID（schema 中该消息的 id）。")
        out.append(f"  static const int messageId = {message_id};")
        out.append("")
    for field in fields:
        if field.required:
            requirement = "必填（允许空表）。" if field.allow_empty else "必填。"
        else:
            requirement = "可选。"
        out.append(f"  /// `{field.name}`（`{field.type}`）：{requirement}{field.doc}")
        out.append(f"  final {dart_type(field.type)} {dart_ident(field.name)};")
        out.append("")
    out.append(f"  /// fromJson 从 wire JSON 构造；缺省字段回落默认值。")
    out.append(f"  factory {name}.fromJson(Map<String, dynamic> json) => {name}(")
    for field in fields:
        out.append(f"        {dart_ident(field.name)}: {_json_decode_expr(field.type, field.name)},")
    out.append("      );")
    out.append("")
    out.append("  /// toJson 转 wire JSON（字段名与 schema 一致）。")
    out.append("  Map<String, dynamic> toJson() => <String, dynamic>{")
    for field in fields:
        out.append(f"        '{field.name}': {_json_encode_expr(field.type, dart_ident(field.name))},")
    out.append("      };")
    out.append("")
    body = _validate_body(fields)
    out.append("  /// validate 校验必填字段；返回错误说明，null 表示通过。")
    out.append("  String? validate() {")
    out.extend(body)
    out.append("    return null;")
    out.append("  }")
    out.append("}")
    out.append("")
    return out


def _emit_media(schema: model.Schema) -> list[str]:
    fields = sorted(schema.media.fields, key=lambda f: f.offset if f.offset is not None else 0)
    out: list[str] = [
        f"/// MediaHeader 媒体包头（固定 {schema.media_size} 字节、小端序），所有媒体分片的前缀。",
        "class MediaHeader {",
        "  const MediaHeader({",
    ]
    for field in fields:
        out.append(f"    this.{dart_ident(field.name)} = {_default_value(field.type)},")
    out.append("  });")
    out.append("")
    out.append(f"  /// 包头字节数（= schema [media.header].size）。")
    out.append(f"  static const int byteSize = {schema.media_size};")
    out.append("")
    for field in fields:
        out.append(f"  /// {field.name}（{field.type}，offset {field.offset}）。")
        out.append(f"  final {dart_type(field.type)} {dart_ident(field.name)};")
        out.append("")
    out.append("  /// pack 序列化为小端字节序列（显式 setUintXX，不依赖主机字节序）。")
    out.append("  Uint8List pack() {")
    out.append("    final ByteData data = ByteData(byteSize);")
    for field in fields:
        out.append(_media_line(_DART_SET, field, dart_ident(field.name), "    "))
    out.append("    return data.buffer.asUint8List();")
    out.append("  }")
    out.append("")
    out.append("  /// unpack 从字节序列解析；长度不足返回 null（不越界读）。")
    out.append("  static MediaHeader? unpack(Uint8List buffer) {")
    out.append("    if (buffer.length < byteSize) {")
    out.append("      return null;")
    out.append("    }")
    out.append("    final ByteData data = ByteData.sublistView(buffer);")
    out.append("    return MediaHeader(")
    for field in fields:
        out.append(_media_line(_DART_GET, field, dart_ident(field.name), "        "))
    out.append("      );")
    out.append("  }")
    out.append("}")
    out.append("")
    return out


# 媒体包头读写的「类型 -> Datum 调用」表（一个循环取代 7 个 if/elif 分支）。
_DART_SET = {
    "u8": "data.setUint8({offset}, {value});",
    "u16": "data.setUint16({offset}, {value}, Endian.little);",
    "i16": "data.setInt16({offset}, {value}, Endian.little);",
    "u32": "data.setUint32({offset}, {value}, Endian.little);",
    "i32": "data.setInt32({offset}, {value}, Endian.little);",
    "u64": "data.setUint64({offset}, {value}, Endian.little);",
    "f32": "data.setFloat32({offset}, {value}, Endian.little);",
}

_DART_GET = {
    "u8": "{value}: data.getUint8({offset}),",
    "u16": "{value}: data.getUint16({offset}, Endian.little),",
    "i16": "{value}: data.getInt16({offset}, Endian.little),",
    "u32": "{value}: data.getUint32({offset}, Endian.little),",
    "i32": "{value}: data.getInt32({offset}, Endian.little),",
    "u64": "{value}: data.getUint64({offset}, Endian.little),",
    "f32": "{value}: data.getFloat32({offset}, Endian.little),",
}


def _media_line(table: dict[str, str], field: model.Field, value: str, indent: str) -> str:
    """按媒体包头字段生成一行 pack/unpack 语句（indent 由调用点决定，保持 Dart 缩进）。"""
    _kind, arg = model.parse_type(field.type)
    template = table.get(arg)
    if template is None:
        raise model.SchemaError("<media>", field.type, f"媒体包头不支持 {arg}（只允许定长标量）")
    return indent + template.format(offset=int(field.offset or 0), value=value)


def emit_messages(schema: model.Schema) -> str:
    """messages_gen.dart：常量 + 枚举 + 结构体 + 全部消息类 + MediaHeader。"""
    _set_schema(schema)
    out = _file_header(schema, model.PROTOCOL_REL.as_posix())
    out += [
        "// 说明：本文件是 Dart 侧协议绑定（生成物）。JSON 绑定在这里实现是安全的——",
        "// Dart 有 dart:convert，不存在 C++17 那种「手写 JSON = 第二套协议实现」的问题。",
        "",
        "import 'dart:convert';",
        "import 'dart:typed_data';",
        "",
    ]
    out += _emit_constants(schema)
    out += _emit_enums(schema)

    for struct_name in sorted(schema.structs):
        struct = schema.structs[struct_name]
        doc = struct.doc or f"{struct.name} 公共结构体。"
        out += _emit_class(schema, struct.name, struct.fields, doc, None)

    for message in schema.messages:
        doc = f"{message.type_name} 对应 {message.ns}.{message.name}（{message.direction}）。{message.doc}"
        out += _emit_class(schema, message.dart_type_name, message.fields, doc, message.id)

    out += _emit_media(schema)
    return "\n".join(out).rstrip("\n") + "\n"


def emit_errors(schema: model.Schema) -> str:
    """errors_gen.dart：ProtocolErrorCode（避开 dart:core 的 Error）。"""
    out = _file_header(schema, model.ERRORS_REL.as_posix())
    out += [
        "// 命名说明：Dart 有 dart:core.Error，因此错误码枚举固定命名 ProtocolErrorCode，",
        "// 消息类 session.error 固定命名 ProtocolError（见 model.dart_type_name 的冲突黑名单）。",
        "",
        "/// ProtocolErrorCode 协议错误码（wire 值即错误码名，三端同值）。",
        "enum ProtocolErrorCode {",
    ]
    for index, error in enumerate(schema.errors):
        suffix = ";" if index == len(schema.errors) - 1 else ","
        out.append(
            f"  {dart_ident(error.name)}('{error.name}', "
            f"retryable: {'true' if error.retryable else 'false'}, "
            f"added: {'true' if error.added else 'false'}){suffix}"
        )
    out += [
        "",
        "  const ProtocolErrorCode(this.wire, {required this.retryable, required this.added});",
        "",
        "  /// wire 值（AUTH_FAILED 等）。",
        "  final String wire;",
        "",
        "  /// 是否允许按 retry_after_ms 重试。",
        "  final bool retryable;",
        "",
        "  /// 是否为本轮新增（相对开发文档错误码表）。",
        "  final bool added;",
        "",
        "  /// parse 解析 wire 值；未知取值返回 null。",
        "  static ProtocolErrorCode? parse(String? value) {",
        "    for (final ProtocolErrorCode item in ProtocolErrorCode.values) {",
        "      if (item.wire == value) {",
        "        return item;",
        "      }",
        "    }",
        "    return null;",
        "  }",
        "",
        "  /// description 中文说明（源 errors.toml，仅用于日志/提示）。",
        "  String get description => _descriptions[this] ?? wire;",
        "",
        "  static const Map<ProtocolErrorCode, String> _descriptions =",
        "      <ProtocolErrorCode, String>{",
    ]
    for error in schema.errors:
        doc = error.doc.replace("'", "\\'")
        out.append(f"    ProtocolErrorCode.{dart_ident(error.name)}: '{doc}',")
    out += [
        "      };",
        "}",
        "",
    ]
    return "\n".join(out).rstrip("\n") + "\n"


def emit(schema: model.Schema) -> dict[Path, str]:
    """纯函数：返回 {相对路径: 文件内容}。profiles_gen.dart 由 emit_profiles 负责。"""
    return {
        DART_DIR / "messages_gen.dart": emit_messages(schema),
        DART_DIR / "errors_gen.dart": emit_errors(schema),
    }
