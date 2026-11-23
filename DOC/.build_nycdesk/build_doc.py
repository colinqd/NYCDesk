from pathlib import Path
from docx import Document
from docx.shared import Pt, Cm, RGBColor
from docx.enum.text import WD_ALIGN_PARAGRAPH
from docx.enum.section import WD_SECTION
from docx.enum.table import WD_TABLE_ALIGNMENT, WD_ALIGN_VERTICAL
from docx.oxml import OxmlElement
from docx.oxml.ns import qn
from PIL import Image, ImageDraw, ImageFont

OUT = Path(r'D:\MyProg\NYCDesk\DOC\NYCDesk-开发文档-v1.0.docx')
BUILD = Path(r'D:\MyProg\NYCDesk\DOC\.build_nycdesk')
IMG = BUILD / 'architecture.png'
BUILD.mkdir(parents=True, exist_ok=True)

BLACK = RGBColor(0, 0, 0)
GRAY = RGBColor(0x59, 0x59, 0x59)

doc = Document()
doc.core_properties.title = 'NYCDesk 开发文档 v1.0'
doc.core_properties.author = 'NYCDesk 项目组'
doc.core_properties.subject = 'CAD 远程桌面：显示正确性优先的架构、流程与实施计划'
doc.core_properties.comments = '内部开发文档'


def set_run_font(run, east='宋体', ascii_font='Times New Roman', size=12, bold=False, color=BLACK):
    run.font.name = ascii_font
    run.font.size = Pt(size)
    run.font.bold = bold
    run.font.color.rgb = color
    rPr = run._element.get_or_add_rPr()
    rFonts = rPr.find(qn('w:rFonts'))
    if rFonts is None:
        rFonts = OxmlElement('w:rFonts')
        rPr.append(rFonts)
    rFonts.set(qn('w:eastAsia'), east)
    rFonts.set(qn('w:ascii'), ascii_font)
    rFonts.set(qn('w:hAnsi'), ascii_font)


def set_style_font(style, east, ascii_font, size, bold=False):
    style.font.name = ascii_font
    style.font.size = Pt(size)
    style.font.bold = bold
    style.font.color.rgb = BLACK
    rPr = style.element.find(qn('w:rPr'))
    if rPr is None:
        rPr = OxmlElement('w:rPr')
        style.element.append(rPr)
    rFonts = rPr.find(qn('w:rFonts'))
    if rFonts is None:
        rFonts = OxmlElement('w:rFonts')
        rPr.append(rFonts)
    rFonts.set(qn('w:eastAsia'), east)
    rFonts.set(qn('w:ascii'), ascii_font)
    rFonts.set(qn('w:hAnsi'), ascii_font)


def setup_section(section):
    section.page_width = Cm(21.0)
    section.page_height = Cm(29.7)
    section.top_margin = Cm(2.5)
    section.bottom_margin = Cm(2.5)
    section.left_margin = Cm(2.5)
    section.right_margin = Cm(2.5)


setup_section(doc.sections[0])

# Normal
normal = doc.styles['Normal']
set_style_font(normal, '宋体', 'Times New Roman', 12, False)
normal.paragraph_format.line_spacing = 1.5
normal.paragraph_format.space_before = Pt(0)
normal.paragraph_format.space_after = Pt(0)
normal.paragraph_format.first_line_indent = Pt(24)
normal.paragraph_format.alignment = WD_ALIGN_PARAGRAPH.JUSTIFY

# Title / Subtitle
title_style = doc.styles['Title']
set_style_font(title_style, '黑体', 'Times New Roman', 18, True)
title_style.paragraph_format.alignment = WD_ALIGN_PARAGRAPH.CENTER
title_style.paragraph_format.space_before = Pt(0)
title_style.paragraph_format.space_after = Pt(18)
title_style.paragraph_format.first_line_indent = Pt(0)

subtitle_style = doc.styles['Subtitle']
set_style_font(subtitle_style, '楷体', 'Times New Roman', 12, False)
subtitle_style.paragraph_format.alignment = WD_ALIGN_PARAGRAPH.CENTER
subtitle_style.paragraph_format.space_before = Pt(0)
subtitle_style.paragraph_format.space_after = Pt(12)
subtitle_style.paragraph_format.first_line_indent = Pt(0)

# Headings
for name, size, before, after in [
    ('Heading 1', 16, 14, 6),
    ('Heading 2', 14, 11, 5),
    ('Heading 3', 12, 9, 4),
]:
    st = doc.styles[name]
    set_style_font(st, '黑体', 'Times New Roman', size, True)
    st.paragraph_format.space_before = Pt(before)
    st.paragraph_format.space_after = Pt(after)
    st.paragraph_format.first_line_indent = Pt(0)
    st.paragraph_format.keep_with_next = True
    st.paragraph_format.line_spacing = 1.2

# Caption
cap = doc.styles['Caption']
set_style_font(cap, '宋体', 'Times New Roman', 10.5, False)
cap.paragraph_format.alignment = WD_ALIGN_PARAGRAPH.CENTER
cap.paragraph_format.first_line_indent = Pt(0)
cap.paragraph_format.line_spacing = 1.0

# List Bullet
lb = doc.styles['List Bullet']
set_style_font(lb, '宋体', 'Times New Roman', 12, False)
lb.paragraph_format.first_line_indent = Pt(0)
lb.paragraph_format.left_indent = Pt(24)
lb.paragraph_format.space_before = Pt(0)
lb.paragraph_format.space_after = Pt(0)
lb.paragraph_format.line_spacing = 1.5

# ===== Helpers =====
table_no = 0


def p_text(text, bold=False, align=WD_ALIGN_PARAGRAPH.JUSTIFY, indent=True,
           size=12, east='宋体', ascii_font='Times New Roman', space_before=0,
           space_after=0, keep_with_next=False):
    p = doc.add_paragraph()
    p.alignment = align
    p.paragraph_format.first_line_indent = Pt(24) if indent else Pt(0)
    p.paragraph_format.space_before = Pt(space_before)
    p.paragraph_format.space_after = Pt(space_after)
    p.paragraph_format.keep_with_next = keep_with_next
    r = p.add_run(text)
    set_run_font(r, east, ascii_font, size, bold)
    return p


def body(text, space_before=0):
    return p_text(text, False, WD_ALIGN_PARAGRAPH.JUSTIFY, True, 12, '宋体', 'Times New Roman',
                  space_before, 0)


def body_bold_prefix(prefix, text):
    p = doc.add_paragraph()
    p.alignment = WD_ALIGN_PARAGRAPH.JUSTIFY
    p.paragraph_format.first_line_indent = Pt(24)
    r1 = p.add_run(prefix)
    set_run_font(r1, '宋体', 'Times New Roman', 12, True)
    r2 = p.add_run(text)
    set_run_font(r2, '宋体', 'Times New Roman', 12, False)
    return p


def bullet(text):
    p = doc.add_paragraph(style='List Bullet')
    p.paragraph_format.first_line_indent = Pt(0)
    p.paragraph_format.left_indent = Pt(24)
    r = p.add_run(text)
    set_run_font(r, '宋体', 'Times New Roman', 12, False)
    return p


def h1(text, first=False):
    if not first:
        doc.add_page_break()
    p = doc.add_heading(text, level=1)
    return p


def h2(text):
    return doc.add_heading(text, level=2)


def h3(text):
    return doc.add_heading(text, level=3)


def table_caption(text):
    global table_no
    table_no += 1
    p = doc.add_paragraph()
    p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    p.paragraph_format.first_line_indent = Pt(0)
    p.paragraph_format.space_before = Pt(6)
    p.paragraph_format.space_after = Pt(4)
    p.paragraph_format.keep_with_next = True
    r = p.add_run(f'表{table_no} {text}')
    set_run_font(r, '宋体', 'Times New Roman', 10.5, False)
    return p


def figure_caption(text):
    p = doc.add_paragraph()
    p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    p.paragraph_format.first_line_indent = Pt(0)
    p.paragraph_format.space_before = Pt(4)
    p.paragraph_format.space_after = Pt(6)
    r = p.add_run(text)
    set_run_font(r, '宋体', 'Times New Roman', 10.5, False)
    return p


def fill_cell(cell, text, bold=False, align=WD_ALIGN_PARAGRAPH.LEFT, size=10.5):
    cell.text = ''
    p = cell.paragraphs[0]
    p.alignment = align
    p.paragraph_format.first_line_indent = Pt(0)
    p.paragraph_format.left_indent = Pt(0)
    p.paragraph_format.right_indent = Pt(0)
    p.paragraph_format.space_before = Pt(0)
    p.paragraph_format.space_after = Pt(0)
    p.paragraph_format.line_spacing = 1.0
    lines = str(text).split('\n')
    for i, line in enumerate(lines):
        if i:
            p.add_run().add_break()
        r = p.add_run(line)
        set_run_font(r, '宋体', 'Times New Roman', size, bold)
    cell.vertical_alignment = WD_ALIGN_VERTICAL.CENTER


def add_table(headers, rows, caption, widths=None, aligns=None, font_size=10.5):
    table_caption(caption)
    ncols = len(headers)
    table = doc.add_table(rows=1, cols=ncols)
    table.style = 'Table Grid'
    table.alignment = WD_TABLE_ALIGNMENT.CENTER
    table.autofit = False

    if widths is None:
        widths = [16.0 / ncols] * ncols
    table.width = Cm(sum(widths))
    for i, w in enumerate(widths):
        table.columns[i].width = Cm(w)

    # cell margins 0.19cm
    tblPr = table._tbl.tblPr
    mar = OxmlElement('w:tblCellMar')
    for side in ('top', 'left', 'bottom', 'right'):
        el = OxmlElement(f'w:{side}')
        el.set(qn('w:w'), '108')
        el.set(qn('w:type'), 'dxa')
        mar.append(el)
    tblPr.append(mar)

    # header
    for i, htext in enumerate(headers):
        cell = table.rows[0].cells[i]
        cell.width = Cm(widths[i])
        fill_cell(cell, htext, True, WD_ALIGN_PARAGRAPH.CENTER, font_size)
        tcPr = cell._tc.get_or_add_tcPr()
        shd = OxmlElement('w:shd')
        shd.set(qn('w:fill'), 'D9D9D9')
        tcPr.append(shd)

    trPr = table.rows[0]._tr.get_or_add_trPr()
    trPr.append(OxmlElement('w:tblHeader'))
    trPr.append(OxmlElement('w:cantSplit'))

    if aligns is None:
        aligns = ['center'] + ['left'] * (ncols - 1)

    for row in rows:
        cells = table.add_row().cells
        trPr2 = table.rows[-1]._tr.get_or_add_trPr()
        trPr2.append(OxmlElement('w:cantSplit'))
        for i, val in enumerate(row):
            cells[i].width = Cm(widths[i])
            al = {'center': WD_ALIGN_PARAGRAPH.CENTER,
                  'left': WD_ALIGN_PARAGRAPH.LEFT,
                  'right': WD_ALIGN_PARAGRAPH.RIGHT}.get(aligns[i], WD_ALIGN_PARAGRAPH.LEFT)
            fill_cell(cells[i], val, False, al, font_size)
    return table


