#!/usr/bin/env python3
"""门禁：门禁自己的阈值（`rules.toml` + `dup_baseline.json`）不许被静默改掉。

为什么需要这道门（2026-12-03 实测）：把 `[dup] abs_cap_ratio` 从 `0.015` 改成 `0.02`
—— 一个字符、不碰任何代码 —— dup 就从 **−273（红）变成 +4684（绿）**，而其余门禁
全部照常 PASS。判据的输入就是判据的信任根，而 `gatelib.load_rules` 只是
`tomllib.load`：全仓没有任何东西守着这个文件。

做法：按 key 给每个值存指纹到 `tools/ci/rules.lock.json`。守卫只做一件事 ——
把当前文件按 key 拍一遍指纹，与锁文件逐 key 比。改任何一个值都必须同时更新锁文件
（`--update-lock`），并且给出理由（`--why`）。**放宽与收紧走同一条路**，没有
「这次是收紧所以不用写」的例外 —— 例外一开，判据就只剩口头约定。

为什么理由写在锁文件里而不是只写在提交信息里：提交信息会在 rebase / squash 里变形或
丢掉，锁文件里那条 `why` 跟着值本身走，`git log -L` 能一直追到「谁为了什么改了这个数」。

覆盖面刻意是**整个文件**，不只 `[dup]`：`exclude_globs` 加一行能让重复量凭空消失，
`[[authgate.allow]]` 加一条能让一处未认证声明合法，二者与抬阈值同性质。

用法：
    python tools/ci/rules_guard.py                   # 校验（人读）
    python tools/ci/rules_guard.py --json            # 机读（runall.py 消费）
    python tools/ci/rules_guard.py --selftest        # 改一个字符必须被抓到
    python tools/ci/rules_guard.py --update-lock --why "..."   # 有意改动后重签
"""

from __future__ import annotations

import hashlib
import json
import shutil
import sys
import tempfile
import tomllib
from pathlib import Path

import gatelib

TOML_REL = Path("tools/ci/rules.toml")
LOCK_REL = Path("tools/ci/rules.lock.json")
BASELINE_REL = Path("tools/ci/dup_baseline.json")
# dup 棘轮基线（dup_baseline.json）也在锁内：它是棘轮判据的输入，删/改它等于动判据，与 rules.toml 同责。
LOCKED_FILES = (TOML_REL, BASELINE_REL)
LOCK_VERSION = 1


def _canonical(value: object) -> str:
    """值的规范形式：结构相同 ⟹ 字节相同（dict 键序、空白都不参与）。"""
    return json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":"))


def value_digest(value: object) -> str:
    return hashlib.sha256(_canonical(value).encode("utf-8")).hexdigest()[:16]


def flatten(table: dict, prefix: str = "") -> dict[str, object]:
    """把嵌套表拍成点号键。

    数组整体作为一个值（含 `[[table]]` 的表数组）：`exclude_globs` 加一行、`allow`
    加一条都落在同一个 key 上，正是要抓的形状。
    """
    out: dict[str, object] = {}
    for key, value in table.items():
        name = f"{prefix}{key}"
        if isinstance(value, dict):
            out.update(flatten(value, name + "."))
        else:
            out[name] = value
    return out


def _load(path: Path) -> dict:
    if path.suffix == ".toml":
        with path.open("rb") as handle:
            return tomllib.load(handle)
    return json.loads(path.read_text(encoding="utf-8"))


def fingerprints(root: Path) -> dict[str, dict[str, dict]]:
    """{相对路径: {key: {"value": 原值, "digest": 指纹}}}。"""
    result: dict[str, dict[str, dict]] = {}
    for relative in LOCKED_FILES:
        path = root / relative
        if not path.is_file():
            continue
        result[relative.as_posix()] = {
            key: {"value": value, "digest": value_digest(value)}
            for key, value in flatten(_load(path)).items()
        }
    return result


def load_lock(root: Path) -> dict | None:
    path = root / LOCK_REL
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except ValueError:
        return None


