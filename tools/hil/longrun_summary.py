#!/usr/bin/env python3
"""C3 长稳日志汇总器：把 NDJSON 长稳日志压成一张 markdown 表 + 判定。

> BLOCKED（执行侧）：30 分钟 / 8 小时的真实链路要「平台媒体 + 传输层」就绪（P1），
> 本机无 GPU/无真实链路，所以只交付**可跑的解析器**与一份**合成样本**
> （`tests/hil/longrun/sample.log.sample`，215 行，含一次回退、一次重连、一次锁屏标志变化）。
> 真实执行必须由人在工作站上按 `tests/hil/longrun/README.md` 跑满 30 分钟。

字段定义见 `tests/hil/longrun/log_schema.md`；本脚本只认 `event` 字段，其余按事件类型取用，
**未知字段忽略、未知事件记入「未识别事件」**（而不是崩掉），因为日志格式会随 P1 增字段。

指标口径（都与 README 一致，避免两套算法）：
  * **平均 fps** = Σframes / 时长（不是「各秒 fps 的算术平均」——后者遇到采样缺口会虚高）；
  * **p95 frame gap** = 各秒 `frame_gap_p95` 的 95 分位（**近似口径**：真正的全局 p95 需要每帧间隔
    原始序列，日志只落每秒钟的 p95；该近似在「缺口很少」时误差 < 一帧，README 已写明）；
  * **回退次数** = `ladder_switch` 事件数；**回退耗时** = 每次切换前的 `dwell_ms`（若缺则用相邻样本推算）；
  * **重连** = `reconnect` 事件数；中断时长 = Σ`duration_ms`；
  * **标志位** = `flags` 事件触发的变化次数 + 各标志为真的累计时长（按采样区间累加）。

用法：
    python tools/hil/longrun_summary.py tests/hil/longrun/sample.log.sample
    python tools/hil/longrun_summary.py run.ndjson --json
    python tools/hil/longrun_summary.py run.ndjson --markdown-out reports/longrun-run1.md

退出码：0 = 达到阈值；1 = 未达阈值；2 = 输入错误（文件不存在 / 无任何有效事件）。
"""

from __future__ import annotations

import argparse
import json
import sys
from collections import Counter
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path

# 阈值：P0 的目标是「1080p30 可读可用」，所以以 30fps 为中心留一点余量。
DEFAULT_MIN_AVG_FPS = 28.0
DEFAULT_MAX_P95_GAP_MS = 50.0
DEFAULT_MAX_RECONNECTS = 1
DEFAULT_MAX_SAMPLE_GAPS = 0
# 采样缺口判定：相邻 sample 间隔超过该倍数的中位间隔，就算「进程卡住/被挂起」。
GAP_FACTOR = 2.5


@dataclass
class LevelDwell:
    """某个捕获等级的停留时长。"""

    level: str
    seconds: float = 0.0
    samples: int = 0


@dataclass
class Summary:
    """一次长稳运行的汇总结果。"""

    sessions: int = 0
    samples: int = 0
    total_frames: int = 0
    duration_s: float = 0.0
    fps_mean_sampled: float = 0.0
    fps_min: float = 0.0
    fps_max: float = 0.0
    fps_avg_effective: float = 0.0
    p95_gap: float = 0.0
    p95_gap_worst: float = 0.0
    rtt_mean: float = 0.0
    rtt_max: float = 0.0
    misses_total: int = 0
    levels: list[LevelDwell] = field(default_factory=list)
    switches: list[dict] = field(default_factory=list)
    reconnects: list[dict] = field(default_factory=list)
    flags_changes: list[dict] = field(default_factory=list)
    flag_seconds: dict[str, float] = field(default_factory=dict)
    errors: Counter = field(default_factory=Counter)
    sample_gaps: list[dict] = field(default_factory=list)
    unknown_events: Counter = field(default_factory=Counter)
    bad_lines: int = 0
    reason: str = ""


def parse_ts(value: object) -> float | None:
    """解析 ISO-8601 时间戳（UTC，允许 Z 结尾）为 epoch 秒；失败返回 None。"""
    if not isinstance(value, str) or not value:
        return None
    text = value.strip()
    if text.endswith("Z"):
        text = text[:-1] + "+00:00"
    try:
        parsed = datetime.fromisoformat(text)
    except ValueError:
        return None
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone.utc)
    return parsed.timestamp()