def add_page_number_footer(section, start_one=False):
    section.footer.is_linked_to_previous = False
    fp = section.footer.paragraphs[0]
    fp.alignment = WD_ALIGN_PARAGRAPH.CENTER
    fp.paragraph_format.first_line_indent = Pt(0)
    run = fp.add_run()
    set_run_font(run, '宋体', 'Times New Roman', 10.5, False)
    fld1 = OxmlElement('w:fldChar')
    fld1.set(qn('w:fldCharType'), 'begin')
    instr = OxmlElement('w:instrText')
    instr.set(qn('xml:space'), 'preserve')
    instr.text = ' PAGE '
    fld2 = OxmlElement('w:fldChar')
    fld2.set(qn('w:fldCharType'), 'separate')
    t = OxmlElement('w:t')
    t.text = '1'
    fld3 = OxmlElement('w:fldChar')
    fld3.set(qn('w:fldCharType'), 'end')
    run._r.append(fld1)
    run._r.append(instr)
    run._r.append(fld2)
    run._r.append(t)
    run._r.append(fld3)
    if start_one:
        pgNumType = OxmlElement('w:pgNumType')
        pgNumType.set(qn('w:start'), '1')
        section._sectPr.append(pgNumType)


def make_architecture_image():
    W, H = 2000, 1150
    img = Image.new('RGB', (W, H), 'white')
    d = ImageDraw.Draw(img)
    f_title = ImageFont.truetype(r'C:\Windows\Fonts\simhei.ttf', 48)
    f_box = ImageFont.truetype(r'C:\Windows\Fonts\msyh.ttc', 27)
    f_small = ImageFont.truetype(r'C:\Windows\Fonts\msyh.ttc', 22)
    f_label = ImageFont.truetype(r'C:\Windows\Fonts\msyh.ttc', 24)

    d.text((80, 42), 'NYCDesk 总体架构（P0 基线）', font=f_title, fill='#102a56')

    def box(xy, title, lines, fill, outline):
        d.rounded_rectangle(xy, radius=18, fill=fill, outline=outline, width=3)
        x1, y1, x2, y2 = xy
        d.text((x1 + 22, y1 + 14), title, font=f_box, fill='#102a56')
        y = y1 + 56
        for line in lines:
            d.text((x1 + 22, y), line, font=f_small, fill='#334155')
            y += 30

    # Host
    d.rounded_rectangle((60, 130, 940, 850), radius=24, fill='#f3f7ff', outline='#1d4ed8', width=3)
    d.text((84, 146), 'Windows / Linux 被控端（物理控制台交互会话）', font=f_box, fill='#102a56')

    box((90, 200, 910, 300), '应用层', ['SolidWorks / 微信 / Office / 浏览器 / 视频'], '#ffffff', '#c9d8ef')
    box((90, 320, 910, 430), 'Capture 捕获（默认全桌面）',
        ['WGC 显示器 → DXGI Desktop Duplication', 'WGC 窗口（可选）→ GDI 桌面（仅兜底）'], '#ffffff', '#c9d8ef')
    box((90, 450, 910, 540), 'GPU Convert / Encode',
        ['BGRA → NV12 / P010 / 4:4:4', 'NVENC / AMF / QSV / Media Foundation'], '#ffffff', '#c9d8ef')
    box((90, 560, 910, 650), 'Transport 传输',
        ['UDP 媒体：分片 + FEC + NACK', 'TCP/TLS 控制：认证 / 输入 / 会话'], '#ffffff', '#c9d8ef')
    box((90, 670, 910, 820), 'Input 输入注入',
        ['SendInput：相对鼠标 / 扫描码键盘', '中键旋转、滚轮缩放、Ctrl+中键平移'], '#ffffff', '#c9d8ef')

    # Client
    d.rounded_rectangle((1060, 130, 1940, 850), radius=24, fill='#f2fbf8', outline='#0f766e', width=3)
    d.text((1084, 146), 'Windows / Linux / Android 主控端', font=f_box, fill='#102a56')

    box((1090, 200, 1910, 300), 'Jitter Buffer', ['1–3 帧（CAD） / 3–8 帧（Office）'], '#ffffff', '#b7d6cf')
    box((1090, 320, 1910, 420), 'Decode 硬解',
        ['D3D11VA / VAAPI / MediaCodec'], '#ffffff', '#b7d6cf')
    box((1090, 440, 1910, 530), 'Render 上屏',
        ['GPU Present / Flutter 原生纹理', '不经过 Canvas / JPEG 二次编码'], '#ffffff', '#b7d6cf')
    box((1090, 550, 1910, 640), 'Input 采集',
        ['相对鼠标 / 绝对鼠标 / 触摸', '扫描码键盘 / 软键盘 / 手势'], '#ffffff', '#b7d6cf')
    box((1090, 660, 1910, 820), 'Session 会话',
        ['idle → connecting → connected', '→ reconnecting → closed'], '#ffffff', '#b7d6cf')

    # Arrows
    d.line((940, 490, 1060, 490), fill='#1d4ed8', width=5)
    d.polygon([(1060, 490), (1038, 478), (1038, 502)], fill='#1d4ed8')
    d.text((948, 452), '视频流', font=f_label, fill='#1d4ed8')

    d.line((1060, 600, 940, 600), fill='#0f766e', width=5)
    d.polygon([(940, 600), (962, 588), (962, 612)], fill='#0f766e')
    d.text((948, 626), '输入事件', font=f_label, fill='#0f766e')

    # Signaling
    d.rounded_rectangle((560, 920, 1440, 1090), radius=18, fill='#fffaf0', outline='#b45309', width=3)
    d.text((584, 936), '直连与信令（同一套会话/协议/状态机）', font=f_box, fill='#7c2d12')
    d.text((584, 982), '直连：IP:port + 密码；信令：WSS + 配对码 + 候选交换 + 中继兜底', font=f_small, fill='#7c2d12')
    d.text((584, 1020), '信令服务器 Go：Linux/Windows 二进制；Android 前台服务 APK（仅信令+STUN）', font=f_small, fill='#7c2d12')
    d.line((500, 850, 700, 920), fill='#b45309', width=3)
    d.line((1500, 850, 1300, 920), fill='#b45309', width=3)

    img.save(IMG, dpi=(300, 300))


make_architecture_image()

# ===== Cover =====
p = doc.add_paragraph()
p.alignment = WD_ALIGN_PARAGRAPH.CENTER
p.paragraph_format.first_line_indent = Pt(0)
p.paragraph_format.space_before = Pt(150)
r = p.add_run('NYCDesk')
set_run_font(r, '黑体', 'Times New Roman', 24, True)

p = doc.add_paragraph()
p.alignment = WD_ALIGN_PARAGRAPH.CENTER
p.paragraph_format.first_line_indent = Pt(0)
p.paragraph_format.space_before = Pt(10)
r = p.add_run('CAD 远程桌面开发文档')
set_run_font(r, '黑体', 'Times New Roman', 18, True)

p = doc.add_paragraph()
p.alignment = WD_ALIGN_PARAGRAPH.CENTER
p.paragraph_format.first_line_indent = Pt(0)
p.paragraph_format.space_before = Pt(12)
r = p.add_run('显示正确性优先的架构、流程与实施计划')
set_run_font(r, '楷体', 'Times New Roman', 12, False)

p = doc.add_paragraph()
p.alignment = WD_ALIGN_PARAGRAPH.CENTER
p.paragraph_format.first_line_indent = Pt(0)
p.paragraph_format.space_before = Pt(80)
r = p.add_run('版本 v1.0')
set_run_font(r, '宋体', 'Times New Roman', 12, False)

p = doc.add_paragraph()
p.alignment = WD_ALIGN_PARAGRAPH.CENTER
p.paragraph_format.first_line_indent = Pt(0)
p.paragraph_format.space_before = Pt(6)
r = p.add_run('2026 年 11 月 21 日')
set_run_font(r, '宋体', 'Times New Roman', 12, False)

p = doc.add_paragraph()
p.alignment = WD_ALIGN_PARAGRAPH.CENTER
p.paragraph_format.first_line_indent = Pt(0)
p.paragraph_format.space_before = Pt(24)
r = p.add_run('内部开发文档')
set_run_font(r, '宋体', 'Times New Roman', 10.5, False)

# ===== Document info section =====
sec2 = doc.add_section(WD_SECTION.NEW_PAGE)
setup_section(sec2)

h1('文档信息', first=True)

add_table(
    ['项目', '内容'],
    [
        ['文档名称', 'NYCDesk 开发文档'],
        ['文档编号', 'NYCDesk-DEV-001'],
        ['版本', 'v1.0'],
        ['状态', '开发基线（P0 待执行）'],
        ['编制日期', '2026-11-21'],
        ['适用项目', 'NYCDesk（承接 YCDesk v3.1 的 CAD 目标）'],
        ['读者', '项目负责人、客户端/服务端开发、测试、安全评审'],
        ['保密级别', '内部'],
    ],
    '文档信息',
    widths=[3.6, 12.4],
    aligns=['center', 'left'],
)

add_table(
    ['版本', '日期', '修订内容', '编制'],
    [
        ['v1.0', '2026-11-21',
         '建立新的开发基线：把 SolidWorks/微信可见性、黑屏/无显示器可用列为 P0；画质后置；明确捕获路径、会话模型与直连/信令统一架构。',
         '项目组'],
    ],
    '修订记录',
    widths=[1.8, 2.8, 9.6, 1.8],
    aligns=['center', 'center', 'left', 'center'],
)

body('编制说明：本文以 D:\\MyProg\\NYCDesk\\DOC 下的既有实施计划、spec、tasks、checklist 为输入，结合 D:\\MyProg\\YCDesk 旧版源码的实测缺口，重新确定 P0 范围。文中“建议”“待确认”项不视为已冻结决策。')

doc.add_page_break()

# ===== TOC =====
p = doc.add_paragraph()
p.alignment = WD_ALIGN_PARAGRAPH.LEFT
p.paragraph_format.first_line_indent = Pt(0)
p.paragraph_format.space_before = Pt(0)
p.paragraph_format.space_after = Pt(12)
r = p.add_run('目录')
set_run_font(r, '黑体', 'Times New Roman', 16, True)

p = doc.add_paragraph()
p.paragraph_format.first_line_indent = Pt(0)
p.paragraph_format.line_spacing = 1.0
run = p.add_run()
set_run_font(run, '宋体', 'Times New Roman', 12, False)
fld1 = OxmlElement('w:fldChar')
fld1.set(qn('w:fldCharType'), 'begin')
instr = OxmlElement('w:instrText')
instr.set(qn('xml:space'), 'preserve')
instr.text = 'TOC \\o "1-2" \\h \\z \\u'
fld2 = OxmlElement('w:fldChar')
fld2.set(qn('w:fldCharType'), 'separate')
t = OxmlElement('w:t')
t.text = '右键更新目录'
fld3 = OxmlElement('w:fldChar')
fld3.set(qn('w:fldCharType'), 'end')
run._r.append(fld1)
run._r.append(instr)
run._r.append(fld2)
run._r.append(t)
run._r.append(fld3)

