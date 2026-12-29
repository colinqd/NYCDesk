#!/usr/bin/env python3
"""secret 字段擦除生成器的正/负对照测试（P0，NYCD-471）。

为什么要有它：内存是否被清零在单测里观测不到（析构后那块内存已不可访问），
所以这条安全约束只能钉在「生成器必须产出擦除守卫」与「schema 只允许把 secret 标在
能擦的位置」两件事上。正向证明真产物带守卫；负向证明去掉守卫/标错位置时检查必红。

用法：python protocol/codegen/secret_wipe_test.py   （全绿 exit 0；任一失败打印 FAIL 并 exit 1）
"""

from __future__ import annotations

import shutil
import sys
import tempfile
from pathlib import Path

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import emit_cpp  # noqa: E402
import gen  # noqa: E402
import model  # noqa: E402

REPO_ROOT = _HERE.parents[1]
FAILURES: list[str] = []


def check(name: str, condition: bool, detail: str = "") -> None:
    print(f"[{'PASS' if condition else 'FAIL'}] {name} {detail}".rstrip())
    if not condition:
        FAILURES.append(name)


def _function_body(codec: str, signature: str) -> str:
    start = codec.find(signature)
    if start < 0:
        return ""
    end = codec.find("\n}\n", start)
    return codec[start : end if end >= 0 else len(codec)]


def _temp_schema_root(protocol_toml: str) -> Path:
    root = Path(tempfile.mkdtemp(prefix="nycd-secret-test-"))
    schema_dir = root / "protocol" / "schema"
    schema_dir.mkdir(parents=True)
    (schema_dir / "protocol.toml").write_text(protocol_toml, encoding="utf-8")
    shutil.copyfile(REPO_ROOT / model.ERRORS_REL, root / model.ERRORS_REL)
    shutil.copyfile(REPO_ROOT / model.PROFILES_REL, root / model.PROFILES_REL)
    return root


def test_positive_guard_present() -> None:
    schema = model.load(REPO_ROOT)
    unlock = next(m for m in schema.messages if m.ns == "session" and m.name == "unlock")
    password = next(f for f in unlock.fields if f.name == "password")
    check("schema-password-secret", password.secret is True, "session.unlock.password.secret=true")
    files = gen.build_outputs(schema, REPO_ROOT)
    codec = files[gen.CODEC_REL]
    check("generator-assertion-pass", gen.verify_secret_fields(schema, files) == [])
    check("guard-struct-emitted", "struct SecretFieldWipe" in codec)
    decode_body = _function_body(codec, "inline Status DecodeUnlockEx(")
    encode_body = _function_body(codec, "inline std::string EncodeUnlock(")
    guard = "SecretFieldWipe secret_wipe{&root, kSecretKeys, 1};"
    for label, body, anchor in (
        ("decode", decode_body, "json::Value root;\n"),
        ("encode", encode_body, "json::Value root = json::Value::MakeObject();\n"),
    ):
        anchor_pos = body.find(anchor)
        guard_pos = body.find(guard)
        check(f"{label}-guard-after-root", anchor_pos >= 0 and guard_pos > anchor_pos)
        check(f"{label}-key-table", 'kSecretKeys[] = {"password"}' in body)


def test_negative_missing_guard_fails_checker() -> None:
    schema = model.load(REPO_ROOT)
    files = gen.build_outputs(schema, REPO_ROOT)
    codec = files[gen.CODEC_REL]
    guard_line = "  SecretFieldWipe secret_wipe{&root, kSecretKeys, 1};\n"
    for label, signature in (
        ("decode", "inline Status DecodeUnlockEx("),
        ("encode", "inline std::string EncodeUnlock("),
    ):
        body = _function_body(codec, signature)
        start = codec.find(signature)
        end = codec.find("\n}\n", start)
        mutated = codec[:start] + body.replace(guard_line, "", 1) + codec[end:]
        mutated_files = dict(files)
        mutated_files[gen.CODEC_REL] = mutated
        problems = gen.verify_secret_fields(schema, mutated_files)
        check(
            f"negative-missing-{label}-guard-detected",
            any(signature in problem for problem in problems),
            f"problems={len(problems)}",
        )


def test_negative_secret_on_non_string_rejected() -> None:
    protocol_toml = (REPO_ROOT / model.PROTOCOL_REL).read_text(encoding="utf-8")
    old = 'password = { type = "string", required = true, secret = true,'
    new = 'password = { type = "u32", required = true, secret = true,'
    assert old in protocol_toml
    root = _temp_schema_root(protocol_toml.replace(old, new, 1))
    try:
        try:
            model.load(root)
            check("negative-non-string-secret-rejected", False, "未抛 SchemaError")
        except model.SchemaError as exc:
            check("negative-non-string-secret-rejected", "secret" in str(exc), str(exc))
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_negative_secret_on_struct_rejected() -> None:
    protocol_toml = (REPO_ROOT / model.PROTOCOL_REL).read_text(encoding="utf-8")
    marker = "[struct.Candidate.fields]"
    assert marker in protocol_toml
    start = protocol_toml.index(marker) + len(marker)
    start = protocol_toml.index("\n", start) + 1
    line_end = protocol_toml.index("\n", start)
    first_line = protocol_toml[start:line_end]
    assert "= {" in first_line
    mutated_line = first_line.replace("= {", '= { secret = true,', 1)
    root = _temp_schema_root(protocol_toml[:start] + mutated_line + protocol_toml[line_end:])
    try:
        try:
            model.load(root)
            check("negative-struct-secret-rejected", False, "未抛 SchemaError")
        except model.SchemaError as exc:
            check("negative-struct-secret-rejected", "secret" in str(exc), str(exc))
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_negative_no_secret_field_emits_no_guard() -> None:
    protocol_toml = (REPO_ROOT / model.PROTOCOL_REL).read_text(encoding="utf-8")
    old = 'password = { type = "string", required = true, secret = true,'
    new = 'password = { type = "string", required = true,'
    assert old in protocol_toml
    root = _temp_schema_root(protocol_toml.replace(old, new, 1))
    try:
        schema = model.load(root)
        codec = emit_cpp.emit_codec(schema)
        check("negative-no-secret-no-guard", "SecretFieldWipe" not in codec)
        unlock = next(m for m in schema.messages if m.ns == "session" and m.name == "unlock")
        password = next(f for f in unlock.fields if f.name == "password")
        check("negative-no-secret-flag-false", password.secret is False)
    finally:
        shutil.rmtree(root, ignore_errors=True)


def main() -> int:
    test_positive_guard_present()
    test_negative_missing_guard_fails_checker()
    test_negative_secret_on_non_string_rejected()
    test_negative_secret_on_struct_rejected()
    test_negative_no_secret_field_emits_no_guard()
    if FAILURES:
        print(f"FAIL: {len(FAILURES)} check(s) failed: {', '.join(FAILURES)}")
        return 1
    print("PASS: secret wipe generator checks")
    return 0


if __name__ == "__main__":
    sys.exit(main())
