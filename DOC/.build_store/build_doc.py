# -*- coding: utf-8 -*-
"""生成《NYCDesk-应用商店上架准备清单-v1.0.docx》"""
import os
from docx import Document
from docx.shared import Pt, Cm, RGBColor
from docx.enum.text import WD_ALIGN_PARAGRAPH
from docx.enum.section import WD_SECTION
from docx.enum.table import WD_TABLE_ALIGNMENT, WD_ALIGN_VERTICAL
from docx.oxml.ns import qn
from docx.oxml import OxmlElement

OUT = r"D:\MyProg\NYCDesk\DOC\NYCDesk-应用商店上架准备清单-v1.0.docx"

CN_BODY = "宋体"
CN_HEAD = "黑体"
EN = "Times New Roman"

_table_no = [0]


def set_run(run, cn=CN_BODY, size=12, bold=False, color=(0, 0, 0)):
    run.font.name = EN
    run.font.size = Pt(size)
    run.bold = bold
    run.font.color.rgb = RGBColor(*color)
    rPr = run._element.get_or_add_rPr()
    rFonts = rPr.find(qn("w:rFonts"))
    if rFonts is None:
        rFonts = OxmlElement("w:rFonts")
        rPr.append(rFonts)
    rFonts.set(qn("w:eastAsia"), cn)
    rFonts.set(qn("w:ascii"), EN)
    rFonts.set(qn("w:hAnsi"), EN)


def setup_styles(doc):
    st = doc.styles["Normal"]
    st.font.name = EN
    st.font.size = Pt(12)
    st.font.color.rgb = RGBColor(0, 0, 0)
    rPr = st.element.get_or_add_rPr()
    rFonts = rPr.find(qn("w:rFonts"))
    if rFonts is None:
        rFonts = OxmlElement("w:rFonts")
        rPr.append(rFonts)
    rFonts.set(qn("w:eastAsia"), CN_BODY)
    rFonts.set(qn("w:ascii"), EN)
    rFonts.set(qn("w:hAnsi"), EN)
    pf = st.paragraph_format
    pf.line_spacing = 1.5
    pf.first_line_indent = Pt(24)
    pf.space_before = Pt(0)
    pf.space_after = Pt(0)
    pf.alignment = WD_ALIGN_PARAGRAPH.JUSTIFY

    conf = [
        ("Heading 1", 16, 14, 6),
        ("Heading 2", 14, 11, 5),
        ("Heading 3", 12, 9, 4),
    ]
    for name, size, before, after in conf:
        s = doc.styles[name]
        s.font.name = EN
        s.font.size = Pt(size)
        s.font.bold = True
        s.font.color.rgb = RGBColor(0, 0, 0)
        rPr = s.element.get_or_add_rPr()
        rFonts = rPr.find(qn("w:rFonts"))
        if rFonts is None:
            rFonts = OxmlElement("w:rFonts")
            rPr.append(rFonts)
        rFonts.set(qn("w:eastAsia"), CN_HEAD)
        rFonts.set(qn("w:ascii"), EN)
        rFonts.set(qn("w:hAnsi"), EN)
        pf = s.paragraph_format
        pf.first_line_indent = Pt(0)
        pf.left_indent = Pt(0)
        pf.space_before = Pt(before)
        pf.space_after = Pt(after)
        pf.line_spacing = 1.5
        pf.keep_with_next = True
        pf.alignment = WD_ALIGN_PARAGRAPH.LEFT


def page_setup(doc):
    for sec in doc.sections:
        sec.page_width = Cm(21.0)
        sec.page_height = Cm(29.7)
        sec.top_margin = Cm(2.5)
        sec.bottom_margin = Cm(2.5)
        sec.left_margin = Cm(2.5)
        sec.right_margin = Cm(2.5)


def h1(doc, text):
    p = doc.add_paragraph(style="Heading 1")
    run = p.add_run(text)
    set_run(run, cn=CN_HEAD, size=16, bold=True)
    return p


def h2(doc, text):
    p = doc.add_paragraph(style="Heading 2")
    run = p.add_run(text)
    set_run(run, cn=CN_HEAD, size=14, bold=True)
    return p


def h3(doc, text):
    p = doc.add_paragraph(style="Heading 3")
    run = p.add_run(text)
    set_run(run, cn=CN_HEAD, size=12, bold=True)
    return p


def body(doc, text):
    p = doc.add_paragraph()
    run = p.add_run(text)
    set_run(run, size=12)
    return p


def caption(doc, text, above=True):
    p = doc.add_paragraph()
    run = p.add_run(text)
    set_run(run, size=10.5)
    pf = p.paragraph_format
    pf.first_line_indent = Pt(0)
    pf.alignment = WD_ALIGN_PARAGRAPH.CENTER
    pf.line_spacing = 1.0
    if above:
        pf.space_before = Pt(6)
        pf.space_after = Pt(4)
        pf.keep_with_next = True
    else:
        pf.space_before = Pt(4)
        pf.space_after = Pt(6)
    return p


def shade(cell, color="D9D9D9"):
    tcPr = cell._tc.get_or_add_tcPr()
    shd = OxmlElement("w:shd")
    shd.set(qn("w:val"), "clear")
    shd.set(qn("w:color"), "auto")
    shd.set(qn("w:fill"), color)
    tcPr.append(shd)


def set_cell_margins(table, left=108, right=108, top=40, bottom=40):
    tblPr = table._tbl.tblPr
    mar = OxmlElement("w:tblCellMar")
    for name, val in (("top", top), ("left", left), ("bottom", bottom), ("right", right)):
        el = OxmlElement(f"w:{name}")
        el.set(qn("w:w"), str(val))
        el.set(qn("w:type"), "dxa")
        mar.append(el)
    tblPr.append(mar)