# update fields on open
settings = doc.settings.element
updateFields = OxmlElement('w:updateFields')
updateFields.set(qn('w:val'), 'true')
settings.append(updateFields)

# ===== Body section =====
sec3 = doc.add_section(WD_SECTION.NEW_PAGE)
setup_section(sec3)
add_page_number_footer(sec3, start_one=True)

# Chapter 1
h1('1 文档定位与决策摘要', first=True)

h2('1.1 文档目的')
body('本文是 NYCDesk 的新开发基线，不是对 YCDesk 0.2.1 的增量修补。它把“能正常显示 SolidWorks、微信，并在显示器关闭/无显示器时仍能显示桌面”列为 P0 生死门，把分辨率、帧率、4:4:4、低延迟等画质指标后置到 P2/P3。文档给出总体架构、模块边界、关键流程、协议接口、实施计划和验收矩阵，供开发、测试与安全评审直接使用。')

h2('1.2 读者与使用方式')
body('项目负责人重点阅读第 3、12、13、14 章，用于确定范围、资源和 Go/No-Go；客户端与服务端开发重点阅读第 4 至 11 章；测试重点阅读第 13 章与附录 B；安全评审重点阅读第 11 章和第 6.4 节。文中标注“建议”的内容尚未冻结，标注“待确认”的内容需要产品负责人拍板。')

h2('1.3 核心结论')
body_bold_prefix('第一，', '远程桌面传的是屏幕像素，不理解 SolidWorks。因此不存在“适配 SolidWorks”的软件接口问题，只有“这条像素管线能不能把 GPU 合成后的画面抓到、传清、传及时”的问题。')
body_bold_prefix('第二，', '被控端必须捕获物理控制台的交互用户会话。RDP 会创建虚拟显示会话，SolidWorks 可能黑视口或禁用硬件加速；Session 0 的服务看不到交互桌面；GDI/BitBlt 抓不到 GPU 合成表面。这三条是普通远程桌面黑屏的主要根因。')
body_bold_prefix('第三，', '默认抓整个桌面，而不是只抓单个应用窗口。捕获顺序为 WGC 显示器、DXGI Desktop Duplication、WGC 窗口、GDI 桌面兜底；连续黑帧自动回退，保证会话不黑死。')
body_bold_prefix('第四，', '“黑屏”要拆成显示器关闭/息屏、无显示器/合盖、Windows 锁屏三类。前两类可以通过阻止休眠、dummy plug 或虚拟显示器解决；锁屏属于安全桌面，用户态进程原则上抓不到，v1 建议采用“不锁屏 + 自动登录”，锁屏只显示状态，不做实时抓取。')
body_bold_prefix('第五，', '直连与信令共用一套会话状态机、一套控制协议、一套媒体协议，只在“如何找到对端”上不同。CAD 与 Office 共用一套客户端，通过两套 profile 调参数，不发布两个产品。')
body_bold_prefix('第六，', 'P0 只验收“看得见、能操作、黑屏/无头能恢复”，1080p30 可读可用即可。1440p60、4K、4:4:4、端到端小于 80ms 放到 P2/P3，不作为 P0 阻塞条件。')

h2('1.4 与既有文件的关系')
add_table(
    ['既有文件/代码', '本文件如何处理'],
    [
        ['YCDesk 0.2.1 源码', '冻结，不再扩展。保留其协议、输入、文件分块等经验，但不再围绕 Electron/WebRTC 旧架构加功能。'],
        ['YCDesk v3.1 实施计划', '沿用平台矩阵、单客户端双 profile、AI 团队与 5–7 个月口径；本文件调整 P0 范围，把 Android 信令、锁屏解锁后移。'],
        ['v3-cad-ai/spec.md、tasks.md、checklist.md', '作为需求与任务输入；本文件把“可见性/黑屏”细化为可执行架构与验收项。'],
        ['本文件', '冲突时以本文件为准；未覆盖的细节回查既有 spec/tasks。'],
    ],
    '既有文件与本文件的关系',
    widths=[5.0, 11.0],
    aligns=['left', 'left'],
)

# Chapter 2
h1('2 现状诊断与重规划理由')

h2('2.1 旧版为什么偏离')
body('旧版的问题不是“功能做错了”，而是“把远程桌面做成了平台”。文件传输、剪贴板、音频、多屏、Windows 服务、凭据提供程序、自动解锁、Web 控制台、自定义 JPEG/RLE 差分、两套 WebRTC 编排，每一个功能都横跨 UI、会话、传输、原生四层。结果是代码规模约 3.5 万行 TS/JS、连接状态 13 个、IPC 通道 119 个、数据通道 5 个，而最核心的“画面是否可见、输入是否跟手”反而没有被单独验证。')
body('复杂度膨胀的直接原因，是此前把文件、剪贴板、音频、多屏、无人值守全部纳入 v1。每增加一个跨平台功能，就要在 Windows、Linux、Android 三端各做一遍，并在两套 WebRTC 编排里各接一遍。对 CAD 场景而言，这些功能不是第一优先级，却先把媒体主链路拖垮了。')

h2('2.2 普通远程桌面为什么看不到 SolidWorks 和微信')
body('SolidWorks 的 3D 视口由 GPU/OpenGL 渲染，微信等应用也大量使用 GPU 合成或硬件加速窗口。普通远程桌面常见的黑屏，不是应用 bug，而是捕获路径或会话模型不对。')
add_table(
    ['现象', '常见根因', '本方案对策'],
    [
        ['菜单和工具栏正常，3D 视口黑或空白', 'GDI/BitBlt 或旧镜像驱动读不到 GPU/OpenGL 合成表面', 'WGC 或 DXGI 抓 DWM 合成后的桌面；不用 GDI 作为主路径'],
        ['通过 RDP 连上后黑屏、报错或 RealView 变灰', 'RDP 虚拟显示驱动改变 OpenGL 能力，SolidWorks 可能禁用硬件加速', '捕获物理控制台会话；被控端不使用 RDP；远程访问用本产品'],
        ['服务后台运行黑屏', 'Session 0 隔离，服务看不到交互桌面', '媒体引擎跑用户会话；服务只做特权操作'],
        ['笔记本双显卡黑屏或花屏', '渲染在独显、合成在集显，抓错 adapter', 'WGC 窗口优先；显示器捕获做 fallback；双显卡矩阵测试'],
        ['HDR/10bit 桌面颜色发灰或过曝', '捕获到 FP16，未做 tone mapping', 'P0 可先关闭 HDR；P2 做 HDR→SDR tone mapping'],
        ['受保护窗口黑屏', 'HDCP 或 SetWindowDisplayAffinity', '不绕过保护；显示占位说明；SolidWorks 通常不启用'],
    ],
    '普通远程桌面黑屏的常见根因',
    widths=[4.6, 6.4, 5.0],
    aligns=['left', 'left', 'left'],
)

h2('2.3 必须坚持的三条铁律')
body_bold_prefix('铁律一，', '像素本质。不要为 SolidWorks、微信分别写采集适配器；统一走“GPU 合成桌面 → 捕获 → 编码 → 解码 → 上屏”，应用差异只体现在测试矩阵。')
body_bold_prefix('铁律二，', '物理控制台。媒体引擎运行在已登录用户的交互会话里；Windows 服务只做开机自启、解锁等特权操作，不搬运视频。被控端一旦用 RDP 登录，物理控制台会被锁到登录界面，捕获端只能看到锁屏。')
body_bold_prefix('铁律三，', '默认全桌面。单窗口捕获会漏掉弹窗、菜单、任务栏和跨窗口拖拽；只有全桌面捕获才像“本地桌面”。WGC 窗口只作为双显卡或单窗口优化的可选路径。')

h2('2.4 重规划后的边界')
body('新的边界是：一套 UI、一套会话、一套协议、两套 profile、一个原生媒体核心。P0 只做画面、输入、直连、密码、单显示器；信令、三端客户端、剪贴板、文件、音频、多屏、无人值守按阶段加入。任何新增功能必须先证明不破坏“可见性、输入、黑屏恢复”三条主链路。')

# Chapter 3
h1('3 目标、场景与范围')

h2('3.1 产品目标')
body('NYCDesk 的目标是一个可在 Windows、Linux、Android 上使用的远程桌面控制程序，支持直连与信令服务器两种连接模式，并能在局域网或可控公网下正常显示、操作 SolidWorks 这类 CAD/3D 软件，同时兼容普通办公远程桌面。Windows/Linux 同时支持主控与被控；Android v1 仅主控。')

h2('3.2 典型场景')
add_table(
    ['场景', '描述', '关键约束'],
    [
        ['同机房/局域网直连', '工作站运行 SolidWorks，笔记本或平板直接连 IP:端口，查看和操作模型。', '有线或 5GHz；P0 1080p30；P2 1440p60；端到端小于 80ms。'],
        ['跨公网信令', '设备注册到信令服务器，输入配对码建立连接；直连失败走中继。', '上行 20Mbps 以上；RTT 尽量小于 40ms；中继带宽要计费。'],
        ['显示器关闭/无头', '工作站放在机房，不接显示器或显示器关闭，远程仍要看到桌面。', '阻止休眠；HDMI/DP dummy plug 或虚拟显示器；保留 2560×1440。'],
        ['普通办公远程', '文档、网页、微信、视频等日常办公。', '1080p30、2–8Mbps；剪贴板/文件可选；可与 CAD 共用客户端。'],
    ],
    '典型使用场景',
    widths=[3.6, 7.0, 5.4],
    aligns=['left', 'left', 'left'],
)

h2('3.3 平台与角色矩阵')
add_table(
    ['平台', '主控', '被控', 'v1 说明'],
    [
        ['Windows 10/11', '支持', '支持', 'CAD 主战场；WGC/DXGI 捕获；NVENC/AMF/QSV/MF 编码；SendInput 注入。'],
        ['Linux（X11）', '支持', '支持', 'X11 捕获/输入；VAAPI 编码；Wayland 暂不支持。'],
        ['Android', '支持', '不支持', '仅主控；MediaCodec 硬解；触摸/虚拟鼠标/软键盘；v2 再评估被控。'],
    ],
    '平台与角色矩阵',
    widths=[3.6, 2.4, 2.4, 7.6],
    aligns=['left', 'center', 'center', 'left'],
)

h2('3.4 功能分级')
add_table(
    ['阶段', '周期', '范围', '出口标准'],
    [
        ['P0 可见性/黑屏', '第 0–3 周', 'WGC/DXGI 捕获、全桌面、黑帧回退、显示器关闭/无头、直连、输入、1080p30。', 'SolidWorks/微信可见；黑屏/无头可恢复；30 分钟稳定。'],
        ['P1 核心', '第 4–10 周', 'Win/Linux/Android 客户端、信令服务器（Win/Linux）、密码、重连、托盘。', '三端可连；直连/信令均可建立会话。'],
        ['P2 CAD/办公', '第 11–16 周', '硬件编码、1440p60、UDP/FEC、剪贴板、文件、多屏、音频（可选）、Android 信令 APK。', '1440p60 可读可用；办公功能回归通过。'],
        ['P3 加固', '第 17–22 周', '锁屏解锁（可选）、无人值守、4K/HDR、安全硬化。', '安全评审通过；锁屏链路可演示。'],
        ['P4 发布', '第 23–30 周', '连接矩阵、长稳、签名、安装/升级/回滚、文档。', 'v1 发布包与验收报告。'],
    ],
    '功能分级与阶段出口',
    widths=[3.2, 2.4, 6.6, 3.8],
    aligns=['left', 'center', 'left', 'left'],
)

