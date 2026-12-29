#!/usr/bin/env python3
"""C++ 生成器：`native/common/include/nycdesk/{protocol,errors,profiles}_gen.hpp`
+ `protocol_codec_gen.hpp`（JSON 编解码，P1-2 起）。

生成范围：
  * `protocol_gen.hpp` / `errors_gen.hpp`：结构体 / 枚举 / 常量 / 字段元数据 + 媒体包头 pack/unpack。
    **纯数据**：不 include json.hpp，这样平台层（win_media）include 契约头时不会被拖进
    `<variant>` + 全套解析器代码。
  * `protocol_codec_gen.hpp`：每条消息的 `Decode<X>/Encode<X>`、公共结构体的
    `Decode<Struct>/Encode<Struct>`、以及 `DecodeMessage/EncodeMessage` 分发。
    放在独立文件是**刻意的**：编解码只给会话/信令层用，平台层不该为它付编译成本。

JSON 编解码必须由生成器产出（评审结论 D3/D4）：手写第二份消息结构 = 第二套协议，
`tools/ci/dupcheck.py` 会把它抓成重复块，契约检查也无法覆盖。

编译要求：C++17，`-Wall -Wextra -Wpedantic` 零警告（全部 `inline`，头文件可多次 include）。
"""

from __future__ import annotations

from pathlib import Path

import model  # noqa: E402

INCLUDE_DIR = Path("native/common/include/nycdesk")

cpp_type = model.cpp_type  # 类型映射唯一实现在 model.py


def cpp_ident(text: str) -> str:
    """snake_case / PascalCase -> UpperCamelCase，末尾缩写首字母大写（TCP -> Tcp）。"""
    upper = model.camel(text)
    parts = [p for p in _split_camel(upper)]
    return "".join(part[:1].upper() + part[1:].lower() if part.isupper() else part for part in parts)


def _split_camel(text: str) -> list[str]:
    """把 PascalCase 拆词：ControlPortTCP -> [Control, Port, TCP]。"""
    parts: list[str] = []
    current = ""
    for index, char in enumerate(text):
        if char.isupper() and current:
            previous = text[index - 1]
            if previous.islower() or previous.isdigit() or (
                index + 1 < len(text) and text[index + 1].islower() and previous.isupper()
            ):
                parts.append(current)
                current = char
                continue
        current += char
    if current:
        parts.append(current)
    return parts


def _preamble(schema: model.Schema, guard: str, source: str, includes: list[str]) -> list[str]:
    """头文件前导：生成物标记 + include guard + 依赖头（空字符串表示空行）。"""
    out = model.banner_lines(schema, source)
    out += [f"#ifndef {guard}", f"#define {guard}", ""]
    for include in includes:
        out.append(f"#include {include}" if include else "")
    out.append("")
    return out


def _const_type(name: str, value: object) -> str:
    if name.endswith("_size"):
        return "std::size_t"
    if not isinstance(value, int) or isinstance(value, bool):
        return "std::uint32_t"
    if value <= 0xFF:
        return "std::uint8_t"
    if value <= 0xFFFF:
        return "std::uint16_t"
    return "std::uint32_t"


def _emit_enums(schema: model.Schema) -> list[str]:
    out: list[str] = []
    for enum_name in sorted(schema.enums):
        values = schema.enums[enum_name]
        out.append(f"// {enum_name} 协议枚举（源 [enums].{enum_name}）。")
        out.append(f"enum class {enum_name} : std::uint8_t {{")
        for index, value in enumerate(values):
            out.append(f"  {value} = {index},")
        out.append("};")
        out.append("")
        out.append(f"// {enum_name}Name 返回 wire 名（与 JSON / 日志一致）。")
        out.append(f"inline constexpr std::string_view {enum_name}Name({enum_name} value) noexcept {{")
        out.append("  switch (value) {")
        for value in values:
            out.append(f"    case {enum_name}::{value}:")
            out.append(f'      return "{value}";')
        out.append("  }")
        out.append('  return "unknown";')
        out.append("}")
        out.append("")
        out.append(f"// Parse{enum_name} 解析 wire 名；未知取值返回 false 且不改动 out。")
        out.append(
            f"inline constexpr bool Parse{enum_name}(std::string_view text, {enum_name}* out) noexcept {{"
        )
        out.append(f"  constexpr std::array<std::string_view, {len(values)}> kNames{{")
        for value in values:
            out.append(f'      "{value}",')
        out.append("  };")
        out.append("  for (std::size_t index = 0; index < kNames.size(); ++index) {")
        out.append("    if (kNames[index] == text) {")
        out.append("      if (out != nullptr) {")
        out.append(f"        *out = static_cast<{enum_name}>(index);")
        out.append("      }")
        out.append("      return true;")
        out.append("    }")
        out.append("  }")
        out.append("  return false;")
        out.append("}")
        out.append("")
    return out


