#!/usr/bin/env python3
"""把一条短字符串（信令服务器串 host:port）渲染成终端二维码，纯标准库、无第三方依赖。

为什么自己写编码器：部署包的硬约束是目标机「不装包、不联网、不编译」（见同目录 README），
而二维码又是装完必须当场打出来的东西。为了它去 apt 装 qrencode 会破坏那条约束，还会让
`install-signaling.sh --dry-run` 在打包机上因为「环境里没有 qrencode」而跳过输出——
跳过就没人看得出码是坏的，所以宁可自带一份。

为什么只支持到版本 10 + 纠错级 M：要编码的东西是一条 `host:port`，最长 253+6 字符的域名形态
在版本 10（M 级 213 字节）内绰绰有余；纠错级 M 能容忍 15% 污损，屏幕反光、手机斜拍都够用，
比 L 稳、比 Q 不必把码放大到占满整屏。

正确性口径：本文件的矩阵摆放/掩码/纠错码**不是**靠「看起来像二维码」验收的，见
`--selftest`（与一份由独立实现 segno 生成的金样板逐模块比对 + RS 伴随式为零 + 格式信息 BCH 自洽），
以及 docs/signaling-deploy-runbook.md §13 里记录的真解码器（zxing-cpp）回读结果。
"""

import argparse
import hashlib
import struct
import sys
import zlib

# 纠错级 M：version -> (每块纠错码字数, 组1块数, 组1数据码字数, 组2块数, 组2数据码字数)
ECC_M = {
    1: (10, 1, 16, 0, 0),
    2: (16, 1, 28, 0, 0),
    3: (26, 1, 44, 0, 0),
    4: (18, 2, 32, 0, 0),
    5: (24, 2, 43, 0, 0),
    6: (16, 4, 27, 0, 0),
    7: (18, 4, 31, 0, 0),
    8: (22, 2, 38, 2, 39),
    9: (22, 3, 36, 2, 37),
    10: (26, 4, 43, 1, 44),
}
# 每版本的总码字数（数据 + 纠错），用来算剩余位与校验块切分是否自洽。
TOTAL_CODEWORDS = {1: 26, 2: 44, 3: 70, 4: 100, 5: 134, 6: 172, 7: 196, 8: 242, 9: 292, 10: 346}
# 剩余位（数据区占不满整字节时补的 0 位）。
REMAINDER_BITS = {1: 0, 2: 7, 3: 7, 4: 7, 5: 7, 6: 7, 7: 0, 8: 0, 9: 0, 10: 0}
# 对齐图形中心坐标（版本 1 没有对齐图形）。
ALIGNMENT_CENTERS = {
    2: (6, 18),
    3: (6, 22),
    4: (6, 26),
    5: (6, 30),
    6: (6, 34),
    7: (6, 22, 38),
    8: (6, 24, 42),
    9: (6, 26, 46),
    10: (6, 28, 50),
}
# 纠错级 M 的两比特编码（格式信息的高 2 位）。
LEVEL_BITS_M = 0b00


class QRError(Exception):
    pass


# ---------------------------------------------------------------- GF(256) / RS

def _build_gf():
    exp = [0] * 512
    log = [0] * 256
    x = 1
    for i in range(255):
        exp[i] = x
        log[x] = i
        x <<= 1
        if x & 0x100:
            x ^= 0x11D
    for i in range(255, 512):
        exp[i] = exp[i - 255]
    return exp, log


GF_EXP, GF_LOG = _build_gf()


def gf_mul(a, b):
    if a == 0 or b == 0:
        return 0
    return GF_EXP[GF_LOG[a] + GF_LOG[b]]


def rs_generator_poly(degree):
    poly = [1]
    for i in range(degree):
        nxt = [0] * (len(poly) + 1)
        for j, coef in enumerate(poly):
            nxt[j] ^= coef
            nxt[j + 1] ^= gf_mul(coef, GF_EXP[i])
        poly = nxt
    return poly


