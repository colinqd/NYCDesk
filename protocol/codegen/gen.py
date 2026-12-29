#!/usr/bin/env python3
"""NYCDesk 协议代码生成入口（唯一入口，其它 emit_*.py 不单独执行）。

用法：
    python protocol/codegen/gen.py              # 生成（仅在内容变化时落盘）
    python protocol/codegen/gen.py --check      # 有漂移 -> 打印文件名并 exit 1
    python protocol/codegen/gen.py --out DIR    # 生成到指定根目录（默认仓库根）

幂等保证：
  * 生成物内不含时间戳 / 随机量 / 绝对路径（manifest 里只有仓库相对路径与内容 sha256）；
  * 文件按路径字典序产出，哈希表按键排序；
  * 统一以 LF 换行、UTF-8 无 BOM 写出，避免 Windows 上 CRLF 抖动；
  * 生成结果必须是各语言格式化工具稳定形态（Go: gofmt clean；C++: -Wall 零警告）。

退出码：0 正常 / 1 漂移（--check）/ 2 schema 错误。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import emit_cpp  # noqa: E402
import emit_dart  # noqa: E402
import emit_go  # noqa: E402
import emit_profiles  # noqa: E402
import emit_wire  # noqa: E402
import model  # noqa: E402

MANIFEST_REL = Path("protocol/gen/manifest.json")
# 生成物目录（用于检出「协议删了消息但文件残留」的孤儿文件）
GENERATED_DIRS = (
    Path("server/signaling/internal/protocol"),
    Path("native/common/include/nycdesk"),
    Path("apps/desktop_ui/lib/protocol/gen"),
    emit_wire.FIXTURE_DIR,
)
GENERATED_SUFFIXES = ("_gen.go", "_gen.hpp", "_gen.dart", ".json")

EXIT_OK = 0
EXIT_DRIFT = 1
EXIT_SCHEMA = 2


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def build_outputs(schema: model.Schema, repo_root: Path) -> dict[Path, str]:
    """汇总五个生成器（含 wire 夹具）的输出 + manifest。返回 {仓库相对路径: 内容}。"""
    files: dict[Path, str] = {}
    for module in (emit_go, emit_cpp, emit_dart, emit_profiles, emit_wire):
        for path, content in module.emit(schema).items():
            if path in files:
                raise model.SchemaError(path, "", f"生成器重复产出同一文件（模块 {module.__name__}）")
            files[path] = content
    files[MANIFEST_REL] = _manifest_text(schema, repo_root, files)
    return {path: files[path] for path in sorted(files, key=lambda item: item.as_posix())}


CODEC_REL = Path("native/common/include/nycdesk/protocol_codec_gen.hpp")


def verify_codec_guards(schema: model.Schema, files: dict[Path, str]) -> list[str]:
    """生成器自检：带 secret 字段的消息，Decode<X>Ex / Encode<X> 必须挂擦除守卫。

    为什么放在生成器里而不是只靠生成物测试：守卫一旦被 emit_cpp 的某次改动漏掉，
    生成物照样能编、行为测试也照样绿（内存清零不可观测），只有对生成文本的断言能当场
    变红。守卫必须出现在 root 声明之后、函数体里，且键表就是该消息的 secret 字段名。
    """
    problems: list[str] = []
    codec = files.get(CODEC_REL, "")
    secret_messages = [m for m in schema.messages if any(f.secret for f in m.fields)]
    if secret_messages and "struct SecretFieldWipe" not in codec:
        problems.append(f"{CODEC_REL.as_posix()}: 缺少 SecretFieldWipe 守卫定义")
    for message in secret_messages:
        name = message.type_name
        keys = [f.name for f in message.fields if f.secret]
        guard = f"SecretFieldWipe secret_wipe{{&root, kSecretKeys, {len(keys)}}};"
        for signature, anchor in (
            (f"inline Status Decode{name}Ex(", "  json::Value root;\n"),
            (f"inline std::string Encode{name}(", "  json::Value root = json::Value::MakeObject();\n"),
        ):
            start = codec.find(signature)
            if start < 0:
                problems.append(f"{CODEC_REL.as_posix()}: 找不到 {signature}...")
                continue
            end = codec.find("\n}\n", start)
            body = codec[start : end if end >= 0 else len(codec)]
            anchor_pos = body.find(anchor)
            if anchor_pos < 0:
                problems.append(f"{CODEC_REL.as_posix()}: {signature}... 找不到 root 声明")
                continue
            if body.find(guard, anchor_pos) < 0:
                problems.append(f"{CODEC_REL.as_posix()}: {signature}... 未在 root 声明后挂 SecretFieldWipe 守卫")
            for key in keys:
                if f'"{key}"' not in body:
                    problems.append(f"{CODEC_REL.as_posix()}: {signature}... 守卫键表缺少 {key}")
    return problems


def _lf_bytes(data: bytes) -> bytes:
    """把 CRLF 归一成 LF，供比较与哈希使用（写出永远是 LF，见 _expected_content）。

    为什么必须归一：检出方可能配了 core.autocrlf=true（Windows 默认），文本文件在
    工作区里就成了 CRLF，而生成物在库内是 LF。比对原始字节会把「内容完全相同」的
    CRLF 检出判成 12 个文件漂移；更糟的是 --check 的修法提示会把 CRLF 内容的哈希
    写进 manifest —— 那才是真漂移，且会让 LF 检出反过来变红。
    仓库根还有 .gitattributes 从检出侧固定换行，两边都堵上。
    """
    return data.replace(b"\r\n", b"\n")


def _manifest_text(schema: model.Schema, repo_root: Path, files: dict[Path, str]) -> str:
    payload = {
        "generator_version": schema.meta["generator_version"],
        "protocol_version": int(schema.meta["protocol_version"]),
        "schema_rev": schema.meta["schema_rev"],
        "message_count": len(schema.messages),
        "error_count": len(schema.errors),
        "media_header_size": schema.media_size,
        "profile_count": len(schema.profiles),
        "source_hashes": {
            relative.as_posix(): sha256_bytes(_lf_bytes((repo_root / relative).read_bytes()))
            for relative in sorted((model.PROTOCOL_REL, model.ERRORS_REL, model.PROFILES_REL), key=lambda p: p.as_posix())
        },
        "files": {path.as_posix(): sha256_bytes(content.encode("utf-8")) for path, content in files.items()},
    }
    return json.dumps(payload, indent=2, sort_keys=True) + "\n"


def _expected_content(content: str) -> bytes:
    """统一 UTF-8 + LF 写出（不做 os.linesep 转换）。"""
    return content.replace("\r\n", "\n").encode("utf-8")


def find_drift(root: Path, files: dict[Path, str], known: dict[Path, str] | None = None) -> list[str]:
    """返回漂移列表（missing / changed / stale），空列表表示零漂移。

    `known` 是「全部生成物」的集合：`--emit-wire-fixtures` 会把比对面收窄到夹具，
    但孤儿文件必须仍按全量算，否则其余生成物会被误报成 stale。
    """
    problems: list[str] = []
    for path, content in files.items():
        target = root / path
        if not target.exists():
            problems.append(f"missing  {path.as_posix()}")
            continue
        if _lf_bytes(target.read_bytes()) != _expected_content(content):
            problems.append(f"changed  {path.as_posix()}")
    for orphan in _find_orphans(root, known if known is not None else files):
        problems.append(f"stale    {orphan}")
    return problems


def _find_orphans(root: Path, files: dict[Path, str]) -> list[str]:
    known = {path.as_posix() for path in files}
    orphans: list[str] = []
    for directory in GENERATED_DIRS:
        base = root / directory
        if not base.is_dir():
            continue
        for candidate in sorted(base.iterdir()):
            if not candidate.is_file():
                continue
            if not candidate.name.endswith(GENERATED_SUFFIXES):
                continue
            relative = candidate.relative_to(root).as_posix()
            if relative not in known:
                orphans.append(relative)
    return orphans


def write_outputs(root: Path, files: dict[Path, str]) -> tuple[int, int]:
    """写出发生变化的文件，返回 (写入数, 未变数)。"""
    written = 0
    unchanged = 0
    for path, content in files.items():
        target = root / path
        data = _expected_content(content)
        if target.exists() and target.read_bytes() == data:
            unchanged += 1
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        written += 1
    return written, unchanged


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        prog="gen.py",
        description="从 protocol/schema/*.toml + protocol/profiles.toml 生成三语言协议代码与 manifest",
    )
    parser.add_argument("--check", action="store_true", help="只校验是否与源码一致（有漂移 exit 1）")
    parser.add_argument("--out", default=None, help="输出根目录（默认仓库根）")
    parser.add_argument("--quiet", action="store_true", help="只输出错误")
    parser.add_argument(
        "--emit-wire-fixtures",
        action="store_true",
        help="只处理 tests/contract/fixtures/kotlin 下的 wire 契约夹具（调试/单跑夹具时用）",
    )
    args = parser.parse_args(argv)

    repo_root = Path(__file__).resolve().parents[2]
    out_root = Path(args.out).resolve() if args.out else repo_root

    try:
        schema = model.load(repo_root)
    except model.SchemaError as exc:
        print(f"schema error: {exc}", file=sys.stderr)
        return EXIT_SCHEMA

    problems = model.validate(schema)
    if problems:
        print(f"schema invalid ({len(problems)} problem(s)):", file=sys.stderr)
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        return EXIT_SCHEMA

    all_files = build_outputs(schema, repo_root)
    guard_problems = verify_codec_guards(schema, all_files)
    if guard_problems:
        print(f"codegen secret-field guard missing ({len(guard_problems)}):", file=sys.stderr)
        for problem in guard_problems:
            print(f"  - {problem}", file=sys.stderr)
        return EXIT_DRIFT
    files = all_files
    if args.emit_wire_fixtures:
        # 夹具默认随其余生成物一起产出（manifest 与 --check 才管得住它们）；这个开关只是
        # 把落盘/比对面收窄到夹具，给「只想刷新夹具」的人一条不需要重写代码生成物的路。
        files = {path: text for path, text in files.items() if path.parent == emit_wire.FIXTURE_DIR}
    if args.check:
        drift = find_drift(out_root, files, all_files)
        if drift:
            print(f"codegen drift detected ({len(drift)} file(s)):", file=sys.stderr)
            for item in drift:
                print(f"  {item}", file=sys.stderr)
            print("fix: python protocol/codegen/gen.py  (禁止手改生成物)", file=sys.stderr)
            return EXIT_DRIFT
        if not args.quiet:
            print(
                f"codegen check: {len(files)} file(s) up to date "
                f"(schema_rev={schema.meta['schema_rev']}, messages={len(schema.messages)}, errors={len(schema.errors)})"
            )
        return EXIT_OK

    written, unchanged = write_outputs(out_root, files)
    if not args.quiet:
        print(
            f"codegen: wrote {written}, unchanged {unchanged}, total {len(files)} "
            f"(schema_rev={schema.meta['schema_rev']})"
        )
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
