#!/usr/bin/env python3
"""门禁：三端扫描码表一致性（P2-K5）。

为什么需要这一道
----------------
三端各有一张手写的 Set-1 扫描码表：
  * 桌面 Dart：`apps/desktop_ui/lib/src/session/scan_code_map.dart`（物理键 → 扫描码）
  * Android Kotlin：`apps/android/app/src/main/java/com/nycdesk/app/input/ScanCodes.kt`（字符 → 扫描码 + Shift）
  * 被控 C++：`native/common/src/input/keymap.cpp`（VK 兼容表）+ `native/linux_media/keymap_evdev.cpp`（扫描码 → evdev）

每端单测只证明「本端表与它自己抄的常量一致」。真正会咬人的是**端与端之间**的漂移：
2026-11-26 实测 Dart 把 NumLock 记成 E0 45（Set-1 规范如此），Linux 表却把 0x0045 映射到
KEY_NUMLOCK。两边单测都是绿的，结果是桌面端按 NumLock、Linux 被控端查表 NotFound 直接丢键。

判据
----
1. 四张表与 `tests/fixtures/keymap/scancode_contract.json` 逐条比对（该 fixture 是唯一期望值）；
2. **双向**卡覆盖率：fixture 登记的键必须有，表里有而 fixture 没登记的键同样判红
   （否则新加一行就能绕过门禁）；
3. 每张表的码必须满足 Set-1 编码：保留位为 0、低字节非 0；
4. 扩展位常量只能来自生成物：Dart 必须引用 `ProtocolConstants.scancodeExtendedBit`，
   C++ 不许出现 `0x0100` 字面量（跳过注释），Kotlin `EXTENDED` 必须等于 fixture 的 `extended_bit`。

为什么不用 codegen 直出四端（记下取舍，便于以后重估）
------------------------------------------------------
codegen 路线要把扫描码表搬进 `protocol/schema/`，再给 C++/Dart 各加一个生成器、给 Android
新增一个 Kotlin 生成器（目前 `protocol/codegen/` 只产 Go/C++/Dart，Android 没有生成物目录），
同时改 `GEN_DIRS`/`GENERATED_SUFFIXES`、manifest、boundary 规则（Android 平台层放生成物要新的豁免口径）
与本门禁。代价是四个子系统一起动，收益是「表只有一份、想漂也漂不了」。
本门禁是那个路线的**下限**：期望值已收敛到一份数据，四张手写表被逐条钉住；
将来真接了 codegen，这道门禁继续作为「生成物与期望值一致」的独立复核（不能自己证明自己）。

用法：
    python tools/ci/check_scancodes.py [--root DIR] [--json]
    python tools/ci/check_scancodes.py --selftest [--json]
"""

from __future__ import annotations

import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path

import gatelib


@dataclass(frozen=True)
class Check:
    """一条门禁检查结果。"""

    name: str
    ok: bool
    detail: str


def verdict(name: str, problems: list[str], ok_detail: str) -> Check:
    if not problems:
        return Check(name, True, ok_detail)
    shown = "；".join(problems[:6])
    suffix = f"（共 {len(problems)} 处）" if len(problems) > 6 else ""
    return Check(name, False, shown + suffix)



#
# 为什么不能只靠各端自己的单测：
#   每端单测只证明「本端表与它自己抄的常量一致」。真正咬人的是**端与端之间**的漂移——
#   2026-11-26 实测：桌面 Dart 把 NumLock 记成 E0 45（Set-1 规范如此），Linux 表却把
#   0x0045 映射到 KEY_NUMLOCK；两边单测都是绿的，结果桌面端按 NumLock、Linux 被控端
#   查表 NotFound，键直接丢掉。所以期望值收敛到
#   tests/fixtures/keymap/scancode_contract.json 这一份数据上，门禁逐端比对，并且
#   **双向**卡覆盖率：表里有、fixture 没登记的键同样算错，否则新加一行就绕过门禁。
#
# 独立性：期望值来自 fixture（按 Set-1 规范人工维护），本文件不 import protocol/codegen。
# ---------------------------------------------------------------------------

SCANCODE_FIXTURE = Path("tests/fixtures/keymap/scancode_contract.json")
DART_SCANCODE_MAP = Path("apps/desktop_ui/lib/src/session/scan_code_map.dart")
DART_EXT_BIT_SITE = Path("apps/desktop_ui/lib/src/session/shared_modifier_state.dart")
KOTLIN_SCANCODES = Path("apps/android/app/src/main/java/com/nycdesk/app/input/ScanCodes.kt")
CPP_VK_KEYMAP = Path("native/common/src/input/keymap.cpp")
CPP_EVDEV_KEYMAP = Path("native/linux_media/keymap_evdev.cpp")

