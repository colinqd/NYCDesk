#!/usr/bin/env python3
"""门禁：token 级复制检测（纯 stdlib 替代 jscpd / PMD-CPD）。

判据（评审结论 §3.5）：重复 token 体积 / 总体积 > 3% -> 失败。

算法：
  1. 词法化前先「去噪」：注释与字符串内容用空格抹掉（保留换行），这样
     «注释抄一遍» 和 «字符串常量雷同» 都不算复制，只有真实代码结构才计入；
  2. 正则词法化出 token 流（标识符 / 数字 / 单字符符号），按行记录位置；
  3. 滑动窗口 N=40 token 哈希；同一哈希出现在 >=2 个文件即视为重复块
     —— 不设「出现次数上限」：出现越多说明越是复制，跳过它等于对大规摸粘贴更宽容，
     而那正是 2026-11-26 复核里 dup 的唯一假阴性来源；
  4. 重复 token 体积 = 各文件中被任一重复窗口覆盖的 token 位置数（两侧都计）。
     这个口径对「两份文件几乎一样」给出接近 100% 的比例，对正常代码给出 0。

排除规则见 rules.toml：生成物（协议只有一份源，生成物重复不算抄）、违规夹具（故意重复）。

用法：
    python tools/ci/dupcheck.py                      # 人读报告（PASS/FAIL + 前 N 块）
    python tools/ci/dupcheck.py --json               # 机读（runall.py 消费）
    python tools/ci/dupcheck.py --selftest [--json]  # 对 tests/fixtures/violations 断言必须命中
"""

from __future__ import annotations

import fnmatch
import hashlib
import json
import re
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

import gatelib  # noqa: E402
from gatelib import load_rules  # noqa: E402

FIXTURE_DIR = Path("tests/fixtures/violations")
TOKEN_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*|[0-9]+|\S")
TRIPLE_QUOTE_SUFFIXES = frozenset({".py", ".dart", ".kt"})

# 绝对上限的默认口径（rules.toml [dup] 可覆盖，见 resolve_abs_cap）。
# 为什么地板是 5700：2026-11-26 门禁三修后实测 5462 + 4.4% 余量，当时的理由是
# 「贴着顶会把下一份正常改动判红」；地板只允许随代码量往上走，不允许随时间自动放宽。
DEFAULT_ABS_FLOOR_TOKENS = 5700
# 为什么比例是 1.5%：它是「绝对上限随规模放大」的斜率，必须比质量线 ratio_max（3%）紧，
# 否则绝对上限永远不起作用；1.5% 是当期实测（1.43%）再往上留一点余量的位置。
DEFAULT_ABS_CAP_RATIO = 0.015
# dup 棘轮基线（tools/ci/dup_baseline.json，由 --update-baseline 写成、被本脚本校验）。
BASELINE_REL = Path("tools/ci/dup_baseline.json")
# 余量与棘轮下降这两条判据的**取值在 rules.toml [dup]**（`yellow_headroom` /
# `baseline_drop_max`），由 rules_guard 锁着。2026-12-13 之前它们是这里的 Python 常量：
# 改一个字符没有任何东西会响，而 yellow 线直接决定「下一批要不要先还债」。
# 缺 key 直接报错而不是回落到默认值 —— 回落等于给「删掉这行」留了一条静默放宽的路。
DUP_JUDGEMENT_KEYS = ("yellow_headroom", "baseline_drop_max")


def judgement(config: dict) -> tuple[int, float]:
    """从 [dup] 取 (yellow_headroom, baseline_drop_max)；缺任何一条都是硬错误。"""
    missing = [key for key in DUP_JUDGEMENT_KEYS if key not in config]
    if missing:
        raise SystemExit(
            f"rules.toml [dup] 缺少判据 {', '.join(missing)}："
            "这两条不许有 Python 默认值（回落就是静默放宽），请写进 rules.toml 并重签 rules.lock.json"
        )
    return int(config["yellow_headroom"]), float(config["baseline_drop_max"])


@dataclass(frozen=True)


class Match:
    """一个重复块（file_a:line_a <-> file_b:line_b，共 tokens 个 token）。"""

    file_a: str
    line_a: int
    file_b: str
    line_b: int
    tokens: int


@dataclass


class Report:
    """一次扫描的结果。"""

    files: int = 0
    total_tokens: int = 0
    dup_tokens: int = 0
    ratio: float = 0.0
    matches: list[Match] = field(default_factory=list)
    files_with_dup: set[str] = field(default_factory=set)
    input_digest: str = ""


