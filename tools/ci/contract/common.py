"""通用断言工具：哈希/首个差异/序列与集合比对/判定/生成物枚举。"""

from __future__ import annotations

import hashlib
from pathlib import Path

from .model import Check

GEN_DIRS = (
    Path("server/signaling/internal/protocol"),
    Path("native/common/include/nycdesk"),
    Path("apps/desktop_ui/lib/protocol/gen"),
    Path("tests/contract/fixtures/kotlin"),
)
GEN_SUFFIXES = ("_gen.go", "_gen.hpp", "_gen.dart", ".json")
def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()
def first_diff(actual: bytes, expected: bytes) -> str:
    """定位首个差异字节（P3-⑤：哈希不截断之外的可读补充）。"""
    limit = min(len(actual), len(expected))
    for index in range(limit):
        if actual[index] != expected[index]:
            return f"首个差异在第 {index} 字节：{actual[index]:02x} != {expected[index]:02x}"
    if len(actual) != len(expected):
        return f"长度不同：{len(actual)} != {len(expected)}（前 {limit} 字节相同）"
    return "逐字节相同（哈希却不等，说明是哈希实现问题）"
def seq_problems(label: str, actual: list, expected: list) -> list[str]:
    """顺序敏感的逐项比对，只报第一处差异（避免刷屏）。"""
    if actual == expected:
        return []
    if len(actual) != len(expected):
        return [f"{label} 数量 {len(actual)} != schema {len(expected)}"]
    for index, (left, right) in enumerate(zip(actual, expected, strict=False)):
        if left != right:
            return [f"{label} 第 {index + 1} 项 {left!r} != schema {right!r}"]
    return [f"{label} 与 schema 不一致"]
def set_problems(label: str, actual: set, expected: set) -> list[str]:
    missing = sorted(str(item) for item in expected - actual)
    extra = sorted(str(item) for item in actual - expected)
    if not missing and not extra:
        return []
    parts = []
    if missing:
        parts.append(f"{label} 缺少 {missing}")
    if extra:
        parts.append(f"{label} 多出 {extra}")
    return parts
def verdict(name: str, problems: list[str], ok_detail: str) -> Check:
    if not problems:
        return Check(name, True, ok_detail)
    shown = "；".join(problems[:6])
    suffix = f"（共 {len(problems)} 处）" if len(problems) > 6 else ""
    return Check(name, False, shown + suffix)
def generated_files(root: Path) -> list[Path]:
    """磁盘上全部生成物（按 *_gen.* 命名约定 + 固定目录）。"""
    files: list[Path] = []
    for directory in GEN_DIRS:
        base = root / directory
        if not base.is_dir():
            continue
        for candidate in sorted(base.iterdir()):
            if candidate.is_file() and candidate.name.endswith(GEN_SUFFIXES):
                files.append(candidate)
    return files
def header_ok(path: Path, header: str) -> bool:
    """生成物首行必须含固定标记。"""
    try:
        first = path.read_text(encoding="utf-8", errors="replace").splitlines()[:1]
    except OSError:
        return False
    return bool(first) and header in first[0]