h2('3.5 非目标')
body('以下内容明确不在 v1 范围：实时查看/操作 Windows 安全桌面与 UAC 画面；Android 被控；Linux Wayland 与登录前采集；同时多路 4K 多屏；双向语音/麦克风；Web 控制台、账号体系、云中转计费；打印/USB 重定向。把它们放进 v1 会重新走回“平台化”的老路。')

h2('3.6 硬约束')
body('被控端必须有人登录物理控制台；被控端不得同时使用 RDP；Windows 被控端需要可用的 GPU 与驱动；局域网建议有线或 5GHz；跨公网需要可用上行带宽与可控 NAT；Windows 服务/凭据提供程序必须通过外部安全评审；发布包需要代码签名。')

# Chapter 4
h1('4 总体架构')

h2('4.1 架构原则')
body('架构只保留一条主链路：捕获、编码、传输、解码、上屏；输入走独立低延迟通道；控制消息走可靠通道。直连和信令是同一个 Transport 接口的两个发现方式，不是两套产品。CAD 和 Office 是同一个会话的两个 profile，不是两个安装包。原生代码只出现在 OS 边界：Windows 的 WGC/DXGI/NVENC/SendInput，Linux 的 X11/VAAPI/XTest，Android 的 MediaCodec/SurfaceView。')

h2('4.2 分层与模块')
add_table(
    ['层', '职责', '对应模块'],
    [
        ['表现层', '窗口、连接列表、会话界面、设置、托盘、手势。', 'UI'],
        ['会话层', '连接、认证、配置协商、状态机、重连、统计。', 'Session'],
        ['传输层', '控制通道、媒体通道、直连/信令、FEC/NACK、加密。', 'Transport'],
        ['媒体层', '捕获、色彩转换、编码、解码、上屏、黑帧检测。', 'Media / Capture'],
        ['输入层', '相对/绝对鼠标、键盘扫描码、触摸、坐标映射。', 'Input'],
        ['安全层', '密码证明、密钥派生、权限、审计、限速。', 'Security'],
        ['服务层', '信令、STUN、可选中继；Windows 服务只做特权操作。', 'Signaling / Service'],
        ['平台层', 'WGC、DXGI、NVENC、AMF、QSV、MF、VAAPI、MediaCodec、SendInput、XTest。', 'Native'],
    ],
    '分层与模块职责',
    widths=[2.6, 8.0, 5.4],
    aligns=['center', 'left', 'left'],
)

h2('4.3 八个模块的边界')
add_table(
    ['模块', '职责', '不做什么'],
    [
        ['UI', 'Flutter 界面、连接管理、设置、手势、状态展示。', '不做视频解码/上屏；不直接调用编码器。'],
        ['Session', '五状态机、认证、能力协商、profile 选择、重连。', '不实现具体捕获/编码；不管理 UI 布局。'],
        ['Transport', 'TCP/TLS 控制、UDP 媒体、直连/信令、FEC/NACK、加密。', '不解析输入语义；不做颜色转换。'],
        ['Media', '帧管线编排、码控、关键帧、统计、黑帧检测。', '不直接操作窗口；不做输入注入。'],
        ['Capture', 'WGC/DXGI/GDI 捕获、显示器枚举、光标分离、GPU 纹理。', '不编码；不做网络发送。'],
        ['Input', '相对/绝对鼠标、扫描码键盘、触摸、坐标映射、注入。', '不做认证；不解析视频。'],
        ['Security', 'PAKE/挑战响应、密钥派生、证书、限速、审计。', '不存屏幕内容；不存明文密码。'],
        ['Signaling', '注册、配对码、候选交换、STUN、中继调度。', '不转发媒体内容；不做账号计费。'],
    ],
    '八个模块的职责边界',
    widths=[2.8, 7.4, 5.8],
    aligns=['left', 'left', 'left'],
)

h2('4.4 直连与信令统一')
body('直连模式：主控输入被控 IP 和端口，控制通道建立 TLS，做密码证明，随后协商媒体参数并开始传输。信令模式：两端先连 WSS 信令服务器，被控注册设备 ID 和候选地址，主控输入一次性配对码，服务器返回候选并协助 UDP 打洞；打洞失败时切中继。两种模式在“认证、配置、开始、输入、统计、结束”这些消息上完全一致，只在“如何拿到对端地址”上不同。')

h2('4.5 五状态会话机')
add_table(
    ['状态', '进入条件', '主要动作', '退出'],
    [
        ['idle', '应用启动，未连接。', '加载配置、枚举设备、等待用户操作。', '用户点击连接 → connecting。'],
        ['connecting', '已拿到对端地址。', '建立控制通道、认证、能力协商、启动捕获。', '成功 → connected；失败/超时 → closed。'],
        ['connected', '认证通过，媒体开始。', '收发视频/输入、心跳、统计、黑帧检测。', '网络中断 → reconnecting；用户断开 → closed。'],
        ['reconnecting', '心跳超时或网络切换。', '指数退避重连、重建媒体、请求关键帧。', '成功 → connected；超过上限 → closed。'],
        ['closed', '用户结束或不可恢复。', '释放捕获/编码/解码、记录原因。', '用户重新连接 → connecting。'],
    ],
    '五状态会话机',
    widths=[3.0, 4.4, 5.6, 3.0],
    aligns=['center', 'left', 'left', 'left'],
)
body('捕获回退、显示器状态、锁屏状态是会话内的正交标志位，不扩展连接状态。这样既保留可观测性，又不会回到 13 个状态的旧路。')

h2('4.6 线程与零拷贝')
body('媒体线程至少分为捕获、转换/编码、网络发送、网络接收/解码、上屏五条；输入独立线程，优先调度。P0 允许 CPU 读回与软件编码，但接口必须按“GPU 纹理直接进编码器”设计，P2 再替换为零拷贝实现。任何一帧都不允许经过 Flutter 的图像管线做二次编码或 JPEG 转换。')

h2('4.7 总体架构图')
doc.add_picture(str(IMG), width=Cm(16.0))
last_p = doc.paragraphs[-1]
last_p.alignment = WD_ALIGN_PARAGRAPH.CENTER
last_p.paragraph_format.first_line_indent = Pt(0)
last_p.paragraph_format.keep_with_next = True
figure_caption('图1 NYCDesk 总体架构')

# Chapter 5
h1('5 捕获与显示正确性')

h2('5.1 捕获路径')
add_table(
    ['路径', '适用', '优点', '风险/限制'],
    [
        ['WGC 显示器', '默认路径，抓整个桌面。', '抓 DWM 合成后的 GPU 画面；SolidWorks/微信/弹窗/任务栏都在内。', 'Windows 10 1903+；Win10 可能显示黄色边框，Win11 可关闭。'],
        ['DXGI Desktop Duplication', 'WGC 不可用或黑屏时。', 'Windows 8+；直接拿桌面纹理；支持光标信息。', '显示器关闭/模式切换会失败；多显卡需选对 output。'],
        ['WGC 窗口', '单窗口优化、双显卡交叉捕获。', '可绕开显示器合成差异；只抓目标窗口。', '漏弹窗/菜单；不适合作为默认。'],
        ['GDI 桌面', '最后兜底。', '保证桌面和普通窗口仍可操作。', 'GPU 应用可能仍黑；不能作为主路径。'],
    ],
    '捕获路径与适用条件',
    widths=[3.4, 4.6, 4.4, 3.6],
    aligns=['left', 'left', 'left', 'left'],
)

h2('5.2 会话模型')
body('捕获进程必须运行在已登录用户的交互会话中，随登录启动。不得在 Session 0 的服务里做桌面捕获；不得在 RDP 会话里运行本产品；不得把 Windows 服务当作媒体宿主。服务只负责开机自启、远程解锁等特权动作，通过命名管道与用户会话通信，且管道必须做 ACL、PID、签名和命令白名单校验。')
body('如果用户通过 RDP 登录被控端，物理控制台会被锁到登录界面，此时捕获端只能看到锁屏。正确做法是：被控端不启动 RDP，直接用 NYCDesk 客户端连接；需要管理时再用带外管理或临时关闭本产品。')

h2('5.3 GPU、双显卡、HDR 与 DPI')
body('双显卡笔记本上，SolidWorks 可能渲染在独显，而桌面合成在集显。优先用 WGC 窗口捕获目标窗口；显示器捕获作为 fallback。测试矩阵必须覆盖 NVIDIA、AMD、Intel 以及 Optimus/混合显卡。HDR 桌面在 DXGI 下可能返回 FP16，P0 先关闭 HDR 验证可见性，P2 再做 tone mapping。DPI 使用 per-monitor v2，捕获物理像素，输入按显示器坐标映射。')

h2('5.4 光标处理')
body('P0 允许光标包含在捕获帧里，先保证可见。P1 起把光标从画面中分离：捕获端读取光标形状、热点和位置，通过控制通道以 60Hz 发送；客户端本地绘制光标。这样光标不随视频帧延迟，SolidWorks 的十字光标和捕捉点不会漂移。')

h2('5.5 黑帧检测与回退')
body('黑帧检测不是“看一张截图”，而是连续帧统计。初始启发式：连续 10 帧中，非黑像素占比低于 1%，且画面方差低于本地基线的 10%，判定为黑帧；连续 3 组触发回退。阈值需在真实 SolidWorks/微信/桌面场景校准，不能写死为发布标准。')
add_table(
    ['级别', '路径', '触发', '处理'],
    [
        ['1', 'WGC 显示器', '默认启动。', '正常采集。'],
        ['2', 'DXGI Desktop Duplication', 'WGC 初始化失败或连续黑帧。', '重建 duplication，选主输出；恢复后切回 WGC。'],
        ['3', 'WGC 窗口', '显示器捕获持续黑，但目标窗口可枚举。', '抓当前前台窗口；提示“窗口模式”。'],
        ['4', 'GDI 桌面', '以上均失败。', '保证桌面可操作；GPU 应用可能仍黑，UI 明确提示。'],
    ],
    '捕获回退阶梯',
    widths=[1.6, 4.4, 5.0, 5.0],
    aligns=['center', 'left', 'left', 'left'],
)
body('回退时会话、输入、文件、剪贴板不得中断；只切换视频源。每次回退记录原因、时间、显示器、前台应用和连续黑帧统计，便于驱动/应用维度的复盘。')

h2('5.6 应用兼容矩阵')
add_table(
    ['应用', '必测内容', 'P0 通过标准'],
    [
        ['SolidWorks', '3D 视口旋转/缩放/平移、装配体、工程图、RealView、全屏、4K、双显卡。', '视口非黑；模型/边线/尺寸可见；可操作；30 分钟不黑。'],
        ['微信', '聊天列表、聊天窗口、图片、视频、内嵌浏览器/小程序。', '窗口非黑；图片/视频可见；可滚动/点击。'],
        ['Chrome/Electron', '普通网页、视频、开发者工具、硬件加速窗口。', '非黑；滚动/输入正常。'],
        ['Office', 'Word/Excel/PPT、滚动、选中、输入法。', '文字清晰；光标/选区正常。'],
        ['视频播放器', '本地/在线视频、全屏、硬件解码。', '画面可见；不要求音画同步（P0 无音频）。'],
    ],
    '应用兼容矩阵',
    widths=[3.4, 8.0, 4.6],
    aligns=['left', 'left', 'left'],
)