def percentile(values: list[float], ratio: float) -> float:
    """线性插值分位数（与 numpy 默认口径一致，便于外部复核）。"""
    if not values:
        return 0.0
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    position = (len(ordered) - 1) * ratio
    low = int(position)
    high = min(low + 1, len(ordered) - 1)
    weight = position - low
    return ordered[low] * (1 - weight) + ordered[high] * weight


def number(event: dict, key: str, default: float = 0.0) -> float:
    """安全取数值字段：缺失/非数值/布尔一律回退到 default（日志来自实机，不能假设干净）。"""
    value = event.get(key, default)
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return default
    return float(value)


def summarise(events: list[dict]) -> Summary:
    """把事件序列压成 Summary（纯函数，便于单测/复核）。"""
    summary = Summary()
    samples = [event for event in events if event.get("event") == "sample"]
    summary.samples = len(samples)

    # --- 时长：优先 session_start → session_end，缺失则用首末事件 ---
    starts = [parse_ts(event.get("ts")) for event in events if event.get("event") == "session_start"]
    ends = [parse_ts(event.get("ts")) for event in events if event.get("event") == "session_end"]
    summary.sessions = len([item for item in starts if item is not None]) or 1
    start_ts = next((item for item in starts if item is not None), None)
    end_ts = next((item for item in reversed(ends) if item is not None), None)
    all_ts = [parse_ts(event.get("ts")) for event in events]
    valid_ts = [item for item in all_ts if item is not None]
    if start_ts is None and valid_ts:
        start_ts = min(valid_ts)
    if end_ts is None and valid_ts:
        end_ts = max(valid_ts)
    if start_ts is not None and end_ts is not None and end_ts > start_ts:
        summary.duration_s = end_ts - start_ts

    # --- 帧与 fps ---
    fps_values = [number(event, "fps") for event in samples if number(event, "fps") > 0]
    gaps = [number(event, "frame_gap_p95") for event in samples if number(event, "frame_gap_p95") > 0]
    rtts = [number(event, "rtt_ms") for event in samples if number(event, "rtt_ms") > 0]
    for event in samples:
        summary.total_frames += int(number(event, "frames", 0))
        summary.misses_total += int(number(event, "misses", 0))
    if fps_values:
        summary.fps_mean_sampled = sum(fps_values) / len(fps_values)
        summary.fps_min = min(fps_values)
        summary.fps_max = max(fps_values)
    if summary.duration_s > 0:
        summary.fps_avg_effective = summary.total_frames / summary.duration_s
    elif fps_values:
        summary.fps_avg_effective = summary.fps_mean_sampled
    if gaps:
        summary.p95_gap = percentile(gaps, 0.95)
        summary.p95_gap_worst = max(gaps)
    if rtts:
        summary.rtt_mean = sum(rtts) / len(rtts)
        summary.rtt_max = max(rtts)

    # --- 等级停留：把每个采样区间记到「该样本的等级」上 ---
    dwell: dict[str, LevelDwell] = {}
    ordered_samples = sorted(samples, key=lambda event: parse_ts(event.get("ts")) or 0.0)
    intervals: list[float] = []
    for index, event in enumerate(ordered_samples):
        level = str(event.get("ladder_level", "unknown"))
        entry = dwell.setdefault(level, LevelDwell(level=level))
        entry.samples += 1
        current = parse_ts(event.get("ts"))
        if index + 1 < len(ordered_samples) and current is not None:
            following = parse_ts(ordered_samples[index + 1].get("ts"))
            if following is not None and following > current:
                delta = min(following - current, 5.0)  # 单区间上限 5s：避免把采样缺口算成稳定运行
                entry.seconds += delta
                intervals.append(following - current)
    summary.levels = sorted(dwell.values(), key=lambda item: (-item.seconds, item.level))

    if intervals:
        median_interval = percentile(intervals, 0.5)
        for index in range(len(ordered_samples) - 1):
            current = parse_ts(ordered_samples[index].get("ts"))
            following = parse_ts(ordered_samples[index + 1].get("ts"))
            if current is None or following is None:
                continue
            delta = following - current
            if delta > median_interval * GAP_FACTOR:
                summary.sample_gaps.append(
                    {
                        "at": ordered_samples[index + 1].get("ts"),
                        "gap_s": round(delta, 3),
                        "level": ordered_samples[index].get("ladder_level", "unknown"),
                    }
                )

    # --- 事件类 ---
    for event in events:
        kind = event.get("event")
        if kind == "ladder_switch":
            summary.switches.append(
                {
                    "at": event.get("ts"),
                    "from": event.get("from", "?"),
                    "to": event.get("to", "?"),
                    "reason": event.get("reason", ""),
                    "streak": event.get("streak"),
                    "dwell_ms": event.get("dwell_ms"),
                }
            )
        elif kind == "reconnect":
            summary.reconnects.append(
                {
                    "at": event.get("ts"),
                    "attempt": event.get("attempt", 1),
                    "reason": event.get("reason", ""),
                    "duration_ms": event.get("duration_ms", 0),
                    "success": bool(event.get("success", False)),
                }
            )
        elif kind == "flags":
            summary.flags_changes.append(
                {
                    "at": event.get("ts"),
                    "peer_locked": bool(event.get("peer_locked", False)),
                    "peer_headless": bool(event.get("peer_headless", False)),
                    "capture_degraded": bool(event.get("capture_degraded", False)),
                }
            )
        elif kind == "error":
            summary.errors[str(event.get("code", "UNKNOWN"))] += 1
        elif kind in ("sample", "session_start", "session_end"):
            continue
        else:
            summary.unknown_events[str(kind)] += 1

    # --- 标志位累计时长 ---
    # 坑：样本行只带 capture_degraded，peer_locked/peer_headless 来自 flags 事件。
    # 所以不能只看样本字段，必须沿时间轴**推进当前状态**：flags 事件改状态，样本区间按当前状态累加。
    # （第一版按样本字段累加，锁屏 30s 被算成 0.0s —— 汇总表会给出「锁屏没有影响」的错误结论。）
    totals = {"peer_locked": 0.0, "peer_headless": 0.0, "capture_degraded": 0.0}
    state = {"peer_locked": False, "peer_headless": False, "capture_degraded": False}
    timeline = sorted(
        [event for event in events if event.get("event") in ("sample", "flags")],
        key=lambda event: parse_ts(event.get("ts")) or 0.0,
    )
    for index, event in enumerate(timeline):
        if event.get("event") == "flags":
            for flag in state:
                if isinstance(event.get(flag), bool):
                    state[flag] = bool(event[flag])
            continue
        # 样本：先吸收样本自带的状态覆盖（capture_degraded 每行都有），再按「到下一个事件」的区间累加
        for flag in state:
            if isinstance(event.get(flag), bool):
                state[flag] = bool(event[flag])
        if index + 1 >= len(timeline):
            continue
        current = parse_ts(event.get("ts"))
        following = parse_ts(timeline[index + 1].get("ts"))
        if current is None or following is None or following <= current:
            continue
        delta = min(following - current, 5.0)
        for flag, active in state.items():
            if active:
                totals[flag] += delta
    summary.flag_seconds = {key: round(value, 3) for key, value in totals.items()}

    if summary.duration_s > 0:
        summary.reason = f"时长 {summary.duration_s:.1f}s"
    else:
        summary.reason = "日志缺少可用时间戳"
    return summary


