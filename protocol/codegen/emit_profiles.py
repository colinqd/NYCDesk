#!/usr/bin/env python3
"""profile 参数表生成器：`protocol/profiles.toml` -> C++ / Dart 头文件 + Go 片段。

为什么 Go 只有片段而不是独立文件：任务书 §1 A4 冻结的 Go 生成物是
`{messages,errors,consts,enums}_gen.go` 四个文件，所以 profile 表作为 `consts_gen.go`
的一部分落地（由 `emit_go.emit_consts()` 调用本模块的 `go_block()`）。

纪律（评审结论 §3.1）：profile 是**配置数据**，不是代码分支。
生成物只提供参数表 + 按名查找，不生成任何 `if (cad)` 逻辑。
"""

from __future__ import annotations

from pathlib import Path

import model  # noqa: E402

CPP_INCLUDE_DIR = Path("native/common/include/nycdesk")
DART_DIR = Path("apps/desktop_ui/lib/protocol/gen")

# ---------------------------------------------------------------------------
# Go 片段（被 emit_go.emit_consts 拼进 consts_gen.go）
# ---------------------------------------------------------------------------


def snake_ident(name: str) -> str:
    """Go 字段名：与 emit_go 一致（MaxWidth / FPS / UseUDP）。"""
    return model.camel(name)


def go_block(schema: model.Schema) -> list[str]:
    """返回 Go 代码行（ProfileParams + ProfileOffice/ProfileCad + 查找函数）。"""
    out: list[str] = [
        "// ProfileParams 一套 profile 参数（源 protocol/profiles.toml）。",
        "// 纪律：CAD/Office 差异是配置数据而不是代码分支；Session 启动时读取一次注入 MediaConfig。",
        "// 字段顺序 = schema PROFILE_FIELD_SPECS 顺序（生成物，勿手改）。",
        "type ProfileParams struct {",
    ]
    rows = [(snake_ident(name), model.go_type(text)) for name, text in model.PROFILE_FIELD_SPECS]
    widths = [max(len(row[index]) for row in rows) for index in range(2)]
    for name, type_text in rows:
        out.append(f"\t{name.ljust(widths[0])} {type_text}")
    out.append("}")
    out.append("")

    ordered = [name for name in model.PROFILE_NAMES if name in schema.profiles]
    for name in ordered:
        var_name = "Profile" + model.camel(name)
        out.append(f"// {var_name} {name} profile 默认参数（P0 口径：1080p30 可读可用）。")
        out.append(f"var {var_name} = ProfileParams{{")
        literals = []
        for field_name, field_type in model.PROFILE_FIELD_SPECS:
            value = dict(schema.profiles[name].values)[field_name]
            literals.append((snake_ident(field_name), _go_literal(field_type, value)))
        width = max(len(key) for key, _ in literals) + 1
        for key, literal in literals:
            out.append(f"\t{(key + ':').ljust(width)} {literal},")
        out.append("}")
        out.append("")

    out.append("// ProfileByName 按 profile 名（office / cad）取参数表；未知名称返回 false。")
    out.append("func ProfileByName(name string) (ProfileParams, bool) {")
    out.append("\tswitch name {")
    for name in ordered:
        out.append(f'\tcase "{name}":')
        out.append(f"\t\treturn Profile{model.camel(name)}, true")
    out.append("\t}")
    out.append("\treturn ProfileParams{}, false")
    out.append("}")
    out.append("")
    out.append("// ProfileNames 返回全部 profile 名（顺序固定，与 schema 一致）。")
    names = ", ".join(f'"{name}"' for name in ordered)
    out.append(f"var ProfileNames = [...]string{{{names}}}")
    out.append("")
    return out