h2('5.7 P0 可见性验收')
body('在 1920×1080、30fps、4–8Mbps 下，SolidWorks 千级零件装配体旋转 5 分钟，视口非黑，模型/边线/尺寸可读；微信聊天/图片/视频可见；Chrome/Office 可见；切换前台应用、全屏、锁屏再恢复后仍可见；连续 30 分钟无整屏黑死。通过后再进入编码/传输/UI 的大规模开发。')

# Chapter 6
h1('6 黑屏、息屏、无显示器与锁屏')

h2('6.1 三种“黑屏”')
add_table(
    ['场景', '现象', '根因', '处理方向'],
    [
        ['显示器关闭/息屏', '远端画面停住或黑。', 'DWM 停止呈现，DXGI 可能不出帧。', '阻止休眠；必要时 dummy plug；唤醒后重建捕获。'],
        ['无显示器/合盖', 'GPU 无输出，SolidWorks 可能不渲染。', '没有 EDID/活动显示。', 'HDMI/DP dummy plug；或 IddCx 虚拟显示器。'],
        ['Windows 锁屏', '抓到锁屏或黑屏。', 'Winlogon 安全桌面，用户态无法捕获。', 'v1 不锁屏；锁屏只显示状态；可选 P3 服务级方案。'],
    ],
    '三类“黑屏”的定义与处理',
    widths=[3.4, 4.2, 4.6, 4.8],
    aligns=['left', 'left', 'left', 'left'],
)

h2('6.2 显示器关闭/息屏')
body('串流期间调用 SetThreadExecutionState，保持 ES_CONTINUOUS、ES_DISPLAY_REQUIRED、ES_SYSTEM_REQUIRED；同时把电源策略的显示器超时和睡眠超时设为 0。必要时注入一次无副作用的鼠标移动唤醒显示器。不要依赖用户在被控端按键盘。显示器唤醒后，DXGI 可能返回 DXGI_ERROR_SESSION_DISCONNECTED 或等待超时，捕获层要能重建 duplication 并请求关键帧。')

h2('6.3 无显示器/合盖')
body('无显示器时，GPU 可能没有活动输出，SolidWorks 不渲染或渲染到不存在的显示。最便宜可靠的方案是 HDMI/DP dummy plug：它提供 EDID，让 GPU 保持一个 2560×1440 或 4K 的活动显示。选择支持 4K60 的型号，避免只支持 1080p。笔记本合盖场景还要把“合盖动作”设为“不采取任何操作”，并禁止睡眠。')
body('虚拟显示器（IddCx）可以作为后续方案，支持自定义分辨率和多虚拟屏，但需要签名的内核驱动和更长的开发/测试周期。P0 先用 dummy plug 验证，不把虚拟显示器作为门槛。')

h2('6.4 锁屏')
body('Windows 锁屏后，桌面切到 Winlogon 安全桌面。普通用户态进程没有权限捕获安全桌面，也无法向 LogonUI 注入输入。这不是代码问题，是 Windows 的安全边界。')
body('v1 建议：被控端设置为“不锁屏 + 自动登录”，物理安全由房间/机柜保证；如果发生锁屏，客户端显示“已锁屏，请在本地解锁”，而不是黑屏。这样可以把凭据提供程序、服务级安全桌面捕获、远程解锁全部移出 P0。')
body('既有 YCDesk v3.1 计划把“远程解锁后继续控制”列入 v1。本文件从 P0 可见性优先和用户态边界出发，建议把它移到 P3 可选：需要 Windows 服务、凭据提供程序、安全桌面捕获和外部安全评审，工期增加约 4–6 周。此项需产品负责人确认。')

h2('6.5 黑屏不断会话')
body('会话层维护 displayState 标志：active、sleeping、headless、locked。它只影响 UI 提示和捕获策略，不改变连接状态。显示器休眠时保持 connected；无显示器时切 dummy plug/虚拟显示；锁屏时保持 connected 但停止抓取，显示锁定提示。恢复后重建捕获并请求关键帧，输入通道不重建。')

h2('6.6 验收与安全权衡')
body('P0 验收：关闭显示器后远端会话不断，唤醒后恢复；拔掉显示器/合盖并插入 dummy plug 后，远端仍有 2560×1440 画面；Win+L 锁屏时客户端显示“已锁屏”，不出现整屏黑死；30 分钟稳定。安全权衡：不锁屏 + 自动登录意味着物理接触机器的人可以直接使用，仅适用于固定工作站、独立房间或机柜等物理可控场景；开放办公区必须走 P3 服务级方案。')

# Chapter 7
h1('7 媒体管线与画质后置')

h2('7.1 管线阶段')
add_table(
    ['阶段', 'P0 实现', 'P2 目标', '关键点'],
    [
        ['捕获', 'WGC/DXGI，1080p30，允许 CPU 读回。', 'GPU 纹理零拷贝，1440p60/4K。', '默认全桌面；光标分离；黑帧回退。'],
        ['转换', 'BGRA→NV12，CPU 或简单 GPU shader。', 'GPU shader；HDR tone map；4:4:4。', '不在 CPU 逐帧缩放。'],
        ['编码', 'Media Foundation 或 x264，4–8Mbps。', 'NVENC/AMF/QSV，CBR，无 B 帧。', '低延迟 preset；关键帧 1s；禁止 lookahead。'],
        ['打包', '简单帧头 + 分片。', 'FEC + NACK + 帧序号。', '一帧多包；丢包可重传；关键帧可请求。'],
        ['传输', 'TCP 控制+媒体（P0 简化）。', 'UDP 媒体 + TCP/TLS 控制。', 'CAD 只走 UDP；办公可 TCP 兜底。'],
        ['缓冲', '100–200ms。', '1–3 帧（CAD）/3–8 帧（Office）。', '按 profile 调整；不固定大缓冲。'],
        ['解码', 'FFmpeg 软解或 D3D11VA。', 'D3D11VA/VAAPI/MediaCodec 硬解。', '解码后直接 GPU 上屏。'],
        ['上屏', '窗口/全屏。', '原生纹理；垂直同步；无额外合成。', '不经 Canvas/JPEG。'],
    ],
    '媒体管线阶段',
    widths=[2.4, 4.6, 4.8, 5.2],
    aligns=['left', 'left', 'left', 'left'],
)

h2('7.2 编码器选择')
add_table(
    ['编码器', '平台', '能力', '使用建议'],
    [
        ['NVENC', 'NVIDIA', 'H.264/HEVC/AV1；支持 4:4:4；低延迟。', 'CAD 首选；P1 起启用。'],
        ['AMF', 'AMD', 'H.264/HEVC；低延迟。', 'AMD 工作站首选。'],
        ['QSV', 'Intel', 'H.264/HEVC；低功耗。', '核显/轻薄本；注意画质。'],
        ['Media Foundation', 'Windows 通用', '硬件 MFT 或软件；控制力较弱。', 'P0 基线/兜底。'],
        ['x264/openh264', '全平台', '软件编码；CPU 占用高。', '仅 P0 或硬件不可用时。'],
    ],
    '编码器选择',
    widths=[3.4, 3.2, 5.6, 4.8],
    aligns=['left', 'left', 'left', 'left'],
)

h2('7.3 码控参数')
body('CAD 场景建议：CBR、无 B 帧、GOP 60（1 秒）、VBV 1 帧、slices 4、lookahead 0、tune 为超低延迟；优先 H.264 High 4:4:4 或 HEVC 4:4:4，客户端不支持时降为 4:2:0 高码率。Office 场景可用更大的 GOP、允许 B 帧、码率 2–8Mbps。所有 profile 都必须关闭场景切换检测带来的突发码率，避免网络抖动。')

h2('7.4 CAD 与 Office 两套 profile')
add_table(
    ['参数', 'CAD Profile', 'Office Profile', 'P0 基线'],
    [
        ['分辨率/帧率', '1440p60；4K30–60 自适应。', '1080p30，可升 60。', '1080p30。'],
        ['码率', '20–50Mbps（LAN）。', '2–8Mbps。', '4–8Mbps。'],
        ['编码/色度', 'H.264/HEVC 4:4:4 优先；否则 4:2:0 高码率。', 'H.264 4:2:0。', 'H.264 4:2:0。'],
        ['抖动缓冲', '1–3 帧。', '3–8 帧。', '100–200ms。'],
        ['输入', '相对鼠标 + 扫描码。', '绝对鼠标 + 软键盘/触摸。', '绝对/相对可切换。'],
        ['传输', 'UDP + FEC/NACK。', 'UDP 优先；TCP 443 兜底。', 'TCP 简化。'],
    ],
    'CAD 与 Office 两套 profile',
    widths=[3.0, 5.4, 4.6, 4.0],
    aligns=['left', 'left', 'left', 'left'],
)

h2('7.5 画质路线')
body('P0 只要求 1080p30 可读可用，允许软编和 100–200ms 缓冲；P1 引入硬件编码与 1080p60，码率 8–12Mbps；P2 上 1440p60、20–40Mbps、4:4:4 或高质量 4:2:0、LAN 小于 80ms；P3 再评估 4K30–60、HDR tone mapping、多显示器。每一级都用同一套验收指标，不靠主观“看起来清楚”。')

h2('7.6 性能预算')
add_table(
    ['环节', '目标耗时（1440p60）', '备注'],
    [
        ['捕获', '2–4ms', 'GPU 纹理；避免 CPU 读回。'],
        ['转换', '1–2ms', 'GPU shader；NV12/P010。'],
        ['编码', '5–8ms', 'NVENC/AMF/QSV 低延迟。'],
        ['网络', '1–3ms', 'LAN 有线/5GHz。'],
        ['解码', '4–6ms', 'D3D11VA/VAAPI/MediaCodec。'],
        ['上屏', '2–4ms', 'GPU 直接呈现；垂直同步。'],
        ['合计', '20–30ms + 显示', '输入到光子建议小于 60ms（LAN）。'],
    ],
    '1440p60 性能预算',
    widths=[3.4, 6.0, 6.6],
    aligns=['left', 'left', 'left'],
)

# Chapter 8
h1('8 输入与交互')

h2('8.1 输入通道')
body('输入事件走独立二进制通道，与视频分离，带时间戳和序号。优先级高于文件/剪贴板；网络拥塞时先丢视频帧，不丢输入。每个事件包含类型、时间、坐标/增量、按键扫描码、按钮状态、显示器 ID。服务端按时间戳重放，避免批量到达造成的“跳变”。')

h2('8.2 相对鼠标')
body('SolidWorks 的中键旋转需要相对鼠标。客户端进入相对模式后，锁定并隐藏本地光标，累计鼠标增量，按 4–8ms 批量发送；服务端用 SendInput 的 MOUSEEVENTF_MOVE 相对注入。光标接近屏幕边缘时，服务端把系统光标回中，避免“撞边”导致旋转停止。相对模式必须关闭系统鼠标加速和指针精度，保证 1:1 映射。')