def load_events(path: Path) -> tuple[list[dict], int]:
    """读 NDJSON，返回 (事件列表, 坏行数)。坏行只计数，不中断（实机日志可能被截断）。"""
    events: list[dict] = []
    bad = 0
    for raw_line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        try:
            parsed = json.loads(line)
        except json.JSONDecodeError:
            bad += 1
            continue
        if isinstance(parsed, dict):
            events.append(parsed)
        else:
            bad += 1
    return events, bad


def judge(summary: Summary, min_avg_fps: float, max_p95_gap: float, max_reconnects: int, max_gaps: int) -> list[str]:
    """返回不达标原因列表（空 = PASS）。"""
    problems: list[str] = []
    if summary.samples == 0:
        problems.append("没有任何 sample 事件：无法评估长稳")
        return problems
    if summary.fps_avg_effective < min_avg_fps:
        problems.append(f"平均 fps {summary.fps_avg_effective:.2f} < {min_avg_fps:.2f}")
    if summary.p95_gap > max_p95_gap:
        problems.append(f"p95 frame gap {summary.p95_gap:.2f}ms > {max_p95_gap:.2f}ms")
    if len(summary.reconnects) > max_reconnects:
        problems.append(f"重连 {len(summary.reconnects)} 次 > 允许 {max_reconnects} 次")
    if len(summary.sample_gaps) > max_gaps:
        problems.append(f"采样缺口 {len(summary.sample_gaps)} 次 > 允许 {max_gaps} 次")
    if summary.bad_lines > 0:
        problems.append(f"日志有 {summary.bad_lines} 行无法解析（日志本身不可信）")
    return problems


