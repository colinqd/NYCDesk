"""schema v3（双向互控 W1）专项断言：grant / 能力前缀 / 媒体头 / input 归一化 / 新增错误码。"""

from __future__ import annotations

import json
import re
import tomllib
from pathlib import Path

from .common import GEN_SUFFIXES, verdict
from .fixtures import CONTRACT_FIXTURE_DIR, _mentions
from .model import Artifacts, Check, Expected
from .parse import (
    CPP_STRUCT_RE,
    DART_CLASS_RE,
    GO_STRUCT_RE,
    parse_cpp_errors,
    parse_dart_errors,
    parse_go_errors,
    read_text,
)

W1_PREFIXES = ("role:", "codec:", "render:", "input:", "tls:")
W1_GRANT_FIELDS = (
    ("grant_id", "string"),
    ("direction_hint", "string"),
    ("holder", "string"),
    ("expires_at_ms", "u64"),
    ("revoked", "bool"),
)
# offset 17 的字节：schema_rev 24 起名字由 `reserved` 改成 `duration_ms`（音频每帧的时长，
# 视频写 0 = 未知）。**字节数、偏移、类型都没变**，所以这条判据守住的东西没变 ——
# "第 17 字节必须是 u8 且三端都有这个字段"。改名而不是新增字段，是因为 20 字节的头已经没有
# 空位，而时长必须随帧走（抖动缓冲按它排程）。
W1_MEDIA_EXT = (("stream_id", 16, "u8"), ("duration_ms", 17, "u8"), ("display_id", 18, "u16"))
W1_NEW_ERRORS = (
    ("ROLE_CONFLICT", 14, False),
    ("GRANT_DENIED", 15, True),
    ("CAPABILITY_UNSUPPORTED", 16, False),
    ("LEASE_EXPIRED", 17, True),
)
W1_ROLES = ("Host", "Client")
W1_VIOLATIONS = Path("tests/fixtures/violations")
def _protocol_toml(root: Path) -> dict:
    """直读 protocol.toml（W1 断言需要 media.header / start / input 的原文，Expected 只存消息字段）。"""
    return tomllib.loads(read_text(root / "protocol/schema/protocol.toml"))
def _w1_struct_body(text: str, name: str, language: str) -> str:
    """取指定 struct/class 的正文；找不到返回空串。"""
    pattern = {"go": GO_STRUCT_RE, "cpp": CPP_STRUCT_RE, "dart": DART_CLASS_RE}[language]
    for struct_name, body in pattern.findall(text):
        if struct_name == name:
            return body
    return ""
def _prefix_tokens(text: str, quote: str) -> list[str]:
    """抽取 `"role:"` 这类命名空间前缀字面量。"""
    return re.findall(re.escape(quote) + r"([a-z]+:)" + re.escape(quote), text)
def check_grant_message(root: Path, expected: Expected, artifacts: Artifacts, cpp_override: str | None = None) -> Check:
    """grant 消息：schema 字段/类型/方向 + 三端生成物都带全部 5 个字段。"""
    protocol = _protocol_toml(root)
    entry = protocol.get("session", {}).get("grant", {})
    problems: list[str] = []
    if not entry:
        problems.append("缺少 [session.grant]")
    else:
        if int(entry.get("id", 0)) != 11:
            problems.append(f"grant.id={entry.get('id')} != 11")
        if entry.get("direction") != "both":
            problems.append(f"grant.direction={entry.get('direction')!r} != 'both'")
        fields = entry.get("fields", {})
        want_names = [name for name, _type in W1_GRANT_FIELDS]
        if list(fields) != want_names:
            problems.append(f"grant 字段顺序 {list(fields)} != {want_names}")
        for name, want_type in W1_GRANT_FIELDS:
            got_type = str(fields.get(name, {}).get("type", ""))
            if got_type != want_type:
                problems.append(f"grant.{name} 类型 {got_type!r} != {want_type!r}")

    for language, path in (
        ("go", artifacts.go_messages),
        ("cpp", artifacts.cpp_protocol),
        ("dart", artifacts.dart_messages),
    ):
        text = cpp_override if language == "cpp" and cpp_override is not None else read_text(path)
        body = _w1_struct_body(text, "Grant", language)
        if not body:
            problems.append(f"{language} 缺少 Grant 结构体")
            continue
        for name, _type in W1_GRANT_FIELDS:
            if not _mentions(body, name):
                problems.append(f"{language} Grant 缺字段 {name}")
    return verdict("grant_message", problems, "grant id=11，5 个字段名/类型三端一致")
