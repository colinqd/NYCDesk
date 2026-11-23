#!/usr/bin/env python3
"""G-CAD-0 截图保真度比较器：纯标准库，不依赖 PIL / numpy / opencv。

> BLOCKED（执行侧）：真正的验收要「工作站上 SolidWorks 真实画面」的截图，
> 本机没有 GPU / WGC / SolidWorks，所以本脚本在本机只能跑 `--selftest`（合成图自测算法）。
> 脚本本身**不 BLOCKED**——它是 Stage C 里唯一能在本机产出真实数字的验证工具之一。

用途：把「远程侧看到的画面」（shot）与「本机截屏」（ref）做对比，给出三个客观指标：

1. **非黑像素比**：luma > `--luma-black`（默认 16，与 `native/common/src/black_frame.cpp`
   的阈值一致）的像素占比。黑屏事故的直接证据：远程侧非黑比接近 0 而本机侧正常。
2. **均值 / 标准差**：判断「整屏纯色」「整屏被压成近黑」这类退化。
3. **SSIM**：8×8 窗口的结构相似度均值（Wang et al. 2004），常数 C1=(0.01·L)²、C2=(0.03·L)²，L=255。
   逐窗口算，最后取均值与最小值（最小值能抓到「局部黑块」，均值会被大面积正常区域稀释）。

为什么自己写 BMP 解析器：任务书要求「纯 stdlib、无 PIL」。BMP 是唯一不需要额外库、又能被
Windows 截图工具/SolidWorks 导出直接产出的无损格式；PNG 需要 zlib 之外的解码器（stdlib 有 zlib
但要自己处理 filter，工作量与收益不成比例，且 PNG 是有损流程里没必要的一环）。

支持的 BMP 子集（够用即可，超出范围直接报错而不是猜）：
  * BITMAPINFOHEADER（40 字节头）；
  * 24bpp / 32bpp，BI_RGB（不压缩）；
  * 负 height（top-down）与正 height（bottom-up）两种行序；
  * 行 4 字节对齐填充。

用法：
    # 自测算法（本机可跑，Stage C 验收命令之一）
    python tests/hil/gcad0/ssim_compare.py --selftest

    # 真实比较（工作站上跑）
    python tests/hil/gcad0/ssim_compare.py --ref local.bmp --shot remote.bmp --json

退出码：0 = 达到阈值（PASS）；1 = 未达阈值（FAIL）；2 = 输入/参数错误。
"""

from __future__ import annotations

import argparse
import json
import math
import struct
import sys
import tempfile
from pathlib import Path

# ---------------------------------------------------------------------------
# 常量（与 native/common 的黑帧判定保持同一口径，避免「两套阈值」）
# ---------------------------------------------------------------------------

LUMA_BLACK_DEFAULT = 16  # 与 BlackFrameConfig::luma_black 一致
NON_BLACK_MIN_DEFAULT = 0.05  # 远程画面至少 5% 非黑才算「有内容」
SSIM_MIN_DEFAULT = 0.90  # 结构相似度下限（1080p30 可读即可，不追求像素级一致）
SSIM_WINDOW = 8
L_DYNAMIC = 255.0
C1 = (0.01 * L_DYNAMIC) ** 2
C2 = (0.03 * L_DYNAMIC) ** 2

BMP_FILE_HEADER_SIZE = 14
BMP_INFO_HEADER_SIZE = 40


class BmpError(ValueError):
    """BMP 解析失败（格式不受支持 / 文件损坏 / 尺寸非法）。"""


def luma(r: int, g: int, b: int) -> int:
    """整数亮度近似（与 native/common/src/black_frame.cpp 的 LumaFromRgb 同式）。"""
    return (77 * r + 150 * g + 29 * b) >> 8