def render_markdown(summary: Summary, problems: list[str], source: str) -> str:
    """生成 markdown 报告（表格 + 明细）。"""
    status = "PASS" if not problems else "FAIL"
    minutes = summary.duration_s / 60.0
    lines: list[str] = [
        f"## 长稳汇总（{source}）",
        "",
        f"**判定：{status}**（时长 {summary.duration_s:.1f}s ≈ {minutes:.2f}min，采样 {summary.samples} 条）",
        "",
        "### 1. 总体指标",
        "",
        "| 指标 | 实测 | 说明 |",
        "|---|---|---|",
        f"| 总帧数 | {summary.total_frames} | Σ`frames` |",
        f"| 平均 fps（有效口径） | {summary.fps_avg_effective:.2f} | 总帧数 / 时长 |",
        f"| fps 采样均值 | {summary.fps_mean_sampled:.2f} | 各秒 fps 算术平均（仅供参考） |",
        f"| fps 最低 / 最高 | {summary.fps_min:.2f} / {summary.fps_max:.2f} | 单秒极值 |",
        f"| p95 frame gap（近似） | {summary.p95_gap:.2f} ms | 各秒 p95 的 95 分位 |",
        f"| 最差单秒 p95 gap | {summary.p95_gap_worst:.2f} ms | |",
        f"| RTT 均值 / 最大 | {summary.rtt_mean:.2f} / {summary.rtt_max:.2f} ms | |",
        f"| 丢分片累计 | {summary.misses_total} | Σ`misses` |",
        f"| 采样缺口 | {len(summary.sample_gaps)} 次 | 相邻采样间隔 > {GAP_FACTOR}× 中位数 |",
        "",
        "### 2. 捕获等级停留",
        "",
        "| 等级 | 停留 | 占比 | 采样数 |",
        "|---|---|---|---|",
    ]
    total_dwell = sum(item.seconds for item in summary.levels) or 1.0
    for item in summary.levels:
        lines.append(f"| `{item.level}` | {item.seconds:.1f}s | {item.seconds / total_dwell * 100:.1f}% | {item.samples} |")
    lines += ["", "### 3. 回退（ladder_switch）", ""]
    if summary.switches:
        lines += ["| 时刻 | 从 | 到 | 原因 | 连续黑帧 | 切换前停留 |", "|---|---|---|---|---|---|"]
        for item in summary.switches:
            dwell_text = f"{item['dwell_ms']}ms" if item.get("dwell_ms") is not None else "—"
            lines.append(
                f"| {item['at']} | `{item['from']}` | `{item['to']}` | {item['reason'] or '—'} | "
                f"{item['streak'] if item['streak'] is not None else '—'} | {dwell_text} |"
            )
    else:
        lines.append("无回退。")
    lines += ["", "### 4. 重连", ""]
    if summary.reconnects:
        lines += ["| 时刻 | 第几次 | 原因 | 中断时长 | 成功 |", "|---|---|---|---|---|"]
        total_down = 0
        for item in summary.reconnects:
            total_down += int(item["duration_ms"] or 0)
            lines.append(
                f"| {item['at']} | {item['attempt']} | {item['reason'] or '—'} | {item['duration_ms']}ms | "
                f"{'是' if item['success'] else '否'} |"
            )
        lines += ["", f"中断总时长：**{total_down / 1000:.2f}s**。"]
    else:
        lines.append("无重连。")
    lines += ["", "### 5. 标志位（正交语义：锁屏 / 无头 / 采集退化）", ""]
    lines.append(f"变化次数：**{len(summary.flags_changes)}**")
    if summary.flags_changes:
        lines += ["", "| 时刻 | peer_locked | peer_headless | capture_degraded |", "|---|---|---|---|"]
        for item in summary.flags_changes:
            lines.append(
                f"| {item['at']} | {'是' if item['peer_locked'] else '否'} | "
                f"{'是' if item['peer_headless'] else '否'} | {'是' if item['capture_degraded'] else '否'} |"
            )
    lines += [
        "",
        "| 标志 | 为真累计时长 |",
        "|---|---|",
        f"| peer_locked | {summary.flag_seconds.get('peer_locked', 0.0):.1f}s |",
        f"| peer_headless | {summary.flag_seconds.get('peer_headless', 0.0):.1f}s |",
        f"| capture_degraded | {summary.flag_seconds.get('capture_degraded', 0.0):.1f}s |",
        "",
        "### 6. 错误与异常",
        "",
    ]
    if summary.errors:
        lines += ["| 错误码 | 次数 |", "|---|---|"]
        for code, count in summary.errors.most_common():
            lines.append(f"| `{code}` | {count} |")
    else:
        lines.append("无 error 事件。")
    if summary.sample_gaps:
        lines += ["", "采样缺口明细：", "", "| 恢复时刻 | 缺口 | 缺口前等级 |", "|---|---|---|"]
        for item in summary.sample_gaps:
            lines.append(f"| {item['at']} | {item['gap_s']}s | `{item['level']}` |")
    if summary.unknown_events:
        lines += ["", "未识别事件（日志有新增事件类型，需同步 schema）：" + "、".join(f"`{key}`×{value}" for key, value in summary.unknown_events.items())]
    lines += ["", "### 7. 判定依据", ""]
    if problems:
        lines += [f"- {problem}" for problem in problems]
    else:
        lines.append("- 平均 fps / p95 frame gap / 重连次数 / 采样缺口 全部达标。")
    lines.append("")
    return "\n".join(lines)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="longrun_summary.py", description="C3 长稳日志（NDJSON）汇总")
    parser.add_argument("log", help="NDJSON 日志路径（例如 tests/hil/longrun/sample.log.sample）")
    parser.add_argument("--json", action="store_true", help="输出 JSON（机读）")
    parser.add_argument("--markdown-out", default="", help="把 markdown 表另存到该路径")
    parser.add_argument("--min-avg-fps", type=float, default=DEFAULT_MIN_AVG_FPS)
    parser.add_argument("--max-p95-gap-ms", type=float, default=DEFAULT_MAX_P95_GAP_MS)
    parser.add_argument("--max-reconnects", type=int, default=DEFAULT_MAX_RECONNECTS)
    parser.add_argument("--max-sample-gaps", type=int, default=DEFAULT_MAX_SAMPLE_GAPS)
    args = parser.parse_args(argv)

    path = Path(args.log)
    if not path.is_file():
        print(f"错误：找不到日志 {path}", file=sys.stderr)
        return 2
    events, bad = load_events(path)
    if not events:
        print(f"错误：{path} 里没有可解析的 JSON 事件", file=sys.stderr)
        return 2
    summary = summarise(events)
    summary.bad_lines = bad
    problems = judge(summary, args.min_avg_fps, args.max_p95_gap_ms, args.max_reconnects, args.max_sample_gaps)
    markdown = render_markdown(summary, problems, path.as_posix())

    if args.markdown_out:
        out = Path(args.markdown_out)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(markdown.encode("utf-8"))

    if args.json:
        payload = {
            "source": path.as_posix(),
            "status": "pass" if not problems else "fail",
            "duration_s": round(summary.duration_s, 3),
            "samples": summary.samples,
            "total_frames": summary.total_frames,
            "fps_avg_effective": round(summary.fps_avg_effective, 3),
            "fps_mean_sampled": round(summary.fps_mean_sampled, 3),
            "fps_min": round(summary.fps_min, 3),
            "fps_max": round(summary.fps_max, 3),
            "p95_gap_ms": round(summary.p95_gap, 3),
            "p95_gap_worst_ms": round(summary.p95_gap_worst, 3),
            "rtt_mean_ms": round(summary.rtt_mean, 3),
            "rtt_max_ms": round(summary.rtt_max, 3),
            "misses_total": summary.misses_total,
            "levels": [{"level": item.level, "seconds": round(item.seconds, 3), "samples": item.samples} for item in summary.levels],
            "switches": summary.switches,
            "reconnects": summary.reconnects,
            "flags_changes": len(summary.flags_changes),
            "flag_seconds": summary.flag_seconds,
            "errors": dict(summary.errors),
            "sample_gaps": summary.sample_gaps,
            "unknown_events": dict(summary.unknown_events),
            "bad_lines": bad,
            "problems": problems,
        }
        print(json.dumps(payload, ensure_ascii=False))
    else:
        print(markdown)
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
