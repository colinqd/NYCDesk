"""版本迁移守卫：v2 字段防偷跑、schema_rev 上限。"""

from __future__ import annotations

import re
from pathlib import Path

from .common import verdict
from .model import Artifacts, Check, Expected
from .parse import read_text

# v2-P2 字段登记表：字段名 -> 该字段被允许出现的最低 schema_rev。
# 语义是「字段出现但 schema_rev 低于登记值 = 偷跑」；字段不出现 = 通过。
#   * scancode_extended_bit 已在 P1-2 随 schema_rev=2 正式落地（常量 + 三端生成物）；
#   * target_window / last_status_detail 是 docs/contracts.md §5/§7 的 v2 候选，
#     定在 rev=3：当前 rev=2 下出现任何一处都说明有人绕过立项改了 schema。
V2_FIELD_MIN_SCHEMA_REV: dict[str, int] = {
    "scancode_extended_bit": 2,
    "target_window": 3,
    "last_status_detail": 3,
}
def schema_rev_number(text: str) -> int | None:
    """把 schema_rev 解析成整数（"2" -> 2）；非数字返回 None（调用方判红，不静默通过）。"""
    match = re.match(r"\s*(\d+)", str(text))
    return int(match.group(1)) if match else None
def _v2_scan(texts: dict[str, str], current_rev: int, registry: dict[str, int] | None = None) -> Check:
    """在给定文本集合里找 v2-P2 登记字段；出现且 schema_rev 低于登记值 = 偷跑。"""
    registry = V2_FIELD_MIN_SCHEMA_REV if registry is None else registry
    problems: list[str] = []
    findings: list[str] = []
    for field, min_rev in registry.items():
        pattern = re.compile(rf"(?<![A-Za-z0-9_]){re.escape(field)}(?![A-Za-z0-9_])")
        hits = [label for label, text in texts.items() if pattern.search(text)]
        if not hits:
            findings.append(f"{field} 未出现（需 rev≥{min_rev}）")
        elif current_rev < min_rev:
            problems.append(f"{field} 出现在 {hits[0]}，但 schema_rev={current_rev} < 登记值 {min_rev}（v2 字段偷跑）")
        else:
            findings.append(f"{field} 已在 rev={current_rev} 冻结（≥{min_rev}）")
    return verdict("v2_field_guard", problems, "无 v2-P2 字段偷跑；" + "；".join(findings))
def check_v2_guard(root: Path, expected: Expected, artifacts: Artifacts) -> Check:
    """v2 字段防偷跑：扫 protocol.toml 与生成物，断言 v2 字段不在低 schema_rev 下出现。"""
    current = schema_rev_number(expected.schema_rev)
    if current is None:
        return Check("v2_field_guard", False, f"schema_rev={expected.schema_rev!r} 不是数字，无法判定 v2 字段是否偷跑")
    texts = {"protocol/schema/protocol.toml": read_text(root / "protocol/schema/protocol.toml")}
    for _label, path in (
        ("cpp_codec", artifacts.cpp_codec),
        ("cpp_protocol", artifacts.cpp_protocol),
        ("go_messages", artifacts.go_messages),
        ("dart_messages", artifacts.dart_messages),
    ):
        if path.is_file():
            texts[path.relative_to(root).as_posix()] = read_text(path)
    return _v2_scan(texts, current)
def check_schema_rev_cap(expected: Expected, rules: dict, override: str | None = None) -> Check:
    """schema_rev 不得超过 rules.toml [contract].schema_rev_max。"""
    cap = int(rules.get("contract", {}).get("schema_rev_max", 0))
    current_text = str(override if override is not None else expected.schema_rev)
    current = schema_rev_number(current_text)
    if cap <= 0:
        return Check("schema_rev_cap", True, f"未配置 schema_rev_max（当前 schema_rev={current_text}），不设上限")
    if current is None:
        return Check("schema_rev_cap", False, f"schema_rev={current_text!r} 非数字，无法与上限 {cap} 比较")
    ok = current <= cap
    return Check("schema_rev_cap", ok, f"schema_rev={current_text} {'≤' if ok else '>'} 上限 {cap}")