def _emit_messages(schema: model.Schema) -> list[str]:
    out: list[str] = []
    out.append(
        f"// ---- 消息 ID（会话 {model.message_span(schema, 'session')} 与信令 "
        f"{model.message_span(schema, 'signaling')} 共享同一空间）----"
    )
    out.append("enum class MsgID : std::uint16_t {")
    for message in schema.messages:
        out.append(f"  // {message.doc}")
        out.append(f"  {message.type_name} = {message.id},")
    out.append("};")
    out.append("")
    out += [
        "inline constexpr std::size_t kMessageCount = "
        f"{len(schema.messages)};" + f"  // {model.message_count_text(schema)}",
        "",
        "// MessageName 返回消息 wire 名（区分命名空间请看 MessageNamespace）。",
        "inline constexpr std::string_view MessageName(MsgID id) noexcept {",
        "  switch (id) {",
    ]
    for message in schema.messages:
        out.append(f"    case MsgID::{message.type_name}:")
        out.append(f'      return "{message.name}";')
    out += [
        "  }",
        '  return "unknown";',
        "}",
        "",
        "// MessageNamespace 返回 session / signaling。",
        "inline constexpr std::string_view MessageNamespace(MsgID id) noexcept {",
        "  switch (id) {",
    ]
    for message in schema.messages:
        out.append(f"    case MsgID::{message.type_name}:")
        out.append(f'      return "{message.ns}";')
    out += [
        "  }",
        '  return "unknown";',
        "}",
        "",
        "// MessageDirection 返回消息允许的传输方向。",
        "inline constexpr std::string_view MessageDirection(MsgID id) noexcept {",
        "  switch (id) {",
    ]
    for message in schema.messages:
        out.append(f"    case MsgID::{message.type_name}:")
        out.append(f'      return "{message.direction}";')
    out += [
        "  }",
        '  return "unknown";',
        "}",
        "",
        "// IsKnownMessage 报告 id 是否为已定义消息。",
        "inline constexpr bool IsKnownMessage(MsgID id) noexcept {",
        "  switch (id) {",
    ]
    for message in schema.messages:
        out.append(f"    case MsgID::{message.type_name}:")
    out += [
        "      return true;",
        "  }",
        "  return false;",
        "}",
        "",
        "// ---- 公共结构体 ----",
        "",
    ]

    for struct_name in _struct_emit_order(schema):
        struct = schema.structs[struct_name]
        out.append(f"// {struct.name} {struct.doc}")
        out.append(f"struct {struct.name} {{")
        for field in struct.fields:
            out.append(f"  {cpp_type(field.type)} {field.name}{{}};")
        out.append("};")
        out.append("")

    out.append("// ---- 消息结构体（字段顺序按 schema 字段名排序，wire 字段名见字段注释）----")
    out.append("")
    for message in schema.messages:
        out.append(f"// {message.type_name} 对应 {message.ns}.{message.name}（id={message.id}，{message.direction}）。")
        out.append(f"struct {message.type_name} {{")
        for field in message.fields:
            if field.allow_empty:
                suffix = "  // required (allow_empty)"
            else:
                suffix = "  // required" if field.required else ""
            out.append(f"  {cpp_type(field.type)} {field.name}{{}};{suffix}")
        out.append(f"  static constexpr MsgID kMessageId = MsgID::{message.type_name};")
        out.append("};")
        out.append("")
    return out


def _emit_media(schema: model.Schema) -> list[str]:
    fields = sorted(schema.media.fields, key=lambda f: f.offset if f.offset is not None else 0)
    out: list[str] = []
    out.append(f"// ---- 媒体包头：固定 {schema.media_size} 字节、小端序、offset 连续 ----")
    out.append("struct MediaHeader {")
    for field in fields:
        out.append(f"  {cpp_type(field.type)} {field.name}{{}};  // offset {field.offset}")
    out.append("};")
    out.append("")
    out.append(f"static_assert(sizeof(MediaHeader) == kMediaHeaderSize, \"MediaHeader must be exactly {schema.media_size} bytes\");")
    out.append("static_assert(kMediaHeaderSize == " + f"{schema.media_size}" + "u, \"kMediaHeaderSize 必须与 [media.header].size 一致\");")
    out.append("")
    out.append("namespace detail {")
    out.append("// 显式小端写读：不依赖主机字节序，也不做未对齐内存访问。")
    out.append("inline void WriteLe16(std::uint8_t* out, std::uint16_t value) noexcept {")
    out.append("  out[0] = static_cast<std::uint8_t>(value & 0xFFu);")
    out.append("  out[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);")
    out.append("}")
    out.append("inline void WriteLe32(std::uint8_t* out, std::uint32_t value) noexcept {")
    out.append("  out[0] = static_cast<std::uint8_t>(value & 0xFFu);")
    out.append("  out[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);")
    out.append("  out[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);")
    out.append("  out[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);")
    out.append("}")
    out.append("inline void WriteLe64(std::uint8_t* out, std::uint64_t value) noexcept {")
    out.append("  for (std::size_t index = 0; index < 8; ++index) {")
    out.append("    out[index] = static_cast<std::uint8_t>((value >> (index * 8u)) & 0xFFu);")
    out.append("  }")
    out.append("}")
    out.append("inline std::uint16_t ReadLe16(const std::uint8_t* in) noexcept {")
    out.append("  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(in[0]) |")
    out.append("                                   static_cast<std::uint16_t>(static_cast<std::uint16_t>(in[1]) << 8u));")
    out.append("}")
    out.append("inline std::uint32_t ReadLe32(const std::uint8_t* in) noexcept {")
    out.append("  return static_cast<std::uint32_t>(static_cast<std::uint32_t>(in[0]) |")
    out.append("                                   (static_cast<std::uint32_t>(in[1]) << 8u) |")
    out.append("                                   (static_cast<std::uint32_t>(in[2]) << 16u) |")
    out.append("                                   (static_cast<std::uint32_t>(in[3]) << 24u));")
    out.append("}")
    out.append("inline std::uint64_t ReadLe64(const std::uint8_t* in) noexcept {")
    out.append("  std::uint64_t value = 0;")
    out.append("  for (std::size_t index = 0; index < 8; ++index) {")
    out.append("    value |= static_cast<std::uint64_t>(in[index]) << (index * 8u);")
    out.append("  }")
    out.append("  return value;")
    out.append("}")
    out.append("// float32 与位表示的往返（memcpy，避免 strict-aliasing 与未对齐访问）。")
    out.append("inline std::uint32_t Float32Bits(float value) noexcept {")
    out.append("  std::uint32_t bits = 0;")
    out.append("  std::memcpy(&bits, &value, sizeof(bits));")
    out.append("  return bits;")
    out.append("}")
    out.append("inline float Float32FromBits(std::uint32_t bits) noexcept {")
    out.append("  float value = 0.0f;")
    out.append("  std::memcpy(&value, &bits, sizeof(value));")
    out.append("  return value;")
    out.append("}")
    out.append("}  // namespace detail")
    out.append("")
    out.append(f"// PackMediaHeader 序列化为 {schema.media_size} 字节小端缓冲。")
    out.append("inline std::array<std::uint8_t, kMediaHeaderSize> PackMediaHeader(const MediaHeader& header) noexcept {")
    out.append("  std::array<std::uint8_t, kMediaHeaderSize> out{};")
    for field in fields:
        out.append(_media_line(_CPP_PACK, field, f"header.{field.name}"))
    out.append("  return out;")
    out.append("}")
    out.append("")
    out.append("// UnpackMediaHeader 解析包头；data 为空 / size 不足 / out 为空返回 false（不越界读）。")
    out.append("inline bool UnpackMediaHeader(const std::uint8_t* data, std::size_t size, MediaHeader* out) noexcept {")
    out.append("  if (data == nullptr || out == nullptr || size < kMediaHeaderSize) {")
    out.append("    return false;")
    out.append("  }")
    for field in fields:
        out.append(_media_line(_CPP_UNPACK, field, f"out->{field.name}"))
    out.append("  return true;")
    out.append("}")
    out.append("")
    return out


