#!/usr/bin/env python3
"""文档漂移检查：只读，不修改任何文件。

六类可机核的漂移（对应 COL-235 §2）：

  ① path    文档里引用的相对路径不存在（Markdown 链接、图片链接 + 行内代码里的仓库路径）
  ② schema  文档写出的 ``schema_rev=N`` 不等于 protocol/schema/protocol.toml 的真值
  ③ version 文档写出的当前版本号/versionCode 不等于 VERSION / build.gradle.kts 的真值
  ④ line    ``file:line`` / ``file:start-end`` 指向的文件不存在或行号越界
  ⑤ const   文档写出的 semantic_pairs.toml 常量值不等于该配对解析出的真值
  ⑥ conflict 已经提交到主干的未解决合并冲突标记（<<<<<<< / >>>>>>>）

用法：
    python tools/ci/docs_drift.py                # 默认检查 docs/**/*.md + README.md + DOC/STATUS.md
    python tools/ci/docs_drift.py --json         # 机器可读输出（runall.py 消费）
    python tools/ci/docs_drift.py --root DIR     # 指定仓库根（runall.py 传入）
    python tools/ci/docs_drift.py docs/foo.md    # 只检查指定文件
    python tools/ci/docs_drift.py --scope docs   # 目录可重复
    python tools/ci/docs_drift.py --selftest     # 必红输入反向断言

约定（写文档的人需要知道）：

  * 当前 schema 版本一律写成 ``schema_rev=26``（等号）；``schema_rev 6（历史）`` 这种
    带空格/括号的写法只表示历史沿革，本脚本不把它当当前值。
  * 当前版本一律写成 ``当前版本：0.5.3`` / ``versionName 0.5.3`` / ``versionCode 503``；
    发布说明里的历史版本号不要带这些前缀。
  * ``docs/archive/**`` 是历史快照：仍检查路径与行号，但不检查 schema/版本号。
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

try:
    import tomllib
except ModuleNotFoundError:  # Python < 3.11
    tomllib = None

ROOT = Path(__file__).resolve().parents[2]

DEFAULT_SCOPES = ("docs", "README.md", "DOC/STATUS.md")


def _configure_utf8_output() -> None:
    """Windows 控制台默认 GBK：不钉住就会把中文漂移信息打成乱码（CI 里无影响，本机复现时才需要）。"""
    for stream in (sys.stdout, sys.stderr):
        reconfigure = getattr(stream, "reconfigure", None)
        if reconfigure is not None:
            reconfigure(encoding="utf-8", errors="replace")


PATH_EXTENSIONS = (
    "c", "cc", "cpp", "cxx", "h", "hpp", "mm", "go", "dart", "kt", "kts", "java",
    "py", "toml", "json", "md", "sh", "ps1", "yml", "yaml", "txt", "xml", "gradle",
)
CODE_PATH_RE = re.compile(
    r"^([A-Za-z0-9_.\-/]+?\.(?:" + "|".join(PATH_EXTENSIONS) + r"))(?:[:：]\d+(?:\s*[-–—~]\s*\d+)?)?$"
)
LINE_REF_RE = re.compile(
    r"(?<![\w./\\-])((?:[A-Za-z]:)?[A-Za-z0-9_./\\-]+?\.(?:"
    + "|".join(PATH_EXTENSIONS)
    + r"))[:：](\d+)(?:\s*[-–—~]\s*(\d+))?"
)
MD_LINK_RE = re.compile(r"(?<!!)\[[^\]]*\]\(([^()\s]+)(?:\s+\"[^\"]*\")?\)")
MD_IMAGE_RE = re.compile(r"!\[[^\]]*\]\(([^()\s]+)(?:\s+\"[^\"]*\")?\)")
MD_LINK_DEF_RE = re.compile(r"^\s*\[[^\]]+\]:\s*(\S+)")
SCHEMA_RE = re.compile(r"schema_rev\s*[=:]\s*[\"']?(\d+)")
VERSION_CLAIM_RE = re.compile(
    r"(?:当前版本(?:号)?|versionName|versionCode)\s*[:：=]?\s*[`\"']?(?:v)?(\d+(?:\.\d+){0,2})"
)
CURRENT_SEMVER_RE = re.compile(r"当前\s*[`\"']?v?(\d+\.\d+\.\d+)`?")
FENCE_RE = re.compile(r"```.*?```", re.S)
INLINE_CODE_RE = re.compile(r"`([^`\n]+)`")
SCHEME_RE = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*:")

CONVENTIONAL_TOP_DIRS = {
    "apps", "coord", "docs", "native", "packaging", "pki", "protocol",
    "reports", "server", "tests", "tools", "DOC",
}
# 构建产物目录：文档可以写它们的名字，但它们本来就不该在仓库里（也不该有人手工维护）。
ARTIFACT_DIRS = {"build", "dist", ".dart_tool", "node_modules", "CMakeFiles", "out", "target"}


def is_artifact(path: str) -> bool:
    return any(segment in ARTIFACT_DIRS for segment in path.replace("\\", "/").split("/"))


class Drift:
    __slots__ = ("kind", "path", "line", "message")

    def __init__(self, kind: str, path: str, line: int, message: str) -> None:
        self.kind = kind
        self.path = path
        self.line = line
        self.message = message

    def as_dict(self) -> dict:
        return {"kind": self.kind, "path": self.path, "line": self.line, "message": self.message}

    def __str__(self) -> str:
        return f"{self.path}:{self.line}: [{self.kind}] {self.message}"


def _read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8-sig", errors="replace")


def _derive_version_code(version: str) -> int | None:
    """与 apps/android/app/build.gradle.kts 文件头同一条规则：major*10000+minor*100+patch。"""
    parts = version.split(".")
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        return None
    major, minor, patch = (int(p) for p in parts)
    if not all(0 <= p <= 99 for p in (major, minor, patch)):
        return None
    return major * 10000 + minor * 100 + patch


def load_truth(root: Path = ROOT) -> dict:
    protocol = root / "protocol" / "schema" / "protocol.toml"
    if tomllib is None:
        raise SystemExit("需要 Python 3.11+（tomllib）来读取 protocol.toml")
    with protocol.open("rb") as handle:
        meta = tomllib.load(handle)["meta"]
    version = _read_text(root / "VERSION").strip()
    build_gradle = root / "apps" / "android" / "app" / "build.gradle.kts"
    text = _read_text(build_gradle) if build_gradle.exists() else ""
    code = re.search(r"versionCode\s*=\s*(\d+)", text)
    name = re.search(r"versionName\s*=\s*\"([^\"]+)\"", text)
    return {
        "schema_rev": int(meta["schema_rev"]),
        "protocol_version": int(meta["protocol_version"]),
        "version": version,
        "version_code": int(code.group(1)) if code else _derive_version_code(version),
        "version_name": name.group(1) if name else version,
    }


def load_pair_truth(root: Path = ROOT) -> list[tuple[str, object, str]]:
    """读出 semantic_pairs.toml 每组的“文档里可以引用”的真值。

    这里只借 semantic_sync 的定位器（const/enum_arg/object_field/param/json_field），
    不重复它的 Dart↔Kotlin 比对：本脚本比的是“文档里写的值”与“已解析出的真值”，
    semantic_sync 比的是“Dart 与 Kotlin 两侧是否同值”。两者对象不同。
    """
    try:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import semantic_sync  # type: ignore
    except Exception as error:  # pragma: no cover - 只在拆分工具目录时发生
        print(f"docs_drift: 无法加载 semantic_sync，常量检查跳过：{error}", file=sys.stderr)
        return []
    result: list[tuple[str, object, str]] = []
    for pair in semantic_sync.load_pairs(root):
        if pair.truth == "dart":
            hit = semantic_sync._locate(root, pair.dart, "dart")
            if hit is not None:
                result.append((pair.name, hit.value, f"{pair.dart['file']}:{hit.line}"))
            continue
        if pair.truth == "kotlin":
            hit = semantic_sync._locate(root, pair.kotlin, "kotlin")
            if hit is not None:
                result.append((pair.name, hit.value, f"{pair.kotlin['file']}:{hit.line}"))
            continue
        value, error = semantic_sync._truth_value(root, pair)
        if value is not None and not error:
            source = pair.truth_file or pair.truth
            if pair.truth_key:
                source = f"{source}#{pair.truth_key}"
            result.append((pair.name, value, source))
    return result


def _claim_pattern(name: str) -> re.Pattern:
    return re.compile(
        re.escape(name)
        + r"\s*[=:]\s*(?:\"([^\"]*)\"|'([^']*)'|`([^`]*)`|([^\s`|，。;）)]+))"
    )


def _values_equal(claim: str, actual: object) -> bool:
    claim = claim.strip().strip("\"'`")
    if isinstance(actual, bool):
        return claim.lower() == ("true" if actual else "false")
    if isinstance(actual, int):
        try:
            return int(claim, 0) == actual
        except ValueError:
            return False
    if isinstance(actual, float):
        try:
            return abs(float(claim) - actual) < 1e-9
        except ValueError:
            return False
    return claim == str(actual).strip()


def resolve_path(raw: str, doc: Path, root: Path = ROOT) -> Path | None:
    """把文档里的相对路径解析成仓库内的绝对路径；外部/绝对路径返回 None（不检查）。"""
    value = raw.strip().strip("<>")
    value = value.split("#", 1)[0].split("?", 1)[0]
    if not value or value.startswith("#"):
        return None
    if SCHEME_RE.match(value) or value.startswith(("/", "~", "\\\\")):
        return None
    if re.match(r"^[A-Za-z]:", value):
        return None
    # 链接目标允许 `path:159` / `path:159-170` 的写法（点进源码行）；存在性按文件查。
    value = re.sub(r":\d+(?:\s*[-–—~]\s*\d+)?$", "", value)
    value = value.replace("\\", "/")
    if value.startswith("./"):
        value = value[2:]
    try:
        from urllib.parse import unquote

        value = unquote(value)
    except Exception:
        pass
    for base in (root, doc.parent, doc.parent.parent):
        candidate = (base / value).resolve()
        try:
            candidate.relative_to(root)
        except ValueError:
            continue
        if candidate.exists():
            return candidate
    return None


def strip_fences(text: str) -> str:
    """把围栏代码块替换成同样行数的空行，保持行号不变。"""
    def blank(match: re.Match) -> str:
        return "\n" * match.group(0).count("\n")

    return FENCE_RE.sub(blank, text)


def check_file(
    doc: Path,
    truth: dict,
    pair_truth: list[tuple[str, object, str]],
    archived: bool,
    *,
    text: str | None = None,
    rel: str | None = None,
    root: Path = ROOT,
) -> list[Drift]:
    if rel is None:
        rel = doc.relative_to(root).as_posix()
    raw = _read_text(doc) if text is None else text
    text = strip_fences(raw)
    lines = text.splitlines()
    drifts: list[Drift] = []

    # ① Markdown 链接与图片链接（图片同样可能被搬走，不能因为前面多个 ! 就跳过）
    for number, line in enumerate(lines, 1):
        targets = [(m.group(1), False) for m in MD_LINK_RE.finditer(line)]
        targets += [(m.group(1), True) for m in MD_IMAGE_RE.finditer(line)]
        definition = MD_LINK_DEF_RE.match(line)
        if definition:
            targets.append((definition.group(1), False))
        for target, is_image in targets:
            resolved = resolve_path(target, doc, root)
            label = "图片链接" if is_image else "链接"
            if resolved is None:
                # 只对“看起来是仓库内相对路径”的目标报缺；外部链接/锚点/绝对路径不查。
                value = target.split("#", 1)[0].split("?", 1)[0]
                if not value or SCHEME_RE.match(value) or value.startswith(("#", "/", "~")):
                    continue
                if re.match(r"^[A-Za-z]:", value) or value.startswith("//") or is_artifact(value):
                    continue
                drifts.append(Drift("path", rel, number, f"{label}目标不存在：{target}"))
                continue
            if not resolved.exists():
                drifts.append(Drift("path", rel, number, f"{label}目标不存在：{target}"))

    # ① 行内代码里的仓库路径（只认带扩展名或已知顶层目录的写法）
    for number, line in enumerate(lines, 1):
        for token in INLINE_CODE_RE.findall(line):
            token = token.strip()
            match = CODE_PATH_RE.match(token)
            candidate = match.group(1) if match else token
            if any(ch in candidate for ch in "<>*|{}() "):
                continue
            if candidate.startswith(("http://", "https://", "drive://")):
                continue
            if "/" not in candidate or "..." in candidate:
                continue
            first = candidate.split("/", 1)[0]
            # 裸文件名与 `net/Foo.kt` 这类“相对某个子工程”的简写不作为相对路径检查：
            # 同一份文档里不写根目录就无法唯一解析。约定见 docs/README.md：
            # 跨仓库引用必须从顶层目录写起（apps/、native/、server/…）。
            if first not in CONVENTIONAL_TOP_DIRS:
                continue
            if candidate.endswith("/"):
                resolved = resolve_path(candidate, doc, root)
                if resolved is None and not is_artifact(candidate):
                    drifts.append(Drift("path", rel, number, f"代码路径不存在：{candidate}"))
                continue
            resolved = resolve_path(candidate, doc, root)
            if resolved is None and not is_artifact(candidate):
                drifts.append(Drift("path", rel, number, f"代码路径不存在：{candidate}"))

    # ⑥ 未解决的合并冲突标记：已提交到主干的冲突块会让整份文档自相矛盾
    for number, line in enumerate(lines, 1):
        if line.startswith("<<<<<<< ") or line.startswith(">>>>>>> "):
            drifts.append(Drift("conflict", rel, number, f"未解决的冲突标记：{line[:24]}"))

    # ② schema_rev=N
    if not archived:
        for number, line in enumerate(lines, 1):
            for claim in SCHEMA_RE.findall(line):
                if int(claim) != truth["schema_rev"]:
                    drifts.append(
                        Drift(
                            "schema",
                            rel,
                            number,
                            f"schema_rev={claim}，实际 {truth['schema_rev']}",
                        )
                    )

    # ③ 当前版本 / versionCode
    if not archived:
        for number, line in enumerate(lines, 1):
            if "历史" in line:
                continue
            for claim in VERSION_CLAIM_RE.findall(line):
                if "." in claim:
                    if claim != truth["version"]:
                        drifts.append(
                            Drift("version", rel, number, f"版本 {claim}，VERSION 为 {truth['version']}")
                        )
                elif truth["version_code"] is not None and int(claim) != truth["version_code"]:
                    drifts.append(
                        Drift(
                            "version",
                            rel,
                            number,
                            f"versionCode {claim}，实际 {truth['version_code']}",
                        )
                    )
            for claim in CURRENT_SEMVER_RE.findall(line):
                if claim != truth["version"]:
                    drifts.append(
                        Drift("version", rel, number, f"当前版本 {claim}，VERSION 为 {truth['version']}")
                    )

    # ⑤ semantic_pairs.toml 里点名的常量值（文档写法：`paircode.min_length=6`）
    if not archived:
        for name, actual, source in pair_truth:
            pattern = _claim_pattern(name)
            for number, line in enumerate(lines, 1):
                if name not in line:
                    continue
                for match in pattern.finditer(line):
                    claim = next(group for group in match.groups() if group is not None)
                    if not _values_equal(claim, actual):
                        drifts.append(
                            Drift(
                                "const",
                                rel,
                                number,
                                f"{name}={claim}，真值 {actual!r}（{source}）",
                            )
                        )

    # ④ file:line 越界 / 文件不存在
    for number, line in enumerate(lines, 1):
        for match in LINE_REF_RE.finditer(line):
            raw_path, start, end = match.group(1), int(match.group(2)), match.group(3)
            if raw_path.startswith(("http", "//")):
                continue
            # 裸文件名（`keys.go:12`）同样无法唯一解析；只查带目录的 file:line。
            if "/" not in raw_path.replace("\\", "/") or "..." in raw_path:
                continue
            resolved = resolve_path(raw_path, doc, root)
            if resolved is None:
                # 不存在与“超出仓库范围的绝对路径”不同：前者是漂移。
                value = raw_path.replace("\\", "/")
                if value.startswith("./"):
                    value = value[2:]
                if value.startswith(("/", "~")) or re.match(r"^[A-Za-z]:", value):
                    continue
                drifts.append(Drift("line", rel, number, f"file:line 指向不存在的文件：{raw_path}"))
                continue
            try:
                total = sum(1 for _ in resolved.open("rb"))
            except OSError:
                drifts.append(Drift("line", rel, number, f"file:line 无法读取：{raw_path}"))
                continue
            if start < 1 or start > total:
                drifts.append(
                    Drift("line", rel, number, f"{raw_path}:{start} 越界（文件共 {total} 行）")
                )
            if end is not None and (int(end) < start or int(end) > total):
                drifts.append(
                    Drift("line", rel, number, f"{raw_path}:{start}-{end} 尾行越界（文件共 {total} 行）")
                )
    return drifts


def selftest(root: Path = ROOT, as_json: bool = False) -> int:
    """每条检查都必须有一个“到了自己那份证据上必须变红”的输入。"""
    truth = load_truth(root)
    pair_truth = load_pair_truth(root)
    cases = [
        ("docs_drift_path", "path", "docs/__selftest__.md", "[坏链接](definitely-missing.md)" + chr(10), None),
        ("docs_drift_image", "path", "docs/__selftest__.md", "![坏图](definitely-missing.png)" + chr(10), "图片链接"),
        ("docs_drift_schema", "schema", "docs/__selftest__.md", "schema_rev=999" + chr(10), None),
        ("docs_drift_version", "version", "docs/__selftest__.md", "当前版本：0.0.0" + chr(10), None),
        ("docs_drift_line", "line", "docs/__selftest__.md", "native/win_media/README.md:99999" + chr(10), None),
        ("docs_drift_const", "const", "docs/__selftest__.md", "paircode.min_length=99" + chr(10), None),
        ("docs_drift_conflict", "conflict", "docs/__selftest__.md", "<<<<<<< HEAD" + chr(10), None),
    ]
    rows: list[dict] = []
    for fixture, kind, rel, body, needle in cases:
        drifts = check_file(root / rel, truth, pair_truth, False, text=body, rel=rel, root=root)
        hits = [
            d for d in drifts
            if d.kind == kind and (needle is None or needle in d.message)
        ]
        rows.append(
            {
                "fixture": fixture,
                "detected": bool(hits),
                "detail": hits[0].message if hits else "MISSED（这条检查不会变红）",
            }
        )
    clean = check_file(
        root / "docs/__selftest__.md",
        truth,
        pair_truth,
        False,
        text="普通文档，没有链接、没有断言。" + chr(10),
        rel="docs/__selftest__.md",
        root=root,
    )
    rows.append(
        {
            "fixture": "docs_drift_clean",
            "detected": not clean,
            "detail": "干净输入不报" if not clean else f"FALSE POSITIVE ({clean[0]})",
        }
    )
    archived = check_file(
        root / "docs/archive/__selftest__.md",
        truth,
        pair_truth,
        True,
        text="schema_rev=999" + chr(10),
        rel="docs/archive/__selftest__.md",
        root=root,
    )
    archived_hit = [d for d in archived if d.kind == "schema"]
    rows.append(
        {
            "fixture": "docs_drift_archive",
            "detected": not archived_hit,
            "detail": "历史文档跳过 schema/版本断言" if not archived_hit else "MISSED（归档文档仍被 schema 检查）",
        }
    )
    all_detected = all(row["detected"] for row in rows)
    if as_json:
        print(
            json.dumps(
                {
                    "gate": "docs_drift",
                    "selftest": True,
                    "detected": rows,
                    "expected": len(rows),
                    "all_detected": all_detected,
                },
                ensure_ascii=False,
            )
        )
    else:
        for row in rows:
            status = "DETECTED" if row["detected"] else "MISS"
            print(f"SELFTEST {row['fixture']} {status} ({row['detail']})")
        passed = sum(1 for row in rows if row["detected"])
        print(f"SELFTEST {passed}/{len(rows)} DETECTED -> {'OK' if all_detected else 'FAIL'}")
    return 0 if all_detected else 1


def collect_files(scopes: list[str], root: Path = ROOT) -> list[Path]:
    files: list[Path] = []
    for scope in scopes:
        path = (root / scope).resolve()
        if path.is_dir():
            files.extend(sorted(p for p in path.rglob("*.md") if p.is_file()))
        elif path.is_file():
            files.append(path)
        else:
            print(f"docs_drift: 跳过不存在的 scope：{scope}", file=sys.stderr)
    seen: set[Path] = set()
    result = []
    for path in files:
        if path not in seen:
            seen.add(path)
            result.append(path)
    return result


def main(argv: list[str]) -> int:
    _configure_utf8_output()
    parser = argparse.ArgumentParser(description="只读检查文档漂移（路径 / schema_rev / 版本 / file:line）")
    parser.add_argument("paths", nargs="*", help="要检查的 Markdown 文件或目录（默认 docs/ 与 README.md）")
    parser.add_argument("--root", default=str(ROOT), help="仓库根目录")
    parser.add_argument("--scope", action="append", default=[], help="可重复；目录或文件")
    parser.add_argument("--json", action="store_true", help="输出单行 JSON（runall.py 消费）")
    parser.add_argument("--quiet", action="store_true", help="只输出汇总")
    parser.add_argument("--selftest", action="store_true", help="用必红输入验证每条检查真的会红")
    args = parser.parse_args(argv)
    root = Path(args.root).resolve()

    if args.selftest:
        return selftest(root, args.json)

    scopes = args.paths or args.scope or list(DEFAULT_SCOPES)
    files = collect_files(scopes, root)
    if not files:
        print("docs_drift: 没有找到要检查的文档", file=sys.stderr)
        return 2

    truth = load_truth(root)
    pair_truth = load_pair_truth(root)
    drifts: list[Drift] = []
    for doc in files:
        rel = doc.relative_to(root).as_posix()
        archived = rel.startswith("docs/archive/")
        drifts.extend(check_file(doc, truth, pair_truth, archived, root=root))

    drifts.sort(key=lambda d: (d.path, d.line, d.kind, d.message))
    if args.json:
        print(
            json.dumps(
                {
                    "gate": "docs_drift",
                    "status": "fail" if drifts else "pass",
                    "truth": truth,
                    "scope": [str(s) for s in scopes],
                    "files_checked": len(files),
                    "drift_count": len(drifts),
                    "files_with_drift": len({d.path for d in drifts}),
                    "drifts": [d.as_dict() for d in drifts],
                },
                ensure_ascii=False,
            )
        )
    else:
        if not args.quiet:
            for drift in drifts:
                print(drift)
        print(
            f"docs_drift: {len(drifts)} drift(s) in {len({d.path for d in drifts})} file(s), "
            f"{len(files)} file(s) checked (schema_rev={truth['schema_rev']}, VERSION={truth['version']})"
        )
    return 1 if drifts else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