def read_bmp(path: Path) -> tuple[int, int, list[int]]:
    """读取 24/32bpp 未压缩 BMP，返回 (width, height, luma 列表)。

    luma 按「从左到右、从上到下」的行主序排列，与 BMP 内部的 bottom-up 存储解耦，
    这样后续窗口计算不用关心行序。
    """
    raw = path.read_bytes()
    if len(raw) < BMP_FILE_HEADER_SIZE + BMP_INFO_HEADER_SIZE:
        raise BmpError(f"{path}: 文件太小，不是合法 BMP（{len(raw)} 字节）")
    if raw[:2] != b"BM":
        raise BmpError(f"{path}: 缺少 BM 魔数（可能不是 BMP）")

    pixel_offset = struct.unpack_from("<I", raw, 10)[0]
    info_size = struct.unpack_from("<I", raw, 14)[0]
    if info_size < BMP_INFO_HEADER_SIZE:
        raise BmpError(f"{path}: 只支持 BITMAPINFOHEADER（40 字节），实际 {info_size}")

    width, raw_height = struct.unpack_from("<ii", raw, 18)
    planes, bit_count = struct.unpack_from("<HH", raw, 26)
    compression = struct.unpack_from("<I", raw, 30)[0]

    if planes != 1:
        raise BmpError(f"{path}: planes 必须为 1，实际 {planes}")
    if bit_count not in (24, 32):
        raise BmpError(f"{path}: 只支持 24/32 位，实际 {bit_count} 位")
    if compression != 0:
        raise BmpError(f"{path}: 只支持 BI_RGB（不压缩），实际 compression={compression}")
    if width <= 0 or raw_height == 0:
        raise BmpError(f"{path}: 尺寸非法 {width}x{raw_height}")

    height = abs(raw_height)
    top_down = raw_height < 0
    bytes_per_pixel = bit_count // 8
    row_stride = ((width * bytes_per_pixel + 3) // 4) * 4
    needed = pixel_offset + row_stride * height
    if len(raw) < needed:
        raise BmpError(f"{path}: 像素数据不足（需要 {needed} 字节，实际 {len(raw)}）")

    pixels: list[int] = [0] * (width * height)
    for row in range(height):
        # BMP 默认 bottom-up：文件里的第 0 行是图像最下面一行。
        target_row = row if top_down else height - 1 - row
        base = pixel_offset + row * row_stride
        out = target_row * width
        for col in range(width):
            offset = base + col * bytes_per_pixel
            b = raw[offset]
            g = raw[offset + 1]
            r = raw[offset + 2]
            pixels[out + col] = luma(r, g, b)
    return width, height, pixels


def write_bmp(path: Path, width: int, height: int, pixel_rgb: list[tuple[int, int, int]]) -> None:
    """写 24bpp bottom-up BMP（只给自测造合成图用，不是产品代码路径）。"""
    row_stride = ((width * 3 + 3) // 4) * 4
    pixel_bytes = bytearray(row_stride * height)
    for y in range(height):
        file_row = height - 1 - y  # bottom-up
        base = file_row * row_stride
        for x in range(width):
            r, g, b = pixel_rgb[y * width + x]
            offset = base + x * 3
            pixel_bytes[offset] = b
            pixel_bytes[offset + 1] = g
            pixel_bytes[offset + 2] = r
    offset = BMP_FILE_HEADER_SIZE + BMP_INFO_HEADER_SIZE
    header = bytearray()
    header += b"BM"
    header += struct.pack("<IHHI", offset + len(pixel_bytes), 0, 0, offset)
    header += struct.pack("<IiiHHIIiiII", BMP_INFO_HEADER_SIZE, width, height, 1, 24, 0, len(pixel_bytes), 2835, 2835, 0, 0)
    path.write_bytes(bytes(header) + bytes(pixel_bytes))


def non_black_ratio(pixels: list[int], threshold: int) -> float:
    """非黑像素占比（luma > threshold）。"""
    if not pixels:
        return 0.0
    count = sum(1 for value in pixels if value > threshold)
    return count / len(pixels)


def mean_std(pixels: list[int]) -> tuple[float, float]:
    """均值与总体标准差（不是样本标准差：这里就是整幅图的总体）。"""
    if not pixels:
        return 0.0, 0.0
    total = sum(pixels)
    mean = total / len(pixels)
    variance = sum((value - mean) ** 2 for value in pixels) / len(pixels)
    return mean, math.sqrt(variance)


def _window_stats(values: list[int]) -> tuple[float, float]:
    """一个窗口的均值与总体方差。"""
    mean = sum(values) / len(values)
    variance = sum((value - mean) ** 2 for value in values) / len(values)
    return mean, variance


def _window_covariance(left: list[int], right: list[int], mean_a: float, mean_b: float) -> float:
    """一个窗口的协方差（总体口径，与方差一致）。"""
    total = 0.0
    for index in range(len(left)):
        total += (left[index] - mean_a) * (right[index] - mean_b)
    return total / len(left)


def ssim(ref: list[int], shot: list[int], width: int, height: int, window: int = SSIM_WINDOW) -> tuple[float, float]:
    """8×8 窗口 SSIM，返回 (均值, 最小值)。

    窗口按 `window` 步进；最后一个窗口对齐到边界（`min(start+window, size)`），
    保证每个像素至少被一个窗口覆盖，不会因为尺寸不是 8 的整数倍而漏掉右边/下边的黑块。
    """
    if len(ref) != len(shot):
        raise BmpError(f"像素数量不一致：{len(ref)} != {len(shot)}")
    if width <= 0 or height <= 0:
        raise BmpError(f"尺寸非法：{width}x{height}")

    scores: list[float] = []
    for top in range(0, height, window):
        bottom = min(top + window, height)
        for left in range(0, width, window):
            right = min(left + window, width)
            block_a: list[int] = []
            block_b: list[int] = []
            for y in range(top, bottom):
                row = y * width
                block_a.extend(ref[row + left : row + right])
                block_b.extend(shot[row + left : row + right])
            mean_a, var_a = _window_stats(block_a)
            mean_b, var_b = _window_stats(block_b)
            cov = _window_covariance(block_a, block_b, mean_a, mean_b)
            numerator = (2 * mean_a * mean_b + C1) * (2 * cov + C2)
            denominator = (mean_a * mean_a + mean_b * mean_b + C1) * (var_a + var_b + C2)
            scores.append(numerator / denominator if denominator else 1.0)

    if not scores:
        return 0.0, 0.0
    return sum(scores) / len(scores), min(scores)


def compare(ref_path: Path, shot_path: Path, luma_black: int) -> dict:
    """比较两张 BMP，返回指标字典（不打印、不判定，便于测试复用）。"""
    ref_w, ref_h, ref_px = read_bmp(ref_path)
    shot_w, shot_h, shot_px = read_bmp(shot_path)
    if (ref_w, ref_h) != (shot_w, shot_h):
        raise BmpError(f"尺寸不一致：ref {ref_w}x{ref_h} vs shot {shot_w}x{shot_h}（必须同分辨率才能比 SSIM）")

    ref_mean, ref_std = mean_std(ref_px)
    shot_mean, shot_std = mean_std(shot_px)
    ssim_mean, ssim_min = ssim(ref_px, shot_px, ref_w, ref_h)
    return {
        "ref": str(ref_path),
        "shot": str(shot_path),
        "width": ref_w,
        "height": ref_h,
        "luma_black": luma_black,
        "ref_non_black_ratio": round(non_black_ratio(ref_px, luma_black), 6),
        "shot_non_black_ratio": round(non_black_ratio(shot_px, luma_black), 6),
        "ref_mean": round(ref_mean, 3),
        "ref_std": round(ref_std, 3),
        "shot_mean": round(shot_mean, 3),
        "shot_std": round(shot_std, 3),
        "ssim_mean": round(ssim_mean, 6),
        "ssim_min": round(ssim_min, 6),
    }


def verdict(report: dict, non_black_min: float, ssim_min: float) -> tuple[bool, list[str]]:
    """按阈值判定，返回 (是否通过, 原因列表)。"""
    reasons: list[str] = []
    shot_ratio = report["shot_non_black_ratio"]
    ref_ratio = report["ref_non_black_ratio"]
    if ref_ratio < non_black_min:
        reasons.append(f"本机截图自身非黑比 {ref_ratio:.4f} < {non_black_min:.4f}：参考图无效（可能本机就是黑屏）")
    if shot_ratio < non_black_min:
        reasons.append(f"远程画面非黑比 {shot_ratio:.4f} < {non_black_min:.4f}：疑似黑屏/空画面")
    if report["ssim_mean"] < ssim_min:
        reasons.append(f"SSIM 均值 {report['ssim_mean']:.4f} < {ssim_min:.4f}")
    if report["ssim_min"] < ssim_min / 2:
        reasons.append(f"SSIM 最小值 {report['ssim_min']:.4f} < {ssim_min / 2:.4f}：存在局部严重失真（黑块/花屏）")
    return (not reasons), reasons


# ---------------------------------------------------------------------------
# 自测：用合成 BMP 验证算法本身（不依赖任何外部素材）
# ---------------------------------------------------------------------------

def _make_solid(width: int, height: int, value: int) -> list[tuple[int, int, int]]:
    return [(value, value, value)] * (width * height)


def _make_noise(width: int, height: int, seed: int) -> list[tuple[int, int, int]]:
    """确定性 LCG 噪点（不用 random 模块，避免版本差异导致自测结果漂移）。"""
    state = seed & 0xFFFFFFFF
    out: list[tuple[int, int, int]] = []
    for _ in range(width * height):
        state = (1103515245 * state + 12345) & 0x7FFFFFFF
        r = (state >> 16) & 0xFF
        state = (1103515245 * state + 12345) & 0x7FFFFFFF
        g = (state >> 16) & 0xFF
        state = (1103515245 * state + 12345) & 0x7FFFFFFF
        b = (state >> 16) & 0xFF
        out.append((r, g, b))
    return out


def _make_gradient(width: int, height: int) -> list[tuple[int, int, int]]:
    out: list[tuple[int, int, int]] = []
    for y in range(height):
        for x in range(width):
            value = (x * 255) // max(width - 1, 1)
            out.append((value, value, value))
    return out


def _make_black_patch(width: int, height: int) -> list[tuple[int, int, int]]:
    """白底 + 右下角 16×16 纯黑块：用来验证 ssim_min 能抓到局部黑块。"""
    out = _make_solid(width, height, 255)
    for y in range(height - 16, height):
        for x in range(width - 16, width):
            out[y * width + x] = (0, 0, 0)
    return out


def selftest() -> int:
    """合成图自测。返回退出码（0 = 全部通过）。"""
    width, height = 64, 48
    checks: list[tuple[str, bool, str]] = []

    def check(name: str, condition: bool, detail: str) -> None:
        checks.append((name, condition, detail))

    with tempfile.TemporaryDirectory(prefix="ssim-selftest-") as tmp:
        tmpdir = Path(tmp)
        paths = {
            "black": tmpdir / "black.bmp",
            "white": tmpdir / "white.bmp",
            "noise_a": tmpdir / "noise_a.bmp",
            "noise_b": tmpdir / "noise_b.bmp",
            "gradient": tmpdir / "gradient.bmp",
            "patch": tmpdir / "patch.bmp",
            "small": tmpdir / "small.bmp",
            "not_bmp": tmpdir / "not_bmp.bmp",
        }
        write_bmp(paths["black"], width, height, _make_solid(width, height, 0))
        write_bmp(paths["white"], width, height, _make_solid(width, height, 255))
        write_bmp(paths["noise_a"], width, height, _make_noise(width, height, 1))
        write_bmp(paths["noise_b"], width, height, _make_noise(width, height, 2))
        write_bmp(paths["gradient"], width, height, _make_gradient(width, height))
        write_bmp(paths["patch"], width, height, _make_black_patch(width, height))
        write_bmp(paths["small"], 8, 8, _make_solid(8, 8, 128))
        paths["not_bmp"].write_bytes(b"NOT A BMP FILE, JUST TEXT" * 4)

        # 1) 解析器往返：写进去的纯色要原样读出来（含 bottom-up 行序）
        w, h, px = read_bmp(paths["white"])
        check(
            "bmp_roundtrip",
            (w, h) == (width, height) and len(px) == width * height and all(value == 255 for value in px),
            f"{w}x{h} pixels={len(px)} 全 255",
        )

        # 2) 全黑自比：SSIM=1，但非黑比=0 —— 「黑屏」靠非黑比抓，不是靠 SSIM
        black_report = compare(paths["black"], paths["black"], LUMA_BLACK_DEFAULT)
        check(
            "black_self_ssim_is_1",
            abs(black_report["ssim_mean"] - 1.0) < 1e-6,
            f"ssim_mean={black_report['ssim_mean']}",
        )
        check(
            "black_non_black_ratio_is_0",
            black_report["shot_non_black_ratio"] == 0.0,
            f"ratio={black_report['shot_non_black_ratio']}",
        )
        # 2b) 全黑 vs 全黑 的判据必须是「非黑比过低」→ FAIL（不能因为 SSIM=1 而放行）
        black_ok, black_reasons = verdict(black_report, NON_BLACK_MIN_DEFAULT, SSIM_MIN_DEFAULT)
        check("black_screen_is_rejected", (not black_ok) and any("非黑比" in item for item in black_reasons), f"{black_reasons}")

        # 3) 全白：非黑比=1，SSIM=1
        white_report = compare(paths["white"], paths["white"], LUMA_BLACK_DEFAULT)
        check(
            "white_is_fully_non_black",
            white_report["shot_non_black_ratio"] == 1.0 and abs(white_report["ssim_mean"] - 1.0) < 1e-6,
            f"ratio={white_report['shot_non_black_ratio']} ssim={white_report['ssim_mean']}",
        )
        white_ok, white_reasons = verdict(white_report, NON_BLACK_MIN_DEFAULT, SSIM_MIN_DEFAULT)
        check("white_screen_passes", white_ok, f"reasons={white_reasons}")

        # 4) 黑 vs 白：SSIM 必须塌到接近 0（结构完全不相似）
        cross = compare(paths["black"], paths["white"], LUMA_BLACK_DEFAULT)
        check("black_vs_white_ssim_near_0", cross["ssim_mean"] < 0.01, f"ssim_mean={cross['ssim_mean']}")

        # 5) 不同种子噪点：SSIM 落在 (0.01, 0.99) —— 「中间值」，证明不是恒等/恒 0 的假实现
        noise = compare(paths["noise_a"], paths["noise_b"], LUMA_BLACK_DEFAULT)
        check(
            "noise_ssim_is_between",
            0.01 < noise["ssim_mean"] < 0.99,
            f"ssim_mean={noise['ssim_mean']}（应严格介于 0.01 与 0.99 之间）",
        )

        # 6) 同种子噪点：必须接近 1（同图自比），否则说明实现引入了随机性
        noise_same = compare(paths["noise_a"], paths["noise_a"], LUMA_BLACK_DEFAULT)
        check("noise_self_ssim_is_1", abs(noise_same["ssim_mean"] - 1.0) < 1e-6, f"ssim_mean={noise_same['ssim_mean']}")

        # 7) 局部黑块：均值仍高，但 ssim_min 必须明显更低 —— 这是「局部黑块」的检出能力
        patch = compare(paths["white"], paths["patch"], LUMA_BLACK_DEFAULT)
        check(
            "local_black_patch_lowers_min",
            patch["ssim_min"] < patch["ssim_mean"] - 0.1,
            f"mean={patch['ssim_mean']} min={patch['ssim_min']}",
        )

        # 8) 渐变与自身的 SSIM=1，且非黑比随阈值变化
        grad = compare(paths["gradient"], paths["gradient"], LUMA_BLACK_DEFAULT)
        check("gradient_self_ssim_is_1", abs(grad["ssim_mean"] - 1.0) < 1e-6, f"ssim_mean={grad['ssim_mean']}")
        # 渐变图（0..255 线性）在低阈值下几乎全过线，把阈值提到 128 才约一半：证明阈值参数真的生效
        grad_mid = compare(paths["gradient"], paths["gradient"], 128)
        check(
            "gradient_non_black_tracks_threshold",
            0.90 < grad["shot_non_black_ratio"] <= 1.0 and 0.45 < grad_mid["shot_non_black_ratio"] < 0.55,
            f"阈值16={grad['shot_non_black_ratio']:.4f} 阈值128={grad_mid['shot_non_black_ratio']:.4f}",
        )

        # 9) 尺寸不一致必须报错（而不是静默裁剪或崩栈）
        mismatch_raised = False
        mismatch_message = ""
        try:
            compare(paths["white"], paths["small"], LUMA_BLACK_DEFAULT)
        except BmpError as error:
            mismatch_raised = True
            mismatch_message = str(error)
        check("size_mismatch_raises", mismatch_raised and "尺寸不一致" in mismatch_message, mismatch_message)

        # 10) 非 BMP 必须报错
        not_bmp_raised = False
        not_bmp_message = ""
        try:
            read_bmp(paths["not_bmp"])
        except BmpError as error:
            not_bmp_raised = True
            not_bmp_message = str(error)
        check("non_bmp_raises", not_bmp_raised, not_bmp_message)

        # 11) 8×8 极小图（窗口恰好一张）也要能算，不能除零
        tiny = compare(paths["small"], paths["small"], LUMA_BLACK_DEFAULT)
        check("tiny_image_ssim_is_1", abs(tiny["ssim_mean"] - 1.0) < 1e-6, f"ssim_mean={tiny['ssim_mean']}")

    failures = [item for item in checks if not item[1]]
    for name, ok, detail in checks:
        print(f"[{'ok' if ok else 'FAIL'}] {name}: {detail}")
    print()
    print(f"ssim_compare selftest: {len(checks) - len(failures)}/{len(checks)} 通过 -> {'OK' if not failures else 'FAIL'}")
    return 0 if not failures else 1


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        prog="ssim_compare.py",
        description="G-CAD-0 截图保真度比较（纯 stdlib，32 位 BMP）",
    )
    parser.add_argument("--ref", help="本机截屏（参考图，BMP）")
    parser.add_argument("--shot", help="远程侧画面（被测图，BMP）")
    parser.add_argument("--luma-black", type=int, default=LUMA_BLACK_DEFAULT, help=f"黑判定阈值（默认 {LUMA_BLACK_DEFAULT}）")
    parser.add_argument("--min-non-black", type=float, default=NON_BLACK_MIN_DEFAULT, help="远程非黑比下限")
    parser.add_argument("--min-ssim", type=float, default=SSIM_MIN_DEFAULT, help="SSIM 均值下限")
    parser.add_argument("--json", action="store_true", help="输出 JSON（机读）")
    parser.add_argument("--selftest", action="store_true", help="用合成 BMP 自测算法（本机可跑）")
    args = parser.parse_args(argv)

    if args.selftest:
        return selftest()
    if not args.ref or not args.shot:
        print("错误：需要 --ref 与 --shot（或使用 --selftest）", file=sys.stderr)
        return 2

    try:
        report = compare(Path(args.ref), Path(args.shot), args.luma_black)
    except (BmpError, OSError) as error:
        print(f"错误：{error}", file=sys.stderr)
        return 2

    passed, reasons = verdict(report, args.min_non_black, args.min_ssim)
    payload = {**report, "status": "pass" if passed else "fail", "reasons": reasons}
    if args.json:
        print(json.dumps(payload, ensure_ascii=False))
    else:
        print(f"尺寸：{report['width']}x{report['height']}  黑阈值：{report['luma_black']}")
        print(f"本机：非黑比 {report['ref_non_black_ratio']:.4f}  均值 {report['ref_mean']:.2f}  标准差 {report['ref_std']:.2f}")
        print(f"远程：非黑比 {report['shot_non_black_ratio']:.4f}  均值 {report['shot_mean']:.2f}  标准差 {report['shot_std']:.2f}")
        print(f"SSIM：均值 {report['ssim_mean']:.4f}  最小 {report['ssim_min']:.4f}")
        print(f"判定：{'PASS' if passed else 'FAIL'}")
        for reason in reasons:
            print(f"  - {reason}")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