def strip_noise(text: str, suffix: str) -> str:
    """把注释与字符串内容抹成空格（保留换行，行号不变）。"""
    out: list[str] = []
    index = 0
    size = len(text)
    hash_comment = suffix in (".py", ".sh")
    while index < size:
        char = text[index]
        nxt = text[index + 1] if index + 1 < size else ""
        if hash_comment and char == "#":
            while index < size and text[index] != "\n":
                out.append(" ")
                index += 1
            continue
        if char == "/" and nxt == "/":
            while index < size and text[index] != "\n":
                out.append(" ")
                index += 1
            continue
        if char == "/" and nxt == "*":
            out.append("  ")
            index += 2
            while index < size and not (text[index] == "*" and index + 1 < size and text[index + 1] == "/"):
                out.append("\n" if text[index] == "\n" else " ")
                index += 1
            if index < size:
                out.append("  ")
                index += 2
            continue
        if char in "\"'":
            triple = text[index : index + 3]
            delimiter = triple if (triple in ('"""', "'''") and suffix in TRIPLE_QUOTE_SUFFIXES) else char
            out.append(" " * len(delimiter))
            index += len(delimiter)
            while index < size:
                if text[index] == "\\" and index + 1 < size:
                    out.append("  ")
                    index += 2
                    continue
                if text.startswith(delimiter, index):
                    out.append(" " * len(delimiter))
                    index += len(delimiter)
                    break
                out.append("\n" if text[index] == "\n" else " ")
                index += 1
            continue
        if char == "`" and suffix == ".go":
            out.append(" ")
            index += 1
            while index < size:
                if text[index] == "`":
                    out.append(" ")
                    index += 1
                    break
                out.append("\n" if text[index] == "\n" else " ")
                index += 1
            continue
        out.append(char)
        index += 1
    return "".join(out)


def tokenize(cleaned: str) -> list[tuple[int, str]]:
    """正则词法化，返回 [(行号, token)]。"""
    tokens: list[tuple[int, str]] = []
    line = 1
    cursor = 0
    for match in TOKEN_RE.finditer(cleaned):
        line += cleaned.count("\n", cursor, match.start())
        cursor = match.start()
        tokens.append((line, match.group(0)))
    return tokens


# 按 (路径, mtime, 大小) 记忆化：metrics.py 要同一棵树的两种口径（生产源码 / 含工具链），
# 两次 scan 的读盘与分词完全一样，只有后面的分析不同。不记忆化的话第二轮是纯重做——
# 实测 metrics 一跑 12.6 秒，其中约 5.6 秒是重复分词（与 dup 门禁单独一次 scan 同量）。
_TOKEN_CACHE: dict[tuple[str, int, int], list[tuple[int, str]]] = {}


def read_tokens(path: Path) -> list[tuple[int, str]]:
    """读取文件并返回 token 流（编码问题按替换处理，不因单文件失败中断门禁）。"""
    try:
        stat = path.stat()
        key: tuple[str, int, int] | None = (str(path.resolve()), stat.st_mtime_ns, stat.st_size)
    except OSError:  # pragma: no cover - 读不到就照旧尝试读，让上层拿到原样的异常语义
        key = None
    if key is not None and key in _TOKEN_CACHE:
        return _TOKEN_CACHE[key]
    text = path.read_text(encoding="utf-8", errors="replace")
    tokens = tokenize(strip_noise(text, path.suffix.lower()))
    if key is not None:
        _TOKEN_CACHE[key] = tokens
    return tokens


def _is_excluded(relative: str, patterns: list[str]) -> bool:
    return any(
        fnmatch.fnmatch(relative, pattern) or fnmatch.fnmatch(Path(relative).name, pattern)
        for pattern in patterns
    )


def collect_sources(root: Path, rules: dict, include_tooling: bool = False) -> list[Path]:
    """按规则收集参与检测的源文件（include_tooling 时额外纳入 .py/.sh）。

    返回顺序**只由相对路径决定**：不同 scan_roots 的结果合成一个字典后统一排序，
    所以它不依赖 rules.toml 里 scan_roots 的书写顺序、也不依赖底层文件系统的枚举顺序。
    这条不变式是「同一棵树量出同一个数」的前提 —— 判据的可复现性不靠 fs 的稳定性。
    """
    config = rules.get("dup", {})
    suffixes = set(config.get("source_suffixes", []))
    if include_tooling:
        suffixes |= set(config.get("tooling_suffixes", []))
    patterns = list(config.get("exclude_globs", []))
    by_relative: dict[str, Path] = {}
    for scan_root in config.get("scan_roots", []):
        base = root / scan_root
        if not base.is_dir():
            continue
        for candidate in base.rglob("*"):
            if not candidate.is_file():
                continue
            if candidate.suffix.lower() not in suffixes:
                continue
            relative = candidate.relative_to(root).as_posix()
            if _is_excluded(relative, patterns):
                continue
            # 用相对路径去重：scan_roots 万一互相嵌套，同一文件不许被算两遍分母。
            by_relative.setdefault(relative, candidate)
    return [by_relative[key] for key in sorted(by_relative)]


def _cluster(starts: list[tuple[int, int]]) -> list[tuple[int, int, int]]:
    """把相邻窗口起点合并成连续块：[(start_a, start_b, window_count)]。"""
    clusters: list[list[int]] = []
    for start_a, start_b in sorted(set(starts)):
        if clusters and start_a == clusters[-1][0] + clusters[-1][2] and start_b == clusters[-1][1] + clusters[-1][2]:
            clusters[-1][2] += 1
        else:
            clusters.append([start_a, start_b, 1])
    return [(item[0], item[1], item[2]) for item in clusters]