# 媒体包头读写的「类型 -> 语句模板」表（显式小端，一个循环取代 7 个 if/elif 分支）。
_CPP_PACK = {
    "u8": "out[{offset}] = {value};",
    "u16": "detail::WriteLe16(out.data() + {offset}, {value});",
    "i16": "detail::WriteLe16(out.data() + {offset}, static_cast<std::uint16_t>({value}));",
    "u32": "detail::WriteLe32(out.data() + {offset}, {value});",
    "i32": "detail::WriteLe32(out.data() + {offset}, static_cast<std::uint32_t>({value}));",
    "u64": "detail::WriteLe64(out.data() + {offset}, {value});",
    "f32": "detail::WriteLe32(out.data() + {offset}, detail::Float32Bits({value}));",
}

_CPP_UNPACK = {
    "u8": "{value} = data[{offset}];",
    "u16": "{value} = detail::ReadLe16(data + {offset});",
    "i16": "{value} = static_cast<std::int16_t>(detail::ReadLe16(data + {offset}));",
    "u32": "{value} = detail::ReadLe32(data + {offset});",
    "i32": "{value} = static_cast<std::int32_t>(detail::ReadLe32(data + {offset}));",
    "u64": "{value} = detail::ReadLe64(data + {offset});",
    "f32": "{value} = detail::Float32FromBits(detail::ReadLe32(data + {offset}));",
}


def _media_line(table: dict[str, str], field: model.Field, value: str) -> str:
    """按媒体包头字段生成一行打包/解包语句。"""
    _kind, arg = model.parse_type(field.type)
    template = table.get(arg)
    if template is None:
        raise model.SchemaError("<media>", field.type, f"媒体包头不支持 {arg}（只允许定长标量）")
    return "  " + template.format(offset=int(field.offset or 0), value=value)


def emit_protocol(schema: model.Schema) -> str:
    """protocol_gen.hpp：常量 + 枚举 + MsgID + 结构体 + 媒体包头。"""
    out = _preamble(
        schema,
        "NYCDESK_PROTOCOL_GEN_HPP_",
        model.PROTOCOL_REL.as_posix(),
        ["<array>", "<cstddef>", "<cstdint>", "<cstring>", "<string>", "<string_view>", "<vector>"],
    )
    out.append("namespace nycdesk::protocol {")
    out.append("")
    out.append("// ---- 版本 ----")
    out.append(f"inline constexpr std::uint16_t kProtocolVersion = {int(schema.meta['protocol_version'])};")
    out.append(f'inline constexpr std::string_view kSchemaRev = "{schema.meta["schema_rev"]}";')
    out.append(f'inline constexpr std::string_view kGeneratorVersion = "{schema.meta["generator_version"]}";')
    out.append("")
    out.append("// ---- 常量（源 [constants]）----")
    for key in sorted(schema.constants):
        value = schema.constants[key]
        if isinstance(value, list):
            continue
        out.append(f"inline constexpr {_const_type(key, value)} k{cpp_ident(key)} = {int(value)};")
    for key in sorted(schema.constants):
        value = schema.constants[key]
        if not isinstance(value, list):
            continue
        if all(isinstance(item, str) for item in value):
            items = ", ".join(f'"{item}"' for item in value)
            out.append(
                f"inline constexpr std::array<std::string_view, {len(value)}> k{cpp_ident(key)}{{{items}}};"
            )
            continue
        items = ", ".join(f"{int(item)}u" for item in value)
        out.append(
            f"inline constexpr std::array<std::uint32_t, {len(value)}> k{cpp_ident(key)}{{{items}}};"
        )
    out.append("")
    out += _emit_enums(schema)
    out += _emit_messages(schema)
    out += _emit_media(schema)
    out.append("}  // namespace nycdesk::protocol")
    out.append("")
    out.append("#endif  // NYCDESK_PROTOCOL_GEN_HPP_")
    return "\n".join(out).rstrip("\n") + "\n"