h2('8.3 键盘')
body('键盘发送扫描码，不发送 Unicode 字符；支持按下/抬起、自动重复、左右 Ctrl/Alt/Shift、CapsLock/NumLock 状态同步。CAD 快捷键依赖物理键位，不能走文本输入。输入法文本可以另走剪贴板或文本事件，不与扫描码混用。')

h2('8.4 绝对与相对模式')
body('办公场景默认绝对鼠标，点击位置与本地光标一致；CAD 场景手动切相对模式。模式由 profile 决定，不做“检测到 SolidWorks 就自动切换”的应用识别，避免误判和不可预期的光标跳变。UI 必须显式显示当前模式，并提供快捷键切换。')

h2('8.5 多屏与 DPI')
body('捕获端枚举显示器，记录分辨率、DPI、缩放、主屏标志；输入坐标统一转换为物理像素，再映射到目标显示器。切换显示器不重建会话，只重建捕获源并请求关键帧。多屏 v1 只做选择/切换，不同时推两路 60fps。')

h2('8.6 Android 输入')
body('Android 主控支持触摸绝对定位、双指滚动、长按右键、软键盘、虚拟鼠标。CAD 场景建议外接蓝牙/USB 鼠标键盘；虚拟鼠标提供相对模式，支持中键旋转。Android 只做输入采集，不做被控注入。')

h2('8.7 输入验收')
body('SolidWorks 中键旋转、滚轮缩放、Ctrl+中键平移全部可用；连续旋转 5 分钟光标不漂移、不撞边；键盘快捷键不粘键、不丢键；切换绝对/相对模式后位置正确；多屏切换后坐标正确；30 分钟无错位。')

# Chapter 9
h1('9 传输、直连与信令')

h2('9.1 两条通道')
add_table(
    ['通道', '协议', '内容', '要求'],
    [
        ['控制通道', 'TCP/TLS 1.3 或 WSS', '认证、会话、配置、输入、剪贴板、文件、统计。', '可靠、低延迟、双向认证；输入优先。'],
        ['媒体通道', 'UDP（P2）；P0 可 TCP', '视频帧、分片、FEC、NACK、关键帧请求。', '低延迟、可丢包、不排队；AES-GCM 加密。'],
    ],
    '控制通道与媒体通道',
    widths=[3.0, 4.4, 6.2, 3.4],
    aligns=['left', 'left', 'left', 'left'],
)

h2('9.2 直连模式')
body('被控端监听可配置端口，默认控制 24800/TCP、媒体 24801/UDP；主控输入 IP、端口、密码。直连不依赖任何服务器，适合局域网、机房、VPN。监听地址默认绑定具体网卡，不默认 0.0.0.0；如必须监听全部网卡，必须强制密码、限速、失败锁定和防火墙提示。')

h2('9.3 信令模式')
body('信令服务器提供注册、查找、配对码、候选交换、STUN 和中继调度。被控启动后注册设备 ID、公钥、内网/公网候选；主控输入一次性配对码，服务器返回候选并协助 UDP 打洞。打洞失败时切中继。信令服务器只转发信令，不转发媒体内容；Android 信令 APK 只做信令+STUN，不做 TURN。')
add_table(
    ['消息', '方向', '作用'],
    [
        ['register', '被控 → 服务器', '注册设备 ID、公钥、候选、能力。'],
        ['lookup', '主控 → 服务器', '用配对码查设备与候选。'],
        ['connect', '主控 → 被控', '请求建立会话，携带认证挑战。'],
        ['candidate', '双向', '交换 UDP/TCP 候选，协助打洞。'],
        ['relay', '服务器 → 双向', '直连失败时分配中继。'],
        ['ping/error', '双向', '保活、错误通知。'],
    ],
    '信令消息',
    widths=[3.0, 4.4, 8.6],
    aligns=['left', 'left', 'left'],
)

h2('9.4 NAT、防火墙与中继')
body('直连优先 UDP 打洞；对称 NAT 或企业防火墙下走中继。CAD 场景坚持 UDP，避免 TCP 队头阻塞；办公场景可保留 TCP 443 兜底，以穿过只放行 HTTPS 的网络。TURN 用 Linux/Windows 上的 coturn 外置，Android 不实现 TURN。中继带宽按 20–50Mbps 预留，成本要计入部署预算。')

h2('9.5 端口与网络要求')
add_table(
    ['项目', '默认值', '说明'],
    [
        ['控制端口', '24800/TCP', '可配置；TLS 1.3。'],
        ['媒体端口', '24801/UDP', '可配置；P0 可走 TCP 24800。'],
        ['信令端口', '3000/443', 'WSS；生产建议 443。'],
        ['局域网', '有线/5GHz', '丢包小于 1%，抖动小于 10ms。'],
        ['跨公网', '上行 20Mbps 以上', 'RTT 尽量小于 40ms；中继另算。'],
    ],
    '端口与网络要求',
    widths=[3.4, 4.6, 8.0],
    aligns=['left', 'center', 'left'],
)

h2('9.6 心跳与重连')
body('心跳 3 秒；连续 3 次无响应判定断线；重连指数退避从 500ms 起，最大 5 秒，最多 10 次；重连成功后重建媒体、请求关键帧，输入通道保留会话 ID。超过上限进入 closed，并在 UI 给出原因和“重试/换网络”建议。')

# Chapter 10
h1('10 协议与接口')

h2('10.1 版本与能力协商')
body('协议版本 v1。握手 Hello 携带平台、客户端版本、支持的编解码、最大分辨率、4:4:4 能力、HDR 能力、输入模式、是否支持 UDP。服务端按 CAD/Office profile 选择参数，客户端能力不足时自动降级并提示，不允许直接失败。')

h2('10.2 会话消息')
add_table(
    ['消息', '方向', '关键字段', '说明'],
    [
        ['hello', '双向', '版本、平台、能力、设备 ID。', '能力协商。'],
        ['auth_challenge', '服务端 → 客户端', '随机数、盐、算法。', '密码证明/挑战响应。'],
        ['auth_response', '客户端 → 服务端', '证明、会话公钥。', '双向认证。'],
        ['start', '双向', 'profile、分辨率、码率、编码。', '开始媒体。'],
        ['config', '服务端 → 客户端', '动态码率、关键帧、显示器。', '运行中调整。'],
        ['input', '客户端 → 服务端', '类型、时间、坐标/增量、扫描码。', '二进制，独立通道。'],
        ['clipboard/file', '双向', '文本/图片/分块/校验。', 'P2 可选。'],
        ['keyframe_request', '客户端 → 服务端', '帧号、原因。', '丢包/黑屏恢复。'],
        ['stats', '双向', 'fps、码率、丢包、RTT、解码耗时。', '可观测。'],
        ['bye/error', '双向', '原因码、详情。', '结束/异常。'],
    ],
    '会话消息',
    widths=[3.6, 4.4, 5.4, 2.6],
    aligns=['left', 'left', 'left', 'left'],
)

h2('10.3 媒体包格式')
body('媒体包头建议 16 字节：版本 1 字节、类型 1 字节、标志 2 字节、帧序号 4 字节、分片序号 2 字节、分片总数 2 字节、时间戳 4 字节；负载为编码帧分片。标志位包含关键帧、帧尾、FEC、加密。接收端按帧序号重组，缺片发 NACK；关键帧缺失发 keyframe_request。')

h2('10.4 信令消息')
body('信令消息使用 JSON，WSS 传输。register 携带设备 ID、公钥、候选、能力；lookup 携带配对码；candidate 携带地址、端口、类型、优先级；relay 携带中继地址和令牌。配对码一次性、10 分钟过期、失败限速。设备 ID 不是密码，不能单独作为认证凭据。')

h2('10.5 错误码')
add_table(
    ['错误码', '含义', '客户端处理'],
    [
        ['AUTH_FAILED', '密码/证明失败。', '提示重试；连续失败锁定。'],
        ['DEVICE_OFFLINE', '设备未注册/离线。', '提示检查被控端。'],
        ['BUSY', '设备已有会话。', '提示等待或强制断开（需权限）。'],
        ['TIMEOUT', '握手/首帧超时。', '重试或换网络。'],
        ['CAPTURE_FAILED', '捕获初始化/回退失败。', '显示桌面兜底/提示。'],
        ['CODEC_UNSUPPORTED', '客户端不支持协商编码。', '降级并提示。'],
        ['NETWORK_UNREACHABLE', 'NAT/防火墙不可达。', '建议中继/VPN。'],
        ['RELAY_REQUIRED', '直连失败，需要中继。', '切中继。'],
        ['INTERNAL', '未分类错误。', '记录日志并反馈。'],
    ],
    '错误码',
    widths=[4.4, 6.6, 5.0],
    aligns=['left', 'left', 'left'],
)

h2('10.6 认证握手')
body('优先使用 PAKE（如 SPAKE2），双方在不发送明文密码的前提下派生会话密钥；P0 可用 TLS 1.3 + HMAC 挑战响应作为基线实现，后续再升级 PAKE。认证必须双向：客户端验证服务端持有同一密码，服务端验证客户端。所有握手消息带随机数和时间戳，服务端做重放窗口校验。')

# Chapter 11
h1('11 安全设计')

h2('11.1 威胁模型')
add_table(
    ['威胁', '后果', '对策'],
    [
        ['未授权连接', '他人看到/操作桌面。', '强制密码/配对码；设备审批；失败限速/锁定。'],
        ['密码暴力破解', '账号被攻破。', 'PAKE/挑战响应；指数退避；日志告警。'],
        ['中间人', '窃听/篡改。', 'TLS 1.3；证书/指纹校验；媒体 AES-GCM。'],
        ['重放', '旧会话被复用。', '随机数、时间戳、会话 ID；一次性配对码。'],
        ['中继窃听', '媒体内容泄露。', '端到端加密；中继只转发密文。'],
        ['恶意输入', '被控端被操控。', '只注入键鼠；不提供 shell/命令执行；权限最小化。'],
        ['服务提权', 'SYSTEM 权限被滥用。', '服务只做白名单动作；IPC ACL/PID/签名。'],
        ['信令 DoS', '服务器不可用。', '限速、连接数上限、配对码失败锁定。'],
    ],
    '威胁模型',
    widths=[4.4, 5.0, 6.6],
    aligns=['left', 'left', 'left'],
)

h2('11.2 认证与授权')
body('直连模式必须设置连接密码，首次启动生成随机密码并显示在托盘；密码不写入日志、不放入 URL。信令模式使用设备 ID + 一次性配对码 + 密码三重约束；配对码只用于建立候选，不替代密码证明。所有连接尝试记录来源 IP、设备 ID、结果，连续失败触发临时锁定。')

h2('11.3 传输加密')
body('控制通道使用 TLS 1.3；自签证书时客户端首次连接显示指纹，用户确认后 pin。媒体通道使用 AES-256-GCM，每包独立 nonce；密钥由 X25519 + HKDF 从认证会话派生，定期轮换。若后续改用 WebRTC，则用 DTLS-SRTP，但不得降低到明文或弱加密。')