def check_capability_prefixes(
    root: Path,
    artifacts: Artifacts,
    override_language: str | None = None,
    override_text: str | None = None,
) -> Check:
    """capability_prefixes：schema 白名单与三端生成物逐字一致。"""
    protocol = _protocol_toml(root)
    declared = protocol.get("constants", {}).get("capability_prefixes")
    problems: list[str] = []
    if tuple(declared or ()) != W1_PREFIXES:
        problems.append(f"constants.capability_prefixes={declared!r} != {list(W1_PREFIXES)}")

    for language, path, quote in (
        ("go", artifacts.go_consts, '"'),
        ("cpp", artifacts.cpp_protocol, '"'),
        ("dart", artifacts.dart_messages, "'"),
    ):
        text = override_text if language == override_language and override_text is not None else read_text(path)
        got = _prefix_tokens(text, quote)
        if sorted(got) != sorted(W1_PREFIXES):
            problems.append(f"{language} 前缀 {got} != {list(W1_PREFIXES)}")
    return verdict("capability_prefixes", problems, "5 个能力命名空间前缀（role/codec/render/input/tls）三端一致")
def check_media_header_ext(root: Path, artifacts: Artifacts, cpp_override: str | None = None) -> Check:
    """媒体头 20 字节：schema offset 16/17/18 + 三端新增字段 + C++ static_assert。"""
    protocol = _protocol_toml(root)
    header = protocol.get("media", {}).get("header", {})
    fields = header.get("fields", {})
    problems: list[str] = []
    if int(header.get("size", 0)) != 20:
        problems.append(f"media.header.size={header.get('size')} != 20")
    for name, offset, want_type in W1_MEDIA_EXT:
        spec = fields.get(name, {})
        if int(spec.get("offset", -1)) != offset:
            problems.append(f"{name} offset={spec.get('offset')} != {offset}")
        if str(spec.get("type", "")) != want_type:
            problems.append(f"{name} 类型 {spec.get('type')!r} != {want_type!r}")

    cpp_text = cpp_override if cpp_override is not None else read_text(artifacts.cpp_protocol)
    cpp_body = _w1_struct_body(cpp_text, "MediaHeader", "cpp")
    if not cpp_body:
        problems.append("C++ 缺少 MediaHeader 结构体")
    else:
        for name, _offset, _type in W1_MEDIA_EXT:
            if not _mentions(cpp_body, name):
                problems.append(f"C++ MediaHeader 缺字段 {name}")
    if "sizeof(MediaHeader) == kMediaHeaderSize" not in cpp_text:
        problems.append("C++ 缺少 sizeof(MediaHeader) == kMediaHeaderSize 的 static_assert")

    go_consts = read_text(artifacts.go_consts)
    if not re.search(r"\bMediaHeaderSize\s*=\s*20\b", go_consts):
        problems.append("Go consts_gen.go 的 MediaHeaderSize 不是 20")
    go_body = _w1_struct_body(read_text(artifacts.go_messages), "MediaHeader", "go")
    for name, _offset, _type in W1_MEDIA_EXT:
        if not _mentions(go_body, name):
            problems.append(f"Go MediaHeader 缺字段 {name}")
    dart_body = _w1_struct_body(read_text(artifacts.dart_messages), "MediaHeader", "dart")
    for name, _offset, _type in W1_MEDIA_EXT:
        if not _mentions(dart_body, name):
            problems.append(f"Dart MediaHeader 缺字段 {name}")
    return verdict("media_header_ext", problems,
                   "媒体头 20 字节，stream_id/duration_ms(旧名 reserved)/display_id 位于 16/17/18 且三端一致")