SCANCODE_LOW_MASK = 0x00FF
# 低字节与 bit8 之外的位全是保留位，必须为 0（对应 media/scancode.hpp 的 kScanCodeReservedMask）。
SCANCODE_RESERVED_MASK = 0xFE00


def scancode_valid(code: int) -> bool:
    """与 media/scancode.hpp 的 IsValidScanCode 同规则：保留位全 0，且低字节非 0。"""
    return (code & SCANCODE_RESERVED_MASK) == 0 and (code & SCANCODE_LOW_MASK) != 0


def scancode_text(code: int) -> str:
    return f"0x{code:04X}"


def parse_dart_scan_codes(text: str, extended_bit: int) -> dict[str, int]:
    """`PhysicalKeyboardKey.keyA: 0x1E` / `...arrowLeft: 0x4B | scancodeExtendedBit`。"""
    entries: dict[str, int] = {}
    pattern = re.compile(r"PhysicalKeyboardKey\.(\w+):\s*(0x[0-9A-Fa-f]+)(\s*\|\s*scancodeExtendedBit)?")
    for match in pattern.finditer(text):
        code = int(match.group(2), 16)
        if match.group(3):
            code |= extended_bit
        entries[match.group(1)] = code
    return entries


def parse_evdev_scan_codes(text: str, extended_bit: int) -> dict[str, int]:
    """`{0x001E, 30}, // A  KEY_A` / `{Ext(0x4B), 105}, // Left KEY_LEFT`。

    键名取注释里 `KEY_` 宏之前那段——维护者写的物理键名，也是 fixture 对齐的锚点。
    """
    entries: dict[str, int] = {}
    pattern = re.compile(
        r"\{\s*(Ext\()?0x([0-9A-Fa-f]{1,4})\)?\s*,\s*\d+\s*\},?\s*//\s*(.+?)\s+KEY_[A-Z0-9_]+",
        re.MULTILINE,
    )
    for match in pattern.finditer(text):
        code = int(match.group(2), 16)
        if match.group(1):
            code |= extended_bit
        entries[match.group(3).strip()] = code
    return entries


def _hex_array(text: str, name: str) -> list[int]:
    match = re.search(name + r"\[\d+\]\s*=\s*\{(.*?)\};", text, re.DOTALL)
    return [int(token, 16) for token in re.findall(r"0x[0-9A-Fa-f]+", match.group(1))] if match else []


def parse_vk_scan_codes(text: str, extended_bit: int) -> dict[str, int]:
    """VK→set-1 兼容表：四张连续区间数组 + switch 里逐项映射。

    名字用源码标识符（去掉 kVk 前缀），fixture 按这些名字登记，于是「删掉一个 case」
    与「改错一个值」都逃不掉。
    """
    entries: dict[str, int] = {}
    for index, code in enumerate(_hex_array(text, "kLetterScan")):
        entries[f"VK_{chr(ord('A') + index)}"] = code
    for index, code in enumerate(_hex_array(text, "kDigitScan")):
        entries[f"VK_{chr(ord('0') + index)}"] = code
    for index, code in enumerate(_hex_array(text, "kFunctionScan")):
        entries[f"VK_F{index + 1}"] = code
    for index, code in enumerate(_hex_array(text, "kNumpadScan")):
        entries[f"VK_NUMPAD{index}"] = code

    split = text.split("switch (vk) {", 1)
    if len(split) != 2:
        return entries
    pending: list[str] = []
    for line in split[1].split("default:", 1)[0].splitlines():
        stripped = line.strip()
        label = re.match(r"case (kVk\w+):", stripped)
        if label:
            pending.append(label.group(1)[3:])
            continue
        if not stripped or stripped.startswith("//"):
            continue
        target = re.match(r"\*out = (WithExtended\()?(0x[0-9A-Fa-f]+)\)?;", stripped)
        if target and pending:
            code = int(target.group(2), 16)
            if target.group(1):
                code |= extended_bit
            for ident in pending:
                entries[ident] = code
        pending = []
    return entries


KOTLIN_CONST = re.compile(r"const val (\w+): Int = (0x[0-9A-Fa-f]+)( or EXTENDED)?")
# 单个字面量 put：字符可以是转义写法（'\n' / '\t' / '\\'），所以用非贪婪抓整段再自己解码。
KOTLIN_PUT = re.compile(r"put\('(.*?)',\s*(SPACE|ENTER|TAB|0x[0-9A-Fa-f]+) to (true|false)\)")
KOTLIN_PUT_CONST = {"SPACE": 0x39, "ENTER": 0x1C, "TAB": 0x0F}
KOTLIN_ESCAPES = {"\\n": "\n", "\\t": "\t", "\\\\": "\\", "\\'": "'"}