def emit_errors(schema: model.Schema) -> str:
    """errors_gen.hpp：错误码枚举 + 名称/可重试/文档查询。"""
    out = _preamble(
        schema,
        "NYCDESK_ERRORS_GEN_HPP_",
        model.ERRORS_REL.as_posix(),
        ["<array>", "<cstddef>", "<cstdint>", "<string_view>"],
    )
    out.append("namespace nycdesk::protocol {")
    out.append("")
    out.append("// ErrorCode 协议错误码（wire 值即错误码名，三端同值）。")
    out.append("enum class ErrorCode : std::uint8_t {")
    for error in schema.errors:
        out.append(f"  // {error.doc}")
        out.append(f"  {cpp_ident(error.name)} = {error.id},")
    out.append("};")
    out.append("")
    out.append(f"inline constexpr std::size_t kErrorCount = {len(schema.errors)};")
    out.append("")
    out.append("// ErrorCodeName 返回 wire 名（AUTH_FAILED 等，与 JSON 一致）。")
    out.append("inline constexpr std::string_view ErrorCodeName(ErrorCode code) noexcept {")
    out.append("  switch (code) {")
    for error in schema.errors:
        out.append(f"    case ErrorCode::{cpp_ident(error.name)}:")
        out.append(f'      return "{error.name}";')
    out.append("  }")
    out.append('  return "unknown";')
    out.append("}")
    out.append("")
    out.append("// IsRetryable 报告该错误是否允许按 retry_after 重试。")
    out.append("inline constexpr bool IsRetryable(ErrorCode code) noexcept {")
    out.append("  switch (code) {")
    for error in schema.errors:
        if error.retryable:
            out.append(f"    case ErrorCode::{cpp_ident(error.name)}:")
    out.append("      return true;")
    out.append("    default:")
    out.append("      return false;")
    out.append("  }")
    out.append("}")
    out.append("")
    out.append("// IsAddedError 报告错误码是否为本轮新增（相对开发文档错误码表）。")
    out.append("inline constexpr bool IsAddedError(ErrorCode code) noexcept {")
    out.append("  switch (code) {")
    for error in schema.errors:
        if error.added:
            out.append(f"    case ErrorCode::{cpp_ident(error.name)}:")
    out.append("      return true;")
    out.append("    default:")
    out.append("      return false;")
    out.append("  }")
    out.append("}")
    out.append("")
    out.append("// ErrorDescription 返回中文说明（来自 errors.toml，仅用于日志/提示）。")
    out.append("inline constexpr std::string_view ErrorDescription(ErrorCode code) noexcept {")
    out.append("  switch (code) {")
    for error in schema.errors:
        doc = error.doc.replace("\\", "\\\\").replace('"', '\\"')
        out.append(f"    case ErrorCode::{cpp_ident(error.name)}:")
        out.append(f'      return "{doc}";')
    out.append("  }")
    out.append('  return "unknown";')
    out.append("}")
    out.append("")
    out.append("// ParseErrorCode 解析 wire 名；未知取值返回 false。")
    out.append("inline constexpr bool ParseErrorCode(std::string_view text, ErrorCode* out) noexcept {")
    out.append(f"  constexpr std::array<std::string_view, {len(schema.errors)}> kNames{{")
    for error in schema.errors:
        out.append(f'      "{error.name}",')
    out.append("  };")
    out.append("  for (std::size_t index = 0; index < kNames.size(); ++index) {")
    out.append("    if (kNames[index] == text) {")
    out.append("      if (out != nullptr) {")
    out.append("        *out = static_cast<ErrorCode>(index + 1);")
    out.append("      }")
    out.append("      return true;")
    out.append("    }")
    out.append("  }")
    out.append("  return false;")
    out.append("}")
    out.append("")
    out.append("}  // namespace nycdesk::protocol")
    out.append("")
    out.append("#endif  // NYCDESK_ERRORS_GEN_HPP_")
    return "\n".join(out).rstrip("\n") + "\n"


def emit(schema: model.Schema) -> dict[Path, str]:
    """纯函数：返回 {相对路径: 文件内容}。profiles_gen.hpp 由 emit_profiles 负责。"""
    return {
        INCLUDE_DIR / "protocol_gen.hpp": emit_protocol(schema),
        INCLUDE_DIR / "protocol_codec_gen.hpp": emit_codec(schema),
        INCLUDE_DIR / "errors_gen.hpp": emit_errors(schema),
    }


# ---------------------------------------------------------------------------
# JSON 编解码生成（protocol_codec_gen.hpp）
#
# 只生成「字段 -> JSON / JSON -> 字段」这一步；解析与序列化本身在
# native/common/{include,src}/nycdesk/json/ 里（一份实现，三端不共享但只有一份 C++ 实现）。
#
# 解码的统一口径（与 Go / Dart 的行为对齐，差异处显式注明）：
#   * 未知键忽略（向前兼容：对端加了新字段不该让老端拒收）；
#   * required 字段缺键 -> 失败；其中属于 model.required_fields 的（string/bytes/list/enum
#     且未标 allow_empty）还要求非空，allow_empty 的 list 只要求键存在；required 结构体
#     只要求键存在（结构体自身的必填字段由 Decode<Struct> 校验）；
#   * **所有** required 字段缺键 -> 失败（比 Go 的 validate 更严，见下方注释）；
#   * 可选字段缺键 / 为 null -> 保持默认值（Go 的 omitempty 会让空字符串/空 bytes 整键消失，
#     所以「缺键」必须等价于默认值，否则两端语义就分了）；
#   * 类型不符 / 数值越界 / 未知枚举值 -> 失败（**绝不静默取 0**）。
# ---------------------------------------------------------------------------

# 标量 -> json::Value 的取值方法名（解码用）。
_CODEC_GETTER = {
    "u8": "AsU8",
    "u16": "AsU16",
    "u32": "AsU32",
    "u64": "AsU64",
    "i16": "AsI16",
    "i32": "AsI32",
    "bool": "AsBool",
    "f32": "AsDouble",
}

# 标量 -> (json::Value 工厂方法, 需要先转换成的中间类型)。编码用。
_CODEC_MAKER = {
    "u8": ("MakeU64", "std::uint64_t"),
    "u16": ("MakeU64", "std::uint64_t"),
    "u32": ("MakeU64", "std::uint64_t"),
    "u64": ("MakeU64", "std::uint64_t"),
    "i16": ("MakeI64", "std::int64_t"),
    "i32": ("MakeI64", "std::int64_t"),
    "bool": ("MakeBool", ""),
    "f32": ("MakeDouble", ""),
}