h2('11.4 直连暴露面')
body('默认不监听 0.0.0.0；绑定具体网卡；必须设置密码；建议只允许私有网段或 VPN。需要公网直连时，明确提示防火墙/端口映射风险，并提供“仅信令”模式。关闭 UPnP 自动映射，避免无意暴露。')

h2('11.5 信令服务器')
body('WSS/TLS；设备注册需要令牌或邀请；配对码 10 分钟过期、一次性；按 IP/设备限速；中继分配需要令牌和配额；不记录屏幕内容、不记录密码；日志保留时间可配置。Android 信令 APK 只监听局域网/热点，默认不暴露公网。')

h2('11.6 服务与锁屏边界')
body('Windows 服务只做开机自启、解锁、会话辅助等白名单动作；不搬运视频、不解析输入、不持有屏幕缓冲。IPC 使用命名管道，ACL 限制到用户 SID，校验客户端 PID、签名和命令白名单。锁屏/凭据提供程序若启用，必须独立安全评审；AI 自审不能作为发布依据。')

h2('11.7 日志与审计')
body('记录连接、认证失败、捕获回退、编码器切换、中继使用、异常退出；不记录屏幕帧、剪贴板内容、密码。日志滚动、脱敏、可导出；默认保留 7 天，可配置。用户可一键清除。')

h2('11.8 依赖与许可')
body('如果参考或复用 Sunshine（GPLv3）、RustDesk（AGPLv3），必须评估分发义务；闭源商业产品不建议直接复用其代码，只参考架构与协议思想。自研代码保持自有许可；引入第三方库建立 SBOM，定期扫描漏洞和许可证。')

# Chapter 12
h1('12 工程结构与实施计划')

h2('12.1 仓库结构')
add_table(
    ['目录', '内容'],
    [
        ['apps/desktop_ui', 'Flutter 桌面 UI（Windows/Linux）：连接、会话、设置、托盘。'],
        ['apps/android', 'Flutter Android 主控 + Kotlin 平台插件（MediaCodec/SurfaceView/输入）。'],
        ['native/win_media', 'C++：WGC/DXGI 捕获、NVENC/AMF/QSV/MF 编码、SendInput。'],
        ['native/linux_media', 'C++：X11 捕获、VAAPI 编码、XTest 输入。'],
        ['native/common', '协议、加密、传输、帧管线公共库。'],
        ['server/signaling', 'Go 信令/STUN；Linux/Windows 二进制；Android gomobile AAR。'],
        ['protocol', '消息 schema、版本、错误码、契约测试。'],
        ['tests', '单元、集成、端到端、硬件在环、性能、长稳。'],
    ],
    '仓库结构',
    widths=[4.4, 11.6],
    aligns=['left', 'left'],
)

h2('12.2 技术栈')
add_table(
    ['领域', '选型', '说明'],
    [
        ['UI', 'Flutter 3.x / Dart', '跨三端 UI；视频走原生纹理，不用 Flutter 图像管线。'],
        ['Windows 媒体', 'C++20；WGC/DXGI；NVENC/AMF/QSV/MF', '零拷贝、硬件编码、SendInput。'],
        ['Linux 媒体', 'C++20；X11/XShm/XComposite；VAAPI；XTest', 'Wayland 后置；X11 优先。'],
        ['Android', 'Flutter + Kotlin；MediaCodec；SurfaceView', '仅主控；硬解上屏；触摸/虚拟鼠标。'],
        ['传输', 'C++/Rust；TCP/TLS；UDP；FEC/NACK', 'P0 可 TCP；P2 切 UDP。'],
        ['加密', 'OpenSSL/libsodium；X25519；AES-GCM', '控制 TLS；媒体端到端加密。'],
        ['信令', 'Go 1.22；WSS；STUN', 'Linux/Windows 二进制；Android gomobile。'],
        ['构建/CI', 'CMake、Flutter、Gradle、Go；GitHub Actions/GitLab CI', '每日构建；硬件在环门禁。'],
    ],
    '技术栈',
    widths=[3.2, 7.6, 5.2],
    aligns=['left', 'left', 'left'],
)

h2('12.3 接口契约')
body('先冻结五份契约：Flutter 与原生媒体的帧/输入/控制接口；控制协议 v1；媒体包格式；信令消息；服务 IPC 与鉴权。每份契约有 schema、版本号、错误码和契约测试。任何模块不得跨契约直接读对方内部状态；跨模块重构必须单独评审。')

h2('12.4 测试与质量门禁')
body('单元测试覆盖协议、加密、状态机、坐标映射、黑帧判定；集成测试覆盖捕获→编码→传输→解码→上屏；端到端覆盖 Win/Linux/Android 连接矩阵；硬件在环覆盖 SolidWorks、微信、Chrome、Office、视频、双显卡、4K、HDR、dummy plug；性能测试覆盖 fps、帧间隔 P95、输入到光子、CPU/GPU；长稳测试 30 分钟和 8 小时；安全测试覆盖密码暴力、重放、MITM、未授权、IPC。')

h2('12.5 实施计划')
add_table(
    ['阶段', '周期', '交付', '门槛'],
    [
        ['P0 可见性/黑屏', '第 0–3 周', 'WGC/DXGI 三路径、黑帧回退、显示器关闭/无头、直连单客户端、输入、1080p30。', 'G0：SolidWorks/微信可见；黑屏/无头恢复；30 分钟稳定。'],
        ['P1 核心', '第 4–10 周', 'Win/Linux/Android 客户端、信令（Win/Linux）、密码、重连、托盘。', 'G1：三端可连；直连/信令均可建立会话。'],
        ['P2 CAD/办公', '第 11–16 周', '硬件编码、1440p60、UDP/FEC、剪贴板、文件、多屏、音频（可选）、Android 信令 APK。', 'G2：1440p60 可读可用；办公回归通过。'],
        ['P3 加固', '第 17–22 周', '锁屏解锁（可选）、无人值守、4K/HDR、安全硬化。', 'G3：安全评审通过；锁屏链路可演示。'],
        ['P4 发布', '第 23–30 周', '连接矩阵、长稳、签名、安装/升级/回滚、文档。', 'G4：v1 发布包与验收报告。'],
    ],
    '实施计划',
    widths=[3.2, 2.4, 6.8, 3.6],
    aligns=['left', 'center', 'left', 'left'],
)

h2('12.6 资源与工期')
body('按 AI agents 6–8 路并行、Windows GPU + SolidWorks、Linux X11、Android 真机、可控网络均具备计算，日历周期 5–7 个月；CAD 4K/60fps 调优、服务/凭据安全评审、Android 信令 APK 全部完成按 6–8 个月；硬件/许可/评审排队则 8–12 个月。1–2 个月完成全功能不现实。人类 Product Owner 与 Security Reviewer 是发布门槛，不能用 AI 自审替代。')

h2('12.7 Go/No-Go 门槛')
body('G0 未过，不进入 P1。G0 的硬条件：SolidWorks 3D 视口非黑且可旋转；微信聊天/图片可见；默认全桌面捕获；显示器关闭后会话不断且可唤醒；无显示器 + dummy plug 可显示；直连密码可用；输入可用；30 分钟稳定。任一不满足，先修捕获/会话模型，不铺 UI、不铺传输、不铺文件功能。')

h2('12.8 代码质量与协作')
body('Spec-first：每个模块先有接口、验收、错误码，再写代码。小 PR + 契约测试；每日集成；禁止跨模块“顺手重构”。静态分析、sanitizer、fuzzing、依赖许可/SBOM 进 CI。硬件在环用 RDP/SSH/ADB 驱动测试，但 CAD 视觉/流畅度必须人类验收。')

# Chapter 13
h1('13 验收矩阵')

h2('13.1 P0 可见性与黑屏')
add_table(
    ['类别', '验收项', '证据'],
    [
        ['SolidWorks', '3D 视口非黑；模型/边线/尺寸可读；旋转/缩放/平移可用；装配体/工程图/RealView/全屏通过。', '录屏 + 本地截图对比 + 非黑像素/SSIM。'],
        ['微信', '聊天/图片/视频可见；滚动/点击正常。', '录屏 + 截图。'],
        ['通用应用', 'Chrome/Electron/Office/视频可见。', '应用矩阵截图。'],
        ['捕获路径', 'WGC 显示器默认；DXGI/WGC 窗口/GDI 回退可触发；会话不黑死。', '日志 + 回退演示。'],
        ['显示器关闭', '会话保持；远程唤醒恢复；无需本地按键。', '录屏 + 日志。'],
        ['无显示器', 'dummy plug 后 2560×1440 可见；合盖不睡眠。', '录屏 + 设备照片/EDID。'],
        ['锁屏', '显示“已锁屏”而非黑屏；不承诺实时抓安全桌面。', '录屏 + 说明。'],
        ['稳定', '30 分钟连续操作；切换应用/全屏/断网重连恢复。', '长稳日志。'],
    ],
    'P0 可见性与黑屏验收',
    widths=[3.4, 9.4, 3.2],
    aligns=['left', 'left', 'left'],
)

h2('13.2 P0 输入与直连')
add_table(
    ['类别', '验收项', '证据'],
    [
        ['鼠标', '绝对/相对模式；中键旋转；滚轮缩放；Ctrl+中键平移；不撞边、不漂移。', 'SolidWorks 操作录屏。'],
        ['键盘', '扫描码；快捷键；不粘键、不丢键；CapsLock/NumLock 同步。', '键位测试记录。'],
        ['多屏/DPI', '切换显示器坐标正确；高 DPI 不偏移；不重建会话。', '多屏录屏 + 坐标日志。'],
        ['直连', 'IP:端口 + 密码；错误密码拒绝；失败限速；监听地址可配置。', '连接日志 + 抓包。'],
    ],
    'P0 输入与直连验收',
    widths=[3.4, 9.4, 3.2],
    aligns=['left', 'left', 'left'],
)

h2('13.3 P1/P2 功能与画质')
add_table(
    ['阶段', '验收项', '证据'],
    [
        ['P1 信令', 'Win/Linux 信令；三端客户端；注册/配对/候选/打洞；断线重连。', '两端日志 + 抓包。'],
        ['P2 CAD', '1440p60；LAN 小于 80ms；输入到光子小于 100ms；4:4:4 或高质量 4:2:0；文本/边线清晰。', '性能基准 + 录屏 + 帧日志。'],
        ['P2 办公', '剪贴板文本/图片；文件分块/校验/续传；多屏切换；音频单向（可选）。', '功能测试 + 校验和。'],
        ['P2 Android 信令', '独立 APK；前台服务；两台客户端经手机信令连接；24h 长稳/耗电。', 'APK + 日志 + 耗电记录。'],
    ],
    'P1/P2 功能与画质验收',
    widths=[3.6, 9.2, 3.2],
    aligns=['left', 'left', 'left'],
)