def parse_kotlin_scan_codes(text: str, extended_bit: int) -> tuple[dict[str, int], dict[str, tuple[int, bool]]]:
    """Kotlin 侧：命名常量（导航键）+ 字符表（软键盘字符 → 扫描码 + 是否需要 Shift）。"""
    consts: dict[str, int] = {}
    for match in KOTLIN_CONST.finditer(text):
        code = int(match.group(2), 16)
        if match.group(3):
            code |= extended_bit
        consts[match.group(1)] = code

    split = text.split("private val charToScan", 1)
    if len(split) != 2:
        raise ValueError("找不到 charToScan 表：Kotlin 侧表结构已改，门禁解析器需要同步")
    body = split[1]
    head, rest = body.split("val shifted = mapOf(", 1)
    shifted_block = rest.split("put(", 1)[0]

    chars: dict[str, tuple[int, bool]] = {}
    for char, code_text in re.findall(r"'(\w)' to (0x[0-9A-Fa-f]+)", head):
        code = int(code_text, 16)
        chars[char] = (code, False)
        chars[char.upper()] = (code, True)
    digits = re.search(r'val digits = "(\d+)"', body)
    if digits is None:
        raise ValueError("找不到 digits 常量：Kotlin 侧表结构已改，门禁解析器需要同步")
    for index, char in enumerate(digits.group(1)):
        chars[char] = (0x0B if char == "0" else 0x02 + index, False)
    for char, code_text in re.findall(r"'(.)' to (0x[0-9A-Fa-f]+)", shifted_block):
        chars[char] = (int(code_text, 16), True)

    puts = KOTLIN_PUT.findall(body)
    # 完整性：每个字面量 put(' 都必须被解析到。出现新写法 -> 判红，而不是静默漏检一张表。
    literal_sites = body.count("put('")
    if literal_sites != len(puts):
        raise ValueError(f"{literal_sites - len(puts)} 处 put('...') 没被解析（新写法？解析器需要同步）")
    for raw, token, shift in puts:
        char = KOTLIN_ESCAPES.get(raw, raw)
        if len(char) != 1:
            raise ValueError(f"无法识别的字符字面量 {raw!r}")
        code = KOTLIN_PUT_CONST.get(token)
        chars[char] = (int(token, 16) if code is None else code, shift == "true")

    return consts, chars


