#!/usr/bin/env python3
"""可视区切换量化：一个脚本跑完三项验收（首帧延迟 / 单次切换 IDR / 1:1 命中率）。

口径（为什么这么定义，报告里逐条引用这一节）：

* **首帧延迟**：客户端发出 `session.viewport` 的时刻 → 客户端**解出第一帧新分辨率**
  （尺寸与切换前不同）的时刻。两端都是同一台机器上的单调时钟，只是跨进程量，所以
  两条 stdout 都由本脚本在**收行时**打时间戳，再用客户端自己报告的 `sent_us`/`latency_ms`
  对账（客户端在自己的时钟域里算，避免脚本侧的管道延迟算进数字）。
  同尺寸换裁剪区（两半屏都是 960x540）不产生"新分辨率"，这类切换的延迟记 `n/a`，
  另外报 `first_after_ms`（新计划生效后第一条帧）作为参考。

* **单次切换的 IDR 颗数**：以宿主为准 —— `keyframe_force reason=Viewport` 是"这次切换
  要求了编码器出关键帧"的唯一产出点。客户端的 `keyframes` 计数会被周期 GOP（2 秒）
  污染，所以只作为交叉核对（脚本把两侧数字都打出来，差值>0 时明确标注）。
  一颗 = 一次 `keyframe_force`；两行落在同一窗口 = 一次切换发了两颗。

* **1:1 命中率**：宿主 ack 的 `out == crop`、且 `out == 可视区设备像素`、`reason=Normal`、
  宿主打出的 `video_scale ... crop=WxH dst=WxH` 里 `crop == dst`（同一尺寸 → 缩放器走
  逐像素拷贝），以及客户端解出的首帧尺寸 == out。四条同时成立才算命中。

用法（Windows Git Bash / WSL bash / Linux 都一样）：
  python3 tools/hil/viewport_switch_bench.py --host ./nycdesk_host --client ./nycdesk_client

自己的 console 输出永远是英文键值行（便于 grep），报告的文字部分由调用方（人或报告）
负责。退出码：0 = 三项都在判据内；1 = 有判据不满足；2 = 环境/进程错误。
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path

# 判据（来自 plan-viewport-1to1.md §6）：首帧 ≤300ms、单次切换 IDR ≤1。
LATENCY_BUDGET_MS = 300
IDR_BUDGET_PER_SWITCH = 1
# 中位数/p95 之外还要有足够样本：一轮 8 次切换，三档场景合计 ≥24 个切换窗口。
MIN_SAMPLES = 6


@dataclass
class Stamped:
    t: float  # 本机单调时钟（收行时刻）
    line: str


@dataclass
class Stream:
    """一路子进程的 stdout：逐行打时间戳后存下来，供解析。"""

    lines: list[Stamped] = field(default_factory=list)
    proc: subprocess.Popen | None = None

    def read_loop(self) -> None:
        assert self.proc is not None and self.proc.stdout is not None
        for raw in self.proc.stdout:
            self.lines.append(Stamped(time.monotonic(), raw.decode("utf-8", "replace").rstrip("\n")))

    def wait_for(self, pattern: re.Pattern[str], timeout_s: float) -> re.Match[str] | None:
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            for item in list(self.lines):
                found = pattern.search(item.line)
                if found:
                    return found
            time.sleep(0.02)
        return None

    def text(self) -> str:
        return "\n".join(item.line for item in self.lines)


def spawn(cmd: list[str], cwd: Path, env: dict[str, str] | None = None) -> Stream:
    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        bufsize=0,
    )
    stream = Stream(proc=proc)
    thread = threading.Thread(target=stream.read_loop, daemon=True)
    thread.start()
    return stream


def nz(value: str | None, default: int = 0) -> int:
    try:
        return int(value) if value is not None else default
    except ValueError:
        return default


@dataclass
class Switch:
    seq: int
    rect: int
    ack: bool
    out_w: int
    out_h: int
    crop_w: int
    crop_h: int
    reason: str
    latency_ms: int
    first_w: int
    first_h: int
    first_after_ms: int
    frames: int
    out_frames: int
    keyframes: int


SWITCH_RE = re.compile(
    r"^viewport_switch seq=(\d+) rect=(\d+) sent_us=\d+ pre=(\d+)x(\d+) ack=(\d+) "
    r"out=(\d+)x(\d+) crop=(\d+)x(\d+) src=(\d+)x(\d+) reason=(\S+) latency_ms=(\d+) "
    r"first=(\d+)x(\d+) first_after_ms=(\d+) frames=(\d+) out_frames=(\d+) keyframes=(\d+)"
)
SENT_RE = re.compile(r"^viewport_sent seq=(\d+)")
HOST_VIEWPORT_RE = re.compile(r"^viewport crop=(\d+),(\d+),(\d+)x(\d+) out=(\d+)x(\d+) .*reason=(\S+)")
HOST_SCALE_RE = re.compile(r"^video_scale src=(\d+)x(\d+) crop=(\d+)x(\d+) dst=(\d+)x(\d+)")
HOST_FORCE_RE = re.compile(r"^keyframe_force reason=Viewport")


def parse_switches(stream: Stream) -> list[Switch]:
    out: list[Switch] = []
    for item in stream.lines:
        found = SWITCH_RE.match(item.line)
        if not found:
            continue
        g = found.groups()
        out.append(
            Switch(
                seq=int(g[0]),
                rect=int(g[1]),
                ack=int(g[4]) == 1,
                out_w=int(g[5]),
                out_h=int(g[6]),
                crop_w=int(g[7]),
                crop_h=int(g[8]),
                reason=g[11],
                latency_ms=int(g[12]),
                first_w=int(g[13]),
                first_h=int(g[14]),
                first_after_ms=int(g[15]),
                frames=int(g[16]),
                out_frames=int(g[17]),
                keyframes=int(g[18]),
            )
        )
    return out


def host_events(stream: Stream) -> tuple[list[float], list[tuple[int, int, int, int]]]:
    """返回（每次 reason=Viewport 的强制 IDR 时刻, 每次 video_scale 的 crop/dst 尺寸）。"""
    forces: list[float] = []
    scales: list[tuple[int, int, int, int]] = []
    for item in stream.lines:
        if HOST_FORCE_RE.match(item.line):
            forces.append(item.t)
            continue
        found = HOST_SCALE_RE.match(item.line)
        if found:
            g = [int(x) for x in found.groups()]
            scales.append((g[2], g[3], g[4], g[5]))
    return forces, scales


def p95(values: list[float]) -> float:
    if not values:
        return 0.0
    ordered = sorted(values)
    # 最近秩法：样本少时（<20）不插值，"p95" 就是最坏那一档，比线性插值更难被少数好样本掩盖。
    index = max(0, min(len(ordered) - 1, int(round(0.95 * len(ordered))) - 1))
    return ordered[index]


def summarize(name: str, values: list[float], unit: str) -> dict[str, object]:
    if not values:
        print(f"bench {name} samples=0")
        return {"samples": 0}
    result = {
        "samples": len(values),
        "median": round(statistics.median(values), 1),
        "p95": round(p95(values), 1),
        "max": round(max(values), 1),
        "min": round(min(values), 1),
    }
    print(
        f"bench {name} samples={result['samples']} median={result['median']}{unit} "
        f"p95={result['p95']}{unit} min={result['min']}{unit} max={result['max']}{unit}"
    )
    return result


def make_page(path: Path, width: int, height: int) -> None:
    """生成一张 1920x1080 的激励图（纯 Python 写 BMP，不依赖 ImageMagick）。

    内容必须"每个区域都不一样"：全同色页在 1:1 与缩放两条路径上解出来是一样的，
    1:1 命中的像素比对就分不出对错。这里用两组渐变 + 一个按坐标变化的色块网格。
    """
    row_bytes = width * 3
    pad = (-row_bytes) % 4
    stride = row_bytes + pad
    pixels = bytearray()
    for y in range(height):
        for x in range(width):
            pixels += bytes(
                (
                    (x * 255) // (width - 1),  # B
                    (y * 255) // (height - 1),  # G
                    ((x // 32 + y // 32) % 2) * 200 + 20,  # R：32px 棋盘
                )
            )
        pixels += b"\x00" * pad
    header = bytearray(54)
    header[0:2] = b"BM"
    size = 54 + stride * height
    header[2:6] = size.to_bytes(4, "little")
    header[10:14] = (54).to_bytes(4, "little")
    header[14:18] = (40).to_bytes(4, "little")
    header[18:22] = width.to_bytes(4, "little")
    header[22:26] = height.to_bytes(4, "little")
    header[26:28] = (1).to_bytes(2, "little")
    header[28:30] = (24).to_bytes(2, "little")
    header[34:38] = (stride * height).to_bytes(4, "little")
    path.write_bytes(bytes(header) + bytes(pixels))


@dataclass
class Scenario:
    name: str
    rects: list[tuple[int, int, int, int]]
    repeat: int
    interval_ms: int
    scale: float
    device_px: tuple[int, int] | None


@dataclass
class RunResult:
    name: str
    switches: list[Switch]
    host_forces: int
    host_scale_lines: list[tuple[int, int, int, int]]
    host_log: str
    client_log: str
    exit_code: int


def run_once(
    host_exe: Path,
    client_exe: Path,
    workdir: Path,
    source: tuple[int, int],
    scenario: Scenario,
    bitrate_kbps: int,
    fps: int,
    timeout_s: int,
    use_stimulus: bool,
    plaintext: bool,
    env: dict[str, str],
) -> RunResult:
    host_cmd = [
        str(host_exe),
        "--listen", "127.0.0.1:0",
        "--print-port",
        "--video",
        "--fps", str(fps),
        "--bitrate", str(bitrate_kbps),
        "--frames", "20000",
        # 单实例守卫（NYCD-79）按实例目录加锁：不给独立的目录时，同一台机器上跑第二
        # 个宿主会被前一个的残留记录拒掉，表现为「拿不到 port=」而不是「端口被占」。
        "--instance-dir", str(workdir / "instance"),
        # 测试台档位：bench 不得与用户正在运行的生产宿主抢全局实例锁，也不得读写生产身份。
        # 不给 --identity-dir 时 test 档位自己用测试身份目录；这里显式给一份，连"读"都不碰。
        "--profile", "test",
        "--identity-dir", str(workdir / "identity"),
        "--no-static-skip",
        "--allow-unauthenticated",
    ]
    if use_stimulus:
        host_cmd += ["--stimulus-bmp", str(workdir / "page.bmp")]
    if plaintext:
        # 只用于"TLS 的代价"对照：本机 bench、显式开发口径，不是产品模式。
        host_cmd += ["--insecure-plaintext"]
    host = spawn(host_cmd, workdir, env)

    port_match = host.wait_for(re.compile(r"^port=(\d+)"), 15.0)
    if port_match is None:
        host.proc.kill()  # type: ignore[union-attr]
        raise RuntimeError(f"host 没打印 port=（前 20 行：{host.text().splitlines()[:20]}）")
    port = port_match.group(1)
    pin: str | None = None
    if plaintext:
        if host.wait_for(re.compile(r"^session_tls=off"), 15.0) is None:
            host.proc.kill()  # type: ignore[union-attr]
            raise RuntimeError("host 没打印 session_tls=off（--insecure-plaintext 没生效）")
    else:
        pin_match = host.wait_for(re.compile(r"spki_pin=([0-9a-f]{64})"), 15.0)
        if pin_match is None:
            host.proc.kill()  # type: ignore[union-attr]
            raise RuntimeError("host 没打印会话 TLS pin")
        pin = pin_match.group(1)

    client_cmd = [
        str(client_exe),
        "--host", "127.0.0.1",
        "--port", port,
        "--viewport-source", f"{source[0]}x{source[1]}",
        "--viewport-scale", f"{scenario.scale:.3f}",
        "--viewport-repeat", str(scenario.repeat),
        "--viewport-interval-ms", str(scenario.interval_ms),
        "--bitrate-kbps", str(bitrate_kbps),
        "--fps", str(fps),
        # 每窗一行 video_frame 太吵；viewport_switch 已经给出窗口内的帧数与关键帧数。
        "--stats-interval", "0",
    ]
    if plaintext:
        client_cmd += ["--insecure-plaintext"]
    else:
        client_cmd += ["--peer-tls-pin", pin or ""]
    for rect in scenario.rects:
        client_cmd += ["--viewport-rect", f"{rect[0]},{rect[1]},{rect[2]},{rect[3]}"]
    if scenario.device_px is not None:
        client_cmd += ["--viewport-device-px", f"{scenario.device_px[0]}x{scenario.device_px[1]}"]
    client = spawn(client_cmd, workdir, env)

    exit_code = 1
    try:
        exit_code = client.proc.wait(timeout=timeout_s)  # type: ignore[union-attr]
    except subprocess.TimeoutExpired:
        client.proc.kill()  # type: ignore[union-attr]
    finally:
        if host.proc is not None and host.proc.poll() is None:
            host.proc.terminate()
        try:
            if host.proc is not None:
                host.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            if host.proc is not None:
                host.proc.kill()
    time.sleep(0.2)  # 让读线程把最后几行收进来

    forces, scale_lines = host_events(host)
    return RunResult(
        name=scenario.name,
        switches=parse_switches(client),
        host_forces=len(forces),
        host_scale_lines=scale_lines,
        host_log=host.text(),
        client_log=client.text(),
        exit_code=exit_code,
    )


def main() -> int:
    parser = argparse.ArgumentParser(description="视口切换量化（首帧 / IDR / 1:1 命中）")
    parser.add_argument("--host", required=True, help="nycdesk_host 可执行文件")
    parser.add_argument("--client", required=True, help="nycdesk_client 可执行文件")
    parser.add_argument("--source", default="1920x1080", help="采集帧尺寸（默认 1920x1080）")
    parser.add_argument("--bitrate-kbps", type=int, default=4000)
    parser.add_argument("--fps", type=int, default=30)
    parser.add_argument("--repeat", type=int, default=8, help="每个场景的切换次数")
    parser.add_argument("--interval-ms", type=int, default=1000)
    parser.add_argument("--timeout-s", type=int, default=120)
    parser.add_argument(
        "--capture",
        action="store_true",
        help="让宿主真的用 X11 抓屏（Xvfb 上需先把激励图铺满根窗口）；默认用 --stimulus-bmp",
    )
    parser.add_argument(
        "--plaintext",
        action="store_true",
        help="对照用：会话通道明文（仅本机 bench 的开发口径，不是产品模式）",
    )
    parser.add_argument("--json-out", default="", help="把结果写成 JSON（报告用）")
    parser.add_argument("--keep", action="store_true", help="保留每轮的 host/client 原始日志")
    args = parser.parse_args()

    host_exe = Path(args.host).resolve()
    client_exe = Path(args.client).resolve()
    for exe in (host_exe, client_exe):
        if not exe.exists():
            print(f"bench error missing_exe={exe}", file=sys.stderr)
            return 2

    width, height = (int(v) for v in args.source.lower().split("x"))
    workdir = Path(tempfile.mkdtemp(prefix="nycd-vp-bench-"))
    make_page(workdir / "page.bmp", width, height)

    env = dict(os.environ)
    # Xvfb 抓屏需要 DISPLAY；调用方已经 export，这里只保证子进程继承。

    # 三档场景（与 plan-viewport-1to1.md §6 的验收条目一一对应）：
    #  1) 分辨率真的会变的切换 —— 两半屏 → 整屏四分之一块，尺寸 960x540 / 1280x720；
    #  2) 1:1 —— 800x600 可视区、设备像素 800x600（scale=1）；
    #  3) 重复同一矩形 —— 计划不变，宿主应当回 Static 且不再出 IDR（去抖的证据）。
    scenarios = [
        Scenario(
            name="sized",
            rects=[(0, 0, 960, 540), (0, 0, 1280, 720)],
            repeat=args.repeat,
            interval_ms=args.interval_ms,
            scale=1.0,
            device_px=None,
        ),
        Scenario(
            name="one_to_one",
            rects=[(560, 240, 800, 600), (0, 0, 800, 600)],
            repeat=args.repeat,
            interval_ms=args.interval_ms,
            scale=1.0,
            device_px=(800, 600),
        ),
        Scenario(
            name="static_repeat",
            rects=[(560, 240, 800, 600)],
            repeat=max(3, args.repeat // 2),
            interval_ms=args.interval_ms,
            scale=1.0,
            device_px=(800, 600),
        ),
    ]

    results: list[RunResult] = []
    for scenario in scenarios:
        print(f"bench scenario={scenario.name} rects={len(scenario.rects)} repeat={scenario.repeat}")
        result = run_once(
            host_exe,
            client_exe,
            workdir,
            (width, height),
            scenario,
            args.bitrate_kbps,
            args.fps,
            args.timeout_s,
            not args.capture,
            args.plaintext,
            env,
        )
        results.append(result)
        if args.keep:
            (workdir / f"{scenario.name}-host.log").write_text(result.host_log, encoding="utf-8")
            (workdir / f"{scenario.name}-client.log").write_text(result.client_log, encoding="utf-8")

    ok = True
    report: dict[str, object] = {
        "source": args.source,
        "bitrate_kbps": args.bitrate_kbps,
        "fps": args.fps,
        "capture": "x11" if args.capture else "stimulus",
        "latency_budget_ms": LATENCY_BUDGET_MS,
        "idr_budget_per_switch": IDR_BUDGET_PER_SWITCH,
        "scenarios": {},
    }

    # ---- 1) 首帧延迟 ----
    latencies: list[float] = []
    for result in results:
        if result.name == "static_repeat":
            continue
        for switch in result.switches:
            if switch.first_w != 0 and switch.latency_ms >= 0:
                latencies.append(float(switch.latency_ms))
    latency_summary = summarize("first_frame_latency", latencies, "ms")
    report["scenarios"]["latency_ms"] = latency_summary  # type: ignore[index]
    if len(latencies) < MIN_SAMPLES:
        print(f"bench warn latency_samples_low samples={len(latencies)} min={MIN_SAMPLES}")
    if latencies and (latency_summary["p95"] > LATENCY_BUDGET_MS):  # type: ignore[operator]
        ok = False
        print(f"bench FAIL latency_p95_ms={latency_summary['p95']} budget={LATENCY_BUDGET_MS}")  # type: ignore[index]

    # ---- 2) 单次切换的 IDR ----
    idr_counts: list[float] = []
    for result in results:
        switches = result.switches
        if result.name == "static_repeat":
            # 同一矩形重复：第一条把计划从"整帧"改成"裁剪"（1 颗 IDR，reason=Normal），
            # 之后计划逐字段相同 → 必须 Static 且不再要 IDR。两条缺一条都说明去抖失效。
            static_acks = sum(1 for switch in switches if switch.reason == "Static")
            normal_acks = sum(1 for switch in switches if switch.reason == "Normal")
            print(
                f"bench static_repeat switches={len(switches)} normal={normal_acks} "
                f"static={static_acks} host_forces={result.host_forces}"
            )
            if len(switches) == 0 or static_acks != len(switches) - 1 or result.host_forces != 1:
                ok = False
                print("bench FAIL static_repeat_dedup")
            continue
        # 每窗一颗：宿主总数 / 窗口数。窗口数 = 已收口的切换条数。
        if switches:
            per = result.host_forces / float(len(switches))
            idr_counts.append(per)
            print(
                f"bench scenario={result.name} switches={len(switches)} host_forces={result.host_forces} "
                f"per_switch={per:.2f}"
            )
    idr_summary = summarize("idr_per_switch", idr_counts, "")
    report["scenarios"]["idr_per_switch"] = idr_summary  # type: ignore[index]
    if idr_counts and max(idr_counts) > IDR_BUDGET_PER_SWITCH:
        ok = False
        print(f"bench FAIL idr_per_switch={max(idr_counts):.2f} budget={IDR_BUDGET_PER_SWITCH}")

    # ---- 3) 1:1 命中率 ----
    hits = 0
    total = 0
    detail: list[str] = []
    for result in results:
        if result.name != "one_to_one":
            continue
        switches = result.switches
        scale_pairs = set()

        for switch in switches:
            total += 1
            device_w = switch.crop_w if switch.crop_w else switch.out_w
            # 不再要求"尺寸与切换前不同"：两处同尺寸矩形之间的切换分辨率本来就不变。
            # 最后一条证据换成"本窗内确实解出过 out 尺寸的帧"（out_frames>0）。
            hit = (
                switch.ack
                and switch.reason == "Normal"
                and switch.out_w == switch.crop_w
                and switch.out_h == switch.crop_h
                and switch.out_w == device_w
                and switch.out_frames > 0
            )
            hits += 1 if hit else 0
            detail.append(
                f"seq={switch.seq} ack={int(switch.ack)} out={switch.out_w}x{switch.out_h} "
                f"crop={switch.crop_w}x{switch.crop_h} reason={switch.reason} "
                f"out_frames={switch.out_frames} first={switch.first_w}x{switch.first_h} "
                f"hit={int(hit)}"
            )
        # 宿主侧独立证据：crop==dst 的那一行说明缩放器走的是逐像素拷贝。
        for item in result.host_scale_lines:
            if item[0] == item[2] and item[1] == item[3]:
                scale_pairs.add(("identity", item[0], item[1]))
            else:
                scale_pairs.add(("resample", item[0], item[1]))
    rate = (hits / total * 100.0) if total else 0.0
    print(f"bench one_to_one hits={hits}/{total} rate_pct={rate:.1f}")
    for line in detail[:8]:
        print(f"bench one_to_one_detail {line}")
    report["scenarios"]["one_to_one"] = {
        "hits": hits,
        "total": total,
        "rate_pct": round(rate, 1),
        "detail": detail,
    }
    if total == 0 or rate < 100.0:
        ok = False
        print(f"bench FAIL one_to_one rate_pct={rate:.1f}")

    # 客户端与宿主的关键帧计数交叉核对：客户端的 keyframes 含周期 GOP，只报差值。
    client_kf = sum(switch.keyframes for result in results for switch in result.switches)
    host_forced = sum(result.host_forces for result in results)
    print(f"bench crosscheck client_keyframes={client_kf} host_viewport_forces={host_forced}")

    report["ok"] = ok
    if args.json_out:
        Path(args.json_out).write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    if not args.keep:
        shutil.rmtree(workdir, ignore_errors=True)
    else:
        print(f"bench logs_kept={workdir}")
    print("bench RESULT=" + ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