def compare(current: dict[str, dict[str, dict]], lock: dict | None) -> dict:
    """逐 key 比对，返回 {missing_lock, files: {rel: {changed, added, removed, no_why}}}。"""
    files: dict[str, dict] = {}
    locked_files = (lock or {}).get("files", {})
    for relative, keys in current.items():
        locked = locked_files.get(relative, {}).get("keys", {})
        changed: list[dict] = []
        added: list[str] = []
        removed: list[str] = []
        no_why: list[str] = []
        for key in sorted(set(keys) | set(locked)):
            entry = locked.get(key)
            if entry is None:
                added.append(key)
                continue
            if not str(entry.get("why", "")).strip():
                no_why.append(key)
            if key not in keys:
                removed.append(key)
                continue
            if entry.get("digest") != keys[key]["digest"]:
                changed.append({"key": key, "was": entry.get("value"), "now": keys[key]["value"]})
        files[relative] = {"changed": changed, "added": added, "removed": removed, "no_why": no_why}
    for relative in locked_files:
        if relative not in current:
            files[relative] = {
                "changed": [],
                "added": [],
                "removed": sorted(locked_files[relative].get("keys", {})),
                "no_why": [],
                "absent": True,
            }
    return {"missing_lock": lock is None, "files": files}


def failed(comparison: dict) -> bool:
    if comparison["missing_lock"]:
        return True
    for report in comparison["files"].values():
        if report.get("absent") or report["changed"] or report["added"] or report["removed"] or report["no_why"]:
            return True
    return False


def _short(value: object, limit: int = 60) -> str:
    text = _canonical(value)
    return text if len(text) <= limit else text[: limit - 1] + "…"