def check_scancode_tables(root: Path, overrides: dict[Path, str] | None = None) -> Check:
    """三端（Dart / Kotlin / C++ VK + Linux evdev）扫描码表与共用 fixture 逐项比对。"""
    name = "scancode_tables"
    overrides = overrides or {}
    required = (
        SCANCODE_FIXTURE,
        DART_SCANCODE_MAP,
        DART_EXT_BIT_SITE,
        KOTLIN_SCANCODES,
        CPP_VK_KEYMAP,
        CPP_EVDEV_KEYMAP,
    )
    missing = [path.as_posix() for path in required if not (root / path).is_file() and (root / path) not in overrides]
    if missing:
        return Check(name, False, f"缺少输入文件 {missing}")

    def read(relative: Path) -> str:
        if (root / relative) in overrides:
            return overrides[root / relative]
        return (root / relative).read_text(encoding="utf-8")

    try:
        fixture = json.loads(read(SCANCODE_FIXTURE))
        extended_bit = int(fixture["extended_bit"])
        dart = parse_dart_scan_codes(read(DART_SCANCODE_MAP), extended_bit)
        evdev = parse_evdev_scan_codes(read(CPP_EVDEV_KEYMAP), extended_bit)
        vk = parse_vk_scan_codes(read(CPP_VK_KEYMAP), extended_bit)
        kotlin_consts, kotlin_chars = parse_kotlin_scan_codes(read(KOTLIN_SCANCODES), extended_bit)
    except (KeyError, ValueError) as exc:
        return Check(name, False, f"表解析失败：{exc}")

    problems: list[str] = []
    claimed: dict[str, set[str]] = {end: set() for end in ("dart", "evdev", "vk", "kotlin_const", "kotlin_char")}
    parsed: dict[str, dict] = {"dart": dart, "evdev": evdev, "vk": vk}

    for entry in fixture.get("entries", ()):
        try:
            key = str(entry["key"])
            expected = int(str(entry["set1"]), 16)
        except (KeyError, TypeError, ValueError) as exc:
            problems.append(f"fixture 条目格式错误 {entry!r}：{exc}")
            continue
        if not scancode_valid(expected):
            problems.append(f"fixture 的 {key} = {scancode_text(expected)} 本身违反 Set-1 编码规则")
        for end in ("dart", "evdev", "vk"):
            for ident in entry.get(end, ()):
                claimed[end].add(ident)
                actual = parsed[end].get(ident)
                if actual is None:
                    problems.append(f"{key}: {end} 表里没有 {ident}")
                elif actual != expected:
                    problems.append(
                        f"{key}: {end} 的 {ident} = {scancode_text(actual)}，"
                        f"期望 {scancode_text(expected)}"
                    )
        for const in entry.get("kotlin_consts", ()):
            claimed["kotlin_const"].add(const)
            actual = kotlin_consts.get(const)
            if actual is None:
                problems.append(f"{key}: Kotlin 没有常量 {const}")
            elif actual != expected:
                problems.append(f"{key}: Kotlin {const} = {scancode_text(actual)}，期望 {scancode_text(expected)}")
        for char, shift in entry.get("kotlin_chars", ()):
            claimed["kotlin_char"].add(char)
            actual = kotlin_chars.get(char)
            if actual is None:
                problems.append(f"{key}: Kotlin 字符表里没有 {char!r}")
            elif actual != (expected, bool(shift)):
                problems.append(
                    f"{key}: Kotlin 字符 {char!r} = ({scancode_text(actual[0])}, shift={actual[1]})，"
                    f"期望 ({scancode_text(expected)}, shift={bool(shift)})"
                )

    for end, table in (("dart", dart), ("evdev", evdev), ("vk", vk)):
        extra = sorted(set(table) - claimed[end])
        if extra:
            problems.append(f"{end} 表里有 fixture 未登记的键 {extra}（新键必须同时进 fixture）")
        illegal = sorted(f"{ident}={scancode_text(code)}" for ident, code in table.items() if not scancode_valid(code))
        if illegal:
            problems.append(f"{end} 表含非法 ScanCode（保留位非 0 或低字节 0）{illegal}")
    extra_chars = sorted(repr(char) for char in set(kotlin_chars) - claimed["kotlin_char"])
    if extra_chars:
        problems.append(f"Kotlin 字符表里有 fixture 未登记的字符 {extra_chars}")
    extra_consts = sorted(set(kotlin_consts) - claimed["kotlin_const"] - {"EXTENDED"})
    if extra_consts:
        problems.append(f"Kotlin 有 fixture 未登记的常量 {extra_consts}")

    # 扩展位常量只允许有一个来源：生成物。手写字面量 = 迟早与生成物漂移。
    dart_site = read(DART_EXT_BIT_SITE)
    if re.search(r"const\s+int\s+scancodeExtendedBit\s*=\s*0x", dart_site):
        problems.append(
            "shared_modifier_state.dart 手写了 scancodeExtendedBit = 0x…；"
            "必须引用生成常量 messages_gen.dart 的 ProtocolConstants.scancodeExtendedBit"
        )
    elif "ProtocolConstants.scancodeExtendedBit" not in dart_site:
        problems.append("shared_modifier_state.dart 的 scancodeExtendedBit 来源不明（既非生成常量也非字面量）")
    if kotlin_consts.get("EXTENDED") != extended_bit:
        problems.append(
            f"Kotlin EXTENDED = {kotlin_consts.get('EXTENDED')}，"
            f"与 fixture extended_bit={extended_bit} 不一致"
        )
    for relative in (CPP_VK_KEYMAP, CPP_EVDEV_KEYMAP):
        # 只看代码行：注释里写「bit 0x0100」是在解释规则，不是手写常量。
        code = "\n".join(line.split("//", 1)[0] for line in read(relative).splitlines())
        if re.search(r"0x0100|0x100\b", code):
            problems.append(f"{relative.as_posix()} 出现扩展位字面量，应使用生成常量 kScanCodeExtendedFlag")

    detail = (
        f"{len(fixture.get('entries', ()))} 条共用期望 × dart {len(dart)} / vk {len(vk)} / "
        f"evdev {len(evdev)} / kotlin {len(kotlin_consts)} 常量 + {len(kotlin_chars)} 字符"
    )
    return verdict(name, problems, detail)


