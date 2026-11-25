#!/usr/bin/env python3
"""W5.3：为打包产物生成 CycloneDX 1.5 JSON SBOM（随包发布）。

只依赖标准库。组件来源是「实际被打进包里的文件」——每个可执行文件一条
`type=application` 组件，哈希用 SHA-256；协议事实源单独记一条组件，版本取
`protocol/schema/protocol.toml` 的 meta（protocol_version / schema_rev）。

用法（仓库根）：
  python packaging/sbom/gen_cyclonedx.py --version 0.1.0-w5
  python packaging/sbom/gen_cyclonedx.py --version 0.1.0-w5 --package-dir packaging/dist/nycdesk-0.1.0-w5-win-x64-portable
退出码：0 = 已生成；2 = 缺包目录。
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import re
import uuid
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def read_protocol_meta() -> tuple[str, str]:
    """从协议事实源读 protocol_version / schema_rev；读不到时返回空串（不猜）。"""
    toml_path = REPO_ROOT / "protocol" / "schema" / "protocol.toml"
    if not toml_path.exists():
        return "", ""
    text = toml_path.read_text(encoding="utf-8", errors="replace")
    version = re.search(r"^\s*protocol_version\s*=\s*(\d+)", text, re.MULTILINE)
    schema = re.search(r'^\s*schema_rev\s*=\s*"([^"]+)"', text, re.MULTILINE)
    return (version.group(1) if version else "", schema.group(1) if schema else "")


def build_components(package_dir: Path) -> list[dict]:
    components: list[dict] = []
    for path in sorted(package_dir.rglob("*")):
        if not path.is_file():
            continue
        if path.name in {"MANIFEST.txt"}:
            continue
        relative = path.relative_to(package_dir).as_posix()
        is_binary = path.suffix.lower() == ".exe"
        components.append(
            {
                "type": "application" if is_binary else "file",
                "name": relative,
                "version": "0.0.0",
                "hashes": [{"alg": "SHA-256", "content": sha256_of(path)}],
            }
        )
    return components


def main() -> int:
    parser = argparse.ArgumentParser(description="生成 CycloneDX 1.5 SBOM")
    parser.add_argument("--version", required=True)
    parser.add_argument("--package-dir", default="")
    parser.add_argument("--out", default="")
    args = parser.parse_args()

    package_dir = (
        Path(args.package_dir)
        if args.package_dir
        else REPO_ROOT / "packaging" / "dist" / f"nycdesk-{args.version}-win-x64-portable"
    )
    if not package_dir.is_dir():
        print(f"FAIL: 包目录不存在：{package_dir}（先跑 packaging/windows/build-portable.ps1）")
        return 2

    components = build_components(package_dir)
    protocol_version, schema_rev = read_protocol_meta()
    if protocol_version or schema_rev:
        components.append(
            {
                "type": "data",
                "name": "nycdesk-protocol-schema",
                "version": f"{protocol_version or '?'}.{schema_rev or '?'}",
                "description": "协议事实源 protocol/schema/*.toml（生成物的输入）",
            }
        )

    bom = {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "serialNumber": f"urn:uuid:{uuid.uuid4()}",
        "version": 1,
        "metadata": {
            "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(),
            "tools": [{"vendor": "NYCDesk", "name": "gen_cyclonedx.py", "version": "1.0"}],
            "component": {
                "type": "application",
                "name": "NYCDesk",
                "version": args.version,
            },
        },
        "components": components,
    }

    out_path = Path(args.out) if args.out else (
        REPO_ROOT / "packaging" / "dist" / "sbom" / f"nycdesk-{args.version}.cdx.json"
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(bom, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"sbom={out_path}")
    print(f"components={len(components)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