def input_digest(tokens_by_file: dict[str, list[tuple[int, str]]], window: int) -> str:
    """给「判据真正读到的输入」拍一个指纹：窗口长度 + 按路径排序后的 (相对路径, token 流)。

    为什么需要它：这份门禁量的是**工作区**（不是某个提交），所以两棵树即使同一个 HEAD，
    未提交改动 / 未被 exclude_globs 覆盖的构建产物也会让 dup 与 total 不同。2026-11-26 有两次
    「同一棵树两次跑差 116 token」的争论，实际是两个相邻提交（`f50a59e` / `a3db967`），
    白花了解释成本。有了摘要，「两次是不是量了同一个输入」比一句话而不是靠人对数字。

    只覆盖 token 流、不含行号与空白：摘要是「判据的唯一输入」。摘要相同 ⟹ dup/cap/headroom
    必然相同（行号会因注释/空行移动而变，但它不参与判定，不该让摘要跟着变）。
    窗口长度也并进去：它与 token 流一起决定重复块，只改 rules.toml 的 window_tokens 而摘要不变，
    就等于让「输入相同」这句话失真。`min_tokens_per_file` 不必单列 —— 被它丢掉的文根本不在流里。
    """
    digest = hashlib.sha256()
    digest.update(b"window=%d\0" % window)
    for path in sorted(tokens_by_file):
        digest.update(path.encode("utf-8"))
        digest.update(b"\0")
        digest.update("\x1f".join(token for _, token in tokens_by_file[path]).encode("utf-8"))
        digest.update(b"\0")
    return digest.hexdigest()


def analyse(tokens_by_file: dict[str, list[tuple[int, str]]], window: int, max_blocks: int) -> Report:
    """核心算法：窗口哈希 -> 重复块 -> 比例。

    不变式（改这个函数时必须保住）：`dup_tokens` / `total_tokens` 只由「文件相对路径 + token 流」
    这个**集合**决定，与文件遍历顺序、字典插入顺序、`PYTHONHASHSEED` 全都无关。所以入口先按路径
    排序，后面所有可能影响数值的迭代都走这个有序视图；任何 `set` / `dict` 的迭代顺序都不参与计算
    （`_cluster` 收 `sorted(set(...))`，`first_start` 的键也被 `sorted` 过）。
    这条不是理论洁癖：重复块选取一旦对顺序敏感，塞进去的真重复就可能被顺序掩盖，门禁会变绿。
    """
    ordered = sorted(tokens_by_file.items())
    report = Report(files=len(tokens_by_file), input_digest=input_digest(tokens_by_file, window))
    report.total_tokens = sum(len(tokens) for _, tokens in ordered)
    if window <= 0 or report.total_tokens == 0:
        return report

    index: dict[tuple[str, ...], list[tuple[str, int]]] = {}
    for path, tokens in ordered:
        if len(tokens) < window:
            continue
        keywords = [token for _, token in tokens]
        for start in range(len(tokens) - window + 1):
            key = tuple(keywords[start : start + window])
            index.setdefault(key, []).append((path, start))

    covered: dict[str, set[int]] = {path: set() for path in tokens_by_file}
    pair_starts: dict[tuple[str, str], list[tuple[int, int]]] = {}
    for occurrences in index.values():
        paths = {path for path, _ in occurrences}
        if len(paths) < 2:
            continue
        # 这里不放「出现次数超过 N 就跳过」的上限：同一个窗口出现得越多，越是复制，
        # 越该计入重复体积。早先的 `len(occurrences) > 64: continue` 正好把「65 份
        # 逐字节相同的文件」整段排除在统计之外，重复 token 不动、比值反降 —— 门禁于是
        # 对「大规模粘贴」比对「两份文件抄一遍」更宽容（P0-9 的第一处假阴性）。
        first_start: dict[str, int] = {}
        for path, start in occurrences:
            covered[path].update(range(start, start + window))
            first_start.setdefault(path, start)
        names = sorted(first_start)
        for left in range(len(names)):
            for right in range(left + 1, len(names)):
                pair = (names[left], names[right])
                pair_starts.setdefault(pair, []).append((first_start[names[left]], first_start[names[right]]))

    matches: list[Match] = []
    for (file_a, file_b), starts in pair_starts.items():
        for start_a, start_b, windows in _cluster(starts):
            tokens = tokens_by_file[file_a]
            line_a = tokens[start_a][0] if start_a < len(tokens) else 0
            tokens_b = tokens_by_file[file_b]
            line_b = tokens_b[start_b][0] if start_b < len(tokens_b) else 0
            matches.append(
                Match(
                    file_a=file_a,
                    line_a=line_a,
                    file_b=file_b,
                    line_b=line_b,
                    tokens=windows + window - 1,
                )
            )
            report.files_with_dup.update({file_a, file_b})

    matches.sort(key=lambda item: (-item.tokens, item.file_a, item.line_a, item.file_b, item.line_b))
    report.matches = matches[:max_blocks]
    report.dup_tokens = sum(len(positions) for positions in covered.values())
    report.ratio = report.dup_tokens / report.total_tokens if report.total_tokens else 0.0
    return report