def check_input_norm(root: Path, protocol_override: dict | None = None) -> Check:
    """input 归一化：x_norm/y_norm 是唯一写入坐标（MouseMove 必填），x/y 标 DEPRECATED，direction 双向。"""
    protocol = protocol_override if protocol_override is not None else _protocol_toml(root)
    entry = protocol.get("session", {}).get("input", {})
    fields = entry.get("fields", {})
    problems: list[str] = []
    if entry.get("direction") != "both":
        problems.append(f"session.input.direction={entry.get('direction')!r} != 'both'")
    for name in ("x_norm", "y_norm"):
        spec = fields.get(name, {})
        if not spec:
            problems.append(f"缺少 {name}")
            continue
        if str(spec.get("type", "")) != "u16":
            problems.append(f"{name} 类型 {spec.get('type')!r} != 'u16'")
        doc = str(spec.get("doc", ""))
        if "必填" not in doc or "MouseMove" not in doc:
            problems.append(f"{name} 的 doc 必须声明「kind=MouseMove 时必填」（当前 {doc!r}）")
    if str(fields.get("direction_hint", {}).get("type", "")) != "string":
        problems.append("缺少 direction_hint(string)")
    for name in ("x", "y"):
        spec = fields.get(name, {})
        if "DEPRECATED" not in str(spec.get("doc", "")):
            problems.append(f"{name} 的 doc 未标 DEPRECATED")
        if spec.get("required"):
            problems.append(f"{name} 已废弃，不得 required=true")
    return verdict(
        "input_norm_fields",
        problems,
        "x_norm/y_norm 为唯一写入坐标（MouseMove 必填），x/y 仅解码兼容（DEPRECATED）",
    )
def check_deprecated_not_written(root: Path, extra_json: Path | None = None) -> Check:
    """deprecated 字段不得出现在写入样例：input*.json 契约夹具禁止出现 x / y。"""
    protocol = _protocol_toml(root)
    fields = protocol.get("session", {}).get("input", {}).get("fields", {})
    problems: list[str] = []
    for name in ("x", "y"):
        if "DEPRECATED" not in str(fields.get(name, {}).get("doc", "")):
            problems.append(f"{name} 未标 DEPRECATED（deprecated 约束失效）")
    for name in ("x_norm", "y_norm"):
        if name not in fields:
            problems.append(f"缺少替代字段 {name}")

    fixtures = sorted((root / CONTRACT_FIXTURE_DIR).glob("input*.json"))
    if extra_json is not None:
        fixtures.append(extra_json)
    for path in fixtures:
        try:
            payload = json.loads(read_text(path))
        except ValueError:
            problems.append(f"{path.name} 不是合法 JSON")
            continue
        if isinstance(payload, dict):
            for name in ("x", "y"):
                if name in payload:
                    problems.append(f"{path.name} 写入样例使用了 deprecated 字段 {name!r}（必须用 x_norm/y_norm）")
    return verdict("deprecated_fields_not_written", problems, f"{len(fixtures)} 份 input 写入样例均未使用 x/y")