def _go_literal(type_text: str, value: object) -> str:
    kind, arg = model.parse_type(type_text)
    if kind == "scalar":
        if arg == "string":
            return f'"{value}"'
        if arg == "bool":
            return "true" if value else "false"
        return str(int(value))  # type: ignore[arg-type]
    if kind == "enum":
        return f'{arg}("{value}")'
    if kind == "list":
        items = ", ".join(f'"{item}"' for item in value)  # type: ignore[union-attr]
        return f"[]string{{{items}}}"
    raise model.SchemaError("<profile-go>", type_text, f"profile 不支持 {kind}")


# ---------------------------------------------------------------------------
# C++ profiles_gen.hpp
# ---------------------------------------------------------------------------


def emit_cpp(schema: model.Schema) -> str:
    """profiles_gen.hpp：ProfileParams 结构体 + 两套参数表的 constexpr 常量。"""
    rev = schema.meta.get("schema_rev", "?")
    gen = schema.meta.get("generator_version", "?")
    out = [
        f"// {model.GENERATED_HEADER}",
        f"// source: {model.PROFILES_REL.as_posix()} schema_rev={rev} generator_version={gen}",
        "// regenerate: python protocol/codegen/gen.py",
        "",
        "#ifndef NYCDESK_PROFILES_GEN_HPP_",
        "#define NYCDESK_PROFILES_GEN_HPP_",
        "",
        "#include <array>",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        '#include "nycdesk/protocol_gen.hpp"',
        "",
        "namespace nycdesk::protocol {",
        "",
        "// profile 参数字段顺序（与 protocol/profiles.toml 的 11 个字段一一对应）：",
        "//   max_width, max_height, fps, bitrate_kbps, codec_pref/codec_pref_count,",
        "//   chroma, input_mode, capture_default, use_udp, keyframe_interval, req_keyframe_on_gap",
        "// 注意：为兼容 C++17（无 designated initializer），下面用位置初始化，顺序不可改。",
        "struct ProfileParams {",
        "  std::uint16_t max_width{};",
        "  std::uint16_t max_height{};",
        "  std::uint16_t fps{};",
        "  std::uint32_t bitrate_kbps{};",
        "  const std::string_view* codec_pref{nullptr};",
        "  std::size_t codec_pref_count{0};",
        "  Chroma chroma{};",
        "  InputMode input_mode{};",
        "  std::string_view capture_default{};",
        "  bool use_udp{false};",
        "  std::uint16_t keyframe_interval{};",
        "  bool req_keyframe_on_gap{false};",
        "};",
        "",
        "namespace detail {",
    ]
    ordered = [name for name in model.PROFILE_NAMES if name in schema.profiles]
    for name in ordered:
        codec = dict(schema.profiles[name].values)["codec_pref"]
        items = ", ".join(f'"{item}"' for item in codec)
        out.append(
            f"inline constexpr std::array<std::string_view, {len(codec)}> "
            f"kCodecPref{model.camel(name)}{{{items}}};"
        )
    out.append("}  // namespace detail")
    out.append("")
    for name in ordered:
        values = dict(schema.profiles[name].values)
        chroma = values["chroma"]
        input_mode = values["input_mode"]
        out.append(f"// kProfile{model.camel(name)} {name} profile 默认参数（P0：1080p30 可读可用）。")
        out.append(f"inline constexpr ProfileParams kProfile{model.camel(name)}{{")
        out.append(f"    {int(values['max_width'])}u,")
        out.append(f"    {int(values['max_height'])}u,")
        out.append(f"    {int(values['fps'])}u,")
        out.append(f"    {int(values['bitrate_kbps'])}u,")
        out.append(f"    detail::kCodecPref{model.camel(name)}.data(),")
        out.append(f"    detail::kCodecPref{model.camel(name)}.size(),")
        out.append(f"    Chroma::{chroma},")
        out.append(f"    InputMode::{input_mode},")
        out.append(f'    "{values["capture_default"]}",')
        out.append(f"    {'true' if values['use_udp'] else 'false'},")
        out.append(f"    {int(values['keyframe_interval'])}u,")
        out.append(f"    {'true' if values['req_keyframe_on_gap'] else 'false'},")
        out.append("};")
        out.append("")
    out.append("// ProfileParamsFor 按 ProfileId 取参数表（Session 启动时读一次，之后只传值）。")
    out.append("inline constexpr const ProfileParams& ProfileParamsFor(ProfileId id) noexcept {")
    out.append("  return id == ProfileId::Cad ? kProfileCad : kProfileOffice;")
    out.append("}")
    out.append("")
    out.append("}  // namespace nycdesk::protocol")
    out.append("")
    out.append("#endif  // NYCDESK_PROFILES_GEN_HPP_")
    return "\n".join(out).rstrip("\n") + "\n"