class _Namer:
    """生成唯一的局部变量名（嵌套 list<struct> 时不同层不能撞名）。"""

    def __init__(self) -> None:
        self._counters: dict[str, int] = {}

    def next(self, prefix: str) -> str:
        index = self._counters.get(prefix, 0) + 1
        self._counters[prefix] = index
        return f"{prefix}{index}"


def _fail(indent: str, reason: str) -> str:
    return f"{indent}return Status::InvalidArgument;  // {reason}"


def _emit_decode_value(field_type: str, node: str, target: str, out: list[str], indent: str, namer: _Namer) -> None:
    """把 `node`（一个 json::Value*）解码进 `target`（左值访问器）。失败即 return。"""
    kind, arg = model.parse_type(field_type)
    if kind == "scalar":
        if arg in _CODEC_GETTER:
            if arg == "f32":
                # json::Value::AsDouble 只接受 double*：f32 字段先解到 double 再收窄，
                # 否则生成的代码把 float* 传给 double* 直接编不过（schema_rev 6 的 Display.scale）。
                number = namer.next("number")
                out.append(f"{indent}double {number} = 0.0;")
                out.append(f"{indent}if (!{node}->AsDouble(&{number})) {{")
                out.append(_fail(indent + "  ", "f32 取值失败（类型不符 / 越界）"))
                out.append(f"{indent}}}")
                out.append(f"{indent}{target} = static_cast<float>({number});")
                return
            out.append(f"{indent}if (!{node}->{_CODEC_GETTER[arg]}(&{target})) {{")
            out.append(_fail(indent + "  ", f"{arg} 取值失败（类型不符 / 越界）"))
            out.append(f"{indent}}}")
            return
        text = namer.next("text")
        out.append(f"{indent}std::string_view {text};")
        out.append(f"{indent}if (!{node}->AsString(&{text})) {{")
        out.append(_fail(indent + "  ", "string 类型不符"))
        out.append(f"{indent}}}")
        if arg == "string":
            out.append(f"{indent}{target}.assign({text});")
            return
        if arg == "bytes":
            out.append(f"{indent}if (!json::Base64Decode({text}, &{target})) {{")
            out.append(_fail(indent + "  ", "bytes 不是规范 base64"))
            out.append(f"{indent}}}")
            return
        raise model.SchemaError("<codec>", field_type, f"标量 {arg} 没有编解码规则")
    if kind == "enum":
        text = namer.next("text")
        out.append(f"{indent}std::string_view {text};")
        out.append(f"{indent}if (!{node}->AsString(&{text})) {{")
        out.append(_fail(indent + "  ", f"enum:{arg} 必须是字符串 wire 名"))
        out.append(f"{indent}}}")
        out.append(f"{indent}if (!Parse{arg}({text}, &{target})) {{")
        out.append(_fail(indent + "  ", f"未知枚举值（禁止静默取 0）"))
        out.append(f"{indent}}}")
        return
    if kind == "struct":
        out.append(f"{indent}if (!IsOk(Decode{arg}(*{node}, &{target}))) {{")
        out.append(_fail(indent + "  ", f"嵌套结构体 {arg} 解码失败"))
        out.append(f"{indent}}}")
        return
    if kind == "list":
        elem_kind, elem_arg = model.parse_type(arg)
        out.append(f"{indent}if (!{node}->IsArray()) {{")
        out.append(_fail(indent + "  ", "list 必须是数组"))
        out.append(f"{indent}}}")
        out.append(f"{indent}{target}.clear();")
        index = namer.next("index")
        element = namer.next("element")
        out.append(f"{indent}for (std::size_t {index} = 0; {index} < {node}->size(); ++{index}) {{")
        out.append(f"{indent}  const json::Value* {element} = nullptr;")
        out.append(f"{indent}  if (!{node}->TryAt({index}, &{element}) || {element} == nullptr) {{")
        out.append(_fail(indent + "    ", "数组下标越界（不可达）"))
        out.append(f"{indent}  }}")
        inner = indent + "  "
        if elem_kind == "scalar" and elem_arg == "string":
            text = namer.next("text")
            out.append(f"{inner}std::string_view {text};")
            out.append(f"{inner}if (!{element}->AsString(&{text})) {{")
            out.append(_fail(inner + "  ", "数组元素必须是字符串"))
            out.append(f"{inner}}}")
            out.append(f"{inner}{target}.push_back(std::string({text}));")
        elif elem_kind == "scalar" and elem_arg in _CODEC_GETTER:
            # 数值/布尔标量列表（schema_rev 38 的 privacy_screen.monitors 是 list<u32>）：
            # 与单个标量同一条取值口径，类型不符/越界一律失败，不静默取 0。
            if elem_arg == "f32":
                number = namer.next("number")
                out.append(f"{inner}double {number} = 0.0;")
                out.append(f"{inner}if (!{element}->AsDouble(&{number})) {{")
                out.append(_fail(inner + "  ", "数组元素 f32 取值失败（类型不符 / 越界）"))
                out.append(f"{inner}}}")
                out.append(f"{inner}{target}.push_back(static_cast<float>({number}));")
            else:
                item = namer.next("item")
                out.append(f"{inner}{model.cpp_type(elem_arg)} {item}{{}};")
                out.append(f"{inner}if (!{element}->{_CODEC_GETTER[elem_arg]}(&{item})) {{")
                out.append(_fail(inner + "  ", f"数组元素 {elem_arg} 取值失败（类型不符 / 越界）"))
                out.append(f"{inner}}}")
                out.append(f"{inner}{target}.push_back({item});")
        elif elem_kind == "enum":
            text = namer.next("text")
            item = namer.next("item")
            out.append(f"{inner}std::string_view {text};")
            out.append(f"{inner}if (!{element}->AsString(&{text})) {{")
            out.append(_fail(inner + "  ", "数组元素必须是字符串"))
            out.append(f"{inner}}}")
            out.append(f"{inner}{elem_arg} {item}{{}};")
            out.append(f"{inner}if (!Parse{elem_arg}({text}, &{item})) {{")
            out.append(_fail(inner + "  ", "数组内含未知枚举值"))
            out.append(f"{inner}}}")
            out.append(f"{inner}{target}.push_back({item});")
        elif elem_kind == "struct":
            item = namer.next("item")
            out.append(f"{inner}{elem_arg} {item}{{}};")
            out.append(f"{inner}if (!IsOk(Decode{elem_arg}(*{element}, &{item}))) {{")
            out.append(_fail(inner + "  ", f"数组元素 {elem_arg} 解码失败"))
            out.append(f"{inner}}}")
            out.append(f"{inner}{target}.push_back(std::move({item}));")
        else:
            raise model.SchemaError("<codec>", field_type, f"list 元素类型 {arg} 没有编解码规则")
        out.append(f"{indent}}}")
        return
    raise model.SchemaError("<codec>", field_type, f"类型种类 {kind} 没有编解码规则")