def resolve_abs_cap(config: dict, total_tokens: int) -> tuple[int, str]:
    """算出本次的绝对重复 token 上限，返回 (上限, 生效方式)。

    为什么上限要随规模推导而不是写死常数：dup token 总量本身随代码量增长 —— 平台并行的
    socket 生命周期、测试 TU 的 CHECK 骨架、两端配置翻译，都是「同一个契约定两份实现」的
    合法重复，写多少行就有多少 token。固定常数作用在增长的量上，迟早会因为「代码变多」
    而误报，与「重复占比是否健康」完全脱钩（2026-11-26 之后的实测：两批新增代码自身
    0 重复 token，占比反而下降，绝对量却把余量从 238 挤到 51）。

    口径：
      * abs_cap 显式配置 → 直接用（优先级最高，留给「临时收紧」这种人工干预）；
      * 否则 max(地板, round(比例 × 当次总 token))；
      * 地板保证 ratchet 语义：随代码量只能放大，不会因为删代码/加代码自动放宽到更低值。
    比例门禁 ratio_max（3%）仍是「占比是否健康」的质量线；绝对上限只负责
    「重复总量不许无界增长」，两者是不同问题，不能用同一个数字表达。
    """
    override = int(config.get("abs_cap", 0) or 0)
    if override > 0:
        return override, "override"
    # 兼容：老 rules.toml 里的常数 abs_max_tokens 当显式覆盖处理（合并期间可能读到旧文件）。
    legacy = int(config.get("abs_max_tokens", 0) or 0)
    if legacy > 0:
        return legacy, "override"
    floor = int(config.get("abs_floor_tokens", DEFAULT_ABS_FLOOR_TOKENS))
    ratio = float(config.get("abs_cap_ratio", DEFAULT_ABS_CAP_RATIO))
    by_ratio = round(ratio * total_tokens)
    if by_ratio > floor:
        return by_ratio, "ratio"
    return floor, "floor"


def load_baseline(root: Path) -> dict | None:
    path = root / BASELINE_REL
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except ValueError:
        return None


def ratchet(report: Report, config: dict, baseline: dict | None) -> dict:
    """棘轮：dup 较基线的变动要有说法。

    比较前先对 input_digest（它覆盖窗口长度 + token 流）：
      * digest 不同 = 代码变了 → 与基线不可比，本轮不报警，只提示用 --update-baseline
        把本次实测值写成新记录（基线文件由提交者显式刷新，门禁自己不写）；
      * digest 相同而 dup_tokens 变了 = 工具或口径变了（results 不该变）→ FAIL 人工确认；
        其中下降 > baseline_drop_max（rules.toml [dup]，被 rules_guard 锁着）的按
        「基线 X → 现在 Y」点名。
    """
    if baseline is None:
        return {
            "status": "missing",
            "detail": (
                f"{BASELINE_REL.as_posix()} 不存在：没有基线就没有棘轮（删基线 = 关这条闸），"
                "跑 --update-baseline 生成"
            ),
            "baseline_dup_tokens": None,
        }
    base = baseline.get("dup_tokens")
    base_digest = baseline.get("input_digest")
    if base_digest != report.input_digest:
        return {
            "status": "stale",
            "detail": (
                f"与基线不可比：input_digest 变了（基线 {str(base_digest)[:12]} → 本次 "
                f"{report.input_digest[:12]}，代码变了）。"
                "本轮不报警；提交前跑 --update-baseline 把本次实测值写成新记录"
            ),
            "baseline_dup_tokens": base,
        }
    if not isinstance(base, int) or base <= 0:
        return {
            "status": "drift",
            "detail": "基线里 dup_tokens 缺失或非法，需人工确认后 --update-baseline 重写",
            "baseline_dup_tokens": base,
        }
    if report.dup_tokens != base:
        drop_max = judgement(config)[1]
        drop = 1.0 - (report.dup_tokens / float(base))
        where = (
            f"基线 {base} → 现在 {report.dup_tokens}，掉了 {drop:.0%}（> {drop_max:.0%}）"
            if drop > drop_max
            else f"基线 {base} → 现在 {report.dup_tokens}"
        )
        detail = (
            f"input_digest 相同但 dup_tokens 变了（{where}）：同一份输入不该测出不同结果——"
            "工具或口径被动过，需人工确认（排除工具变更后 --update-baseline 重写）"
        )
        return {"status": "drift", "detail": detail, "baseline_dup_tokens": base}
    return {"status": "ok", "detail": f"与基线一致（{base}）且 input_digest 相同", "baseline_dup_tokens": base}


def dup_status(headroom: int, passed: bool, yellow_headroom: int) -> str:
    """三态：fail / yellow（余量 < yellow_headroom，仍通过但显眼）/ pass。

    `yellow_headroom` 由调用方从 [dup] 传进来（被 rules_guard 锁着），不在这里给默认值：
    默认值就是「改不动的那一份判据」，正是这道门要防的东西。
    """
    if not passed:
        return "fail"
    return "yellow" if headroom < yellow_headroom else "pass"


@dataclass(frozen=True)
class Verdict:
    """一次判定的结果：两道闸各自是否满足，以及生效的上限来自哪里。"""

    passed: bool
    cap: int
    mode: str
    headroom: int
    ratio_ok: bool
    cap_ok: bool


