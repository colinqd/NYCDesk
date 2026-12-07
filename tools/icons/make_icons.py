"""三端图标生成器（NYCD-173）：源图 → Android 主控/服务器 mipmap、Windows exe、托盘两态。

源图是 ycdesk 的图标（github.com/colinqd/ycdesk，MIT，Copyright (c) 2024 YCDesk），
仓库内副本见 `tools/icons/source/ycdesk-icon.png`，出处与许可写在
`apps/desktop_ui/assets/icons/README.md`。

为什么不是一个「缩放到各尺寸」的脚本：源图是**白色圆角底板 + 淡蓝 YC 字形**，
底板本身就是背景。白色底放在白色启动器上、浅色任务栏上都会连轮廓一起消失，
所以这里把**底板换成 UI 主题的深色**、只保留字形；字形颜色取自 UiPalette ——
底板与字形的对比度因此和界面里的文字同一口径，而不是靠肉眼调出来的。

颜色全部从 `apps/android/app/src/main/java/com/nycdesk/app/view/UiPalette.kt` 现读，
读不到或常量改名就报错退出：图标颜色和界面主题漂开之后，只有用户在桌面上才看得出来。

用法（仓库根执行，一条命令重建全部产物）：

    python tools/icons/make_icons.py            # 重建
    python tools/icons/make_icons.py --check    # 只校验磁盘产物与源图是否一致
    python tools/icons/make_icons.py --preview reports/assets/NYCD-173-icon-preview.png

`--check` 比的是**像素**不是字节：不同 Pillow 版本的 zlib 输出不同，比字节会在别人机器上
误报「不一致」，而误报几次之后这条断言就没人信了。
"""

from __future__ import annotations

import argparse
import io
import re
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFont

REPO_ROOT = Path(__file__).resolve().parents[2]
SOURCE_PNG = REPO_ROOT / "tools/icons/source/ycdesk-icon.png"
UI_PALETTE = REPO_ROOT / "apps/android/app/src/main/java/com/nycdesk/app/view/UiPalette.kt"

ANDROID_RES = {
    "主控": REPO_ROOT / "apps/android/app/src/main/res",
    "服务器": REPO_ROOT / "apps/android_server/app/src/main/res",
}
DESKTOP_APP_ICON = REPO_ROOT / "apps/desktop_ui/windows/runner/resources/app_icon.ico"
DESKTOP_TRAY_IDLE = REPO_ROOT / "apps/desktop_ui/assets/tray/tray_idle.ico"
DESKTOP_TRAY_CONTROLLED = REPO_ROOT / "apps/desktop_ui/assets/tray/tray_controlled.ico"
PREVIEW_DEFAULT = REPO_ROOT / "reports/assets/NYCD-173-icon-preview.png"

# 密度 → 传统图标边长（48dp）/ adaptive 前景边长（108dp）
DENSITIES = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}
FOREGROUND_DP = 108

EXE_ICON_SIZES = (16, 24, 32, 48, 64, 128, 256)
# 托盘尺寸覆盖 Windows 缩放比例：100%→16、125%→20、150%→24、200%→32、250%→40、300%→48。
TRAY_ICON_SIZES = (16, 20, 24, 32, 40, 48)

SS = 8  # 底板超采样倍数：8 倍下采样后圆角在 16px 上也干净

# 警示底上的字形用纯白：UiPalette 最亮的一档 INK(#E6EDF3) 压在 DANGER(#F85149) 上只有 2.8:1，
# 而「被控中」是这套图标里最需要一眼看见的状态。
ALERT_MARK = (0xFF, 0xFF, 0xFF)

# 源图字形实心色与白色底板之差（(95,186,253) 一档约 158）不写死：取源图自身的 95 分位，
# 换源图时不会静默变成半透明。
GLYPH_DELTA_PERCENTILE = 95