def _emit_decode_fields(fields: tuple[model.Field, ...], source: str, value: str, out: list[str]) -> None:
    """逐字段生成解码语句（source = 承载 JSON 的 json::Value 左值；value = 目标结构体变量名）。"""
    namer = _Namer()
    # 必填且必须非空的字段（判据与 Go/Dart 共用 model.required_fields）。
    # 枚举不在其中：C++ 枚举是 enum class，没有"空"的概念，非法值已被 Parse<Enum> 挡掉
    # （与 emit_dart 的 `continue  # 枚举无非法值` 同一处理）。
    # 结构体也不在其中：required 结构体的键存在性已由下面的 `field.required` 分支检查，
    # 结构体本身没有 `.empty()`（S-13）。
    non_empty = {
        field.name
        for field, kind, _arg in model.required_fields(model.Message("", "", 0, "", "", fields))
        if kind not in ("enum", "struct")
    }
    for field in fields:
        node = namer.next("node")
        target = f"{value}.{field.name}"
        out.append(f'  const json::Value* {node} = {source}.Find("{field.name}");')
        if field.required:
            out.append(f"  if ({node} == nullptr) {{")
            out.append(_fail("    ", f"必填键 {field.name} 缺失"))
            out.append("  }")
            _emit_decode_value(field.type, node, target, out, "  ", namer)
            if field.name in non_empty:
                out.append(f"  if ({target}.empty()) {{")
                out.append(_fail("    ", f"必填字段 {field.name} 不得为空"))
                out.append("  }")
        else:
            out.append(f"  if ({node} != nullptr && !{node}->IsNull()) {{")
            _emit_decode_value(field.type, node, target, out, "    ", namer)
            out.append("  }")


def _emit_encode_value(field_type: str, accessor: str, out: list[str], indent: str, namer: _Namer) -> str:
    """返回把 `accessor` 编码成 json::Value 的**表达式**；需要多条语句时先写进 out。

    只用于「单个值 -> 一个 json::Value」的场景（数组元素、结构体字段），
    顶层对象的键写出由 _emit_encode_fields 负责。
    """
    kind, arg = model.parse_type(field_type)
    if kind == "scalar":
        if arg in _CODEC_MAKER:
            maker, cast_type = _CODEC_MAKER[arg]
            if cast_type:
                return f"json::Value::{maker}(static_cast<{cast_type}>({accessor}))"
            return f"json::Value::{maker}({accessor})"
        if arg == "string":
            return f"json::Value::MakeString({accessor})"
        if arg == "bytes":
            return (
                f"json::Value::MakeString(json::Base64Encode(MakeSpan({accessor}.data(), {accessor}.size())))"
            )
        raise model.SchemaError("<codec>", field_type, f"标量 {arg} 没有编码规则")
    if kind == "enum":
        return f"json::Value::MakeString({arg}Name({accessor}))"
    if kind == "struct":
        return f"Encode{arg}({accessor})"
    if kind == "list":
        items = namer.next("items")
        entry = namer.next("entry")
        out.append(f"{indent}json::Value {items} = json::Value::MakeArray();")
        out.append(f"{indent}for (const auto& {entry} : {accessor}) {{")
        inner = _emit_encode_value(arg, entry, out, indent + "  ", namer)
        out.append(f"{indent}  {items}.Push({inner});")
        out.append(f"{indent}}}")
        return items
    raise model.SchemaError("<codec>", field_type, f"类型种类 {kind} 没有编码规则")


def _emit_encode_fields(fields: tuple[model.Field, ...], value: str, out: list[str]) -> None:
    namer = _Namer()
    for field in fields:
        accessor = f"{value}.{field.name}"
        expression = _emit_encode_value(field.type, accessor, out, "  ", namer)
        if model.omits_when_empty(field):
            # 与 Go 的 `json:"x,omitempty"` 完全同一条判据（model.omits_when_empty）：
            # 可选且为空的 string / bytes 不出键。解码端必须把「缺键」当默认值——生成物已保证。
            out.append(f"  if (!{accessor}.empty()) {{")
            out.append(f'    root.Set("{field.name}", {expression});')
            out.append("  }")
        else:
            out.append(f'  root.Set("{field.name}", {expression});')