def evaluate(report: Report, config: dict) -> Verdict:
    """对一次扫描结果下判定（main 与 --selftest 共用这一份，避免两套口径）。"""
    threshold = float(config.get("ratio_max", 0.03))
    cap, mode = resolve_abs_cap(config, report.total_tokens)
    ratio_ok = report.ratio <= threshold
    cap_ok = report.dup_tokens <= cap
    return Verdict(
        passed=ratio_ok and cap_ok,
        cap=cap,
        mode=mode,
        headroom=cap - report.dup_tokens,
        ratio_ok=ratio_ok,
        cap_ok=cap_ok,
    )


def _cap_note(cap: int, mode: str, config: dict, total_tokens: int) -> str:
    """把「这次是地板在生效还是比例在生效」写成一行，读报告的人不用自己算。"""
    ratio = float(config.get("abs_cap_ratio", DEFAULT_ABS_CAP_RATIO))
    floor = int(config.get("abs_floor_tokens", DEFAULT_ABS_FLOOR_TOKENS))
    if mode == "override":
        return f"cap {cap} = 显式配置（abs_cap），地板/比例均未生效"
    by_ratio = round(ratio * total_tokens)
    if mode == "ratio":
        return f"cap {cap} = {ratio:.2%} × 总 token（高于地板 {floor}）"
    return f"cap {cap} = 地板（{ratio:.2%} × 总 token 只有 {by_ratio}）"


def scan(root: Path, rules: dict, files: list[Path] | None = None, include_tooling: bool = False) -> Report:
    """扫描仓库（或给定文件列表），返回 Report。"""
    config = rules.get("dup", {})
    window = int(config.get("window_tokens", 40))
    min_tokens = int(config.get("min_tokens_per_file", 120))
    max_blocks = int(config.get("max_blocks", 10))
    targets = files if files is not None else collect_sources(root, rules, include_tooling)
    tokens_by_file: dict[str, list[tuple[int, str]]] = {}
    for path in targets:
        tokens = read_tokens(path)
        if len(tokens) < min_tokens:
            continue
        try:
            relative = path.resolve().relative_to(root.resolve()).as_posix()
        except ValueError:  # pragma: no cover - 传入仓库外文件时退化为文件名
            relative = path.name
        tokens_by_file[relative] = tokens
    return analyse(tokens_by_file, window, max_blocks)


# 除 dup_block_*.cpp 之外的固定反证条数：1 个巨量复制构造 + 2 个比例上限场景 + 3 个上限推导边界。
# 写死成常量是为了让「少了一条」显示成 MISS，而不是悄悄少检一条还报 OK。
_FIXED_SELFTEST_CASES = 9


def _selftest(root: Path, rules: dict) -> tuple[list[dict], int, bool]:
    """断言违规夹具被检出：返回 (detected 列表, 期望条数, 是否全部命中)。"""
    fixtures = sorted((root / FIXTURE_DIR).glob("dup_block_*.cpp"))
    if len(fixtures) < 2:
        return [], 0, False
    report = scan(root, rules, fixtures)
    detected: list[dict] = []
    for fixture in fixtures:
        name = fixture.name
        if name not in scan_name_set(report):
            continue
        detail = "未出现在重复块中"
        for match in report.matches:
            if match.file_a.endswith(name) or match.file_b.endswith(name):
                counterpart = match.file_b if match.file_a.endswith(name) else match.file_a
                line = match.line_a if match.file_a.endswith(name) else match.line_b
                detail = f"与 {Path(counterpart).name} 重复 {match.tokens} token（本文件第 {line} 行起）"
                break
        detected.append({"fixture": name, "detail": detail})
    detected.extend(_selftest_massive_copy(root, rules))
    detected.extend(_selftest_proportional_cap(root))
    detected.extend(_selftest_cap_resolution())
    detected.extend(_selftest_ratchet(root))
    detected.extend(_selftest_dup_status(rules))
    expected = len(fixtures) + _FIXED_SELFTEST_CASES
    return detected, expected, len(detected) >= expected


def _selftest_massive_copy(root: Path, rules: dict) -> list[dict]:
    """65 份逐字节相同的文件必须计入重复体积（P0-9 的第一处假阴性）。

    原来 `len(occurrences) > 64: continue` 会让「出现次数越多」的窗口整段跳过：
    65 份完全相同的大文件（纯复制 1 万 token）反而判 PASS。出现越多越该判红，
    所以这里直接断言这条路径复燃即自测失败。

    为什么用临时目录生成而不是入库 65 个夹具文件：要覆盖的是「同一窗口被大量重复」
    这条分支，入库 65 份会把仓库撑大，临时文件对同一条分支的证明力完全一样。
    """
    body = "\n".join(f"int sample_value_{index} = {index};" for index in range(90))
    with tempfile.TemporaryDirectory(prefix="nycdesk-dup-copy-") as tmp:
        base = Path(tmp)
        copies = []
        for index in range(65):
            candidate = base / f"copy_{index:02d}.cpp"
            candidate.write_text(body + "\n", encoding="utf-8")
            copies.append(candidate)
        report = scan(root, rules, sorted(copies))
    if report.dup_tokens <= 0:
        return []
    return [
        {
            "fixture": "massive_copy_65x.cpp",
            "detail": f"65 份逐字节相同的文件 → dup_tokens={report.dup_tokens}（旧实现因出现次数上限记 0）",
        }
    ]