def write_lock(root: Path, why: str) -> dict:
    """重签锁文件：变动的 key 记本次 `why`，未变动的沿用旧理由。"""
    if not why.strip():
        raise SystemExit("--update-lock 必须带 --why：理由是这个文件唯一的价值")
    previous = load_lock(root) or {}
    previous_files = previous.get("files", {})
    current = fingerprints(root)
    files: dict[str, dict] = {}
    for relative, keys in current.items():
        old_keys = previous_files.get(relative, {}).get("keys", {})
        entries: dict[str, dict] = {}
        for key, item in keys.items():
            old = old_keys.get(key)
            unchanged = old is not None and old.get("digest") == item["digest"]
            entries[key] = {
                "digest": item["digest"],
                "value": item["value"],
                "why": str(old.get("why", "")).strip() if unchanged else why.strip(),
            }
        files[relative] = {"keys": entries}
    payload = {
        "version": LOCK_VERSION,
        "note": (
            "门禁阈值的指纹锁（tools/ci/rules_guard.py 校验）。"
            "改 rules.toml / dup_baseline.json 的任何值都必须重签："
            "python tools/ci/rules_guard.py --update-lock --why \"为什么改\"。"
            "放宽与收紧走同一条路。"
        ),
        "files": files,
    }
    (root / LOCK_REL).write_text(
        json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    return payload


def _selftest(root: Path) -> tuple[list[dict], int]:
    """两条反证：改一个字符必须红；删掉锁文件也必须红（否则删 lock 就能关掉这道门）。"""
    detected: list[dict] = []
    with tempfile.TemporaryDirectory(prefix="nycdesk-rules-guard-") as tmp:
        copy = Path(tmp)
        for relative in (*LOCKED_FILES, LOCK_REL):
            source = root / relative
            if source.is_file():
                (copy / relative).parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(source, copy / relative)
        text = (copy / TOML_REL).read_text(encoding="utf-8")
        tampered = text.replace("abs_cap_ratio = 0.015", "abs_cap_ratio = 0.02", 1)
        if tampered != text:
            (copy / TOML_REL).write_text(tampered, encoding="utf-8")
            comparison = compare(fingerprints(copy), load_lock(copy))
            hits = [item for report in comparison["files"].values() for item in report["changed"]]
            if any(item["key"] == "dup.abs_cap_ratio" for item in hits):
                hit = next(item for item in hits if item["key"] == "dup.abs_cap_ratio")
                detected.append(
                    {
                        "fixture": "rules_guard_threshold_one_char",
                        "detail": f"abs_cap_ratio {hit['was']} → {hit['now']}（一个字符）被抓到",
                    }
                )
        (copy / LOCK_REL).unlink()
        comparison = compare(fingerprints(copy), load_lock(copy))
        if comparison["missing_lock"]:
            detected.append(
                {
                    "fixture": "rules_guard_lock_deleted",
                    "detail": "删掉 rules.lock.json 后判红（否则删锁文件就等于关掉这道门）",
                }
            )
    return detected, 2


def main(argv: list[str]) -> int:
    parser = gatelib.build_parser("rules_guard.py", "门禁阈值指纹守卫（rules.toml / dup_baseline.json）")
    parser.add_argument("--update-lock", action="store_true", help="重签 locks（必须带 --why）")
    parser.add_argument("--why", default="", help="本次改动阈值/基线的理由，写进锁文件")
    args = parser.parse_args(argv)
    root = Path(args.root).resolve()

    if args.update_lock:
        payload = write_lock(root, args.why)
        keys = sum(len(item["keys"]) for item in payload["files"].values())
        print(f"UPDATED rules_guard {len(payload['files'])} 个文件 / {keys} 个 key 已重签（why：{args.why.strip()}）")
        return 0

    if args.selftest:
        detected, expected = _selftest(root)
        if expected < 2:
            detected = detected[:expected]
        return gatelib.emit_selftest("rules_guard", detected, expected, args.json)

    current = fingerprints(root)
    lock = load_lock(root)
    comparison = compare(current, lock)
    bad = failed(comparison)
    key_count = sum(len(keys) for keys in current.values())
    payload = {
        "gate": "rules_guard",
        "status": "fail" if bad else "pass",
        "files": len(current),
        "keys": key_count,
        "missing_lock": comparison["missing_lock"],
        "changed": [
            {"file": relative, **item}
            for relative, report in comparison["files"].items()
            for item in report["changed"]
        ],
        "added": [
            {"file": relative, "key": key}
            for relative, report in comparison["files"].items()
            for key in report["added"]
        ],
        "removed": [
            {"file": relative, "key": key}
            for relative, report in comparison["files"].items()
            for key in report["removed"]
        ],
        "no_why": [
            {"file": relative, "key": key}
            for relative, report in comparison["files"].items()
            for key in report["no_why"]
        ],
        "absent": [relative for relative, report in comparison["files"].items() if report.get("absent")],
    }

    lines = [
        f"{'FAIL' if bad else 'PASS'} rules_guard files={len(current)} keys={key_count} "
        f"changed={len(payload['changed'])} added={len(payload['added'])} removed={len(payload['removed'])}"
    ]
    if comparison["missing_lock"]:
        lines.append(
            f"  {LOCK_REL.as_posix()} 不存在：删掉锁文件就等于关掉这道门。"
            "首次启用时用 --update-lock --why \"...\" 生成。"
        )
    for item in payload["changed"]:
        lines.append(
            f"  changed {item['file']} {item['key']}：{_short(item['was'])} → {_short(item['now'])}"
        )
    for item in payload["added"]:
        lines.append(f"  added {item['file']} {item['key']}：新增的 key 也必须进锁（它会改变判据）")
    for item in payload["removed"]:
        lines.append(f"  removed {item['file']} {item['key']}：锁里有、文件里没有（被删的阈值同样改变判据）")
    for item in payload["no_why"]:
        lines.append(f"  no-why {item['file']} {item['key']}：锁里这条没有理由 —— 没有理由的阈值与随便改无法区分")
    for relative in payload["absent"]:
        lines.append(f"  absent {relative}：锁着的文件不存在了")
    if bad:
        lines.append(
            "  如果这次改动是有意的：python tools/ci/rules_guard.py --update-lock "
            "--why \"为什么改这个值（放宽或收紧都写）\"，并把重签后的锁文件一起提交。"
        )
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