def _emit_struct_codec(schema: model.Schema) -> list[str]:
    out: list[str] = []
    out.append("// ---- 公共结构体编解码 ----")
    out.append("")
    for struct_name in sorted(schema.structs):
        struct = schema.structs[struct_name]
        out.append(f"// Decode{struct.name} 从 JSON 对象解出 {struct.name}；非对象 / 类型不符返回失败。")
        out.append(f"inline Status Decode{struct.name}(const json::Value& node, {struct.name}* out) {{")
        out.append("  if (out == nullptr || !node.IsObject()) {")
        out.append(_fail("    ", "结构体必须是 JSON 对象"))
        out.append("  }")
        out.append(f"  {struct.name} value{{}};")
        _emit_decode_fields(struct.fields, "node", "value", out)
        out.append("  *out = std::move(value);")
        out.append("  return Status::Ok;")
        out.append("}")
        out.append("")
        out.append(f"// Encode{struct.name} 把 {struct.name} 写成 JSON（键顺序 = schema 字段顺序）。")
        out.append(f"inline json::Value Encode{struct.name}(const {struct.name}& value) {{")
        out.append("  json::Value root = json::Value::MakeObject();")
        _emit_encode_fields(struct.fields, "value", out)
        out.append("  return root;")
        out.append("}")
        out.append("")
    return out


def _secret_guard_lines(secret_keys: list[str]) -> list[str]:
    """secret 字段的 RAII 擦除守卫（声明在 root 之后、所有 early return 之前）。"""
    keys = ", ".join(f'"{key}"' for key in secret_keys)
    return [
        f"  constexpr std::string_view kSecretKeys[] = {{{keys}}};",
        f"  SecretFieldWipe secret_wipe{{&root, kSecretKeys, {len(secret_keys)}}};",
    ]


def _emit_message_codec(schema: model.Schema) -> list[str]:
    out: list[str] = []
    out.append(f"// ---- 消息编解码（{len(schema.messages)} 条，全部由 protocol.toml 生成）----")
    out.append("")
    for message in schema.messages:
        name = message.type_name
        secret_keys = [field.name for field in message.fields if field.secret]
        out.append(
            f"// {name}：{message.ns}.{message.name}（id={message.id}，{message.direction}）。"
        )
        out.append(f"inline Status Decode{name}Ex(std::string_view text, {name}* out) {{")
        out.append("  if (out == nullptr) {")
        out.append(_fail("    ", "out 为空"))
        out.append("  }")
        out.append("  json::Value root;")
        if secret_keys:
            out += _secret_guard_lines(secret_keys)
        out.append("  if (!IsOk(json::Parse(text, &root))) {")
        out.append(_fail("    ", "JSON 语法错误"))
        out.append("  }")
        out.append("  if (!root.IsObject()) {")
        out.append(_fail("    ", "消息体必须是 JSON 对象"))
        out.append("  }")
        out.append(f"  {name} value{{}};")
        _emit_decode_fields(message.fields, "root", "value", out)
        out.append("  *out = std::move(value);")
        out.append("  return Status::Ok;")
        out.append("}")
        out.append("")
        out.append(f"// Decode{name} 只关心「成功/失败」的调用方用这个薄壳。")
        out.append(f"inline bool Decode{name}(std::string_view text, {name}* out) {{")
        out.append(f"  return IsOk(Decode{name}Ex(text, out));")
        out.append("}")
        out.append("")
        out.append(f"// Encode{name} 序列化为 wire JSON。")
        out.append(f"inline std::string Encode{name}(const {name}& value) {{")
        out.append("  json::Value root = json::Value::MakeObject();")
        if secret_keys:
            out += _secret_guard_lines(secret_keys)
        _emit_encode_fields(message.fields, "value", out)
        out.append("  return json::Write(root);")
        out.append("}")
        out.append("")
    return out


def _emit_dispatch(schema: model.Schema) -> list[str]:
    alternatives = ", ".join(message.type_name for message in schema.messages)
    out: list[str] = []
    out.append("// ---- 统一分发（信封里的 MsgID 决定用哪条消息解码）----")
    out.append("")
    out.append(
        f"// Message 是全部 {len(schema.messages)} 条消息的统一载体。`std::variant` 保证「要么是某条消息，要么什么都不是」"
    )
    out.append("// 之外的第三种状态不存在——比 `void* + id` 少一类未定义行为。")
    out.append(f"using Message = std::variant<{alternatives}>;")
    out.append("")
    out.append("// DecodeMessage 按 id 解码；id 未知或字段非法返回 InvalidArgument。")
    out.append("inline Status DecodeMessage(MsgID id, std::string_view text, Message* out) {")
    out.append("  if (out == nullptr) {")
    out.append(_fail("    ", "out 为空"))
    out.append("  }")
    out.append("  switch (id) {")
    for message in schema.messages:
        name = message.type_name
        out.append(f"    case MsgID::{name}: {{")
        out.append(f"      {name} value{{}};")
        out.append(f"      const Status status = Decode{name}Ex(text, &value);")
        out.append("      if (!IsOk(status)) {")
        out.append("        return status;")
        out.append("      }")
        out.append("      *out = std::move(value);")
        out.append("      return Status::Ok;")
        out.append("    }")
    out.append("  }")
    out.append(_fail("  ", "未知 MsgID"))
    out.append("}")
    out.append("")
    out.append("// EncodeMessage 序列化；返回的 JSON 体不含信封（id 由 framing 层单独携带）。")
    out.append("inline std::string EncodeMessage(const Message& message) {")
    for message in schema.messages:
        name = message.type_name
        out.append(f"  if (const auto* found = std::get_if<{name}>(&message)) {{")
        out.append(f"    return Encode{name}(*found);")
        out.append("  }")
    out.append('  return std::string();  // 不可达：variant 一定命中上面某一条')
    out.append("}")
    out.append("")
    return out