# 自测用的缩比参数：把「地板 5700 / 斜率 1.5%」等比例缩到 600 / 1.5%，
# 这样几万 token 的临时树就能走完与真实仓库**同一条**代码路径（resolve_abs_cap → evaluate）。
# 判据本身是齐次的：cap = max(floor, ratio × total)，scale 变了结论不变，只有绝对规模变。
_SCALED_SELFTEST_RULES = {
    "ratio_max": 0.03,
    "abs_floor_tokens": 600,
    "abs_cap_ratio": 0.015,
    "window_tokens": 40,
    "min_tokens_per_file": 120,
    "max_blocks": 10,
    # 自测树用的是**缩小后的阈值**（好让几十行的临时树也能触发），但两条判据（yellow 线、
    # 棘轮下降线）必须显式给：judgement() 没有默认值，缺了就报错。
    "yellow_headroom": 200,
    "baseline_drop_max": 0.20,
}


def _write_scaled_tree(base: Path, files: int, lines: int, duplicated_lines: int) -> list[Path]:
    """造一棵「大部分唯一、只有一小块被复制」的临时树。"""
    paths: list[Path] = []
    for file_index in range(files):
        rows = [f"int unique_{file_index}_{line} = {file_index * 1000 + line};" for line in range(lines)]
        candidate = base / f"unit_{file_index:03d}.cpp"
        candidate.write_text("\n".join(rows) + "\n", encoding="utf-8")
        paths.append(candidate)
    if duplicated_lines > 0:
        # 把前 duplicated_lines 行原样复制到第二个文件：这是「一段代码抄两份」的最小形态。
        source = (base / "unit_000.cpp").read_text(encoding="utf-8").splitlines()[:duplicated_lines]
        (base / "unit_001.cpp").write_text("\n".join(source + ["int unique_001_tail = 1;"]) + "\n", encoding="utf-8")
    return sorted(paths)


def _selftest_proportional_cap(root: Path) -> list[dict]:
    """绝对上限随规模推导的两条反证（P0-9 之后的第二次口径修正）。

    场景 A（不误报）：总量大、比例低 —— 上限由 1.5% 推出且高于地板，重复量在闸下，必须 PASS。
      这正是旧常数上限出问题的那种情况：代码变多让分母变大，常数不变于是误报。
    场景 B（必须红）：同样的规模，复制块大到超过 1.5% × 总量，但**仍低于** ratio_max（3%）。
      它必须由绝对上限判红 —— 如果哪天有人把上限改回「跟着实测值走」，这条会变绿。
    """
    rules = {"dup": dict(_SCALED_SELFTEST_RULES)}
    detected: list[dict] = []
    for name, duplicated_lines, expect_pass in (
        ("dup_cap_proportional_high_volume_low_ratio", 40, True),
        ("dup_cap_proportional_over_ratio", 120, False),
    ):
        with tempfile.TemporaryDirectory(prefix="nycdesk-dup-cap-") as tmp:
            base = Path(tmp)
            targets = _write_scaled_tree(base, files=100, lines=120, duplicated_lines=duplicated_lines)
            report = scan(root, rules, targets)
        verdict = evaluate(report, rules["dup"])
        matched = verdict.passed == expect_pass
        # 两条都要求「上限确实由比例推导」：否则场景 A 在「永远用地板」的实现下也会 PASS，
        # 断言就变成了一句空话（这正是缩比参数存在的意义 —— 让缩比后的比例值高于地板）。
        if verdict.mode != "ratio":
            matched = False
        # 场景 B 还要求「红的理由确实是绝对上限」，否则它可能只是撞上 ratio_max，证明不了这条闸。
        if not expect_pass and not (verdict.ratio_ok and not verdict.cap_ok):
            matched = False
        if matched:
            detected.append(
                {
                    "fixture": name,
                    "detail": (
                        f"dup {report.dup_tokens}/{report.total_tokens} ({report.ratio:.2%}) "
                        f"cap={verdict.cap}({verdict.mode}) → {'PASS' if verdict.passed else 'FAIL'}，"
                        f"符合预期（ratio_ok={verdict.ratio_ok} cap_ok={verdict.cap_ok}）"
                    ),
                }
            )
    return detected


def _selftest_cap_resolution() -> list[dict]:
    """上限推导本身的边界（生产参数，不缩比）：地板、比例、显式覆盖三种优先级。"""
    cases = [
        ("dup_cap_floor_applies", {}, 366202, 5700, "floor"),
        # 395302 × 1.5% = 5929.53 → round() 进位成 5930（口径就是 round，不截断）。
        ("dup_cap_ratio_applies", {}, 395302, 5930, "ratio"),
        ("dup_cap_explicit_override_wins", {"abs_cap": 6000}, 1_000_000, 6000, "override"),
    ]
    detected: list[dict] = []
    for name, config, total, expect_cap, expect_mode in cases:
        cap, mode = resolve_abs_cap(config, total)
        if cap == expect_cap and mode == expect_mode:
            detected.append(
                {"fixture": name, "detail": f"total={total} → cap={cap}（{mode}），符合预期"}
            )
    return detected