# 消费端扫描范围：手写的、真正读 session.input 的源码。生成物按 *_gen.* 命名排除
# （生成的解码器必须能读 x/y 才能「仅解码兼容」，它出现在这里就是误报）。
CONSUMER_SOURCE_ROOTS = (Path("native"), Path("apps"), Path("server"))
CONSUMER_SOURCE_SUFFIXES = (".cpp", ".cc", ".hpp", ".h", ".kt", ".dart", ".go")
# 一条 C++ 声明：protocol::Input move / const protocol::Input& in / protocol::Input* p。
CPP_INPUT_DECL = re.compile(
    r"(?:nycdesk::)?protocol::Input\s*(?:const\s*)?(?:&&|&|\*)?\s*([A-Za-z_]\w*)"
)
# Kotlin/Dart/Go 里读 wire 键 "x"/"y"。写（赋值）不算：`this["x"] = 0` 是生产者补零，合法。
WIRE_KEY_READS = {
    "x": (
        re.compile(r"\b(?:get|opt)(?:Int|Long|Double|Float|Boolean|String)\s*\(\s*[\"']x[\"']"),
        re.compile(r"\[\s*[\"']x[\"']\s*\](?!\s*=(?!=))"),
        re.compile(r"\.get\s*\(\s*[\"']x[\"']\s*\)"),
    ),
    "y": (
        re.compile(r"\b(?:get|opt)(?:Int|Long|Double|Float|Boolean|String)\s*\(\s*[\"']y[\"']"),
        re.compile(r"\[\s*[\"']y[\"']\s*\](?!\s*=(?!=))"),
        re.compile(r"\.get\s*\(\s*[\"']y[\"']\s*\)"),
    ),
}
# 读 wire 键 "x"/"y" 一律判红，不设「这个文件是不是在处理输入」的前置判断：
# 那种判断会给「一个完全不认识 x_norm 的消费端」开口子，而那正是要抓的形状。
# schema 里另有 struct Display 的 x/y（虚拟桌面原点，不是废弃字段），若将来真有 Dart/Kotlin
# 端要解析它，就在这里加一条带理由的例外，让它在评审里被看见，而不是靠模式猜。
CONSUMER_WIRE_KEY_ALLOWLIST: tuple[str, ...] = ()
def _consumer_sources(root: Path) -> list[Path]:
    """「手写源码」清单：排除生成物、构建产物与生成目录。"""
    files: list[Path] = []
    for relative in CONSUMER_SOURCE_ROOTS:
        base = root / relative
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix not in CONSUMER_SOURCE_SUFFIXES:
                continue
            if path.name.endswith(GEN_SUFFIXES):
                continue
            if any(part in {"build", "node_modules", ".dart_tool", "gen"} for part in path.parts):
                continue
            files.append(path)
    return files
def check_input_consumer_fields(root: Path) -> Check:
    """消费端（读 session.input 的一方）必须读 x_norm/y_norm，不得读已废弃的 x/y。

    为什么只查生产端不够（NYCD-18 教训）：生产端样例一直是 x_norm/y_norm，
    消费者 input_pipeline.cpp 却读 x/y —— 两个字段都在协议里、都能解码、夹具也按 x/y 造数据，
    于是 33 个单测全绿，而真机上每一次绝对移动都注入到 (0,0)。写端契约（input_norm_fields /
    deprecated_fields_not_written）抓不到这类错误，读端必须单独钉住。
    """
    problems: list[str] = []
    scanned_cpp = 0
    scanned_wire = 0
    for path in _consumer_sources(root):
        try:
            text = read_text(path)
        except OSError:
            problems.append(f"{path.as_posix()} 读取失败")
            continue
        relative = path.relative_to(root).as_posix()
        if path.suffix in (".cpp", ".cc", ".hpp", ".h"):
            scanned_cpp += 1
            for match in CPP_INPUT_DECL.finditer(text):
                name = match.group(1)
                if name in {"if", "else", "for", "while", "return", "sizeof"}:
                    continue
                for field, legit in (("x", "x_norm"), ("y", "y_norm")):
                    read = re.compile(
                        r"\b" + re.escape(name) + r"\s*(?:\.|->)\s*" + field + r"\b"
                    )
                    for hit in read.finditer(text):
                        line = text.count("\n", 0, hit.start()) + 1
                        problems.append(
                            f"{relative}:{line} 读了 deprecated 字段 {name}.{field}（必须读 {legit}；"
                            "x/y 恒为 0，绝对注入会全部落到屏幕左上角）"
                        )
        else:
            scanned_wire += 1
            if relative in CONSUMER_WIRE_KEY_ALLOWLIST:
                continue
            for field, patterns in WIRE_KEY_READS.items():
                for pattern in patterns:
                    for hit in pattern.finditer(text):
                        line = text.count("\n", 0, hit.start()) + 1
                        problems.append(
                            f"{relative}:{line} 读了 deprecated wire 键 {field!r}"
                            f"（输入坐标必须读 {field}_norm）"
                        )
    return verdict(
        "input_consumer_fields",
        problems,
        f"{scanned_cpp} 份 C++ + {scanned_wire} 份 Dart/Kotlin/Go 消费端源码均只读 x_norm/y_norm",
    )
