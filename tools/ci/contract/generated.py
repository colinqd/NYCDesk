"""生成物一致性：gen.py --check、manifest 自洽（rev / sha256 / 集合）、生成物头。"""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

from .common import generated_files, header_ok, sha256_bytes
from .model import Check


def check_gen_check(root: Path) -> Check:
    """① gen.py --check 必须 exit 0。"""
    gen_py = root / "protocol/codegen/gen.py"
    result = subprocess.run(
        [sys.executable, str(gen_py), "--check"],
        cwd=str(root),
        capture_output=True,
        text=True,
        check=False,
    )
    detail = (result.stdout.strip() or result.stderr.strip()).replace("\n", " | ")[:400]
    return Check("gen_check", result.returncode == 0, f"exit={result.returncode} {detail}")
def check_manifest(root: Path, manifest_path: Path, expected_rev: str, header: str) -> list[Check]:
    """② manifest 哈希 + schema_rev + 集合一致；③ 生成物头标记。"""
    if not manifest_path.is_file():
        return [Check("manifest", False, f"缺少 {manifest_path.relative_to(root).as_posix()}")]

    payload = json.loads(manifest_path.read_text(encoding="utf-8"))
    declared: dict[str, str] = dict(payload.get("files", {}))
    checks: list[Check] = []

    checks.append(
        Check(
            "manifest_schema_rev",
            str(payload.get("schema_rev")) == expected_rev,
            f"manifest={payload.get('schema_rev')} toml={expected_rev}",
        )
    )

    mismatched: list[str] = []
    for relative, digest in sorted(declared.items()):
        target = root / relative
        if not target.is_file():
            mismatched.append(f"{relative} 缺失")
            continue
        data = target.read_bytes()
        actual = sha256_bytes(data)
        if actual != digest:
            # P3-⑤：不截断哈希——手改最后一个字节也必须肉眼可见
            mismatched.append(f"{relative}（{len(data)} 字节）sha256 实际={actual} 声明={digest}")
    checks.append(
        Check(
            "manifest_hashes",
            not mismatched,
            f"{len(declared)} 个文件 sha256 全部匹配（完整 64 位十六进制，不截断）"
            if not mismatched
            else "; ".join(mismatched[:5]),
        )
    )

    on_disk = {path.relative_to(root).as_posix() for path in generated_files(root)}
    missing_in_manifest = sorted(on_disk - set(declared))
    missing_on_disk = sorted(set(declared) - on_disk)
    checks.append(
        Check(
            "manifest_coverage",
            not missing_in_manifest and not missing_on_disk,
            "集合一致"
            if not missing_in_manifest and not missing_on_disk
            else f"未登记={missing_in_manifest} 未生成={missing_on_disk}",
        )
    )

    # JSON 夹具不能写注释，生成标记由 manifest 的 sha256 与 `gen.py --check` 的字节级比对承担；
    # 这里只对代码生成物断言首行（手加一个未登记的 .json 会先被 manifest_coverage 判红）。
    bad_header = [
        path.relative_to(root).as_posix()
        for path in generated_files(root)
        if path.suffix != ".json" and not header_ok(path, header)
    ]
    checks.append(
        Check(
            "generated_header",
            not bad_header,
            "全部含 Code generated 头" if not bad_header else f"缺头={bad_header}",
        )
    )
    return checks
