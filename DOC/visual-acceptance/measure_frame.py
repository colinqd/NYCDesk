#!/usr/bin/env python3
"""从截图里量出画面几何，输出一条可直接粘贴进结果文件的 JSON 记录。

用法：
    python measure_frame.py --shot img/V-D-01.png --src 1920x1200 --mode fit --case V-D-01
    python measure_frame.py --shot img/V-D-04.png --stimulus stimulus-16x10.bmp --mode fill
    python measure_frame.py --shot img/V-D-03.png --src 1920x823 --ar 21:9 --mode fit

判据（v2，2026-11-26 重写）
--------------------------
v1 把「窗口客户区」当成内容矩形，再用角块尺寸反推内容高度。这个假设只在**内容
完整可见**时成立：fill 档内容被背板裁掉，角块自己就被裁掉一截，反推出的内容高度
偏小，于是把「等比放大后裁切」误报成 GEOMETRY_MISMATCH（V-D-04 写成裁 48.9px，
真值是 120px）。actual 档四角块全在视口外，v1 直接 UNMEASURABLE（V-D-05）。

v2 换成「背板 → 比例链 → 预测色块位置」这一路：

1. **先自动检测黑背板**。背板是画面容器（`session_shell_page.dart` 的
   `DecoratedBox(color: Colors.black)` + `ClipRRect`），三档都画在它上面，
   尺寸不随档位变，只随窗口宽高与远端比例变。测试图本身也是黑底，于是背板与内容
   背景连成一片——正好：最大连通的纯黑区域就是视口矩形。不硬编码 960×480，
   换窗口尺寸、换 DPI 自适应。
2. **比例从背板算，不从色块算**：fit = min(bw/fw, bh/fh)、fill = max(...)、actual = 1.0。
   这是被测代码 `SessionViewGeometry.compute` 三档的定义；内容矩形必然居中。
3. **正中洋红块只做交叉检验**：边长按 `0.0595 × 源宽 × 档位比例` 独立算出，与实测比。
   它永远在正中、不会被裁，所以三档都能用。它只印证比例，不参与决定比例。
4. **角块只用来验证**：把每块角块的期望可见矩形（源图位置 × 比例，再与背板求交）
   算出来，逐边和实测比。裁切/拉伸/偏移都会在这一步露出来，方向明确。
   绝不再用角块反推内容高度——那正是 v1 的错。

两处工具缺陷一并修掉：

* **white 撞色**：v1 把「同色点集包围盒」当色块，窗口底色偏浅或 Android 整屏白字
  会把 161×161 的块撑成 693×550，fill 掉到 0.08 后被当散点丢弃。v2 改成「最大连通块」，
  并且只在背板矩形内找色块（`--roi` 是背板检测失败时的兜底）。散点不再有机会撑大包围盒。
* **工具条遮挡**：桌面端工具条（`black.withValues(alpha:0.6)`）和纹理徽标
  （`black54`）压在背板上，会盖住右上角块的一截。v1 会把这截算成「色块变小」。
  v2 对被遮的边做一次混色取证：条带内的像素若确实等于「色块 × (1-α)」，就判为
  UI 遮挡（同时报出 α），否则才是几何错。
"""
import argparse
import json
import sys

from PIL import Image

from stimulus_geometry import CENTER_BLOCK, COLORS, CORNER_BLOCKS

BLACK_TOL = 12          # 背板：编码抖动实测在 0..8，(12) 足以覆盖又不吞掉深灰页面底
COLOR_TOL = 40          # 色块：吸收编码振铃与缩放插值，沿用 v1
TOL_SCALE_REL = 0.04    # 中心块交叉检验：成块越小相对误差越大
TOL_SCALE_PX = 2.0
TOL_EDGE_PX = 3.0       # 色块包围盒逐边容差（实测残差 ≤2px）
TOL_ASPECT = 0.01       # 未被裁切的角块，宽高比与源图的偏差上限（方案要求的 ±1%）
# 盖在画面上的半透明层，混色取证只在被遮的那条带里做：命中就说明「色块被 UI 盖住」，
# 而不是「色块变小/被裁」。三种实测来源：
#   0.60  桌面工具条 Colors.black.withValues(alpha:0.6)
#   0.54  桌面纹理徽标 Colors.black54
#   0.667 Android 主控端帧计数标签底色 #AA010409（alpha 0xAA），NYCD-22 定位
OVERLAY_ALPHAS = (0.60, 0.54, 0.667)


