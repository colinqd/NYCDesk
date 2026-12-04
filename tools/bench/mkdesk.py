#!/usr/bin/env python3
"""按目标宽度渲染「一屏真实桌面内容」，输出 BMP 序列 + 每帧的文字行矩形。

为什么要有它：地板的依据必须是「文字在这个码率下还读得出来吗」，而判据要能落到
具体的像素上。所以激励不是色块/噪点，而是一个**像用户真的在看的东西**：
带标题栏/菜单栏/边框/滚动条的窗口，里面有 13px 正文、12px 等宽代码、任务栏小字。
同时把每一行文字的矩形与原文写进 `regions.json`（**生产者侧的真值**）——
品质指标与 OCR 都用这份真值，不在测量端另猜一遍文字在哪（CREW：夹具必须从生产者那一侧取值）。

用法：python tools/bench/mkdesk.py --out DIR [--width 1080] [--height 608]
       [--frames 48] [--scene desk|noise] [--motion scroll|caret|none] [--ref-index 0]
       [--downscale 1920x1080]

`--downscale` 复现手机「适应窗口」那一档：桌面按 1920x1080 渲染（13px 正文），再缩到目标宽度。
缩放之后 13px 的字在 1080 宽上只剩 7.3px —— 这是用户最常看到的那一档，也是文字最难受的一档；
不加这个参数就是 1:1 取可视区（字还是 13px）。两者都要量，地板取两者里更吃码率的那个。

产物：DIR/000.bmp ... （24bpp BMP，按帧序）、DIR/regions.json、DIR/ref.bmp（--ref-index 那帧的副本）。
"""

import argparse
import json
import os
import random

from PIL import Image, ImageDraw, ImageFont

FONT_BODY = r"C:\Windows\Fonts\segoeui.ttf"
FONT_MONO = r"C:\Windows\Fonts\consola.ttf"
FONT_CJK = r"C:\Windows\Fonts\msyh.ttc"

BODY_LINES = [
    "Quarterly report 2026 — draft 3",
    "The rollout is blocked on the signing service: it returns",
    "TLS_CHAIN_INCOMPLETE for every leaf issued after Nov 20.",
    "责任人：服务端 24h 内补链，客户端不再重试该错误码。",
    "Next steps: rehearse the leaf swap, verify with openssl",
    "s_client -check_ss_sig, then ship the pin refresh.",
    "Open question: does the relay keep the old leaf cached?",
    "Measured 151 pass / 0 fail on the merged tree, 158 on",
    "the branch — the difference is batch 3 only.",
]

CODE_LINES = [
    "func (s *Store) Put(k string, v []byte) error {",
    "    if len(v) == 0 {",
    "        return ErrEmpty",
    "    }",
    "    s.mu.Lock()",
    "    defer s.mu.Unlock()",
    "    s.data[k] = append([]byte(nil), v...)",
    "    return nil",
    "}",
]

STATUS_TEXT = "行 12, 列 34    UTF-8    LF    已连接  1080x608   30 fps"


def load_font(path, size):
    return ImageFont.truetype(path, size)