def _struct_emit_order(schema: model.Schema) -> list[str]:
    """结构体按依赖顺序输出：被别的结构体引用的先输出。

    为什么不能按名字排序：schema_rev 6 的 DeviceInfo 有 list<Display> 字段，
    而 "DeviceInfo" < "Display"，按名字排序会先定义 DeviceInfo、后定义 Display，
    生成的 C++ 在 DeviceInfo 处看到未声明的 Display（Dart/Go 不在乎顺序，C++ 在乎）。
    """
    deps: dict[str, set[str]] = {}
    for name, struct in schema.structs.items():
        refs: set[str] = set()
        for field in struct.fields:
            kind, arg = model.parse_type(field.type)
            if kind == "struct":
                refs.add(arg)
            elif kind == "list":
                inner_kind, inner_arg = model.parse_type(arg)
                if inner_kind == "struct":
                    refs.add(inner_arg)
        deps[name] = refs
    order: list[str] = []
    done: set[str] = set()

    def visit(name: str, stack: set[str]) -> None:
        if name in done:
            return
        if name in stack:
            raise model.SchemaError(model.PROTOCOL_REL, f"struct.{name}", "结构体引用成环，无法按依赖排序")
        stack.add(name)
        for ref in sorted(deps.get(name, ())):
            visit(ref, stack)
        stack.discard(name)
        done.add(name)
        order.append(name)

    for name in sorted(deps):
        visit(name, set())
    return order


def emit_codec(schema: model.Schema) -> str:
    """protocol_codec_gen.hpp：结构体 + 消息的 JSON 编解码，不含信封。"""
    out = _preamble(
        schema,
        "NYCDESK_PROTOCOL_CODEC_GEN_HPP_",
        model.PROTOCOL_REL.as_posix() + "（codec 部分）",
        [
            "<cstddef>",
            "<cstdint>",
            "<string>",
            "<string_view>",
            "<utility>",
            "<variant>",
            "<vector>",
            "",
            '"nycdesk/common/status.hpp"',
            '"nycdesk/json/json.hpp"',
            '"nycdesk/protocol_gen.hpp"',
        ],
    )
    out.append("namespace nycdesk::protocol {")
    out.append("")
    out.append("// 为什么编解码单独一个头文件、而不是并进 protocol_gen.hpp：")
    out.append("//   protocol_gen.hpp 是**纯数据契约**，平台层（native/win_media）会直接 include 它取")
    out.append("//   枚举与常量；把 json.hpp（<variant> + 解析器实现）拖进去，等于让每个平台 TU 都编一遍")
    out.append("//   用不到的代码。平台层永远不需要 Encode/Decode（那是会话层的事）。")
    out.append("")
    out.append("// 解码口径（三端对齐，差异处显式注明）：")
    out.append("//   * 未知键忽略（对端加字段不能让老端拒收）；")
    out.append("//   * required 字段缺键 -> 失败；string/bytes/list 另要求非空（allow_empty 的 list 除外，model.required_fields）；")
    out.append("//     required 结构体只要求键存在（结构体自身的必填字段由 Decode<Struct> 校验）；")
    out.append("//     标量 0/false 是合法值，但**键仍必须出现**（比 Go 的 validate 更严一格：")
    out.append("//     Go 侧的 required 标量缺键会静默取 0，C++ 侧直接拒收。放宽容易收紧难，宁可先严）；")
    out.append("//   * 可选字段缺键或为 null -> 默认值（Go 的 omitempty 会让空 string 整键消失，")
    out.append("//     所以「缺键 == 默认值」是互通的必要条件）；")
    out.append("//   * 类型不符 / 数值越界 / 未知枚举值 -> 失败，绝不静默取 0。")
    out.append("")
    if any(field.secret for message in schema.messages for field in message.fields):
        out.append("// 秘密字段擦除守卫（schema 里标了 secret = true 的字段，当前只有 unlock.password）。")
        out.append("// 为什么不能靠析构：json::Value 析构只把字符串缓冲还给分配器，内容仍留在内存里。")
        out.append("// 守卫挂在 root 声明之后、所有 early return 之前：解码/编码的每一条返回路径（含异常）")
        out.append("// 都会在离开作用域时把秘密字段从 root 里擦掉。Find 返回 const Value*，WipeString")
        out.append("// 非 const，需要 const_cast（与宿主 peer_session 的写法一致）。")
        out.append("struct SecretFieldWipe {")
        out.append("  json::Value* root;")
        out.append("  std::string_view const* names;")
        out.append("  std::size_t count;")
        out.append("  SecretFieldWipe(json::Value* root_in, std::string_view const* names_in, std::size_t count_in)")
        out.append("      : root(root_in), names(names_in), count(count_in) {}")
        out.append("  SecretFieldWipe(const SecretFieldWipe&) = delete;")
        out.append("  SecretFieldWipe& operator=(const SecretFieldWipe&) = delete;")
        out.append("  ~SecretFieldWipe() {")
        out.append("    if (root == nullptr) {")
        out.append("      return;")
        out.append("    }")
        out.append("    for (std::size_t index = 0; index < count; ++index) {")
        out.append("      if (const json::Value* value = root->Find(names[index])) {")
        out.append("        const_cast<json::Value*>(value)->WipeString();")
        out.append("      }")
        out.append("    }")
        out.append("  }")
        out.append("};")
        out.append("")
    # 结构体按名字排序生成，前面的结构体可能引用后面的（DeviceInfo 引用 Display）。
    # 先给所有结构体编解码一个前向声明，否则生成的 TU 里 EncodeDisplay 还没声明就被调用。
    out.append("// 结构体编解码的前向声明（结构体按名字排序，前向引用必须有声明）。")
    for struct_name in sorted(schema.structs):
        out.append(f"inline Status Decode{struct_name}(const json::Value& node, {struct_name}* out);")
        out.append(f"inline json::Value Encode{struct_name}(const {struct_name}& value);")
    out.append("")
    out += _emit_struct_codec(schema)
    out += _emit_message_codec(schema)
    out += _emit_dispatch(schema)
    out.append("}  // namespace nycdesk::protocol")
    out.append("")
    out.append("#endif  // NYCDESK_PROTOCOL_CODEC_GEN_HPP_")
    return "\n".join(out).rstrip("\n") + "\n"