def classifier_factory(classes):
    """像素分类带缓存：一张图里不同颜色值有限，缓存放得下，省掉每像素 6 次比较。

    为什么不用 numpy：这个脚本要和 make_stimulus.py 跑在只有 Pillow 的机器上。
    """
    cache = {}

    def classify(c):
        k = cache.get(c)
        if k is None:
            k = -1
            for i, (_name, rgb, tol) in enumerate(classes):
                if (abs(c[0] - rgb[0]) <= tol and abs(c[1] - rgb[1]) <= tol
                        and abs(c[2] - rgb[2]) <= tol):
                    k = i
                    break
            cache[c] = k
        return k

    return classify


def row_runs(data, w, y, x0, x1, classify):
    """一行里「同类且连续」的像素段 [(class, x_start, x_end)]，坐标含两端。"""
    out = []
    base = y * w * 3
    cur = -2
    start = x0
    for x in range(x0, x1 + 1):
        i = base + x * 3
        k = classify((data[i], data[i + 1], data[i + 2]))
        if k != cur:
            if cur >= 0:
                out.append((cur, start, x - 1))
            cur = k
            start = x
    if cur >= 0:
        out.append((cur, start, x1))
    return out


def components(data, w, rect, classes):
    """按行段做 4 连通，返回 {class_index: [comp, ...]}，comp 按像素数降序。

    为什么按行段而不是逐像素泛洪：1256×979 的图 1.2M 像素，纯 Python 逐像素 BFS
    要几十秒；按行段合并只有几千段。黑背板那种整行全黑，一段就顶一行。
    """
    x0, y0, x1, y1 = rect
    classify = classifier_factory(classes)
    parent = {}

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    def union(a, b):
        ra, rb = find(a), find(b)
        if ra != rb:
            parent[rb] = ra

    runs = []
    prev = []
    next_id = 0
    for y in range(y0, y1 + 1):
        cur = []
        for cls, rx0, rx1 in row_runs(data, w, y, x0, x1, classify):
            cid = next_id
            next_id += 1
            parent[cid] = cid
            for pcls, px0, px1, pcid in prev:
                if pcls == cls and px0 <= rx1 and px1 >= rx0:
                    union(cid, pcid)
            cur.append((cls, rx0, rx1, cid))
            runs.append((cls, rx0, rx1, y, cid))
        prev = cur

    acc = {}
    for cls, rx0, rx1, y, cid in runs:
        root = find(cid)
        a = acc.get(root)
        n = rx1 - rx0 + 1
        if a is None:
            acc[root] = {"cls": cls, "n": n, "x0": rx0, "x1": rx1, "y0": y, "y1": y}
        else:
            a["n"] += n
            if rx0 < a["x0"]:
                a["x0"] = rx0
            if rx1 > a["x1"]:
                a["x1"] = rx1
            if y > a["y1"]:
                a["y1"] = y

    out = {}
    for a in acc.values():
        a["w"] = a["x1"] - a["x0"] + 1
        a["h"] = a["y1"] - a["y0"] + 1
        a["fill"] = a["n"] / float(max(1, a["w"] * a["h"]))
        out.setdefault(a["cls"], []).append(a)
    for v in out.values():
        v.sort(key=lambda b: b["n"], reverse=True)
    return out


def detect_backdrop(comps, img_w, img_h, black_cls):
    """最大纯黑连通块 = 背板（视口矩形）。只做形状合理性检查，不写死尺寸。"""
    best = None
    for c in comps.get(black_cls, []):
        if c["w"] < 0.25 * img_w or c["h"] < 0.10 * img_h:
            continue
        if c["fill"] < 0.45:      # 背板被内容色块啃掉一块是正常的，但要还是块状
            continue
        if best is None or c["n"] > best["n"]:
            best = c
    return best


def pick_block(comps, cls, min_px=120, min_fill=0.85):
    """该颜色的最大连通块 = 色块本体。

    min_fill 0.85 而不是 v1 的 0.55：色块是实心矩形，只有边缘会被编码/插值啃掉，
    文字图标这类「看着像一块」的东西填充率低得多。
    """
    for c in comps.get(cls, []):
        if c["n"] < min_px:
            continue
        if c["fill"] < min_fill:
            continue
        return c
    return None