h2('13.4 P3/P4 安全与发布')
add_table(
    ['阶段', '验收项', '证据'],
    [
        ['P3 锁屏/无人值守', '服务/凭据/解锁链路（若启用）；IPC 鉴权；安全评审记录。', '评审报告 + 演示。'],
        ['P4 安全', '密码暴力/重放/MITM/未授权/IPC/信令 DoS 测试通过。', '渗透测试报告。'],
        ['P4 连接矩阵', 'Win↔Win、Win↔Linux、Linux↔Win、Linux↔Linux、Android→Win/Linux；直连+信令。', '矩阵测试记录。'],
        ['P4 发布', 'Win 安装包、Linux AppImage/deb、Android APK、服务器二进制/APK；安装/升级/回滚/签名。', '发布包 + 校验和。'],
    ],
    'P3/P4 安全与发布验收',
    widths=[4.0, 8.8, 3.2],
    aligns=['left', 'left', 'left'],
)

# Chapter 14
h1('14 风险与待确认决策')

h2('14.1 风险与应对')
add_table(
    ['风险', '影响', '应对'],
    [
        ['GPU/驱动/双显卡导致黑屏', 'P0 直接失败。', 'WGC 窗口 fallback；驱动矩阵；dummy plug；抓帧对比。'],
        ['误用 RDP/Session 0', '捕获不到桌面。', '启动时检测会话；拒绝 RDP；服务不承载媒体。'],
        ['HDR/10bit 颜色异常', '画面发灰/过曝。', 'P0 关闭 HDR；P2 tone mapping。'],
        ['无显示器无 EDID', 'SolidWorks 不渲染。', 'dummy plug 先行；虚拟显示器后置。'],
        ['锁屏安全边界', '无法抓安全桌面。', 'v1 不锁屏；P3 服务/凭据 + 外部评审。'],
        ['NAT/中继不可达', '信令模式连不上。', 'UDP 打洞 + TURN 外置；TCP 443 兜底。'],
        ['硬件编码器缺失', 'CAD 画质/延迟不达标。', '软件编码兜底；能力检测/降级提示。'],
        ['Flutter 与原生纹理集成', '视频卡顿/黑屏。', '契约测试；平台纹理 PoC；不经过 Canvas。'],
        ['范围蔓延', '回到 3.5 万行老路。', 'P0 冻结；新功能必须过“不破坏三条主链路”评审。'],
        ['AI 集成冲突', '返工/上下文漂移。', '接口契约、小 PR、每日集成、Orchestrator 裁决。'],
        ['许可/供应链', '分发合规风险。', 'SBOM；GPL/AGPL 只参考不直接复用；法务评审。'],
    ],
    '风险与应对',
    widths=[5.0, 4.2, 6.8],
    aligns=['left', 'left', 'left'],
)

h2('14.2 待确认决策')
add_table(
    ['决策', '建议', '影响'],
    [
        ['锁屏是否必须 v1', '建议否；P3 可选。', 'v1 不锁屏 + 自动登录；P3 加服务/凭据/解锁，工期 +4–6 周。'],
        ['Android 是否仅主控', '建议是。', '不做 MediaProjection/无障碍注入，节省 2–3 周。'],
        ['目标分辨率/网络', '建议 2K60 为主，LAN 优先，WAN 20Mbps+。', '决定编码器、码率、中继预算。'],
        ['无头方案', '建议先用 HDMI/DP dummy plug。', '零驱动开发；虚拟显示器后置。'],
        ['是否复用 GPL/AGPL 内核', '建议只参考，不直接复用。', '避免分发义务；自研媒体核心 4–6 个月。'],
        ['团队模型', '建议 AI agents + 人类安全签收。', 'AI 不能替代代码签名/安全评审。'],
    ],
    '待确认决策',
    widths=[4.0, 6.0, 6.0],
    aligns=['left', 'left', 'left'],
)

h2('14.3 结论与下一步')
body('先做 G0 的五件事：在真实 SolidWorks 工作站上验证 WGC 显示器、DXGI、WGC 窗口三条捕获路径；验证微信/Chrome/Office/视频；验证显示器关闭/无显示器/dummy plug；验证直连密码与输入；连续 30 分钟。建议同时用 Sunshine/Parsec 做两天基线对照，确认工作站、显示器、网络和 SolidWorks 本身没有问题；基线只作参照，不作为交付依赖。G0 通过后再进入 P1 的客户端与信令开发。')

# Appendix A
h1('附录 A 关键参数')

add_table(
    ['类别', '参数', '默认值/建议'],
    [
        ['连接', '连接总超时', '30 秒'],
        ['连接', '握手超时', '10 秒'],
        ['连接', '首帧超时', '10 秒'],
        ['连接', '心跳', '3 秒；3 次无响应判离线'],
        ['连接', '重连', '500ms 起指数退避，最大 5 秒，最多 10 次'],
        ['输入', '相对鼠标批量', '4–8ms；高刷新鼠标可 1kHz 上报'],
        ['输入', '滚轮节流', '16ms'],
        ['输入', '空闲', '100ms 心跳/保活'],
        ['端口', '控制', '24800/TCP（可配置）'],
        ['端口', '媒体', '24801/UDP（可配置）'],
        ['端口', '信令', '3000/443（生产建议 443）'],
        ['捕获', 'P0', 'WGC 显示器，1080p30'],
        ['捕获', 'P2', '1440p60；4K30–60 自适应'],
        ['编码', 'P0', 'H.264 4:2:0，4–8Mbps，软/硬编'],
        ['编码', 'P2', 'H.264/HEVC，4:4:4 优先，20–50Mbps'],
        ['缓冲', 'CAD', '1–3 帧'],
        ['缓冲', 'Office', '3–8 帧'],
        ['安全', '控制通道', 'TLS 1.3'],
        ['安全', '媒体', 'AES-256-GCM；X25519/HKDF'],
        ['安全', '配对码', '一次性，10 分钟过期'],
        ['显示', '休眠', 'SetThreadExecutionState 保持显示/系统'],
        ['显示', '无头', 'HDMI/DP dummy plug，4K60 EDID'],
        ['显示', '锁屏', 'v1 不锁屏 + 自动登录；P3 可选'],
    ],
    '关键参数',
    widths=[3.0, 5.0, 8.0],
    aligns=['center', 'left', 'left'],
    font_size=9.5,
)

# Appendix B
h1('附录 B 测试清单')

h2('B.1 可见性')
add_table(
    ['编号', '测试', '通过标准'],
    [
        ['V-01', 'SolidWorks 3D 视口', '非黑；模型/边线/尺寸可读。'],
        ['V-02', 'SolidWorks 旋转/缩放/平移', '连续 5 分钟可用；无整屏黑死。'],
        ['V-03', 'SolidWorks 装配体/工程图/RealView/全屏', '各模式可见。'],
        ['V-04', '微信聊天/图片/视频', '可见、可滚动/点击。'],
        ['V-05', 'Chrome/Electron/Office/视频', '可见、输入正常。'],
        ['V-06', '双显卡/4K/HDR', '记录结果；P0 允许关闭 HDR。'],
        ['V-07', '黑帧回退', 'WGC→DXGI→WGC 窗口→GDI 可触发；会话不断。'],
    ],
    '可见性测试清单',
    widths=[2.0, 7.0, 7.0],
    aligns=['center', 'left', 'left'],
)

h2('B.2 黑屏/无头/锁屏')
add_table(
    ['编号', '测试', '通过标准'],
    [
        ['S-01', '关闭显示器', '会话不断；唤醒恢复；无需本地按键。'],
        ['S-02', '显示器休眠/系统睡眠', '串流期间不进入；恢复后重建捕获。'],
        ['S-03', '拔显示器/合盖 + dummy plug', '2560×1440 可见；SolidWorks 正常渲染。'],
        ['S-04', 'Win+L 锁屏', '显示“已锁屏”；不黑死；不承诺抓安全桌面。'],
        ['S-05', 'RDP 同时连接', '检测并拒绝/提示；不抓 RDP 会话。'],
    ],
    '黑屏/无头/锁屏测试清单',
    widths=[2.0, 7.0, 7.0],
    aligns=['center', 'left', 'left'],
)

h2('B.3 输入/传输/安全/长稳')
add_table(
    ['编号', '测试', '通过标准'],
    [
        ['I-01', '相对鼠标/中键/滚轮/快捷键', '不漂移、不撞边、不粘键。'],
        ['I-02', '多屏/DPI 切换', '坐标正确；不重建会话。'],
        ['T-01', '直连/信令/打洞/中继', '均可建立；失败有明确错误码。'],
        ['T-02', '丢包/抖动/断网重连', '输入优先；视频可恢复；关键帧请求有效。'],
        ['A-01', '密码暴力/重放/MITM/未授权', '拒绝/锁定/告警；无明文密码。'],
        ['A-02', 'IPC/服务权限', 'ACL/PID/签名/白名单生效。'],
        ['L-01', '30 分钟长稳', '无黑死、无崩溃、无内存增长。'],
        ['L-02', '8 小时长稳', '内存/句柄/GPU 稳定；可重连。'],
    ],
    '输入/传输/安全/长稳测试清单',
    widths=[2.0, 7.0, 7.0],
    aligns=['center', 'left', 'left'],
)

# Appendix C
h1('附录 C 参考资料')

body('以下资料用于核对 API、协议与开源实现，不构成对第三方代码的复用许可。涉及具体版本时，以官方文档为准。')
add_table(
    ['资料', '用途', '链接'],
    [
        ['Microsoft Windows Graphics Capture', 'WGC 捕获窗口/显示器。', 'https://learn.microsoft.com/en-us/windows/uwp/audio-video-camera/screen-capture'],
        ['Microsoft DXGI Desktop Duplication', '桌面复制 API。', 'https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nn-dxgi1_2-idxgioutputduplication'],
        ['Microsoft SetThreadExecutionState', '阻止显示器/系统休眠。', 'https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-setthreadexecutionstate'],
        ['Microsoft SendInput', '键鼠注入。', 'https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput'],
        ['Sunshine', '低延迟串流架构参考（GPLv3）。', 'https://github.com/LizardByte/Sunshine'],
        ['RustDesk', 'Flutter + 原生核心 + 自建信令参考（AGPLv3）。', 'https://github.com/rustdesk/rustdesk'],
        ['Flutter', '跨平台 UI。', 'https://flutter.dev'],
        ['Go', '信令服务器。', 'https://go.dev'],
        ['本地：YCDesk v3.1 实施计划', '需求与范围输入。', 'D:\\MyProg\\NYCDesk\\DOC\\YCDesk-v3-CAD与AI团队-实施计划.html'],
        ['本地：v3-cad-ai/spec.md', '需求细化输入。', 'D:\\MyProg\\NYCDesk\\DOC\\v3-cad-ai\\spec.md'],
        ['本地：v3-cad-ai/tasks.md', '任务拆分输入。', 'D:\\MyProg\\NYCDesk\\DOC\\v3-cad-ai\\tasks.md'],
        ['本地：v3-cad-ai/checklist.md', '验收清单输入。', 'D:\\MyProg\\NYCDesk\\DOC\\v3-cad-ai\\checklist.md'],
    ],
    '参考资料',
    widths=[4.6, 6.0, 5.4],
    aligns=['left', 'left', 'left'],
    font_size=9.5,
)

body('（全文完）', space_before=12)

doc.save(str(OUT))
print(f'SAVED: {OUT}')