def draw_window(width, height, pan, caret_x, selection):
    """画一屏「记事本 + 代码面板」。pan 是正文向上平移的像素数（滚动）。"""
    image = Image.new("RGB", (width, height), (30, 30, 30))
    draw = ImageDraw.Draw(image)
    title_font = load_font(FONT_BODY, 13)
    menu_font = load_font(FONT_CJK, 12)
    body_font = load_font(FONT_CJK, 13)
    mono_font = load_font(FONT_MONO, 12)
    status_font = load_font(FONT_BODY, 12)

    title_h, menu_h, status_h, border = 28, 22, 20, 2
    # 窗口边框 + 标题栏（深色主题，与真机 Windows 11 一致的高对比标题）
    draw.rectangle([0, 0, width - 1, height - 1], outline=(90, 90, 96), width=border)
    draw.rectangle([border, border, width - border - 1, title_h], fill=(43, 43, 48))
    draw.text((12, 6), "notes.md — 记事本", font=title_font, fill=(230, 230, 235))
    for offset in (0, 1, 2):
        cx = width - 22 - offset * 26
        draw.line([cx - 5, 12, cx + 5, 22], fill=(200, 200, 205), width=1)
        draw.line([cx + 5, 12, cx - 5, 22], fill=(200, 200, 205), width=1)
    # 菜单栏
    menu_top = title_h + 1
    draw.rectangle([border, menu_top, width - border - 1, menu_top + menu_h], fill=(37, 37, 41))
    menu_x = 14
    for label in ("文件", "编辑", "查看", "帮助"):
        draw.text((menu_x, menu_top + 4), label, font=menu_font, fill=(215, 215, 220))
        menu_x += 52
    # 内容区：左侧正文 + 右侧代码面板，中间一条分隔线
    content_top = menu_top + menu_h + 1
    content_bottom = height - status_h - border
    split = int(width * 0.62)
    draw.rectangle([border, content_top, split, content_bottom], fill=(250, 250, 252))
    draw.rectangle([split + 1, content_top, width - border - 1, content_bottom], fill=(30, 30, 34))
    draw.line([split, content_top, split, content_bottom], fill=(180, 180, 186), width=1)

    regions = []
    line_h = 19
    body_top = content_top + 10
    # 正文要**铺满**内容区：只画固定几行的话，画布越大墨迹占比越小，同一段文字在
    # 1920 上反而比 1080 更容易压——那是"稀疏画布"的假象，不是真实的桌面。
    visible = draw.textbbox((0, 0), "Hg", font=body_font)
    glyph_h = visible[3] - visible[1]
    body_rows = max(1, (content_bottom - body_top) // line_h)
    body_text = [BODY_LINES[index % len(BODY_LINES)] for index in range(body_rows + 2)]
    for index, text in enumerate(body_text):
        y = body_top + index * line_h - pan
        if y + glyph_h < content_top or y > content_bottom:
            continue
        if selection and index == selection[0]:
            draw.rectangle([18, y - 2, split - 12, y + glyph_h + 3], fill=(180, 205, 250))
        draw.text((20, y), text, font=body_font, fill=(24, 24, 28))
        bbox = draw.textbbox((20, y), text, font=body_font)
        regions.append({"rect": [bbox[0], bbox[1], bbox[2] - bbox[0], bbox[3] - bbox[1]],
                        "text": text, "kind": "body"})
    # 光标（每帧横移一次，制造"正在输入"那种局部高频）
    caret_top = body_top + caret_x // 1
    draw.rectangle([20 + (caret_x % 220), caret_top - 1, 21 + (caret_x % 220), caret_top + glyph_h],
                   fill=(20, 20, 24))
    # 代码面板：等宽小字 + 行号 + 一个当前行高亮；同样铺满内容区（理由同上）。
    code_left = split + 14
    code_top = content_top + 8
    code_rows = max(1, (content_bottom - code_top) // 16)
    code_text = [CODE_LINES[index % len(CODE_LINES)] for index in range(code_rows + 1)]
    for index, text in enumerate(code_text):
        y = code_top + index * 16
        if y + 12 > content_bottom:
            break
        draw.text((split + 8, y), str(index + 1), font=mono_font, fill=(120, 120, 130))
        if index == 4:
            draw.rectangle([code_left - 2, y - 2, width - border - 8, y + 13], fill=(45, 45, 55))
        draw.text((code_left, y), text, font=mono_font, fill=(214, 214, 220))
        bbox = draw.textbbox((code_left, y), text, font=mono_font)
        regions.append({"rect": [bbox[0], bbox[1], bbox[2] - bbox[0], bbox[3] - bbox[1]],
                        "text": text, "kind": "code"})
    # 滚动条 + 滑块
    bar_x = width - border - 13
    draw.rectangle([bar_x, content_top, width - border - 1, content_bottom], fill=(238, 238, 242))
    thumb_top = content_top + 40 + pan
    draw.rectangle([bar_x + 3, thumb_top, width - border - 4, thumb_top + 90], fill=(160, 160, 168))
    # 状态栏小字（12px）
    draw.rectangle([border, height - status_h - border, width - border - 1, height - border - 1],
                   fill=(43, 43, 48))
    draw.text((14, height - status_h - border + 3), STATUS_TEXT, font=status_font,
              fill=(205, 205, 212))
    bbox = draw.textbbox((14, height - status_h - border + 3), STATUS_TEXT, font=status_font)
    regions.append({"rect": [bbox[0], bbox[1], bbox[2] - bbox[0], bbox[3] - bbox[1]],
                    "text": STATUS_TEXT, "kind": "status"})
    return image, regions


def frame_for(scene, index, width, height, motion, rng):
    if scene == "noise":
        # 满屏随机：不可压内容，用来量"码率目标到底约束不约束编码器"。
        data = bytes(rng.getrandbits(8) for _ in range(width * height * 3))
        return Image.frombytes("RGB", (width, height), data), []
    if motion == "scroll":
        pan = (index * 4) % 90
        selection, caret = None, (index * 3) % 400
    elif motion == "caret":
        pan, selection, caret = 0, None, (index * 6) % 400
    else:
        pan, selection, caret = 0, None, 40
    return draw_window(width, height, pan, caret, selection)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--width", type=int, default=1080)
    parser.add_argument("--height", type=int, default=608)
    parser.add_argument("--frames", type=int, default=48)
    parser.add_argument("--scene", choices=["desk", "noise"], default="desk")
    parser.add_argument("--motion", choices=["scroll", "caret", "none"], default="scroll")
    parser.add_argument("--ref-index", type=int, default=0)
    parser.add_argument("--downscale", default="", help="按这个尺寸渲染再缩到目标宽高，如 1920x1080")
    args = parser.parse_args()

    if args.width % 2 or args.height % 2:
        raise SystemExit("宽高必须是偶数（NV12 对齐）")
    os.makedirs(args.out, exist_ok=True)
    rng = random.Random(20261204)

    render_w, render_h = args.width, args.height
    if args.downscale:
        render_w, render_h = (int(part) for part in args.downscale.lower().split("x"))
    sx = args.width / float(render_w)
    sy = args.height / float(render_h)

    frames = []
    for index in range(args.frames):
        image, regions = frame_for(args.scene, index, render_w, render_h, args.motion, rng)
        if args.downscale:
            image = image.resize((args.width, args.height), Image.LANCZOS)
            regions = [dict(line, rect=[int(round(line["rect"][0] * sx)), int(round(line["rect"][1] * sy)),
                                        max(2, int(round(line["rect"][2] * sx))),
                                        max(2, int(round(line["rect"][3] * sy)))])
                       for line in regions]
        path = os.path.join(args.out, f"{index:03d}.bmp")
        # 24bpp BI_RGB：产品库 bmp.hpp 只认 24/32bpp BI_RGB，且探针与宿主都从这份文件读。
        image.save(path, "BMP")
        frames.append({"index": index, "file": os.path.basename(path), "lines": regions})

    design = {"width": args.width, "height": args.height, "scene": args.scene,
              "motion": args.motion, "frames": frames}
    with open(os.path.join(args.out, "regions.json"), "w", encoding="utf-8") as handle:
        json.dump(design, handle, ensure_ascii=False)

    ref_index = min(max(args.ref_index, 0), args.frames - 1)
    ref_image, _ = frame_for(args.scene, ref_index, render_w, render_h, args.motion, rng)
    if args.downscale:
        ref_image = ref_image.resize((args.width, args.height), Image.LANCZOS)
    ref_image.save(os.path.join(args.out, "ref.bmp"), "BMP")
    text_lines = len(design["frames"][0]["lines"])
    print(json.dumps({"out": args.out, "frames": args.frames, "width": args.width,
                      "height": args.height, "scene": args.scene, "motion": args.motion,
                      "lines_per_frame": text_lines}, ensure_ascii=False))


if __name__ == "__main__":
    main()