def rs_encode(data, nsym):
    gen = rs_generator_poly(nsym)
    out = list(data) + [0] * nsym
    for i in range(len(data)):
        coef = out[i]
        if coef:
            for j in range(1, len(gen)):
                out[i + j] ^= gf_mul(gen[j], coef)
    return out[len(data):]


def rs_syndromes(block, nsym):
    """RS 伴随式：全为零才说明「数据 + 纠错码」在这套域上是自洽的。"""
    return [
        _poly_eval(list(block), GF_EXP[i]) for i in range(nsym)
    ]


def _poly_eval(coeffs, x):
    acc = 0
    for c in coeffs:
        acc = gf_mul(acc, x) ^ c
    return acc


# ---------------------------------------------------------------- 位流与编码

class BitBuffer:
    def __init__(self):
        self.bits = []

    def put(self, value, length):
        for i in range(length - 1, -1, -1):
            self.bits.append((value >> i) & 1)

    def __len__(self):
        return len(self.bits)


def data_codeword_count(version):
    ec_per_block, g1_blocks, g1_bits, g2_blocks, g2_bits = ECC_M[version]
    del ec_per_block
    return g1_blocks * g1_bits + g2_blocks * g2_bits


def choose_version(payload):
    for version in sorted(ECC_M):
        count_bits = 8 if version <= 9 else 16
        needed = 4 + count_bits + 8 * len(payload)
        if needed <= data_codeword_count(version) * 8:
            return version
    raise QRError(
        "内容 %d 字节超过版本 10 / 纠错级 M 的容量（%d 字节）：只支持到 host:port 这种长度"
        % (len(payload), data_codeword_count(10) - 2)
    )


def build_codewords(payload, version):
    capacity = data_codeword_count(version)
    bits = BitBuffer()
    bits.put(0b0100, 4)  # 字节模式
    bits.put(len(payload), 8 if version <= 9 else 16)
    for byte in payload:
        bits.put(byte, 8)
    # 终止符：最多 4 个 0；后面补到字节边界。
    terminator = min(4, capacity * 8 - len(bits))
    bits.put(0, terminator)
    while len(bits) % 8:
        bits.put(0, 1)
    data = [int("".join(str(b) for b in bits.bits[i:i + 8]), 2) for i in range(0, len(bits.bits), 8)]
    # 交替填充字节，直到占满数据容量（0xEC / 0x11 是规范规定的填充字节）。
    pad = [0xEC, 0x11]
    index = 0
    while len(data) < capacity:
        data.append(pad[index % 2])
        index += 1
    assert len(data) == capacity

    ec_per_block, g1_blocks, g1_len, g2_blocks, g2_len = ECC_M[version]
    blocks, eccs, offset = [], [], 0
    for count, length in ((g1_blocks, g1_len), (g2_blocks, g2_len)):
        for _ in range(count):
            block = data[offset:offset + length]
            offset += length
            blocks.append(block)
            eccs.append(rs_encode(block, ec_per_block))
    assert offset == capacity

    # 交错：先按列取各块的数据码字，再按列取纠错码字（规范 §7.6）。
    interleaved = []
    for i in range(max(len(b) for b in blocks)):
        for block in blocks:
            if i < len(block):
                interleaved.append(block[i])
    for i in range(ec_per_block):
        for ecc in eccs:
            interleaved.append(ecc[i])
    total = TOTAL_CODEWORDS[version]
    if len(interleaved) != total:
        raise QRError("交错的码字数 %d 与版本 %d 的总码字数 %d 不符" % (len(interleaved), version, total))
    return interleaved, blocks, eccs, ec_per_block


# ---------------------------------------------------------------- 矩阵