def strip_covered(strip, excludes):
    """条带是否基本落在 --exclude 矩形里（≥50% 面积）。落在里面就说明这条边看不见，
    不是「色块小了」。"""
    if not excludes:
        return False
    x0, y0, x1, y1 = (int(round(v)) for v in strip)
    x0, x1 = min(x0, x1), max(x0, x1)
    y0, y1 = min(y0, y1), max(y0, y1)
    if x1 < x0 or y1 < y0:
        return False
    area = max(1, (x1 - x0 + 1) * (y1 - y0 + 1))
    cov = 0
    for ex in excludes:
        ix0, ix1 = max(x0, ex[0]), min(x1, ex[2])
        iy0, iy1 = max(y0, ex[1]), min(y1, ex[3])
        if ix1 >= ix0 and iy1 >= iy0:
            cov += (ix1 - ix0 + 1) * (iy1 - iy0 + 1)
    return cov >= 0.5 * area


def overlay_strip_hits(data, w, rgb, strip, tol=COLOR_TOL):
    """在被遮的条带里找「色块 × (1-α)」——半透明黑盖上去的产物。

    返回命中的 α（取覆盖率最高的那个），没有则 None。这是把「UI 遮挡」和
    「色块真的变小了」区分开的唯一证据：遮挡留下的像素是混色，尺寸错误留下的是
    黑底或别的颜色。
    """
    x0, y0, x1, y1 = (int(round(v)) for v in strip)
    x0, x1 = min(x0, x1), max(x0, x1)
    y0, y1 = min(y0, y1), max(y0, y1)
    if x1 < x0 or y1 < y0:
        return None
    total = 0
    counts = [0] * len(OVERLAY_ALPHAS)
    resid = [0.0] * len(OVERLAY_ALPHAS)
    for y in range(y0, y1 + 1, 2):
        base = y * w * 3
        for x in range(x0, x1 + 1, 2):
            i = base + x * 3
            c = (data[i], data[i + 1], data[i + 2])
            total += 1
            for k, alpha in enumerate(OVERLAY_ALPHAS):
                keep = 1.0 - alpha
                want = (rgb[0] * keep, rgb[1] * keep, rgb[2] * keep)
                if (abs(c[0] - want[0]) <= tol and abs(c[1] - want[1]) <= tol
                        and abs(c[2] - want[2]) <= tol):
                    counts[k] += 1
                    resid[k] += (abs(c[0] - want[0]) + abs(c[1] - want[1])
                                 + abs(c[2] - want[2])) / 3.0
    if not total:
        return None
    # 候选 α 之间只差 0.06~0.13，容差 40 会让小的 α 先命中；所以取「覆盖过半」里
    # 残差最小的那个，否则 0.667 的覆盖层会被报成 0.60。
    best = None
    for k, n in enumerate(counts):
        if n < 0.5 * total:
            continue
        mean = resid[k] / n
        if best is None or mean < best[1]:
            best = (OVERLAY_ALPHAS[k], mean)
    return best[0] if best else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shot", required=True)
    ap.add_argument("--mode", choices=("fit", "fill", "actual"), default="fit")
    ap.add_argument("--src", default=None, help="源图像素尺寸，如 1920x1200")
    ap.add_argument("--stimulus", default=None, help="直接给激励图（BMP），从它读源图尺寸")
    ap.add_argument("--ar", default=None, help="源图宽高比，如 16:10；给出则校验 --src 与它一致")
    ap.add_argument("--case", default="")
    ap.add_argument("--roi", default=None,
                    help="背板检测的兜底搜索矩形 x0,y0,x1,y1；不给则全图找")
    ap.add_argument("--backdrop", default=None,
                    help="直接指定背板矩形 x0,y0,x1,y1（背板不是纯黑的实现用）")
    ap.add_argument("--exclude", action="append", default=None, metavar="X0,Y0,X1,Y1",
                    help="UI 覆盖层矩形，可给多次。矩形内的像素不参与色块统计，"
                         "预测边落在矩形里的那条边也不参与判定。用于不透明覆盖层"
                         "（半透明层由混色取证自动识别，不需要手给）")
    ap.add_argument("--baseline-center", type=float, default=None,
                    help="fit 档下量到的 center_block_px，用来算缩放倍率")
    a = ap.parse_args()

    try:                                    # Windows 控制台默认 GBK，中文会变成乱码
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass

    rec = {"case": a.case, "shot": a.shot, "mode": a.mode, "measured": {},
           "verdict_hint": "", "verdict_reasons": [], "notes": []}

    def emit(code):
        print(json.dumps(rec, ensure_ascii=False, indent=2))
        return code

    # ---- 源图尺寸 ----
    fw = fh = None
    if a.stimulus:
        with Image.open(a.stimulus) as sim:
            fw, fh = sim.size
        rec["stimulus"] = {"path": a.stimulus, "size": [fw, fh]}
    if a.src:
        try:
            sw, sh = (int(v) for v in a.src.lower().split("x"))
        except ValueError:
            print("--src 需要 WxH，如 1920x1200", file=sys.stderr)
            return 2
        if fw and (sw, sh) != (fw, fh):
            rec["notes"].append(f"--src {sw}x{sh} 与 --stimulus 的 {fw}x{fh} 不一致，以 --stimulus 为准")
        else:
            fw, fh = sw, sh
    if not fw or not fh:
        print("必须给 --src 或 --stimulus：不知道源图像素尺寸就算不出比例链", file=sys.stderr)
        return 2
    rec["src"] = [fw, fh]

    if a.ar:
        n, d = (float(v) for v in a.ar.split(":"))
        dev = (fw / fh) / (n / d) - 1
        rec["ar_check"] = {"declared": a.ar, "src_ratio": round(fw / fh, 4),
                           "deviation": f"{dev * 100:+.2f}%"}
        if abs(dev) > 0.005:
            rec["notes"].append(f"--ar {a.ar} 与 --src 比例差 {dev * 100:+.2f}%，按 --src 计算")

    # ---- 读图 ----
    with Image.open(a.shot) as im:
        img = im.convert("RGB")
    w, h = img.size
    data = img.tobytes()
    rec["image_size"] = [w, h]

    rois = None
    if a.roi:
        try:
            rois = tuple(int(v) for v in a.roi.split(","))
            if len(rois) != 4:
                raise ValueError
        except ValueError:
            print("--roi 需要 4 个整数：x0,y0,x1,y1", file=sys.stderr)
            return 2
        rec["roi"] = list(rois)

    excludes = []
    for spec in (a.exclude or []):
        try:
            ex = tuple(int(v) for v in spec.split(","))
            if len(ex) != 4:
                raise ValueError
        except ValueError:
            print("--exclude 需要 4 个整数：x0,y0,x1,y1", file=sys.stderr)
            return 2
        excludes.append(ex)
    if excludes:
        rec["exclude"] = [list(e) for e in excludes]

    classes = [("black", (0, 0, 0), BLACK_TOL)]
    classes += [(name, rgb, COLOR_TOL) for name, rgb in COLORS.items()]
    idx = {name: i for i, (name, _rgb, _tol) in enumerate(classes)}

    scan = rois if rois else (0, 0, w - 1, h - 1)
    comps = components(data, w, scan, classes)
    if excludes:
        # 排除层：把矩形内的像素标成「都不是」，色块被覆盖的那部分自然不进连通块，
        # 也就不会被算成「色块缺了一块」。为什么不在分类里做：components() 还要
        # 用来找黑背板，背板不能被挖洞。
        masked = bytearray(data)
        for ex in excludes:
            for y in range(max(0, ex[1]), min(h, ex[3] + 1)):
                base = y * w * 3
                for x in range(max(0, ex[0]), min(w, ex[2] + 1)):
                    i = base + x * 3
                    masked[i] = masked[i + 1] = masked[i + 2] = 0xFF
        data_masked = bytes(masked)
    else:
        data_masked = data

    # ---- 背板 ----
    if a.backdrop:
        bx0, by0, bx1, by1 = (int(v) for v in a.backdrop.split(","))
        backdrop = {"x0": bx0, "y0": by0, "x1": bx1, "y1": by1, "source": "cli"}
    else:
        bd = detect_backdrop(comps, w, h, idx["black"])
        if not bd:
            rec["verdict_hint"] = "UNMEASURABLE"
            rec["verdict_reasons"].append("没找到黑背板")
            rec["notes"].append("画面不是画在纯黑背板上，或背板被界面元素切碎。"
                                "用 --backdrop x0,y0,x1,y1 指定视口矩形，或用 --roi 缩小搜索范围")
            return emit(1)
        backdrop = dict(bd)
        backdrop["source"] = "auto"
    B = {"x0": backdrop["x0"], "y0": backdrop["y0"],
         "x1": min(backdrop["x1"], w - 1), "y1": min(backdrop["y1"], h - 1)}
    bw, bh = B["x1"] - B["x0"] + 1, B["y1"] - B["y0"] + 1
    rec["backdrop"] = {"x0": B["x0"], "y0": B["y0"], "w": bw, "h": bh,
                       "source": backdrop["source"]}

    # 色块只在背板内找：背板就是视口，窗外的东西（页面底色、别的窗口）一律不算。
    # 这一条同时是 v1 white 撞色的根因修复。
    if not a.backdrop:
        comps = components(data_masked, w, (B["x0"], B["y0"], B["x1"], B["y1"]), classes)

    # ---- 比例链：fit=contain / fill=cover / actual=1:1 ----
    scale = {"fit": min(bw / fw, bh / fh),
             "fill": max(bw / fw, bh / fh),
             "actual": 1.0}[a.mode]

    content_w, content_h = fw * scale, fh * scale
    cx0 = B["x0"] + (bw - content_w) / 2.0
    cy0 = B["y0"] + (bh - content_h) / 2.0
    rec["content_origin"] = [round(cx0, 1), round(cy0, 1)]

    # ---- 中心洋红块：交叉检验比例（不参与决定比例） ----
    mag = pick_block(comps, idx["magenta"], min_px=60)
    side_src = int(CENTER_BLOCK * fw)
    mag_expect = side_src * scale
    scale_check = {"mode_scale": round(scale, 4),
                   "center_block_expected_px": round(mag_expect, 1),
                   "center_block_src_px": side_src}
    scale_ok = None
    if mag:
        tol_px = max(TOL_SCALE_PX, TOL_SCALE_REL * mag_expect)
        dev_px = mag["w"] - mag_expect
        scale_check.update({
            "center_block_px": mag["w"],
            "center_block_wh": [mag["w"], mag["h"]],
            "scale_from_center": round(mag["w"] / float(side_src), 4),
            "dev_px": round(dev_px, 1),
            "tol_px": round(tol_px, 1),
        })
        scale_ok = abs(dev_px) <= tol_px
        scale_check["ok"] = scale_ok
        if not scale_ok:
            rec["verdict_reasons"].append(
                f"中心块 {mag['w']}px，按 {a.mode} 比例应为 {mag_expect:.1f}±{tol_px:.1f}px，"
                f"差 {dev_px:+.1f}px —— 实际比例不是 {scale:.4f}")
        if abs(mag["w"] - mag["h"]) > 1:
            rec["notes"].append(f"中心块非正方：{mag['w']}×{mag['h']}（源图是正方，超 1px 说明纵向被压/拉）")
    else:
        rec["verdict_reasons"].append("没找到正中洋红块，比例无从交叉检验")
    rec["scale_check"] = scale_check

    # ---- 逐块比对：预测可见矩形 vs 实测 ----
    measured_blocks, predicted, block_dev, occluded, excl_edges = {}, {}, {}, {}, {}
    block_prob = []          # (块名, 说明)：几何是全局属性，出问题的块有几个决定结论
    for name in ("red", "green", "blue", "white"):
        rgb = COLORS[name]
        sx0, sy0, sx1, sy1 = (int(v * s) for v, s in zip(
            CORNER_BLOCKS[name], (fw, fh, fw, fh)))
        px0, py0 = cx0 + sx0 * scale, cy0 + sy0 * scale
        px1, py1 = cx0 + sx1 * scale, cy0 + sy1 * scale
        ix0, iy0 = max(px0, B["x0"]), max(py0, B["y0"])
        ix1, iy1 = min(px1, B["x1"] + 1.0), min(py1, B["y1"] + 1.0)
        vw, vh = ix1 - ix0, iy1 - iy0
        inside = vw > 1 and vh > 1
        predicted[name] = {
            "visible": inside,
            "x0": round(ix0, 1) if inside else None,
            "y0": round(iy0, 1) if inside else None,
            "w": round(vw, 1) if inside else 0.0,
            "h": round(vh, 1) if inside else 0.0,
            "clipped_x": inside and vw < (px1 - px0) - 0.5,
            "clipped_y": inside and vh < (py1 - py0) - 0.5,
        }

        got = pick_block(comps, idx[name])
        if not inside:
            if got:
                block_prob.append((name, f"{name} 应完全在视口外，却测到 {got['w']}×{got['h']} "
                                          f"@({got['x0']},{got['y0']})"))
            continue
        if not got:
            block_prob.append((name, f"{name} 应在 ({ix0:.0f},{iy0:.0f}) 处 {vw:.0f}×{vh:.0f} 可见，未检出"))
            continue
        measured_blocks[name] = {"x0": got["x0"], "y0": got["y0"], "w": got["w"], "h": got["h"]}

        # 逐边比对：预测边落在背板边界上的那条是「裁切边」，不参与判定。
        # 每条边附一条「缺失条带」给混色取证用——那是「实测比预测少掉的那块面积」，
        # 端点必须归一化成 x0<=x1、y0<=y1，否则取证函数直接返回 None（这里踩过，
        # 结果整个遮挡判定成了死代码）。
        gy0, gx0 = got["y0"], got["x0"]
        gy1, gx1 = got["y0"] + got["h"], got["x0"] + got["w"]
        edges = []
        if ix0 > B["x0"] + 0.5:
            edges.append(("left", gx0 - ix0, 1,
                          (ix0, max(iy0, gy0), gx0 - 1, min(iy1, gy1))))
        if ix1 < B["x1"] + 0.5:
            edges.append(("right", gx1 - ix1, -1,
                          (gx1, max(iy0, gy0), ix1 - 1, min(iy1, gy1))))
        if iy0 > B["y0"] + 0.5:
            edges.append(("top", gy0 - iy0, 1,
                          (max(ix0, gx0), iy0, min(ix1, gx1) - 1, gy0 - 1)))
        if iy1 < B["y1"] + 0.5:
            edges.append(("bottom", gy1 - iy1, -1,
                          (max(ix0, gx0), gy1, min(ix1, gx1) - 1, iy1 - 1)))

        dev = {}
        for label, d, inward_sign, strip in edges:
            dev[label] = round(d, 1)
            if abs(d) <= TOL_EDGE_PX:
                continue
            if d * inward_sign > 0:      # 实测比预测「小」——可能是 UI 盖住了
                if strip_covered(strip, excludes):
                    excl_edges.setdefault(name, []).append(
                        {"edge": label, "px": round(abs(d), 1)})
                    continue
                alpha = overlay_strip_hits(data_masked, w, rgb, strip)
                if alpha is not None:
                    occluded.setdefault(name, []).append(
                        {"edge": label, "px": round(abs(d), 1), "overlay_alpha": alpha})
                    continue
            block_prob.append((name, f"{name} 的 {label} 边差 {d:+.1f}px（容差 {TOL_EDGE_PX:.0f}）"))
        block_dev[name] = dev
    rec["measured"]["occluded_by_ui"] = occluded
    rec["measured"]["excluded_by_cli"] = excl_edges

    # 未被裁也未被遮的角块：宽高比直接对源图（角块非正方是源图设计决定的，不能假设正方）
    aspect = {}
    for name, m in measured_blocks.items():
        p = predicted[name]
        if p["clipped_x"] or p["clipped_y"] or name in occluded or name in excl_edges:
            continue
        sx0, sy0, sx1, sy1 = (int(v * s) for v, s in zip(
            CORNER_BLOCKS[name], (fw, fh, fw, fh)))
        want = (sx1 - sx0) / float(sy1 - sy0)
        got = m["w"] / float(m["h"])
        dev = got / want - 1
        aspect[name] = {"src_ratio": round(want, 4), "shot_ratio": round(got, 4),
                        "deviation": f"{dev * 100:+.2f}%"}
        if abs(dev) > TOL_ASPECT:
            block_prob.append((name, f"{name} 宽高比 {got:.4f} 对源图 {want:.4f} "
                                      f"差 {dev * 100:+.2f}%"))
    rec["aspect_check"] = aspect
    if not aspect:
        rec["notes"].append("没有「完整可见且未被 UI 遮挡」的角块，宽高比这一路不适用；"
                            "几何由预测矩形逐边比对覆盖")

    clipped = [n for n, p in predicted.items() if p["clipped_x"] or p["clipped_y"]]
    if clipped:
        rec["notes"].append("被背板裁切（fill/actual 的正常行为，不是缺陷）：" + ", ".join(clipped))
    for name, hits in excl_edges.items():
        rec["notes"].append(
            f"{name} 的 " + "、".join(h["edge"] for h in hits) + " 边落在 --exclude 矩形内"
            + "（" + "/".join(f"{h['px']:.0f}px" for h in hits) + "），该边不参与判定")
    for name, hits in occluded.items():
        rec["notes"].append(
            f"{name} 的 " + "、".join(h["edge"] for h in hits) + " 边被 UI 盖住 "
            + "/".join(f"{h['px']:.0f}px" for h in hits)
            + "（条带像素 = 色块 × (1-α)，α="
            + "/".join(f"{h['overlay_alpha']:.2f}" for h in hits)
            + "），该边不参与判定")

    # ---- 裁切量：fill/actual 才会有 ----
    over_x = max(0.0, content_w - bw)
    over_y = max(0.0, content_h - bh)
    rec["measured"].update({
        "content_w": round(content_w, 1),
        "content_h": round(content_h, 1),
        "content_ratio": round(fw / float(fh), 4),
        "crop_px": {"x": round(over_x, 1), "y": round(over_y, 1),
                    "per_side_x": round(over_x / 2.0, 1), "per_side_y": round(over_y / 2.0, 1)},
        "center_block_px": mag["w"] if mag else None,
        "partially_clipped": clipped,
        "blocks": measured_blocks,
        "block_dev_px": block_dev,
    })
    if a.baseline_center and mag:
        rec["measured"]["zoom_vs_baseline"] = round(mag["w"] / a.baseline_center, 3)
    rec["predicted_blocks"] = predicted

    # ---- 结论 ----
    bad_blocks = {name for name, _ in block_prob}
    if len(bad_blocks) >= 2 or (bad_blocks and scale_ok is False):
        rec["verdict_hint"] = "GEOMETRY_MISMATCH"
        rec["verdict_reasons"].extend(msg for _, msg in block_prob)
    elif bad_blocks:
        # 只有一块不对、其余三块与中心块都吻合：整幅几何（比例链）是对的，
        # 偏差被限制在这一块上。典型是色差退化（V-A-02 的 green 顶 17 行被压成
        # (1,88,6)）——判成「整幅拉伸」会把颜色问题说成几何问题。
        rec["verdict_hint"] = "SINGLE_BLOCK_EDGE"
        rec["verdict_reasons"].extend(msg for _, msg in block_prob)
        rec["notes"].append(
            "只有 " + ", ".join(sorted(bad_blocks)) + " 这一块与预测不符，其余三块与中心块都吻合："
            "整幅比例链成立，偏差局限在该块，请先排除该块的颜色退化（边缘行未过色差容差）再谈几何")
    elif scale_ok is False:
        rec["verdict_hint"] = "GEOMETRY_MISMATCH"
    elif scale_ok is None:
        rec["verdict_hint"] = "UNMEASURABLE"
    else:
        rec["verdict_hint"] = "GEOMETRY_OK"
        rec["notes"].append(
            f"{a.mode} 档比例 {scale:.4f}（背板 {bw}×{bh} ÷ 源图 {fw}×{fh}），"
            f"内容 {content_w:.1f}×{content_h:.1f} 居中，"
            + (f"裁切 x{over_x:.1f} / y{over_y:.1f}px，" if over_x or over_y else "无裁切，")
            + f"中心块实测 {mag['w']}px 对期望 {mag_expect:.1f}px 印证同一比例")
    return emit(0 if rec["verdict_hint"] == "GEOMETRY_OK" else 1)


if __name__ == "__main__":
    sys.exit(main())