def set_borders(table):
    tblPr = table._tbl.tblPr
    borders = OxmlElement("w:tblBorders")
    for edge in ("top", "left", "bottom", "right", "insideH", "insideV"):
        el = OxmlElement(f"w:{edge}")
        el.set(qn("w:val"), "single")
        el.set(qn("w:sz"), "4")
        el.set(qn("w:space"), "0")
        el.set(qn("w:color"), "000000")
        borders.append(el)
    tblPr.append(borders)


def fill_cell(cell, text, size=10.5, bold=False, align=WD_ALIGN_PARAGRAPH.LEFT):
    cell.text = ""
    p = cell.paragraphs[0]
    run = p.add_run(text)
    set_run(run, size=size, bold=bold)
    pf = p.paragraph_format
    pf.first_line_indent = Pt(0)
    pf.left_indent = Pt(0)
    pf.right_indent = Pt(0)
    pf.space_before = Pt(0)
    pf.space_after = Pt(0)
    pf.line_spacing = 1.0
    pf.alignment = align
    cell.vertical_alignment = WD_ALIGN_VERTICAL.CENTER


def add_table(doc, headers, rows, widths, cap=None, first_col_center=True, cap_no=None):
    if cap:
        if cap_no:
            caption(doc, "表%s  %s" % (cap_no, cap), above=True)
        else:
            _table_no[0] += 1
            caption(doc, "表%d  %s" % (_table_no[0], cap), above=True)
    table = doc.add_table(rows=1, cols=len(headers))
    table.style = "Table Grid"
    table.alignment = WD_TABLE_ALIGNMENT.CENTER
    table.autofit = False
    table.allow_autofit = False
    tblPr = table._tbl.tblPr
    layout = OxmlElement("w:tblLayout")
    layout.set(qn("w:type"), "fixed")
    tblPr.append(layout)
    set_borders(table)
    set_cell_margins(table)
    tblW = OxmlElement("w:tblW")
    tblW.set(qn("w:w"), str(int(sum(widths) * 567)))
    tblW.set(qn("w:type"), "dxa")
    tblPr.append(tblW)

    hdr = table.rows[0]
    trPr = hdr._tr.get_or_add_trPr()
    th = OxmlElement("w:tblHeader")
    trPr.append(th)
    cs = OxmlElement("w:cantSplit")
    trPr.append(cs)
    for i, h in enumerate(headers):
        c = hdr.cells[i]
        c.width = Cm(widths[i])
        fill_cell(c, h, bold=True, align=WD_ALIGN_PARAGRAPH.CENTER)
        shade(c)

    for row in rows:
        tr = table.add_row()
        trPr = tr._tr.get_or_add_trPr()
        cs = OxmlElement("w:cantSplit")
        trPr.append(cs)
        for i, val in enumerate(row):
            c = tr.cells[i]
            c.width = Cm(widths[i])
            if i == 0 and first_col_center:
                fill_cell(c, val, align=WD_ALIGN_PARAGRAPH.CENTER)
            else:
                fill_cell(c, val, align=WD_ALIGN_PARAGRAPH.LEFT)

    for row in table.rows:
        for i, c in enumerate(row.cells):
            c.width = Cm(widths[i])
    return table


def add_field(paragraph, instr, placeholder="1"):
    run = paragraph.add_run()
    f1 = OxmlElement("w:fldChar")
    f1.set(qn("w:fldCharType"), "begin")
    it = OxmlElement("w:instrText")
    it.set(qn("xml:space"), "preserve")
    it.text = instr
    f2 = OxmlElement("w:fldChar")
    f2.set(qn("w:fldCharType"), "separate")
    t = OxmlElement("w:t")
    t.text = placeholder
    f3 = OxmlElement("w:fldChar")
    f3.set(qn("w:fldCharType"), "end")
    for e in (f1, it, f2, t, f3):
        run._r.append(e)
    return run