def _selftest_ratchet(root: Path) -> list[dict]:
    """棘轮反证：同一 input_digest 下，dup_tokens 凭空掉 >20% 必须判红。

    用临时小树走 analyse -> evaluate -> ratchet 同一条代码路径：第一遍扫描定出真值，
    然后在不动文件清单、不动口径的前提下把基线数值抬高 27%——等价于「同一份输入
    测出凭空下降」，棘轮必须点名「基线 X -> 现在 Y」。基线文件在真仓库里还有
    tools/ci/rules_guard.py 的指纹锁，这里只验判据本身。
    """
    rules = {"dup": dict(_SCALED_SELFTEST_RULES)}
    body = "\n".join(f"int twin_{index} = {index};" for index in range(60))
    detected: list[dict] = []
    with tempfile.TemporaryDirectory(prefix="nycdesk-dup-ratchet-") as tmp:
        base = Path(tmp)
        left = base / "left.cpp"
        right = base / "right.cpp"
        left.write_text(body + "\nint tail_left = 1;\n", encoding="utf-8")
        right.write_text(body + "\nint tail_right = 2;\n", encoding="utf-8")
        first = scan(root, rules, [left, right])
        inflated_baseline = {
            "dup_tokens": round(first.dup_tokens * 1.27),
            "input_digest": first.input_digest,
        }
        state = ratchet(first, rules["dup"], inflated_baseline)
        base_tokens = inflated_baseline["dup_tokens"]
        if (
            state["status"] == "drift"
            and str(base_tokens) in state["detail"]
            and str(first.dup_tokens) in state["detail"]
        ):
            detected.append(
                {
                    "fixture": "dup_ratchet_drop_over_20pct",
                    "detail": (
                        f"同 digest 下基线 {base_tokens} -> 现在 {first.dup_tokens}"
                        f"（掉 {1 - first.dup_tokens / base_tokens:.0%}）→ drift FAIL（点名基线与现值）"
                    ),
                }
            )
        # 第二条反证：代码真的变了（digest 不同）时不得报警——「digest 不同只更新记录」的一半。
        right.write_text(
            chr(10).join(f"int unique_after_edit_{index} = {index};" for index in range(60)) + chr(10),
            encoding="utf-8",
        )
        second = scan(root, rules, [left, right])
        stale_baseline = {"dup_tokens": second.dup_tokens, "input_digest": first.input_digest}
        state = ratchet(second, rules["dup"], stale_baseline)
        if state["status"] == "stale" and first.input_digest != second.input_digest:
            detected.append(
                {
                    "fixture": "dup_ratchet_digest_changed_no_alarm",
                    "detail": (
                        f"代码变更后 digest {first.input_digest[:8]}.. -> {second.input_digest[:8]}..，"
                        "对旧基线判 stale（不报警，交 --update-baseline 刷新）"
                    ),
                }
            )
    return detected


def _selftest_dup_status(rules: dict) -> list[dict]:
    """余量三态边界一次验三条：yellow-1 → yellow、yellow → pass、-1 → fail。

    钉住的是「快撞墙要提前喊」这条判据本身：把 [dup].yellow_headroom 改小，边界这条
    立刻变 pass，自测就缺一条。三条都断在同一个 fixture 里，只占自测清单一行。

    边界值**从配置读**而不是写死 200：判据的取值只有一处（rules.toml，被 rules_guard
    锁着），自测验的是「边界语义」而不是「那个数字」。改配置要重签锁文件并写理由，
    改完之后这条自测仍然验同一个语义。
    """
    yellow = judgement(rules.get("dup", {}))[0]
    cases = [(yellow - 1, True, "yellow"), (yellow, True, "pass"), (-1, False, "fail")]
    actual = [(headroom, passed, dup_status(headroom, passed, yellow)) for headroom, passed, _ in cases]
    if actual == cases:
        return [
            {
                "fixture": "dup_status_boundary_199_200_neg1",
                "detail": (
                    f"headroom {yellow - 1} → yellow、{yellow} → pass、-1 → fail"
                    f"（[dup].yellow_headroom={yellow} 的边界）"
                ),
            }
        ]
    return []


def scan_name_set(report: Report) -> set[str]:

    """把 files_with_dup 里的相对路径归一成文件名集合（夹具目录是扁平结构）。"""
    return {Path(path).name for path in report.files_with_dup}