# ---------------------------------------------------------------------------
# Dart profiles_gen.dart
# ---------------------------------------------------------------------------


def emit_dart(schema: model.Schema) -> str:
    """profiles_gen.dart：ProfileParams + office/cad 两套常量。"""
    rev = schema.meta.get("schema_rev", "?")
    gen = schema.meta.get("generator_version", "?")
    out = [
        f"// {model.GENERATED_HEADER}",
        f"// source: {model.PROFILES_REL.as_posix()} schema_rev={rev} generator_version={gen}",
        "// regenerate: python protocol/codegen/gen.py",
        "",
        "import 'messages_gen.dart';",
        "",
        "/// ProfileParams 一套 profile 参数（源 protocol/profiles.toml）。",
        "///",
        "/// 纪律：CAD/Office 差异是配置数据而不是代码分支；Session 启动时读取一次注入媒体配置。",
        "class ProfileParams {",
        "  const ProfileParams({",
    ]
    for name, type_text in model.PROFILE_FIELD_SPECS:
        out.append(f"    required this.{model.dart_ident(name)},")
    out.append("  });")
    out.append("")
    for name, type_text in model.PROFILE_FIELD_SPECS:
        out.append(f"  /// `{name}`（`{type_text}`）。")
        out.append(f"  final {model.dart_type(type_text)} {model.dart_ident(name)};")
    out.append("")
    for profile_name in [n for n in model.PROFILE_NAMES if n in schema.profiles]:
        values = dict(schema.profiles[profile_name].values)
        out.append(f"  /// {profile_name} profile 默认参数（P0：1080p30 可读可用）。")
        out.append(f"  static const ProfileParams {model.dart_ident(profile_name)} = ProfileParams(")
        for field_name, field_type in model.PROFILE_FIELD_SPECS:
            literal = _dart_literal(field_type, values[field_name])
            out.append(f"        {model.dart_ident(field_name)}: {literal},")
        out.append("      );")
        out.append("")
    out.append("  /// of 按 ProfileId 取参数表；未知 ID 回落到 office（只有两套 profile）。")
    out.append("  static ProfileParams of(ProfileId id) =>")
    out.append("      id == ProfileId.cad ? cad : office;")
    out.append("}")
    out.append("")
    return "\n".join(out).rstrip("\n") + "\n"


def _dart_literal(type_text: str, value: object) -> str:
    kind, arg = model.parse_type(type_text)
    if kind == "scalar":
        if arg == "string":
            return f"'{value}'"
        if arg == "bool":
            return "true" if value else "false"
        return str(int(value))  # type: ignore[arg-type]
    if kind == "enum":
        return f"{arg}.{model.dart_ident(str(value))}"
    if kind == "list":
        items = ", ".join(f"'{item}'" for item in value)  # type: ignore[union-attr]
        return f"<String>[{items}]"
    raise model.SchemaError("<profile-dart>", type_text, f"profile 不支持 {kind}")


def emit(schema: model.Schema) -> dict[Path, str]:
    """纯函数：返回 {相对路径: 文件内容}（C++ 与 Dart 两个完整文件）。"""
    return {
        CPP_INCLUDE_DIR / "profiles_gen.hpp": emit_cpp(schema),
        DART_DIR / "profiles_gen.dart": emit_dart(schema),
    }