def _finder_like(run_row, x):
    """N3 罚分用的「类定位图形」：1011101 + 四白。返回该位置是否命中。"""
    size = len(run_row)
    if x + 7 > size:
        return False
    pattern = run_row[x:x + 7]
    if pattern != [1, 0, 1, 1, 1, 0, 1]:
        return False
    before_white = all(run_row[i] == 0 for i in range(max(0, x - 4), x)) and (x >= 4 or x == 0)
    after = x + 7
    after_white = all(run_row[i] == 0 for i in range(after, min(size, after + 4))) and (after + 4 <= size or after == size)
    return before_white or after_white


def _penalty(modules):
    size = len(modules)
    score = 0
    # N1：行/列里连续 5 个以上同色。N2：2x2 同色块。
    for lines in (modules, [[modules[r][c] for r in range(size)] for c in range(size)]):
        for line in lines:
            run = 1
            for i in range(1, size):
                if line[i] == line[i - 1]:
                    run += 1
                else:
                    if run >= 5:
                        score += 3 + (run - 5)
                    run = 1
            if run >= 5:
                score += 3 + (run - 5)
    for r in range(size - 1):
        for c in range(size - 1):
            v = modules[r][c]
            if v == modules[r][c + 1] == modules[r + 1][c] == modules[r + 1][c + 1]:
                score += 3
    # N3：类定位图形。
    for line in modules:
        for x in range(size):
            if _finder_like(line, x):
                score += 40
    for c in range(size):
        column = [modules[r][c] for r in range(size)]
        for x in range(size):
            if _finder_like(column, x):
                score += 40
    # N4：深色比例偏离 50%。
    dark = sum(sum(row) for row in modules)
    percent = dark * 100 // (size * size)
    score += 10 * (abs(percent - 50) // 5)
    return score


def _format_bits(mask):
    data = (LEVEL_BITS_M << 3) | mask
    rem = data
    for _ in range(10):
        rem = (rem << 1) ^ ((rem >> 9) * 0x537)
    return ((data << 10) | rem) ^ 0x5412


def _version_bits(version):
    rem = version
    for _ in range(12):
        rem = (rem << 1) ^ ((rem >> 11) * 0x1F25)
    return (version << 12) | rem


def _mask_condition(mask, r, c):
    if mask == 0:
        return (r + c) % 2 == 0
    if mask == 1:
        return r % 2 == 0
    if mask == 2:
        return c % 3 == 0
    if mask == 3:
        return (r + c) % 3 == 0
    if mask == 4:
        return (r // 2 + c // 3) % 2 == 0
    if mask == 5:
        return (r * c) % 2 + (r * c) % 3 == 0
    if mask == 6:
        return ((r * c) % 2 + (r * c) % 3) % 2 == 0
    if mask == 7:
        return ((r + c) % 2 + (r * c) % 3) % 2 == 0
    raise QRError("掩码编号越界：%d" % mask)


class _Canvas:
    def __init__(self, version):
        self.version = version
        self.size = version * 4 + 17
        self.modules = [[0] * self.size for _ in range(self.size)]
        self.func = [[False] * self.size for _ in range(self.size)]

    def set_func(self, r, c, dark):
        if 0 <= r < self.size and 0 <= c < self.size:
            self.modules[r][c] = 1 if dark else 0
            self.func[r][c] = True

    def draw_fixed(self):
        size = self.size
        # 先画定时图形，再画定位图形：定时图形横竖两条都**穿过**定位图形的边，
        # 后画的定位图形必须盖住它（否则定位图形的整条黑边会被定时图形切成黑白相间，
        # 扫描器找不到第三个定位角）。顺序反了是一类「图看着像、扫不出来」的错。
        for i in range(size):
            self.set_func(6, i, i % 2 == 0)
            self.set_func(i, 6, i % 2 == 0)
        # 定位图形 + 分隔符：定位图形外一圈必须是白（扫描器靠它找边界）。
        for (top, left) in ((0, 0), (0, size - 7), (size - 7, 0)):
            for dr in range(-1, 8):
                for dc in range(-1, 8):
                    r, c = top + dr, left + dc
                    if not (0 <= r < size and 0 <= c < size):
                        continue
                    dark = (
                        (0 <= dr <= 6 and dc in (0, 6))
                        or (0 <= dc <= 6 and dr in (0, 6))
                        or (2 <= dr <= 4 and 2 <= dc <= 4)
                    )
                    self.set_func(r, c, dark)
        # 定时图形已在上面画过（必须在定位图形之前）。
        # 对齐图形：中心在 ALIGNMENT_CENTERS 的笛卡尔积上。只排除与**定位图形**重叠的
        # 三个角（(6,6)、(6,末尾)、(末尾,6)）——落在定时图形上的那两个（如 v7 的 (6,22)）
        # 必须照画，它会盖掉那一段定时图形。按「该格已是功能图形就跳过」来排除是错的：
        # 那样会少画两个图形，数据区凭空多出 40 格，符号能画出来但**扫不出来**（实测 v7+ 全部解不出）。
        centers = ALIGNMENT_CENTERS.get(self.version, ())
        last = len(centers) - 1
        for i, r in enumerate(centers):
            for j, c in enumerate(centers):
                if (i == 0 and j == 0) or (i == 0 and j == last) or (i == last and j == 0):
                    continue
                for dr in range(-2, 3):
                    for dc in range(-2, 3):
                        self.set_func(r + dr, c + dc, max(abs(dr), abs(dc)) != 1)
        # 暗模块（固定为深色）。
        self.set_func(4 * self.version + 9, 8, True)
        # 版本信息（v>=7）占两处 3x6。
        if self.version >= 7:
            bits = _version_bits(self.version)
            for i in range(18):
                bit = (bits >> i) & 1
                a = size - 11 + i % 3
                b = i // 3
                self.set_func(b, a, bit)
                self.set_func(a, b, bit)

    def reserve_format(self):
        size = self.size
        for i in range(9):
            if not self.func[8][i]:
                self.func[8][i] = True
            if not self.func[i][8]:
                self.func[i][8] = True
        for i in range(8):
            self.func[8][size - 1 - i] = True
        for i in range(7):
            self.func[size - 1 - i][8] = True

    def draw_format(self, mask):
        size = self.size
        bits = _format_bits(mask)

        def bit(i):
            return (bits >> i) & 1 == 1

        for i in range(6):
            self.set_func(i, 8, bit(i))
        self.set_func(7, 8, bit(6))
        self.set_func(8, 8, bit(7))
        self.set_func(8, 7, bit(8))
        for i in range(9, 15):
            self.set_func(8, 14 - i, bit(i))
        for i in range(8):
            self.set_func(8, size - 1 - i, bit(i))
        for i in range(8, 15):
            self.set_func(size - 15 + i, 8, bit(i))
        self.set_func(size - 8, 8, True)

    def draw_data(self, bits):
        size = self.size
        index = 0
        right = size - 1
        while right > 0:
            if right == 6:  # 第 6 列是竖直定时图形，整列跳过。
                right -= 1
            for vert in range(size):
                for j in range(2):
                    col = right - j
                    upward = ((right + 1) & 2) == 0
                    row = (size - 1 - vert) if upward else vert
                    if not self.func[row][col] and index < len(bits):
                        self.modules[row][col] = bits[index]
                        index += 1
            right -= 2
        if index != len(bits):
            raise QRError("数据位没放完：放了 %d / %d 位" % (index, len(bits)))


def encode(text, version=None):
    """返回 (modules, version, mask)：modules 是 0/1 的方阵（不含静默区）。"""
    payload = text.encode("utf-8")
    if version is None:
        version = choose_version(payload)
    elif version not in ECC_M:
        raise QRError("版本 %s 不在支持范围（1..10）" % version)
    elif len(payload) > data_codeword_count(version) - 2:
        raise QRError("内容 %d 字节放不进版本 %d" % (len(payload), version))

    codewords, _, _, _ = build_codewords(payload, version)
    bits = []
    for word in codewords:
        for i in range(7, -1, -1):
            bits.append((word >> i) & 1)
    bits.extend([0] * REMAINDER_BITS[version])

    canvas = _Canvas(version)
    canvas.draw_fixed()
    canvas.reserve_format()
    canvas.draw_data(bits)

    best = None
    for mask in range(8):
        candidate = _Canvas(version)
        candidate.modules = [row[:] for row in canvas.modules]
        candidate.func = canvas.func
        size = candidate.size
        for r in range(size):
            for c in range(size):
                if not candidate.func[r][c] and _mask_condition(mask, r, c):
                    candidate.modules[r][c] ^= 1
        candidate.draw_format(mask)
        score = _penalty(candidate.modules)
        if best is None or score < best[0]:
            best = (score, mask, candidate.modules)
    _, mask, modules = best
    return modules, version, mask


# ---------------------------------------------------------------- 渲染

def _padded(modules, border):
    size = len(modules)
    width = size + 2 * border
    rows = [[0] * width for _ in range(border)]
    for row in modules:
        rows.append([0] * border + list(row) + [0] * border)
    rows.extend([[0] * width for _ in range(border)])
    return rows


def render_half_blocks(modules, border=2):
    """半块字符：一行文本 = 两行模块，高度减半，扫码时占屏更少。"""
    rows = _padded(modules, border)
    if len(rows) % 2:
        rows.append([0] * len(rows[0]))
    glyphs = {(True, True): "\u2588", (True, False): "\u2580", (False, True): "\u2584", (False, False): " "}
    return "\n".join(
        "".join(glyphs[(bool(rows[r][c]), bool(rows[r + 1][c]))] for c in range(len(rows[0])))
        for r in range(0, len(rows), 2)
    )


def render_ascii(modules, border=2):
    """纯 ASCII：半块字符在某些终端（等宽字体缺字、ssh 客户端重编码）会显示成问号，
    这时候宁可用两倍宽的方块，也别给出一个「看起来是二维码但扫不出来」的东西。"""
    rows = _padded(modules, border)
    return "\n".join("".join("##" if v else "  " for v in row) for row in rows)


def write_png(path, modules, scale=8, border=4):
    """8 位灰度 PNG（静默区 4 模块，规范要求的白边）。纯标准库，供截图/打印/解码核对。"""
    size = len(modules)
    dim = (size + 2 * border) * scale

    def crc(chunk_type, data):
        return struct.pack(">I", zlib.crc32(chunk_type + data) & 0xFFFFFFFF)

    raw = bytearray()
    for y in range(dim):
        raw.append(0)  # 过滤类型 0（None）
        my = y // scale - border
        for x in range(dim):
            mx = x // scale - border
            dark = 0 <= my < size and 0 <= mx < size and modules[my][mx]
            raw.append(0 if dark else 255)

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + crc(kind, data)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", dim, dim, 8, 0, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as handle:
        handle.write(png)


# ---------------------------------------------------------------- 自检

# 由独立实现 segno 生成的金样板（segno.encode(data, error='m')，逐模块取 0/1）。
# 本文件里没有第二份「和实现同源」的期望值：这些字符串只来自外部编码器，
# 所以它能抓到「摆放/掩码/纠错表被我改坏了」这类回归。
GOLDEN = [
    ("nyc.example.com:8443", 2, 6, [
        "1111111011100100101111111",
        "1000001011000100001000001",
        "1011101010011101101011101",
        "1011101000011111001011101",
        "1011101011110000001011101",
        "1000001000100010101000001",
        "1111111010101010101111111",
        "0000000001011111000000000",
        "1001111110001000010010111",
        "0011000000010001100110100",
        "0000111011110111100010101",
        "0111110000100010011000101",
        "1011001100110110101001010",
        "1011110010001011100011110",
        "1100101100100011011001011",
        "1000100011101111011101100",
        "1000111110011000111111100",
        "0000000010010000100011110",
        "1111111011101110101010101",
        "1000001011110101100011001",
        "1011101010110101111110011",
        "1011101010001101001000011",
        "1011101001110101010111011",
        "1000001000011100000101111",
        "1111111010111100110111001",
    ]),
    ("a:1", 1, 4, [
        "111111101100001111111",
        "100000100011101000001",
        "101110100010101011101",
        "101110101110101011101",
        "101110101000101011101",
        "100000101111001000001",
        "111111101010101111111",
        "000000001011100000000",
        "100010111111011111001",
        "000000011001100100000",
        "110101111001001111100",
        "110001010100011011010",
        "011011110010111001011",
        "000000001010111000110",
        "111111101100110000010",
        "100000100111100101011",
        "101110101001001110111",
        "101110100011100101011",
        "101110100101001111100",
        "100000100000011010100",
        "111111101110111000101",
    ]),
    ("nycdesk.example.com:8443", 2, 6, [
        "1111111011011010001111111",
        "1000001011111000101000001",
        "1011101010100110101011101",
        "1011101001000100101011101",
        "1011101010101110101011101",
        "1000001000110010101000001",
        "1111111010101010101111111",
        "0000000000111101100000000",
        "1001111110110000110010111",
        "0000000010110101110110100",
        "0010011110001111110110101",
        "0011110000011000011101101",
        "1101011100010011101101010",
        "1011010011101001100011010",
        "1110101100100101101111111",
        "1001000111101010011101100",
        "1001011010011110111111100",
        "0000000010010010100011110",
        "1111111011101100101010101",
        "1000001010110111100011001",
        "1011101011011001111110000",
        "1011101011101000111000111",
        "1011101000110001010010111",
        "1000001001101001000111111",
        "1111111010010010101101001",
    ]),
    ("signal.example.com:8443", 2, 5, [
        "1111111000010010001111111",
        "1000001010011010101000001",
        "1011101010100010101011101",
        "1011101010001111101011101",
        "1011101001110110101011101",
        "1000001001010100101000001",
        "1111111010101010101111111",
        "0000000010101001000000000",
        "1000001010101101011001110",
        "0100010111011101000111100",
        "0001101011111001001000111",
        "0001010000101001111011011",
        "0100011100001010101001010",
        "1011000111000011000101100",
        "1000111101011011110101111",
        "1001010100110010011111110",
        "1000001100010101111111101",
        "0000000011001010100010010",
        "1111111001110100101010101",
        "1000001000001001100011010",
        "1011101000001101111111111",
        "1011101001100000111001011",
        "1011101001111100110101001",
        "1000001001010010101010001",
        "1111111010001110111001001",
    ]),
    ("code@nyc.example.com:8443", 2, 2, [
        "1111111001011000101111111",
        "1000001001000101001000001",
        "1011101011111010101011101",
        "1011101011010110001011101",
        "1011101010111100001011101",
        "1000001011100111101000001",
        "1111111010101010101111111",
        "0000000011011011100000000",
        "1011111000110111001111100",
        "1110110011111100100100000",
        "1101011010001011011011011",
        "0111100011101011111110010",
        "1101001100111100011011110",
        "1010100100000110110000000",
        "1011111110111101000110011",
        "1010110111110001001000010",
        "1001111101011101111111001",
        "0000000011001110100011000",
        "1111111000000000101011011",
        "1000001011111000100010011",
        "1011101010000101111111100",
        "1011101010111010011010111",
        "1011101011001010100101101",
        "1000001001000001101100001",
        "1111111011000100011010111",
    ]),
    ("ip-10-0-13-7.eu-central-1.compute.internal:8443", 4, 2, [
        "111111100100001010111101001111111",
        "100000100001100110100110101000001",
        "101110101111001110010101001011101",
        "101110101001000000100001001011101",
        "101110101000101110001111101011101",
        "100000101001000000110110101000001",
        "111111101010101010101010101111111",
        "000000001010100010011110100000000",
        "101111100001011001011011101111100",
        "001110000101111011111111101100101",
        "110100101011111111000110000100100",
        "000000000001010011101101001100110",
        "110011111101001010001000010010010",
        "110111000010100101100111101001011",
        "101101110101101110001110111000010",
        "000100010111001100100111110001110",
        "001010111010101101101001000010001",
        "011011011010100010111101111101001",
        "111001111110000110100000011001110",
        "111110001110011000011110001010100",
        "010000101100111100110101010111010",
        "110101011000110111001001101000001",
        "101001110100001000010110100101110",
        "100101001110110010011110010001111",
        "101000100000100001110011111110011",
        "000000001100000011011000100010111",
        "111111100111100101001011101011110",
        "100000101010100011101000100010110",
        "101110101100111010001110111111010",
        "101110101110101100100101000111001",
        "101110101011011110101000111100000",
        "100000100110001100000110000101100",
        "111111101000100101100011110101010",
    ]),
]


def cmd_selftest():
    failures = []

    def check(condition, message):
        if not condition:
            failures.append(message)

    for text, want_version, want_mask, want_rows in GOLDEN:
        modules, version, mask = encode(text)
        actual = ["".join(str(v) for v in row) for row in modules]
        check(actual == want_rows, "%r: 矩阵与金样板不一致（本实现 version=%d mask=%d，金样板 version=%d mask=%d）"
              % (text, version, mask, want_version, want_mask))
        check(version == want_version, "%r: 版本 %d ≠ 金样板 %d" % (text, version, want_version))
        check(mask == want_mask, "%r: 掩码 %d ≠ 金样板 %d" % (text, mask, want_mask))

    # 结构不变量：数据区格数必须**恰好**等于码字位数 + 剩余位。
    # 这条抓到过的真实错误：v7+ 的对齐图形被「已占用就跳过」错剔掉两个，数据区凭空多 40 格，
    # 图能画出来、每个模块都在合法位置，但扫描器读不出来（见 §13 的实测）。
    for version in sorted(ECC_M):
        canvas = _Canvas(version)
        canvas.draw_fixed()
        canvas.reserve_format()
        free = sum(1 for r in range(canvas.size) for c in range(canvas.size) if not canvas.func[r][c])
        need = TOTAL_CODEWORDS[version] * 8 + REMAINDER_BITS[version]
        check(free == need, "版本 %d: 数据区 %d 格 ≠ 码字位 %d" % (version, free, need))
        _, g1_blocks, g1_len, g2_blocks, g2_len = ECC_M[version]
        check(g1_blocks * g1_len + g2_blocks * g2_len == data_codeword_count(version),
              "版本 %d: 纠错表分组容量自相矛盾" % version)

    for text in ["a:1", "127.0.0.1:8443", "x" * 200, "signal.example.com:8443",
                 "a-very-long-subdomain-for-a-self-hosted-signaling-server.example.com:65533"]:
        modules, version, mask = encode(text)
        payload = text.encode("utf-8")
        _, blocks, eccs, ec_per_block = build_codewords(payload, version)
        for index, (block, ecc) in enumerate(zip(blocks, eccs)):
            syndromes = rs_syndromes(block + ecc, ec_per_block)
            check(all(s == 0 for s in syndromes),
                  "%r: 第 %d 块 RS 伴随式非零 %r" % (text, index, syndromes))
        for candidate_mask in range(8):
            bits = _format_bits(candidate_mask)
            # 格式信息 = 5 位数据（纠错级 + 掩码）经 BCH(15,5) 扩展后，再异或 0x5412（规范要求，
            # 避免全零）。所以「数据位」要把那层异或还原回来才可比。
            payload_bits = bits ^ 0x5412
            check((payload_bits >> 10) == ((LEVEL_BITS_M << 3) | candidate_mask),
                  "%r: 格式信息高 5 位与掩码 %d 不符" % (text, candidate_mask))
            # BCH(15,5) 自洽：去掉 0x5412 掩码后，用生成多项式除必须余 0。
            remainder = payload_bits
            for shift in range(14, 9, -1):
                if remainder & (1 << shift):
                    remainder ^= 0x537 << (shift - 10)
            check(remainder == 0, "%r: 格式信息 BCH 余数非零 %r" % (text, remainder))
        check(0 <= mask < 8, "%r: 掩码编号越界 %d" % (text, mask))
        check(len(modules) == version * 4 + 17, "%r: 尺寸与版本不自洽" % text)
        # 渲染不能吃掉模块：半块图每行两行模块，行数必须是矩阵行数的一半（含静默区）。
        half = render_half_blocks(modules).splitlines()
        padded = len(modules) + 2 * 2
        check(len(half) == (padded + 1) // 2, "%r: 半块渲染行数 %d 与矩阵 %d 不符" % (text, len(half), padded))
        check(render_ascii(modules).count("##") == sum(sum(row) for row in modules),
              "%r: ASCII 渲染的深色模块数与矩阵不符" % text)

    if failures:
        for message in failures:
            print("FAIL  " + message)
        print("connect-qr selftest: FAIL（%d 项）" % len(failures))
        return 1
    print("connect-qr selftest: PASS（金样板 %d 条 + 数据区格数/RS 伴随式/格式信息 BCH/渲染行数）" % len(GOLDEN))
    return 0


# ---------------------------------------------------------------- 入口

def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="connect-qr.py",
        description="把一条短字符串渲染成终端二维码（纯标准库）。",
    )
    parser.add_argument("--text", help="要编码的内容（通常是 host:port）")
    parser.add_argument("--ascii", action="store_true", help="用两倍宽的 ASCII 方块，不用半块字符")
    parser.add_argument("--png", metavar="PATH", help="同时写一份 PNG（8 位灰度，静默区 4 模块）")
    parser.add_argument("--scale", type=int, default=8, help="PNG 每模块像素数（默认 8）")
    parser.add_argument("--version", type=int, help="强制版本 1..10（默认按内容自动选最小版本）")
    parser.add_argument("--digest", action="store_true", help="只打印矩阵的 SHA-256（核对用，不渲染）")
    parser.add_argument("--selftest", action="store_true", help="跑内置自检（不编码外部输入）")
    args = parser.parse_args(argv)

    if args.selftest:
        return cmd_selftest()
    if args.text is None:
        parser.error("需要 --text（或用 --selftest）")

    try:
        modules, version, mask = encode(args.text, args.version)
    except QRError as error:
        print("connect-qr: %s" % error, file=sys.stderr)
        return 2
    if args.digest:
        rows = "\n".join("".join(str(v) for v in row) for row in modules)
        print("%s version=%d mask=%d" % (hashlib.sha256(rows.encode()).hexdigest(), version, mask))
        return 0
    if args.png:
        try:
            write_png(args.png, modules, scale=max(1, args.scale))
        except OSError as error:
            print("connect-qr: 写 PNG 失败：%s" % error, file=sys.stderr)
            return 1
    art = render_ascii(modules) if args.ascii else render_half_blocks(modules)
    try:
        print(art)
    except UnicodeEncodeError:
        # 控制台编码放不下半块字符（Windows 的 GBK 控制台、LANG=C 的 ssh 会话）时退成两倍宽的
        # ASCII 方块：宁可图宽一倍，也不能让安装脚本在最后一步因为打印二维码而崩掉。
        print(render_ascii(modules))
    return 0


if __name__ == "__main__":
    sys.exit(main())