def main(argv: list[str]) -> int:
    parser = gatelib.build_parser("dupcheck.py", "token 级复制检测（阈值见 rules.toml [dup].ratio_max）")
    parser.add_argument(
        "--include-tooling",
        action="store_true",
        help="额外扫描 Python/shell 工具链（诊断用，不属于 A5 的 3%% 门禁口径）",
    )
    parser.add_argument(
        "--update-baseline",
        action="store_true",
        help="把当次实测写成 dup 棘轮基线（tools/ci/dup_baseline.json；提交前代码变更后刷新）",
    )
    args = parser.parse_args(argv)
    root = Path(args.root).resolve()
    rules = load_rules(root)
    config = rules.get("dup", {})
    threshold = float(config.get("ratio_max", 0.03))

    if args.selftest:
        detected, expected, _ok = _selftest(root, rules)
        return gatelib.emit_selftest("dup", detected, expected, args.json)

    report = scan(root, rules, include_tooling=args.include_tooling)

    if args.update_baseline:
        if args.include_tooling:
            raise SystemExit("--update-baseline 只对门禁口径生效；--include-tooling 是诊断口径，不能当基线")
        payload = {
            "note": (
                "dup 棘轮基线（dupcheck.py 校验）。input_digest 与本次相同而数值不同 = 工具/口径变动，判红；"
                "代码变更后 digest 必然不同，由提交者跑 --update-baseline 显式刷新。"
                "本文件被 tools/ci/rules_guard.py 的锁机制覆盖（改它也要重签 rules.lock.json）。"
            ),
            "gate": "dup",
            "dup_tokens": report.dup_tokens,
            "total_tokens": report.total_tokens,
            "abs_cap": int(evaluate(report, config).cap),
            "abs_headroom": int(evaluate(report, config).headroom),
            "yellow_headroom": judgement(config)[0],
            "drop_max": judgement(config)[1],
            "files": report.files,
            "input_digest": report.input_digest,
        }
        (root / BASELINE_REL).write_text(json.dumps(payload, ensure_ascii=False, indent=2) + chr(10), encoding="utf-8")
        print(
            f"UPDATED dup baseline dup={report.dup_tokens} cap={payload['abs_cap']} "
            f"headroom={payload['abs_headroom']} input={report.input_digest[:12]}"
        )
        print('  记得同步重签 rules_guard：python tools/ci/rules_guard.py --update-lock --why "..."')
        return 0

    # 双判据：比值 + 绝对 token 上限。比值管「占比」，绝对上限管「重复总量无界增长」。
    # 绝对上限随规模推导（见 resolve_abs_cap），不是写死的常数。
    verdict = evaluate(report, config)
    ratchet_state = ratchet(report, config, load_baseline(root))
    abs_cap, abs_mode = verdict.cap, verdict.mode
    # 棘轮「基线缺失 / digest 相同而数值漂移」判红；digest 不同（代码变了）不报警，只提示刷新。
    passed = verdict.passed and ratchet_state["status"] in ("ok", "stale")
    status = dup_status(verdict.headroom, passed, judgement(config)[0])
    payload = {
        "gate": "dup",
        "status": "pass" if passed else "fail",
        "ratio": round(report.ratio, 6),
        "threshold": threshold,
        # abs_max_tokens 保留为「本次生效的上限」的别名：runall/metrics 与历史脚本读的是这个名字，
        # 换名会让下游读到 None 而静默放行一条判据。
        "abs_max_tokens": abs_cap,
        "abs_cap": abs_cap,
        "abs_cap_mode": abs_mode,
        "abs_cap_floor": int(config.get("abs_floor_tokens", DEFAULT_ABS_FLOOR_TOKENS)),
        "abs_cap_ratio": float(config.get("abs_cap_ratio", DEFAULT_ABS_CAP_RATIO)),
        "abs_headroom": verdict.headroom,
        "ratio_ok": verdict.ratio_ok,
        "abs_ok": verdict.cap_ok,
        "files": report.files,
        # 棘轮结果与三态：yellow 不是失败，但必须显眼（下一批先抽公共段）。
        "ratchet": ratchet_state,
        "dup_status": status,
        "yellow_headroom": judgement(config)[0],
        "tooling": bool(args.include_tooling),
        # 口径参数一并落进载荷：两份报告数字不同时，先看 window/min 是不是同一套。
        "window_tokens": int(config.get("window_tokens", 40)),
        "min_tokens_per_file": int(config.get("min_tokens_per_file", 120)),
        # 判据输入的指纹：两次测量的这个值相同，dup/cap/headroom 必然逐位相同；
        # 不同则说明「同一棵树」这个前提不成立（未提交改动、构建产物、不同提交）。
        "input_digest": report.input_digest,
        "total_tokens": report.total_tokens,
        "dup_tokens": report.dup_tokens,
        "matches": [
            {"a": f"{m.file_a}:{m.line_a}", "b": f"{m.file_b}:{m.line_b}", "tokens": m.tokens}
            for m in report.matches
        ],
    }
    verdict_text = {"fail": "FAIL", "yellow": "YELLOW", "pass": "PASS"}[status]
    lines = [
        f"{verdict_text} dup {report.dup_tokens}/{report.total_tokens} ({report.ratio:.2%}) "
        f"cap={abs_cap}({float(config.get('abs_cap_ratio', DEFAULT_ABS_CAP_RATIO)):.2%}) "
        f"headroom={verdict.headroom} "
        f"[{_cap_note(abs_cap, abs_mode, config, report.total_tokens)}, ratio_max {threshold:.2%}, "
        f"{report.files} files, input {report.input_digest[:12]}]"
    ]
    if status == "yellow":
        lines.append(
            f"  YELLOW 余量 {verdict.headroom} < {judgement(config)[0]}：下一批先抽公共段再写新测试（不许抬 cap）"
        )
    lines.append(f"  ratchet={ratchet_state['status']} {ratchet_state['detail']}")
    lines += [f"  {m.file_a}:{m.line_a} <-> {m.file_b}:{m.line_b} ({m.tokens} tokens)" for m in report.matches]
    return gatelib.emit_gate(payload, lines, args.json)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