def check_start_roles(root: Path, protocol_override: dict | None = None) -> Check:
    """start.roles / active_direction / coord_space 的类型与取值域（由 Role 枚举小写映射固定）。"""
    protocol = protocol_override if protocol_override is not None else _protocol_toml(root)
    fields = protocol.get("session", {}).get("start", {}).get("fields", {})
    problems: list[str] = []
    if str(fields.get("roles", {}).get("type", "")) != "list<string>":
        problems.append(f"roles 类型 {fields.get('roles', {}).get('type')!r} != 'list<string>'")
    for name in ("active_direction", "coord_space"):
        if str(fields.get(name, {}).get("type", "")) != "string":
            problems.append(f"{name} 类型 {fields.get(name, {}).get('type')!r} != 'string'")
    role_values = tuple(protocol.get("enums", {}).get("Role", ()))
    if role_values != W1_ROLES:
        problems.append(f"Role 枚举 {role_values} 必须恰为 {W1_ROLES}（roles 取值域 = 其小写）")
    return verdict("start_roles", problems, "roles=list<string>（host/client），active_direction/coord_space 为 string")
def check_new_errors(artifacts: Artifacts, cpp_override: str | None = None) -> Check:
    """新 4 错误码：id 14..17、retryable 与 added=true，三端一致。"""
    problems: list[str] = []
    cpp_text = cpp_override if cpp_override is not None else read_text(artifacts.cpp_errors)
    cpp = parse_cpp_errors(cpp_text)
    id_by_name: dict[str, int] = cpp["id_by_name"]  # type: ignore[assignment]
    go = parse_go_errors(read_text(artifacts.go_errors))
    go_wire_to_const = {wire: const for const, wire in go["const_to_wire"].items()}  # type: ignore[union-attr]
    dart = {
        wire: (retryable, added)
        for _ident, wire, retryable, added in parse_dart_errors(read_text(artifacts.dart_errors))
    }

    for name, want_id, want_retryable in W1_NEW_ERRORS:
        enum_name = "".join(part[:1].upper() + part[1:].lower() for part in name.split("_"))
        if id_by_name.get(enum_name) != want_id:
            problems.append(f"C++ {name} id={id_by_name.get(enum_name)} != {want_id}")
        const = go_wire_to_const.get(name)
        if const is None:
            problems.append(f"Go 缺少 {name}")
        else:
            if bool(go["retryable"].get(const, False)) != want_retryable:  # type: ignore[union-attr]
                problems.append(f"Go {name} retryable 不符")
            if not bool(go["added"].get(const, False)):  # type: ignore[union-attr]
                problems.append(f"Go {name} added 不为 true")
        if name not in dart:
            problems.append(f"Dart 缺少 {name}")
        else:
            retryable, added = dart[name]
            if retryable != want_retryable:
                problems.append(f"Dart {name} retryable 不符")
            if not added:
                problems.append(f"Dart {name} added 不为 true")
    return verdict("new_errors", problems, "ROLE_CONFLICT/GRANT_DENIED/CAPABILITY_UNSUPPORTED/LEASE_EXPIRED = 14..17")