def main():
    doc = Document()
    setup_styles(doc)
    page_setup(doc)

    sec_cover = doc.sections[0]

    # ---------------- 封面 ----------------
    for _ in range(4):
        p = doc.add_paragraph()
        p.paragraph_format.first_line_indent = Pt(0)

    p = doc.add_paragraph()
    p.paragraph_format.first_line_indent = Pt(0)
    p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    p.paragraph_format.space_after = Pt(18)
    set_run(p.add_run("NYCDesk 应用商店上架准备清单"), cn=CN_HEAD, size=18, bold=True)

    p = doc.add_paragraph()
    p.paragraph_format.first_line_indent = Pt(0)
    p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    p.paragraph_format.space_after = Pt(12)
    set_run(p.add_run("多平台发布流程、字段说明与材料模板"), cn="楷体", size=12)

    for _ in range(4):
        p = doc.add_paragraph()
        p.paragraph_format.first_line_indent = Pt(0)

    info = [
        ("文档版本", "v1.0"),
        ("编制日期", "2026 年 12 月 5 日"),
        ("适用产品", "NYCDesk 远程桌面（Windows / Linux / Android / iOS / macOS）"),
        ("覆盖渠道", "Microsoft Store、Apple App Store、Google Play、国内安卓商店"),
        ("文档用途", "上架执行与审核应对，可直接对照勾选"),
    ]
    t = doc.add_table(rows=0, cols=2)
    t.alignment = WD_TABLE_ALIGNMENT.CENTER
    t.autofit = False
    for k, v in info:
        row = t.add_row()
        row.cells[0].width = Cm(4.0)
        row.cells[1].width = Cm(11.0)
        fill_cell(row.cells[0], k, size=10.5, align=WD_ALIGN_PARAGRAPH.CENTER)
        fill_cell(row.cells[1], v, size=10.5)
        shade(row.cells[0], "F2F2F2")
    for row in t.rows:
        row.cells[0].width = Cm(4.0)
        row.cells[1].width = Cm(11.0)

    # ---------------- 目录 ----------------
    sec_toc = doc.add_section(WD_SECTION.NEW_PAGE)
    sec_toc.footer.is_linked_to_previous = False

    p = doc.add_paragraph()
    p.paragraph_format.first_line_indent = Pt(0)
    p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    p.paragraph_format.space_after = Pt(12)
    set_run(p.add_run("目　录"), cn=CN_HEAD, size=16, bold=True)

    p = doc.add_paragraph()
    p.paragraph_format.first_line_indent = Pt(0)
    p.paragraph_format.line_spacing = 1.0
    add_field(p, 'TOC \\o "1-2" \\h \\z \\u', "打开文档后按 F9 或右键“更新域”生成目录")

    # ---------------- 正文 ----------------
    sec_body = doc.add_section(WD_SECTION.NEW_PAGE)
    sec_body.footer.is_linked_to_previous = False
    pgNum = OxmlElement("w:pgNumType")
    pgNum.set(qn("w:start"), "1")
    sec_body._sectPr.append(pgNum)

    fp = sec_body.footer.paragraphs[0]
    fp.alignment = WD_ALIGN_PARAGRAPH.CENTER
    fp.paragraph_format.first_line_indent = Pt(0)
    add_field(fp, "PAGE", "1")

    # 1
    h1(doc, "1  适用范围与总体策略")

    h2(doc, "1.1  文档用途")
    body(doc, "本清单用于指导 NYCDesk 在主流应用商店完成上架，覆盖账号注册、资质办理、包体准备、字段填写、审核应对与后续维护六个环节。每一项均给出可直接执行的判断标准，而不是原则性描述。")
    body(doc, "清单中的字段名称以各平台开发者后台当期界面为准，费用与政策以平台最新页面为准。平台规则调整频繁，尤其是涉及敏感权限与远程访问类应用的条款，提交前应再次核对后台提示，不应以本文档的历史记录替代当期确认。")

    h2(doc, "1.2  双轨分发策略")
    body(doc, "远程桌面软件由控制端与被控端两类组件构成，两者的分发渠道不能相同。控制端负责解码画面、注入输入事件，运行在用户前台，行为边界清晰，符合商店对交互式应用的预期；被控端需要开机自启、常驻系统服务、捕获整个桌面并向系统注入输入，这类行为与商店的沙箱模型和权限政策存在结构性冲突。")
    body(doc, "因此采取双轨策略：控制端优先通过商店分发，以获得安装信任、自动更新通道和用户触达；被控端通过官网提供带签名的安装包，两者共用同一账号体系、配对协议与版本兼容策略。这一取舍不是权宜之计，而是由组件的权限模型决定的长期安排。")

    h2(doc, "1.3  组件与渠道对照")
    body(doc, "下表确定每个组件的唯一推荐渠道。同一组件不应在两个渠道分别维护两套功能，否则会造成协议版本与安全策略分叉。")
    add_table(
        doc,
        ["组件", "运行平台", "建议渠道", "主要理由"],
        [
            ["控制端", "Windows", "Microsoft Store、官网", "前台交互应用，无系统级常驻需求，适合商店分发与自动更新"],
            ["控制端", "Android", "Google Play、国内安卓商店、官网", "手机端以商店为主要入口，需完成封闭测试与 APP 备案"],
            ["控制端", "iOS / iPadOS", "Apple App Store", "系统不允许侧载，商店是唯一合规渠道"],
            ["控制端", "macOS", "官网公证 DMG", "Mac App Store 强制沙箱，屏幕录制与后台监听难以通过"],
            ["被控端", "Windows", "官网签名 MSI / EXE", "需服务常驻、开机自启、桌面捕获与会话控制"],
            ["被控端", "Linux", "官网 deb / AppImage / rpm", "消费级商店不覆盖，且需系统级权限"],
            ["信令与中继", "服务器", "不通过商店", "属于后端服务，需单独完成 ICP 备案与安全评估"],
        ],
        [2.6, 3.0, 5.2, 5.2],
        cap="组件与分发渠道对照",
    )

    # 2
    h1(doc, "2  时间倒排与关键路径")

    h2(doc, "2.1  资质倒排")
    body(doc, "软著登记与 APP 备案是周期最长且无法压缩的两项，必须在开发收尾阶段同步启动。以下节点以计划发布日为基准倒推，实际周期以受理机构当期进度为准。")
    add_table(
        doc,
        ["节点", "工作项", "前置依赖", "说明"],
        [
            ["T-90", "确定软件全称、简称与版本号", "产品命名定稿", "后续软著、备案、商店名称必须完全一致"],
            ["T-90", "提交计算机软件著作权登记", "源程序前后各 30 页、用户手册", "常规审查周期较长，可按需申请加急"],
            ["T-75", "域名注册、服务器就绪并完成 ICP 备案", "主体资质", "APP 备案沿用同一主体信息，无需重复填报"],
            ["T-60", "提交 APP 备案", "ICP 备案、包名、签名证书", "由接入服务商代为提交，省级通信管理局受理"],
            ["T-45", "注册各平台开发者账号并完成核验", "营业执照或身份证明", "企业账号需 DUNS 号或营业执照"],
            ["T-40", "隐私政策与用户协议定稿并上线", "权限清单确定", "必须公网可访问，且与实际权限一致"],
            ["T-30", "商店素材定稿", "界面冻结", "截图中出现的功能必须与提审版本一致"],
            ["T-21", "启动 Google Play 封闭测试", "内测包、测试者名单", "12 名测试者连续 14 天保持参与"],
            ["T-14", "提交 Microsoft Store 认证", "MSIX 包", "通常 1 至 3 个工作日完成"],
            ["T-7", "提交国内安卓商店", "软著证书、备案号", "各厂商审核约 3 至 7 天"],
            ["T-0", "正式发布", "全部审核通过", "同步开放官网下载与升级通道"],
        ],
        [2.0, 6.0, 4.0, 4.0],
        cap="上架资质与提交节点倒排",
    )

    h2(doc, "2.2  三条并行线")
    body(doc, "资质线由行政或商务人员推进，交付物是证书与备案号；技术线由开发人员推进，交付物是签名包体与权限声明；材料线由产品或运营人员推进，交付物是文案、截图与隐私政策。三条线在 T-7 汇合，任一延迟都会直接推迟发布日。")
    body(doc, "实践中最容易失控的是材料线，因为截图需要真实可用的功能与稳定的界面。建议在 T-30 前冻结界面，此后仅修复缺陷，不再调整布局与文案，避免截图与提审版本不一致导致退件。")

    # 3
    h1(doc, "3  通用材料清单")
    body(doc, "本章列出的材料在所有渠道复用，一次准备到位可以显著减少重复工作。各平台对尺寸与字数的具体要求不同，以最严格的一方为准准备源文件，再按平台裁剪。")

    h2(doc, "3.1  视觉素材")
    add_table(
        doc,
        ["素材", "规格", "数量", "适用平台"],
        [
            ["应用图标源图", "1024×1024，无透明通道", "1", "全平台"],
            ["Google Play 图标", "512×512", "1", "Google Play"],
            ["特色图片", "1024×500", "1", "Google Play"],
            ["宣传图", "1920×1080", "1", "Microsoft Store"],
            ["手机截图", "1080×1920 竖版", "4 至 6", "Google Play、App Store、国内商店"],
            ["平板截图", "2048×2732", "3 至 5", "App Store（iPad）"],
            ["桌面截图", "1920×1080", "3 至 5", "Microsoft Store、macOS"],
            ["应用内展示图", "与截图同尺寸", "按需", "国内商店活动位"],
        ],
        [3.8, 5.2, 2.6, 4.4],
        cap="通用视觉素材清单",
    )
    body(doc, "截图的第一张决定转化率。对 NYCDesk 而言，首图应当是远程画面中完整显示 SolidWorks 三维模型与特征树的工作界面，而不是登录页或连接列表，这直接回答用户最关心的问题。")

    h2(doc, "3.2  文本材料")
    add_table(
        doc,
        ["材料", "字数上限", "用途", "编写要求"],
        [
            ["应用名称", "30 字符", "全平台", "与软著全称或简称一致，不得随意变更"],
            ["副标题", "30 字符", "App Store", "说明核心差异，不堆砌关键词"],
            ["简短说明", "80 字符", "Google Play、国内商店", "一句话说清远程查看并操作 CAD 工作站"],
            ["完整描述", "4000 字符", "全平台", "按附录 A 结构撰写"],
            ["关键词", "100 字符", "App Store", "逗号分隔，不重复品牌词"],
            ["版本更新说明", "500 字符", "全平台", "按附录 E 模板撰写"],
            ["隐私政策", "无上限", "全平台", "按附录 B 框架撰写，独立成页"],
            ["用户协议", "无上限", "国内商店必需", "与隐私政策分开成文，单独链接"],
        ],
        [3.2, 2.6, 4.4, 5.8],
        cap="通用文本材料清单",
    )

    h2(doc, "3.3  技术与合规材料")
    add_table(
        doc,
        ["材料", "说明", "必要性"],
        [
            ["软件著作权登记证书", "名称须与商店展示名一致，改名需先办变更", "国内商店强制，海外建议具备"],
            ["APP 备案号", "在应用显著位置展示并链接备案系统", "国内强制"],
            ["ICP 备案号", "网站与信令服务所用域名", "国内强制"],
            ["营业执照", "企业主体，与软著权利人一致或具备授权", "国内强制"],
            ["测试账号与演示主机", "可完整演示配对与连接流程", "Apple、Google 必填"],
            ["权限说明表", "逐项说明权限用途与拒绝后果", "全平台，见附录 C"],
            ["安全说明文档", "加密方式、数据流向、日志留存策略", "审核问询时提供"],
            ["内容分级问卷", "IARC 统一问卷", "全平台"],
        ],
        [4.2, 7.4, 4.4],
        cap="技术与合规材料清单",
    )

    # 4
    h1(doc, "4  Microsoft Store 上架清单")

    h2(doc, "4.1  账号与前置条件")
    body(doc, "在 storedeveloper.microsoft.com 注册开发者账号。个人账号与企业账号在新流程下均免收注册费，个人账号使用政府签发的身份证件加自拍完成核验，企业账号需提供 DUNS 号或营业执照等成立文件。核验通过后进入 Partner Center 的“应用和游戏”页面开始提交。")
    body(doc, "账号类型一经确定无法在后台互转。若后续需要以企业名义发布，必须重新注册企业账号，因此首次注册时就应按实际发布主体选择，避免应用积累的评价与下载量无法迁移。")

    h2(doc, "4.2  打包与签名")
    body(doc, "商店接受 MSIX 与 MSI / EXE 两类包体，两者的签名责任完全不同，这一差异直接影响发布成本。")
    add_table(
        doc,
        ["打包方式", "签名责任", "更新机制", "适用场景"],
        [
            ["MSIX", "微软在认证后自动重签名，无需自购证书", "商店托管更新", "控制端首选"],
            ["MSI / EXE", "须自行使用受信任证书完成 Authenticode 签名", "需自行实现更新检查", "被控端官网分发"],
            ["未签名 EXE", "无签名", "无", "不建议，SmartScreen 会直接拦截"],
        ],
        [3.0, 6.4, 3.4, 3.2],
        cap="Microsoft Store 包体与签名方式对比",
    )
    body(doc, "控制端建议打包为 MSIX，可直接省去代码签名证书的采购与轮换成本；被控端需要安装系统服务与驱动组件，不适合放入 MSIX 的隔离环境，应以签名 MSI 分发，并在安装包中一并部署更新程序。")

    h2(doc, "4.3  提交字段")
    add_table(
        doc,
        ["字段", "填写内容", "注意事项"],
        [
            ["保留的产品名称", "NYCDesk", "提交前先在 Partner Center 查重"],
            ["产品类型", "应用，Windows 桌面", "选择 MSIX 打包提交"],
            ["类别", "工作效率，子类远程访问", "影响推荐位与搜索归类"],
            ["定价与可用性", "免费，全部市场", "内购或订阅另行配置"],
            ["年龄分级", "按 IARC 问卷结果", "远程访问类通常为 12 岁以上"],
            ["隐私政策 URL", "公网可访问页面", "必填，缺失无法提交"],
            ["系统要求", "Windows 10 1809 及以上，x64 / arm64", "必须与实际构建一致"],
            ["商店描述", "见附录 A", "不超过 10000 字符"],
            ["商店截图", "至少 1 张，1920×1080", "首图体现 CAD 场景"],
            ["提交选项", "渐进式推出", "建议先放量 10% 观察崩溃率"],
        ],
        [3.6, 6.6, 5.6],
        cap="Microsoft Store 提交字段",
    )

    h2(doc, "4.4  审核要点")
    body(doc, "微软的认证重点是包体可安装性、系统兼容性与政策合规，通常 1 至 3 个工作日完成，复杂应用可能延长。常见问题集中在三处：声明的最低系统版本高于实际构建、截图与实际界面不符、隐私政策未覆盖实际收集的数据。")
    body(doc, "若应用需要访问网络端口或后台常驻，应在提交说明中主动写明用途与用户可见的关闭入口。主动说明可以把审核方的疑问前移，减少往返。")

    # 5
    h1(doc, "5  Apple App Store 上架清单")

    h2(doc, "5.1  账号与前置条件")
    body(doc, "需加入 Apple Developer Program 并完成年费缴纳。企业主体建议申请组织账号，需提供 DUNS 编号；个人账号在应用归属与转让上限制较多。创建 App ID 时应同步开启所需的 Capability，后续变更需要重新生成描述文件。")

    h2(doc, "5.2  构建与上传")
    body(doc, "使用 Xcode 归档并通过 App Store Connect 上传。上传前需确认隐私清单已声明所用的 SDK 及其数据收集行为，否则会在上传阶段被自动拒绝。若应用使用加密通信，需在出口合规问卷中如实选择，使用系统标准加密可适用豁免条款。")

    h2(doc, "5.3  提交字段")
    add_table(
        doc,
        ["字段", "填写内容", "注意事项"],
        [
            ["App 名称", "NYCDesk", "30 字符以内"],
            ["副标题", "CAD 与办公远程桌面", "30 字符以内"],
            ["主类别", "商务，次类别效率", "影响榜单归类"],
            ["年龄分级", "按问卷结果，通常 4+ 或 12+", "问卷与实际内容一致"],
            ["App 隐私", "隐私清单与数据收集声明", "必须与实际集成的 SDK 一致"],
            ["描述", "见附录 A", "4000 字符以内"],
            ["关键词", "远程桌面,远程控制,CAD,SolidWorks,办公", "100 字符以内，逗号分隔"],
            ["截图", "6.9 英寸、6.5 英寸及 iPad 13 英寸", "缺少任一套尺寸会被拒"],
            ["审核备注", "见附录 D", "提供演示账号与复现步骤"],
            ["出口合规", "使用标准加密则选择豁免", "与加密实现保持一致"],
        ],
        [3.4, 6.6, 5.8],
        cap="App Store 提交字段",
    )

    h2(doc, "5.4  沙箱限制与应对")
    body(doc, "Mac App Store 要求应用启用沙箱，被控端需要长期监听端口、捕获全屏、模拟键鼠事件，这些能力与沙箱的权限模型冲突，实际审核中很难通过。行业通行做法是 Mac 被控端以公证过的 DMG 在官网分发，客户端则正常上架，两者通过同一账号体系连接。")
    body(doc, "iOS 端只作为控制端使用，不提供被他机控制的能力，因此不涉及后台常驻与屏幕采集，审核风险较低。审核时仍需提供可用的演示主机，否则审核员无法验证连接流程，会以无法评估功能为由退回。")

    # 6
    h1(doc, "6  Google Play 上架清单")

    h2(doc, "6.1  账号与封闭测试门槛")
    body(doc, "注册 Play Console 需支付一次性费用并完成身份验证。新建的个人开发者账号必须先完成一轮封闭测试：至少 12 名测试者连续 14 天保持参与，之后才能申请生产访问权限。企业账号不适用该限制。")
    body(doc, "这一门槛会实质推迟发布计划，应在 T-21 前组织好测试者并确保其每日实际打开应用。测试者中途退出会导致周期重算，建议准备 15 人以上的名单留出余量。")

    h2(doc, "6.2  技术声明")
    body(doc, "目标 Android 14 及以上的应用必须为每个前台服务声明类型。屏幕共享需使用 mediaProjection 类型，在清单中声明 FOREGROUND_SERVICE_MEDIA_PROJECTION 权限，并在 Play Console 的“应用内容”页面单独申报该用途。声明缺失会导致运行时抛出异常，也会在审核阶段被直接拒绝。")
    body(doc, "若控制端需要向本机注入输入事件，通常要依赖无障碍服务。Play 对无障碍 API 的用途审查严格，仅允许辅助残障用户等有限场景。远程控制用途存在被判为滥用的风险，因此 Android 端建议只做查看与轻量操作，完整控制能力保留在桌面端。")

    h2(doc, "6.3  提交字段")
    add_table(
        doc,
        ["字段", "填写内容", "注意事项"],
        [
            ["应用名称", "NYCDesk", "30 字符以内"],
            ["简短说明", "远程查看并操作你的 CAD 工作站", "80 字符以内"],
            ["完整说明", "见附录 A", "4000 字符以内"],
            ["应用图标", "512×512", "不得含透明通道"],
            ["特色图片", "1024×500", "必填项"],
            ["截图", "至少 2 张，手机与平板分别提供", "建议 4 至 6 张"],
            ["内容分级", "IARC 问卷", "必填，影响分区可见性"],
            ["目标受众", "18 岁以上", "与分级结果保持一致"],
            ["数据安全", "逐项声明收集与共享行为", "必须与隐私政策一致"],
            ["前台服务类型", "mediaProjection", "Android 14 以上必须申报"],
            ["测试轨道", "封闭测试 12 人，连续 14 天", "生产访问的前置条件"],
        ],
        [3.4, 6.6, 5.8],
        cap="Google Play 提交字段",
    )

    h2(doc, "6.4  审核风险点")
    body(doc, "除封闭测试门槛外，主要风险集中在权限申报与数据安全表单的一致性。表单中声明“不收集数据”而隐私政策写明收集连接日志，会被判定为误导；声明收集设备标识但未在隐私政策中列出，同样会被拒。")
    body(doc, "另一类风险是描述中的表述。使用“远程控制他人设备”“无需对方确认”等措辞会被归入高风险类别，应当改为强调本人设备的跨端访问，并明确说明每次连接都需要被控端确认。")

    # 7
    h1(doc, "7  国内安卓商店上架清单")

    h2(doc, "7.1  资质要求")
    body(doc, "国内渠道的审核以资质为主，技术问题反而次要。依据工信部移动互联网应用程序备案要求，在境内从事互联网信息服务的应用须完成备案，未备案不得上架；分发平台也不得为未备案应用提供分发服务。")
    body(doc, "软件著作权的分量因平台而异。小米要求上架应用提供计算机软件著作权登记证书、APP 电子版权证书或软件著作权认证证书三者之一；华为将备案列为必须项，软著列为建议项，但实际审核会核查知识产权归属。稳妥做法是两者齐备。")
    body(doc, "软著权利人应与上架主体一致，若使用第三方公司登记的证书，需提供授权说明。应用在商店展示的名称必须与软著全称或简称对得上，改名后要先办理登记事项变更，否则会在提交阶段被退回。")

    h2(doc, "7.2  备案流程")
    body(doc, "备案通过接入服务商提交，不由开发者直接向通信管理局报送。流程为：准备主体身份材料与企业资质，在接入商备案系统填写应用名称、包名、域名与服务器信息，完成真实性核验，由省级通信管理局审核，通过后获得备案编号。材料齐全的情况下，受理机构应在二十个工作日内完成备案。")
    body(doc, "备案完成后须在应用显著位置展示备案编号，并在编号下方按要求链接备案系统网址。应用信息发生变更或停止服务时，应办理变更或注销手续，不能仅更新商店页面。")

    h2(doc, "7.3  提交字段")
    add_table(
        doc,
        ["字段", "填写内容", "注意事项"],
        [
            ["应用名称", "NYCDesk", "与软著证书名称一致"],
            ["包名", "com.nycdesk.client", "上架后不可更改"],
            ["版本号与版本代码", "1.0.0 / 10000", "必须递增，不可回退"],
            ["软著证书", "计算机软件著作权登记证书", "小米强制三选一"],
            ["APP 备案号", "由接入服务商下发", "华为等平台列为必须项"],
            ["营业执照", "企业主体", "个人主体功能受限"],
            ["隐私政策与用户协议", "两个独立页面", "必须公网可访问"],
            ["权限说明", "逐项填写用途与场景", "缺失是常见退件原因"],
            ["测试账号", "可用账号与演示主机", "审核阶段会实际登录验证"],
            ["应用分类", "效率 / 办公", "分类错误影响分发与推荐"],
        ],
        [3.4, 6.6, 5.8],
        cap="国内安卓商店提交字段",
    )

    h2(doc, "7.4  审核要点")
    body(doc, "国内平台的审核会实际运行应用，因此演示主机必须在审核期内保持在线，测试账号不能过期。若审核时无法连接，会以功能无法验证为由退回，重新排队将额外消耗数天。")
    body(doc, "权限说明是第二大退件原因。读取设备信息、自启动、悬浮窗、无障碍等权限必须逐项写明使用场景，且说明文字要能被普通用户理解，不能只写技术术语。涉及自启动的，还应在应用内提供明显可关闭的开关。")

    # 8
    h1(doc, "8  远程控制类软件专项合规")

    h2(doc, "8.1  授权与可见性")
    body(doc, "远程控制类应用近年来是各平台的重点审查对象，核心要求是让被控方始终知情并可随时终止。被控端应提供常驻的状态提示，明确显示当前是否处于被连接状态、连接方标识与已持续时间；断开操作必须在两处可用，即被控端界面与控制端界面。")
    body(doc, "首次连接必须经过被控端确认，确认信息应包含连接方设备名称与来源 IP 的城市级位置。不支持在用户不知情的情况下静默建立连接，也不应提供隐藏托盘图标或隐藏进程的能力，这类设计会被直接判定为恶意行为。")

    h2(doc, "8.2  权限最小化")
    body(doc, "只申请功能必需且用户可理解的权限。屏幕捕获、输入注入、开机自启是三项核心权限，其余如通讯录、短信、通话记录、精确定位均与功能无关，申请即构成风险。Android 端应避免申请 MANAGE_EXTERNAL_STORAGE 等宽泛权限，改用分区存储与文件选择器。")

    h2(doc, "8.3  安全说明要素")
    body(doc, "审核问询与用户质疑都集中在数据流向，准备一份可随时提供的安全说明能显著缩短沟通。说明应包含四项内容：传输是否端到端加密及所用算法，画面与输入数据是否经过服务器留存及留存时长，账号与配对凭据的存储方式，以及日志记录的范围与访问权限。")
    body(doc, "若采用信令服务器中转，需明确说明服务器仅转发加密后的媒体流，无法解密内容；若在特定网络条件下降级为中继转发，应说明降级条件与用户可见提示。含糊其辞会被要求补充材料。")

    h2(doc, "8.4  防滥用机制")
    body(doc, "应具备基础的滥用防护，包括连接频率限制、异常地理位置告警、配对码有效期与一次性使用、失败次数锁定。这些机制不仅降低被用于诈骗的风险，也是审核时证明产品设计审慎的直接证据。")
    body(doc, "同时应提供举报与滥用上报入口，并在隐私政策中写明处理流程。部分平台会就此项单独问询，提前准备可减少一轮往返。")

    # 9
    h1(doc, "9  版本更新与长期维护")

    h2(doc, "9.1  更新节奏")
    body(doc, "控制端建议保持每两至四周一次的功能更新，被控端因涉及系统服务，建议合并为每月一次，并在发布说明中提示两端协议版本的最低兼容要求。强制升级会给用户带来中断，宜采用宽限期策略，在旧版本停止工作前提前通知。")

    h2(doc, "9.2  版本号规范")
    body(doc, "采用主版本、次版本、修订号三段式。主版本变更表示协议不兼容，需双端同步升级；次版本表示新增功能且向后兼容；修订号仅用于缺陷修复。Android 的版本代码必须单调递增，iOS 的构建号同理，回退版本会被商店直接拒绝。")

    h2(doc, "9.3  下架与合规复查")
    body(doc, "平台政策通常在年中与年末集中调整，建议每季度复查一次已上架页面的合规项，重点是隐私政策与实际权限的一致性、数据安全表单、前台服务类型声明。应用被投诉或下架时，应先在后台查看具体条款编号，再针对性整改，避免盲目重新提交导致账号信誉受损。")

    # ---------------- 附录 ----------------
    def h1c(text):
        p = doc.add_paragraph(style="Heading 1")
        run = p.add_run(text)
        set_run(run, cn=CN_HEAD, size=16, bold=True)
        p.alignment = WD_ALIGN_PARAGRAPH.CENTER
        p.paragraph_format.page_break_before = True
        return p

    h1c("附录A  商店简介与详细描述模板")
    body(doc, "以下文案可直接作为提交底稿，方括号内为需要替换的信息。同一份描述可复用于各平台，仅需按字数上限裁剪，不应针对不同平台改写产品定位，否则会造成用户认知不一致。")
    add_table(
        doc,
        ["段落", "作用", "参考写法"],
        [
            ["第一段", "产品定位", "NYCDesk 是一款面向工程师与办公用户的远程桌面工具，可在 Windows、Linux、Android 与 iOS 之间建立直连或经信令服务器中转的加密连接。"],
            ["第二段", "核心能力", "支持查看并操作远端桌面、多显示器切换、文件双向传输、剪贴板同步与无人值守连接，连接过程需被控端确认。"],
            ["第三段", "与普通远程桌面的差异", "针对三维 CAD 场景优化画面采集路径，SolidWorks 的模型视图、特征树与独占全屏窗口均可正常呈现；显示器关闭、主机无头或系统锁屏时仍可获取桌面画面。"],
            ["第四段", "典型场景", "出差时查看工位电脑、居家操作工作站、跨系统协作与远程协助，不改变原有软件授权与本地文件布局。"],
            ["第五段", "安全说明", "媒体流端到端加密，配对需一次性验证码，被控端常驻状态提示并可随时断开，连接日志仅用于安全审计。"],
            ["第六段", "支持信息", "提供使用文档与邮件支持，被控端在官网单独下载，与控制端版本保持兼容。"],
        ],
        [2.4, 4.0, 9.6],
        cap="商店完整描述段落模板",
        cap_no="A.1",
    )
    body(doc, "简短说明控制在 80 字符以内，推荐写法为：远程查看并操作你的 CAD 工作站，SolidWorks 与办公应用原样呈现。")
    body(doc, "描述中禁止出现以下表述：远程控制他人电脑、无需对方同意、隐藏运行、后台静默、绕过权限。这类措辞会直接触发高风险判定，即便功能本身合规也会被拒。")

    h1c("附录B  隐私政策框架模板")
    body(doc, "隐私政策须独立成页并公网可访问。以下十节为最低覆盖范围，缺少任一项都可能被平台以信息不完整退回。")
    add_table(
        doc,
        ["章节", "必须写明的内容"],
        [
            ["收集的信息", "账号信息、设备型号与系统版本、连接元数据（时间、时长、两端地域）、诊断日志，逐项说明采集字段"],
            ["使用目的", "每类信息对应的具体用途，不得写“用于改进服务”这类笼统表述"],
            ["画面与输入数据", "是否采集、是否经过服务器、是否留存及留存时长、加密方式，这一段是审核重点"],
            ["共享与第三方", "列明集成的统计、推送、崩溃分析 SDK 及其收集范围，未集成的不得写入"],
            ["存储与期限", "数据存储的国家或地区、保存期限、到期后的处理方式"],
            ["用户权利", "访问、更正、导出、删除、注销账号的具体路径与响应时限"],
            ["未成年人", "是否面向未成年人、年龄限制与监护措施"],
            ["安全措施", "传输与存储加密、访问控制、安全事件通知机制"],
            ["政策更新", "更新方式与生效时间，重大变更的通知途径"],
            ["联系方式", "数据保护负责人邮箱与通信地址"],
        ],
        [3.6, 12.4],
        cap="隐私政策章节框架",
        cap_no="B.1",
    )

    h1c("附录C  权限使用说明表模板")
    body(doc, "下表既是国内商店的必填内容，也是应用内权限弹窗文案的来源。面向用户的说明必须让非技术用户看懂，不能只写权限名称。")
    add_table(
        doc,
        ["权限", "触发时机", "面向用户的说明文字", "未授权的后果"],
        [
            ["屏幕捕获", "用户点击开始共享", "用于把你当前桌面的画面发送给你已授权的设备", "无法共享画面，仅能查看对方"],
            ["输入注入", "控制端发起键鼠操作", "用于把远端设备的鼠标与键盘操作应用到本机", "只能观看，不能操作"],
            ["开机自启", "用户在设置中开启无人值守", "用于断电重启后保持可连接，可随时关闭", "需手动启动被控端"],
            ["网络监听", "建立直连", "用于接受已配对设备的直接连接，端口与加密方式见帮助文档", "仅能通过信令服务器连接"],
            ["通知", "被连接或有文件传输时", "用于提示当前连接状态与传输进度", "状态提示仅在应用内可见"],
            ["存储读写", "用户选择文件传输", "用于读取或保存你主动选择的文件", "无法传输文件"],
        ],
        [3.0, 3.4, 6.4, 3.2],
        cap="权限使用说明表",
        cap_no="C.1",
    )

    h1c("附录D  审核备注与演示账号模板")
    body(doc, "审核备注是决定审核效率的关键材料。Apple 与 Google 的审核人员无法自行搭建被控环境，必须由你提供可直接登录的演示条件，并保证在审核期内持续可用。")
    body(doc, "中文版本建议如下填写：测试账号为 [demo@nycdesk.com]，密码为 [XXXXXX]；演示主机地址为 [demo.nycdesk.com:8443]，配对码为 [123456]，有效期至 [YYYY-MM-DD]；复现路径为登录后点击“连接”，选择演示主机，输入配对码，进入桌面后打开示例 CAD 文件；本应用为远程桌面客户端，需配合官网单独下载的被控端使用，审核期间演示主机保持在线；联系邮箱为 [support@nycdesk.com]。")
    body(doc, "英文版本建议如下填写：Test account: [demo@nycdesk.com] / [XXXXXX]. Demo host: [demo.nycdesk.com:8443], pairing code [123456], valid until [YYYY-MM-DD]. Steps: sign in, tap Connect, select the demo host, enter the pairing code, then open the sample CAD file on the remote desktop. This app is a remote desktop client and requires the host agent distributed from our website; the demo host stays online during review. Contact: [support@nycdesk.com].")
    body(doc, "演示主机应预置一个可打开的三维模型文件，让审核人员能直接验证 CAD 画面显示效果。空桌面会让“是否真的支持三维图形”这一核心卖点无法被评估，容易引来额外问询。")

    h1c("附录E  版本更新说明模板")
    body(doc, "更新说明按新增、优化、修复、兼容提示四段撰写，每段不超过三条，避免罗列内部重构细节。参考写法如下：")
    body(doc, "版本 [1.0.1]。新增：支持多显示器单独选择与切换。优化：提升三维视图在高分屏下的清晰度，降低首次连接等待时间。修复：修复锁屏状态下偶发黑屏的问题。兼容提示：被控端需同步升级至 [1.0.1]，旧版本将在 [YYYY-MM-DD] 后停止连接。")

    h1c("附录F  上架自检表")
    body(doc, "下表用于提交前的最终核对，建议打印后逐项确认并签字。任一项未通过都不应提交，因为退回后重新排队的时间成本远高于自查。")
    add_table(
        doc,
        ["环节", "检查项", "结果", "备注"],
        [
            ["资质", "软著证书名称与商店展示名一致", "", ""],
            ["资质", "APP 备案号已下发并在应用内展示", "", ""],
            ["资质", "营业执照与软著权利人一致或具备授权", "", ""],
            ["包体", "安装包已签名，安装过程无警告", "", ""],
            ["包体", "最低系统版本与商店声明一致", "", ""],
            ["包体", "版本代码单调递增，未回退", "", ""],
            ["功能", "首次连接需被控端确认", "", ""],
            ["功能", "被控端有常驻状态提示且可随时断开", "", ""],
            ["功能", "显示器关闭与锁屏状态下仍可获取画面", "", ""],
            ["功能", "SolidWorks 三维视图与特征树正常显示", "", ""],
            ["素材", "首图为 CAD 场景的实际界面", "", ""],
            ["素材", "截图与提审版本界面一致", "", ""],
            ["素材", "图标无透明通道，各尺寸齐全", "", ""],
            ["文本", "描述中无高风险措辞", "", ""],
            ["文本", "隐私政策与实际权限逐项对应", "", ""],
            ["文本", "用户协议单独成文并可访问", "", ""],
            ["合规", "权限说明表已填写完整", "", ""],
            ["合规", "数据安全表单与隐私政策一致", "", ""],
            ["合规", "前台服务类型已申报 mediaProjection", "", ""],
            ["合规", "未申请与功能无关的敏感权限", "", ""],
            ["审核", "演示账号可登录且未过期", "", ""],
            ["审核", "演示主机在审核期内保持在线", "", ""],
            ["审核", "审核备注已附复现步骤", "", ""],
            ["发布", "已配置渐进式放量与崩溃监控", "", ""],
        ],
        [2.2, 9.8, 2.0, 2.0],
        cap="上架提交前自检表",
        cap_no="F.1",
    )

    doc.save(OUT)
    print("saved:", OUT)


if __name__ == "__main__":
    main()