def _scancode_probe(root: Path, relative: Path, drifted: str, scenario: str, symptom: str) -> tuple[bool, str]:
    """真实仓库 PASS + 注入漂移后 FAIL = 这一条真的可证伪。"""
    real = check_scancode_tables(root)
    if not real.ok:
        return False, f"真实仓库本应 PASS，实际 FAIL：{real.detail}"
    path = root / relative
    if drifted == path.read_text(encoding="utf-8"):
        return False, f"构造 {scenario} 漂移失败（源码写法变了，selftest 需要同步）"
    probe = check_scancode_tables(root, overrides={path: drifted})
    if probe.ok:
        return False, f"{scenario} 未被判红（{symptom}）"
    return True, f"{scenario} 被捕获：{probe.detail[:140]}"


def _case_scancode_numlock(root: Path) -> tuple[bool, str]:
    """场景 scancode_numlock_plain：Linux 表把 NumLock 写回 0x0045（2026-11-26 的真实漂移）。

    Set-1 的 NumLock make code 是 E0 45；0x0045 不是任何键。桌面端按 NumLock 时
    Linux 被控端会查表 NotFound 直接丢键。
    """
    text = (root / CPP_EVDEV_KEYMAP).read_text(encoding="utf-8")
    drifted = re.sub(r"\{Ext\(0x45\), 69\}", "{0x0045, 69}", text)
    return _scancode_probe(root, CPP_EVDEV_KEYMAP, drifted, "NumLock=E0 45 改成 0x0045", "三端一致性失效")


def _case_scancode_dart_ext_bit(root: Path) -> tuple[bool, str]:
    """场景 scancode_dart_ext_bit_dropped：Dart 方向左丢掉扩展位（历史上真出过一次）。

    0x4B 会被远端注入成小键盘 4，光标不动反而在数字区乱敲。
    """
    text = (root / DART_SCANCODE_MAP).read_text(encoding="utf-8")
    drifted = re.sub(
        r"(PhysicalKeyboardKey\.arrowLeft: 0x4B)\s*\|\s*scancodeExtendedBit",
        r"\1",
        text,
    )
    return _scancode_probe(root, DART_SCANCODE_MAP, drifted, "Dart arrowLeft 丢 E0 位", "E0 约定失效")


def _case_scancode_handwritten_bit(root: Path) -> tuple[bool, str]:
    """场景 scancode_handwritten_ext_bit：Dart 把扩展位常量写回字面量 0x0100。

    手写一份协议常量 = 给漂移留了个入口（生成物改了它不会跟着改）。
    """
    text = (root / DART_EXT_BIT_SITE).read_text(encoding="utf-8")
    drifted = text.replace(
        "const int scancodeExtendedBit = ProtocolConstants.scancodeExtendedBit;",
        "const int scancodeExtendedBit = 0x0100;",
    )
    return _scancode_probe(root, DART_EXT_BIT_SITE, drifted, "Dart 手写 scancodeExtendedBit=0x0100", "常量唯一来源失效")


SELFTEST_SCENARIOS: tuple[str, ...] = (
    # 三个场景都要求「真实仓库 PASS + 注入漂移后 FAIL」。
    "scancode_numlock_plain",
    "scancode_dart_ext_bit_dropped",
    "scancode_handwritten_ext_bit",
)


def _selftest(root: Path) -> tuple[list[dict], list[str], bool]:
    """返回 (命中的场景, 附加说明, 是否全部通过)。"""
    detected: list[dict] = []
    notes: list[str] = []
    for scenario, runner in (
        ("scancode_numlock_plain", _case_scancode_numlock),
        ("scancode_dart_ext_bit_dropped", _case_scancode_dart_ext_bit),
        ("scancode_handwritten_ext_bit", _case_scancode_handwritten_bit),
    ):
        ok_case, detail_case = runner(root)
        if ok_case:
            detected.append({"fixture": scenario, "detail": detail_case})
        else:
            notes.append(f"{scenario} 自测失败：{detail_case}")
    return detected, notes, len(detected) == len(SELFTEST_SCENARIOS)


def main(argv: list[str]) -> int:
    parser = gatelib.build_parser("check_scancodes.py", "三端扫描码表一致性（Dart / Kotlin / C++）")
    args = parser.parse_args(argv)
    root = Path(args.root).resolve()

    if args.selftest:
        detected, notes, ok = _selftest(root)
        code = gatelib.emit_selftest("scancode", detected, len(SELFTEST_SCENARIOS), args.json, notes)
        return code if ok else 1

    check = check_scancode_tables(root)
    payload = {
        "gate": "scancode",
        "status": "pass" if check.ok else "fail",
        "checks": [{"name": check.name, "ok": check.ok, "detail": check.detail}],
    }
    lines = [f"{'PASS' if check.ok else 'FAIL'} scancode {check.detail}"]
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