def ui_palette() -> dict[str, tuple[int, int, int]]:
    """从 UiPalette.kt 读 ARGB 常量。找不到就停 —— 静默用备用色等于让图标和界面分家。"""
    text = UI_PALETTE.read_text(encoding="utf-8")
    found: dict[str, tuple[int, int, int]] = {}
    for name in ("SINK", "SURFACE_SOLID", "ACCENT", "INK_MUTED", "DANGER"):
        match = re.search(rf"const val {name}_ARGB: Int = 0x([0-9A-Fa-f]{{8}})", text)
        if match is None:
            raise SystemExit(f"UiPalette.kt 里没有 {name}_ARGB —— 图标配色与界面主题的对应关系断了")
        value = int(match.group(1), 16)
        found[name] = ((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF)
    return found


def glyph_mask() -> Image.Image:
    """把 YC 字形从白色底板里分离成 alpha 蒙版（白底 → 0，实心笔画 → 255）。

    判据是蓝减红：白底两通道相等，字形是 (95,186,253) 一档的淡蓝，差值约 158，
    而两者亮度只差 20% —— 用亮度分离会把笔画和底板的抗锯齿一起糊掉。
    """
    source = Image.open(SOURCE_PNG).convert("RGBA")
    red, _, blue, alpha = source.split()
    delta = ImageChops.subtract(blue, red)
    histogram = delta.histogram()
    peak = max(value for value in range(1, 256) if histogram[value])
    if peak == 0:
        raise SystemExit(f"{SOURCE_PNG} 里找不到蓝色字形：源图被换成了单色版本？")
    # 底板不是纯中性白（边缘带一点淡蓝阴影，蓝减红约 12），不切掉会在字形周围留一圈鬼影。
    # 切在峰值的 1/4：实测底板 ≤12、字形 158，两者差一个数量级，取哪一档都落在空档里。
    floor = max(1, peak // 4)
    reference = max(range(floor, 256), key=lambda value: histogram[value])
    coverage = delta.point(
        lambda v: 0 if v < floor else min(255, round((v - floor) * 255 / (reference - floor)))
    )
    mask = ImageChops.multiply(coverage, alpha)
    box = mask.getbbox()
    if box is None:
        raise SystemExit(f"{SOURCE_PNG} 的字形蒙版是空的")
    return mask.crop(box)


def plate(size: int, color: tuple[int, int, int], *, inset: float, radius: float, shape: str) -> Image.Image:
    """圆角方形（或圆形）底板，超采样后下采样得到干净的边。"""
    canvas = size * SS
    alpha = Image.new("L", (canvas, canvas), 0)
    draw = ImageDraw.Draw(alpha)
    pad = inset * canvas
    box = (pad, pad, canvas - pad - 1, canvas - pad - 1)
    if shape == "circle":
        draw.ellipse(box, fill=255)
    else:
        draw.rounded_rectangle(box, radius=radius * (canvas - 2 * pad), fill=255)
    alpha = alpha.resize((size, size), Image.LANCZOS)
    tile = Image.new("RGBA", (size, size), color + (0,))
    tile.putalpha(alpha)
    return tile


def stamp(size: int, color: tuple[int, int, int], mask: Image.Image, fraction: float) -> Image.Image:
    """把字形按画布比例缩放后居中叠到透明画布上。"""
    edge = max(1, round(size * fraction))
    glyph = Image.new("RGBA", (edge, edge), color + (0,))
    glyph.putalpha(mask.resize((edge, edge), Image.LANCZOS))
    canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    canvas.alpha_composite(glyph, ((size - edge) // 2, (size - edge) // 2))
    return canvas


def optical_fraction(size: int, *, tray: bool) -> float:
    """字形占比。源图是 56%，但 16~32px 下 56% 的笔画只剩 1.5px，糊成一片；
    小尺寸放大一点是图标行业的常规做法（optical sizing），不是随手改比例。"""
    if tray:
        return 0.68 if size <= 20 else (0.64 if size <= 24 else 0.62)
    if size <= 20:
        return 0.70
    if size <= 24:
        return 0.66
    if size <= 32:
        return 0.62
    if size <= 72:
        return 0.58
    return 0.56


def app_icon(size: int, palette: dict[str, tuple[int, int, int]], mask: Image.Image, *, round_shape: bool = False) -> Image.Image:
    """启动器 / exe 图标：深色底板 + 强调色字形。"""
    if round_shape:
        tile = plate(size, palette["SINK"], inset=0.0, radius=0.0, shape="circle")
        fraction = optical_fraction(size, tray=False) * 0.94
    else:
        tile = plate(size, palette["SINK"], inset=0.02, radius=0.20, shape="square")
        fraction = optical_fraction(size, tray=False)
    tile.alpha_composite(stamp(size, palette["ACCENT"], mask, fraction))
    return tile


def adaptive_foreground(size: int, palette: dict[str, tuple[int, int, int]], mask: Image.Image) -> Image.Image:
    """adaptive 前景：只有字形，底板由 <background> 提供。

    占比 46% 而不是 66%：字形四角就是 Y 的两个臂端，方框对角线是边长的 1.41 倍。
    66% 的方框对角线半径 0.66*108/2*1.41 = 50.4dp，远超 66dp 安全区半径 33dp；
    圆形遮罩（可见直径 72dp，半径 36dp）下两个臂端会被削平。46% 时对角线半径 35.1dp，
    落在 36dp 之内，任何遮罩都不切。宁可小一点，也不要在圆形遮罩上看到断臂。
    """
    return stamp(size, palette["ACCENT"], mask, 0.46)


def tray_icon(size: int, plate_color: tuple[int, int, int], mark_color: tuple[int, int, int], mask: Image.Image) -> Image.Image:
    """托盘：整块底板的颜色就是状态色，缩到 16px 也一眼分得出「灰 / 红」。"""
    tile = plate(size, plate_color, inset=0.06, radius=0.26, shape="square")
    tile.alpha_composite(stamp(size, mark_color, mask, optical_fraction(size, tray=True)))
    return tile


def ico_bytes(frames: list[Image.Image]) -> bytes:
    """多尺寸 ICO。每帧都由生成器原生渲染后传进来，不做「拿最大图缩一遍」——
    16px 从 256px 缩下来的结果和原生 16px 差一个档次（预览图里能直接看出来）。"""
    ordered = sorted(frames, key=lambda im: im.size[0])
    largest = ordered[-1]
    buffer = io.BytesIO()
    largest.save(
        buffer,
        format="ICO",
        sizes=[im.size for im in ordered],
        append_images=[im for im in ordered if im is not largest],
    )
    return buffer.getvalue()


def png_bytes(image: Image.Image) -> bytes:
    buffer = io.BytesIO()
    image.save(buffer, format="PNG", optimize=True)
    return buffer.getvalue()


def adaptive_xml() -> bytes:
    return (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        "<!-- 由 tools/icons/make_icons.py 生成，不要手改。\n"
        "     底板是 UiPalette.SINK（与画面底色同一档）：源图的白色底板放到浅色启动器主题里，\n"
        "     会连轮廓一起消失。 -->\n"
        '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
        '    <background android:drawable="@color/ic_launcher_background"/>\n'
        '    <foreground android:drawable="@mipmap/ic_launcher_foreground"/>\n'
        "</adaptive-icon>\n"
    ).encode("utf-8")


def colors_xml(palette: dict[str, tuple[int, int, int]]) -> bytes:
    red, green, blue = palette["SINK"]
    return (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        "<!-- 由 tools/icons/make_icons.py 生成，不要手改（颜色取自 UiPalette.SINK）。 -->\n"
        "<resources>\n"
        f'    <color name="ic_launcher_background">#{red:02X}{green:02X}{blue:02X}</color>\n'
        "</resources>\n"
    ).encode("utf-8")


def build(palette: dict[str, tuple[int, int, int]], mask: Image.Image) -> dict[Path, bytes]:
    """算出全部产物（路径 → 字节）。不落盘，`--check` 与重建走同一条路。"""
    artifacts: dict[Path, bytes] = {}

    for res in ANDROID_RES.values():
        for density, edge in DENSITIES.items():
            folder = res / f"mipmap-{density}"
            artifacts[folder / "ic_launcher.png"] = png_bytes(app_icon(edge, palette, mask))
            artifacts[folder / "ic_launcher_round.png"] = png_bytes(app_icon(edge, palette, mask, round_shape=True))
            artifacts[folder / "ic_launcher_foreground.png"] = png_bytes(
                adaptive_foreground(edge * FOREGROUND_DP // 48, palette, mask)
            )
        artifacts[res / "mipmap-anydpi-v26/ic_launcher.xml"] = adaptive_xml()
        artifacts[res / "mipmap-anydpi-v26/ic_launcher_round.xml"] = adaptive_xml()
        artifacts[res / "values/colors.xml"] = colors_xml(palette)

    artifacts[DESKTOP_APP_ICON] = ico_bytes([app_icon(size, palette, mask) for size in EXE_ICON_SIZES])
    artifacts[DESKTOP_TRAY_IDLE] = ico_bytes(
        [tray_icon(size, palette["SURFACE_SOLID"], palette["INK_MUTED"], mask) for size in TRAY_ICON_SIZES]
    )
    artifacts[DESKTOP_TRAY_CONTROLLED] = ico_bytes(
        [tray_icon(size, palette["DANGER"], ALERT_MARK, mask) for size in TRAY_ICON_SIZES]
    )
    return artifacts


def _frames(image: Image.Image) -> dict[tuple[int, int], Image.Image]:
    if image.format == "ICO":
        sizes = sorted(image.ico.sizes())
        return {size: image.ico.getimage(size).convert("RGBA") for size in sizes}
    return {image.size: image.convert("RGBA")}


def _same_pixels(left: Image.Image, right: Image.Image) -> bool:
    """逐通道比。**不能**直接对 RGBA 差值图调 getbbox()：Pillow 10 起它默认只看 alpha 通道，
    而两张不透明图的 alpha 差值恒为 0 —— 那样比什么都会返回 True（实测把一个像素涂红也判「一致」）。"""
    if left.size != right.size:
        return False
    return all(
        ImageChops.difference(a, b).getbbox() is None for a, b in zip(left.split(), right.split())
    )


def same_artifact(path: Path, expected: bytes) -> bool:
    """比像素，不比字节：不同 Pillow 的 zlib 输出不同，比字节会在别人机器上误报。"""
    if not path.exists():
        return False
    if path.suffix not in (".png", ".ico"):
        return path.read_bytes() == expected
    try:
        with Image.open(path) as actual, Image.open(io.BytesIO(expected)) as wanted:
            actual_frames, wanted_frames = _frames(actual), _frames(wanted)
    except OSError:
        return False
    if actual_frames.keys() != wanted_frames.keys():
        return False
    return all(_same_pixels(actual_frames[size], wanted_frames[size]) for size in actual_frames)


def _load_font(size: int) -> ImageFont.ImageFont:
    for candidate in ("C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/segoeui.ttf"):
        if Path(candidate).exists():
            try:
                return ImageFont.truetype(candidate, size)
            except OSError:
                continue
    return ImageFont.load_default()


def preview_sheet(palette: dict[str, tuple[int, int, int]], mask: Image.Image) -> Image.Image:
    """三背景 × 各尺寸的 1:1 对照图：哪个尺寸糊、哪个背景看不清，一眼可见。"""
    groups = [
        ("启动器 / exe 图标", [app_icon(s, palette, mask) for s in (16, 24, 32, 48, 64, 96, 128, 192, 256)]),
        ("启动器 圆形", [app_icon(s, palette, mask, round_shape=True) for s in (48, 72, 96, 144, 192)]),
        ("托盘 · 未被控", [tray_icon(s, palette["SURFACE_SOLID"], palette["INK_MUTED"], mask) for s in TRAY_ICON_SIZES]),
        ("托盘 · 被控中", [tray_icon(s, palette["DANGER"], ALERT_MARK, mask) for s in TRAY_ICON_SIZES]),
    ]
    backgrounds = [("浅灰 #F0F0F0", (240, 240, 240)), ("纯白 #FFFFFF", (255, 255, 255)), ("深色 #202020", (32, 32, 32))]

    title_font = _load_font(22)
    label_font = _load_font(14)
    margin, label_width, gap = 28, 158, 26
    column_width = max(max(im.size[0] for im in images) for _, images in groups) + gap
    columns = max(len(images) for _, images in groups)
    row_heights = [max(im.size[0] for im in images) + 26 for _, images in groups]

    width = margin * 2 + label_width + columns * column_width
    height = 84 + margin + sum((h + 14) * len(backgrounds) + 18 for h in row_heights)

    sheet = Image.new("RGB", (width, height), (248, 248, 248))
    draw = ImageDraw.Draw(sheet)
    draw.text((margin, 18), "NYCDesk 三端图标 · 1:1 像素 · 三种背景对照（NYCD-173）", fill=(20, 20, 20), font=title_font)
    draw.text(
        (margin, 50),
        "源图 github.com/colinqd/ycdesk（MIT，Copyright (c) 2024 YCDesk）· 由 tools/icons/make_icons.py 生成",
        fill=(110, 110, 110),
        font=label_font,
    )

    y = 84 + margin
    for (name, images), row_height in zip(groups, row_heights):
        for bg_name, bg_color in backgrounds:
            draw.rectangle([margin, y, width - margin, y + row_height], fill=bg_color)
            draw.multiline_text(
                (margin + 10, y + row_height // 2 - 16),
                f"{name}\n{bg_name}",
                fill=(120, 120, 120),
                font=label_font,
                spacing=4,
            )
            for index, image in enumerate(images):
                x = margin + label_width + index * column_width + (column_width - image.size[0]) // 2
                sheet.paste(image, (x, y + (row_height - 22 - image.size[1]) // 2), image)
                draw.text((x, y + row_height - 20), f"{image.size[0]}px", fill=(140, 140, 140), font=label_font)
            y += row_height + 14
        y += 18
    return sheet


def main(argv: list[str]) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        # 控制台默认 cp936 会把中文输出打成乱码，产物没错、证据看起来像错的。
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    parser = argparse.ArgumentParser(description="由 ycdesk 源图重建三端全部图标")
    parser.add_argument("--check", action="store_true", help="只校验磁盘产物与源图是否一致（不写盘）")
    parser.add_argument("--preview", type=Path, help="同时输出三背景对照预览图到该路径")
    args = parser.parse_args(argv)

    if not SOURCE_PNG.exists():
        raise SystemExit(f"缺源图：{SOURCE_PNG}（出处见 apps/desktop_ui/assets/icons/README.md）")
    palette = ui_palette()
    mask = glyph_mask()
    artifacts = build(palette, mask)

    if args.check:
        stale = [path for path, data in artifacts.items() if not same_artifact(path, data)]
        if stale:
            for path in stale:
                print(f"stale: {path.relative_to(REPO_ROOT)}")
            print(f"图标产物与源图不一致：{len(stale)}/{len(artifacts)} 个文件（跑 python tools/icons/make_icons.py 重建）")
            return 1
        print(f"图标产物与源图一致：{len(artifacts)} 个文件")
        return 0

    for path, data in artifacts.items():
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    print(f"写入 {len(artifacts)} 个文件（源图 {SOURCE_PNG.relative_to(REPO_ROOT)}，字形蒙版 {mask.size[0]}×{mask.size[1]}）")

    preview = args.preview or PREVIEW_DEFAULT
    preview.parent.mkdir(parents=True, exist_ok=True)
    sheet = preview_sheet(palette, mask)
    sheet.save(preview, format="PNG", optimize=True)
    print(f"预览图 {preview} {sheet.size[0]}×{sheet.size[1]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
