@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.Manifest
import android.app.*
import android.content.*
import android.content.pm.*
import android.graphics.*
import android.graphics.drawable.*
import android.media.projection.*
import android.os.*
import android.provider.*
import android.text.*
import android.util.TypedValue
import android.view.*
import android.widget.*
import com.nycdesk.app.input.*
import com.nycdesk.app.media.*
import com.nycdesk.app.net.*
import com.nycdesk.app.net.host.*
import com.nycdesk.app.view.*
import java.util.*

/**
 * 应用骨架：顶栏 → 页面 → 底部导航 → 状态条（规格 §2 的 Material 等价物）。
 *
 * 页面只建一次、放在一个 FrameLayout 里：会话覆盖层挂在主控页上，每次切页重建会把
 * 正在进行的连接界面一起丢掉。
 */
internal fun MainActivity.buildRoot(): View {
    val root = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setBackgroundColor(ui.color(R.color.nyc_bg))
    }
    topBar = buildTopBar()
    root.addView(
        topBar,
        LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_topbar_height),
        ),
    )
    pageHost = FrameLayout(this).apply {
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
    }
    pageRole = buildRolePage()
    pageController = buildControllerPage()
    pageControlled = buildControlledPage()
    pageSettings = buildSettingsPage()
    pageLog = buildLogPage()
    for (page in listOf(pageRole, pageController, pageControlled, pageSettings, pageLog)) {
        pageHost.addView(
            page,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )
    }
    root.addView(pageHost)
    bottomNav = buildBottomNav()
    root.addView(
        bottomNav,
        LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_nav_height),
        ),
    )
    statusBar = buildStatusBar()
    root.addView(
        statusBar,
        LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_statusbar_height),
        ),
    )
    showPage(AppShell.Page.ROLE)
    return root
}

/** 顶栏：品牌方块 + 产品名 + 当前页标题 + 日志入口 + 状态徽标（规格 §2 顶栏的 Material 版）。 */
internal fun MainActivity.buildTopBar(): View {
    val bar = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setBackgroundColor(ui.color(R.color.nyc_surface))
        setPadding(dp(16), 0, dp(8), 0)
        elevation = dp(1).toFloat()
    }
    bar.addView(TextView(this).apply {
        text = "NY"
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
        gravity = Gravity.CENTER
        setTextColor(Color.WHITE)
        background = GradientDrawable().apply {
            cornerRadius = dp(8).toFloat()
            setColor(ui.color(R.color.nyc_primary))
        }
        layoutParams = LinearLayout.LayoutParams(dp(26), dp(26)).apply { rightMargin = dp(8) }
    })
    bar.addView(TextView(this).apply {
        text = AppShell.BRAND
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_page))
        setTypeface(Typeface.DEFAULT_BOLD)
        setTextColor(ui.color(R.color.nyc_text))
    })
    topBarTitle = TextView(this).apply {
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_body))
        setTextColor(ui.color(R.color.nyc_text_muted))
        setPadding(dp(8), 0, 0, 0)
    }
    bar.addView(
        topBarTitle,
        LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
    )
    // 顶栏不再有日志按钮（NYCD-186）：它与两页底部的日志盒重复，整条删掉。
    // 整页日志的入口在两个日志盒的标题行（「查看全部」），见 LogBoxActions。
    //
    // 顶栏也不再挂状态徽标（2026-12-13）：它与底部状态条说的是同一件事，
    // 于是同一屏顶部一个「已连接」、底部一个「已连接」。状态词只有状态条那一处。
    return bar
}

/** 底部导航：主页 / 被控端 / 主控端 / 设置（规格 §2 侧栏的 Material 版）。 */
internal fun MainActivity.buildBottomNav(): View {
    val bar = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setBackgroundColor(ui.color(R.color.nyc_surface))
        elevation = dp(1).toFloat()
    }
    navItems = LinkedHashMap()
    navIcons = LinkedHashMap()
    for (page in AppShell.NAV) {
        val item = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            isClickable = true
            isFocusable = true
            contentDescription = AppShell.navDescription(page)
            setOnClickListener { showPage(page) }
        }
        val icon = ui.icon(navIcon(page), R.color.nyc_text_muted)
        item.addView(icon, LinearLayout.LayoutParams(dp(22), dp(22)))
        val label = TextView(this).apply {
            text = page.navLabel
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
            setTextColor(ui.color(R.color.nyc_text_muted))
            gravity = Gravity.CENTER
        }
        item.addView(
            label,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { topMargin = dp(2) },
        )
        item.tag = label
        bar.addView(
            item,
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f),
        )
        navItems[page] = item
        navIcons[page] = icon
    }
    return bar
}

internal fun MainActivity.navIcon(page: AppShell.Page): Int = when (page) {
    AppShell.Page.ROLE -> R.drawable.ic_nav_role
    AppShell.Page.CONTROLLED -> R.drawable.ic_nav_controlled
    AppShell.Page.CONTROLLER -> R.drawable.ic_nav_controller
    AppShell.Page.SETTINGS -> R.drawable.ic_nav_settings
}

/** 状态条：连接状态 · 被控状态 · 版本（规格 §2）。 */
internal fun MainActivity.buildStatusBar(): View {
    val bar = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setBackgroundColor(ui.color(R.color.nyc_surface))
        setPadding(dp(16), 0, dp(16), 0)
    }
    statusLeft = statusCell()
    statusMiddle = statusCell()
    statusRight = statusCell()
    bar.addView(statusLeft)
    bar.addView(
        statusMiddle,
        LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
    )
    bar.addView(statusRight)
    return bar
}

internal fun MainActivity.statusCell(): TextView = TextView(this).apply {
    setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
    setTextColor(ui.color(R.color.nyc_text_muted))
    isSingleLine = true
    ellipsize = TextUtils.TruncateAt.END
}

/**
 * 主页（这次改版的新首页，规格 §4.1）：hero + 两张 role-card。
 *
 * 为什么要有这一页：改前首页直接是连接表单，用户先看到一排输入框，才在卡片上读到自己
 * 其实是「主控端」。先选角色，再谈怎么连 —— 被控端的入口也才有地方摆（哪怕本端还没实现）。
 */
internal fun MainActivity.buildRolePage(): View {
    val scroll = ui.page()
    val col = ui.column(scroll)
    val hero = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        gravity = Gravity.CENTER
        setPadding(0, dp(32), 0, dp(24))
    }
    hero.addView(
        ImageView(this).apply { setImageResource(R.mipmap.ic_launcher) },
        LinearLayout.LayoutParams(dp(64), dp(64)),
    )
    hero.addView(TextView(this).apply {
        text = AppShell.BRAND
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_hero))
        setTypeface(Typeface.DEFAULT_BOLD)
        setTextColor(ui.color(R.color.nyc_text))
        gravity = Gravity.CENTER
        setPadding(0, dp(8), 0, 0)
    })
    hero.addView(TextView(this).apply {
        text = AppShell.HERO_SUBTITLE
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_body))
        setTextColor(ui.color(R.color.nyc_text_muted))
        gravity = Gravity.CENTER
        setPadding(dp(8), dp(6), dp(8), 0)
    })
    col.addView(hero)
    col.addView(
        roleCard(
            AppShell.Page.CONTROLLER,
            "主控端",
            "我在控制别人：连到另一台设备",
            R.drawable.ic_nav_controller,
        ).root,
        ui.cardParams(),
    )
    col.addView(
        roleCard(
            AppShell.Page.CONTROLLED,
            "被控端",
            "允许别人控制我：这台手机变成被控端",
            R.drawable.ic_nav_controlled,
        ).root,
        ui.cardParams(),
    )
    col.addView(
        ui.hint(
            "两个角色要各选一次：手机当主控端时，被控设备在桌面端打开「被控端」。",
        ),
    )
    return scroll
}

internal fun MainActivity.roleCard(page: AppShell.Page, title: String, desc: String, iconRes: Int): Ui.Card {
    val card = ui.card()
    val row = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
    }
    row.addView(ui.icon(iconRes), LinearLayout.LayoutParams(dp(28), dp(28)).apply { marginEnd = dp(12) })
    val texts = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    texts.addView(
        ui.text(title, R.dimen.nyc_text_page, R.color.nyc_text).apply {
            setTypeface(Typeface.DEFAULT_BOLD)
        },
    )
    texts.addView(ui.hint(desc))
    row.addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
    row.addView(ui.text("›", R.dimen.nyc_text_page, R.color.nyc_text_weak))
    card.body.addView(row)
    card.root.isClickable = true
    card.root.isFocusable = true
    card.root.contentDescription = title + "：" + desc
    card.root.setOnClickListener { showPage(page) }
    return card
}

/**
 * 主控端页（规格 §4.3，NYCD-186 调整）：page-top → 连接方式（分段 + 当前方式的字段 + 主操作）
 * → 连接历史 → 详情（可折叠）→ 连接日志（可收起）。
 *
 * 设备信息卡去掉了：用户原话「主控端和被控端页面的设备信息卡片和内容都相同，同一移动到
 * 设置页面显示」，现在只在设置页出现一次。
 */
@Suppress("LongMethod", "CyclomaticComplexMethod") // 主控页是一整页控件树，拆开会让控件创建顺序与字段赋值散掉。
internal fun MainActivity.buildControllerPage(): View {
    val host = FrameLayout(this)
    val scroll = ui.page()
    val col = ui.column(scroll)
    // 页名只在顶栏（`topBarTitle`）说一次：页内再排一个大标题等于同一屏写两遍。

    // ① 连接方式：分段 + 只摆当前方式需要的字段 + 每屏唯一的主动作（ConnectScreen.plan 给结论）。
    val modeCard = ui.card("连接方式")
    modeSegmented = ui.segmented(
        listOf(ConnectScreen.Mode.DIRECT.label, ConnectScreen.Mode.SIGNALING.label),
    ) { index ->
        switchMode(if (index == 0) ConnectScreen.Mode.DIRECT else ConnectScreen.Mode.SIGNALING)
    }
    modeCard.body.addView(modeSegmented, ui.matchWrap())
    modeTagline = ui.hint("")
    modeCard.body.addView(modeTagline)

    directGroup = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    // 已保存的被控端：选中的那台就是这次要连的目标（没有第二个地方描述地址与端口）。
    directGroup.addView(ui.label("已保存的被控端"))
    directDropdown = DropdownPicker(
        this,
        onPick = ::pickDirectTarget,
        onAdd = { showDirectTargetDialog(editAddr = null) },
        onEdit = { showDirectTargetDialog(editAddr = directBook.selected) },
        onDelete = { directBook.selectedTarget()?.let { confirmDeleteDirectTarget(it.addr) } },
    )
    directGroup.addView(directDropdown, ui.matchWrap())
    directCodeInput = ui.field(
        directGroup,
        ConnectScreen.Field.PAIRING_CODE.label,
        "被控端显示的码，例如 ABCD-2345",
    )
    modeCard.body.addView(directGroup)

    signalingGroup = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    signalingGroup.addView(ui.label(ConnectScreen.Field.SERVER.label))
    serverDropdown = DropdownPicker(
        this,
        onPick = ::pickServer,
        onAdd = { showServerFormDialog(editAddr = null) },
        onEdit = { serverBook.selectedServer()?.let { showServerFormDialog(editAddr = it.addr) } },
        onDelete = ::deleteSelectedServer,
    )
    signalingGroup.addView(serverDropdown, ui.matchWrap())
    serverNotice = ui.text("", R.dimen.nyc_text_small, R.color.nyc_success).apply {
        visibility = View.GONE
    }
    signalingGroup.addView(serverNotice)
    signalingGroup.addView(ui.label(ConnectScreen.Field.PAIRING_CODE.label))
    connectStringInput = EditText(this).apply {
        hint = "ABCD-1234（只填配对码；服务器在上面选）"
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_hero))
        setTextColor(ui.color(R.color.nyc_text))
        setHintTextColor(ui.color(R.color.nyc_text_weak))
        isSingleLine = true
        background = getDrawable(R.drawable.bg_field)
        setPadding(dp(12), dp(12), dp(12), dp(12))
        minHeight = dp(52)
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { setMargins(0, dp(2), 0, dp(6)) }
    }
    signalingGroup.addView(connectStringInput)
    // 「这一页只填配对码…请到直连页用」那段整段删掉（用户 2026-12-18 的三问答不全「必须」）：
    // 上方分段控件已经把两种方式摆在同一处，字段 hint 也写了「只填配对码；服务器在上面选」；
    // 再用两行解释"这一页与那一页不是同一个输入框"，是在替用户理解控件。
    inputHint = ui.hint("")
    inputHint.visibility = View.GONE
    signalingGroup.addView(inputHint)
    modeCard.body.addView(signalingGroup)

    // ④ 能力说明：本端暂不支持时，这里说清缺什么、这次该用哪个方式（必须能照做）。
    capabilityNotice = ui.notice("").apply { visibility = View.GONE }
    modeCard.body.addView(capabilityNotice, ui.matchWrap().apply { topMargin = dp(8) })

    // ⑤ 状态区：这里**不写状态词**（未连接 / 连接中 / 已连接 / 失败 归底部状态条，
    // 2026-12-13 去重）。连接过程中的「现在在做什么」由下面那行进度说明负责，
    // 失败原因由错误行负责 —— 各自答一个问题，不互相重复。
    errorText = ui.text("", R.dimen.nyc_text_body, R.color.nyc_danger).apply {
        visibility = View.GONE
        setPadding(0, dp(4), 0, 0)
    }
    modeCard.body.addView(errorText)
    connectStatus = ui.text("", R.dimen.nyc_text_body, R.color.nyc_text_muted).apply {
        visibility = View.GONE
        setPadding(0, dp(4), 0, 0)
    }
    modeCard.body.addView(connectStatus)

    // ⑥ 每屏只有一个主操作。不可用时禁用，出路在下面的 altButton 上。
    connectButton = ui.button("连接", Ui.Kind.PRIMARY)
    modeCard.body.addView(connectButton, ui.matchWrap().apply { topMargin = dp(10) })
    altButton = TextView(this).apply {
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_title))
        setTextColor(ui.color(R.color.nyc_primary))
        gravity = Gravity.CENTER
        minHeight = dp(44)
        isClickable = true
        isFocusable = true
        visibility = View.GONE
        setOnClickListener {
            val plan = ConnectScreen.plan(selectedRole, selectedMode, ConnectScreen.Capability.ANDROID)
            plan.alt?.let { switchMode(it.mode) }
        }
    }
    modeCard.body.addView(altButton)
    col.addView(modeCard.root, ui.cardParams())

    // 「详情（pin、端点与诊断）」整张卡删掉了（NYCD-186 简化）：它的每一行都已在别处有答案 ——
    // pin 状态在下拉那一行、会话 pin 的值在设置页、连的是谁在连接历史、失败原因在连接日志。
    // 唯一独有的两样（端点来源、直连失败的技术细节）改成连接时写进连接日志，不再单开一张卡。

    // ⑦ 连接历史：设置页那三张角色卡删掉之后，「连过哪几台、成了没有」留在这里。
    // 每行是 目标 + 「方式 · 多久以前 · 结果」；清空按钮的可用性由 ConnectionHistoryModel 给
    // （没数据时它不出现，假按钮比没有按钮更糟）。
    val historyCard = ui.card("连接历史", null)
    val historyHead = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
    }
    connectionClearAction = ui.action(ConnectionHistoryModel.CLEAR_TEXT) {
        confirmClearConnectionHistory()
    }
    // 清空放在卡片右上：占位文字吃掉剩余宽度，按钮就靠右了。
    historyHead.addView(ui.hint(""), LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
    historyHead.addView(connectionClearAction)
    historyCard.body.addView(historyHead, ui.matchWrap())
    connectionHistoryBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    historyCard.body.addView(connectionHistoryBox)
    connectionHistoryEmpty = ui.emptyLine(ConnectionHistoryModel.EMPTY_TEXT)
    historyCard.body.addView(connectionHistoryEmpty)
    col.addView(historyCard.root, ui.cardParams())

    // ⑧ 连接日志（固定两行预览）：现场出问题时「刚才那一步做了什么」只能靠这一份。
    val logCard = ui.card("连接日志", "只在本机内存里")
    val logBox = ui.logBox("最近记录")
    logBox.addHeaderAction(LogBoxActions.VIEW_ALL_TEXT) { showLogPage() }
    logBox.addHeaderAction(LogBoxActions.CLEAR_TEXT) { clearConnectLog() }
    logBoxes.add(logBox)
    logCard.body.addView(logBox.view)
    logCard.body.addView(ui.hint(LogBoxActions.CLEAR_NOTE))
    col.addView(logCard.root, ui.cardParams())

    // 会话页是一整块覆盖层：画面铺满整个主控区（否则全屏无从谈起）。
    sessionPane = buildSessionPane().apply {
        visibility = View.GONE
    }
    host.addView(
        scroll,
        FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
        ),
    )
    host.addView(
        sessionPane,
        FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
        ),
    )
    // 会话控制页（COL-267）：连接成功后的落地页。它必须**先**存在（而不是连上时才建）：
    // 连接线程落回界面时要立刻换页，现场建视图会让第一帧闪一下旧页面。
    controlPane = buildControlPage().apply { visibility = View.GONE }
    host.addView(
        controlPane,
        FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
        ),
    )
    // 摄像头浮窗挂在**两个页面的共同父容器**上：控制页与画面页看的是同一块画布，
    // 且它在两页之上浮动（挂进 stage 就只有画面页看得见，2026-12-11 的坑）。
    sessionHost = host
    host.addView(buildCameraWindow())
    host.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeCameraWindow() }
    renderServerRow()
    renderDirectTargetRow()
    renderConnectionHistory()
    renderScreen()
    return host
}

/**
 * 被控端页：连接方式 → 开启监听（配对码 + 三态按钮）→ 入站历史 → 本机网络地址 → 日志。
 *
 * 2026-12-18（用户）：整页与桌面端被控页同序 —— **先选连接方式，再设配对码，最后才是那颗
 * 真的开始监听的按钮**。原来配对码与按钮都塞在「连接方式」卡里，两种方式的字段与主操作
 * 混在一起，看不出"选哪张卡决定怎么听"。设备信息仍然只在设置页出现一次（NYCD-186）。
 * 媒体授权卡整段删除（用户 2026-12-10：三项全部默认开启、不设关闭选项）。
 */
@Suppress("LongMethod", "CyclomaticComplexMethod", "TooGenericExceptionCaught", "EmptyFunctionBlock") // 被控页是一整页控件树，空 lambda 是系统回调占位；拆开会让控件创建顺序散掉。
internal fun MainActivity.buildControlledPage(): View {
    val scroll = ui.page()
    val col = ui.column(scroll)
    // 页名只在顶栏说一次（同主控页）。

    // 设备信息卡去掉了（NYCD-186）：与主控页那张一字不差，现在只在设置页出现一次。
    //
    // 这一行原来是「状态：等待连接 · 捕获范围：…」：状态词与底部状态条重复（2026-12-13），
    // 删掉之后只剩**捕获范围**——那是 NYCD-197 的真事实（Android 14 的系统对话框可能只
    // 录一个 App），而且没有别处能读到它。它跟着「开启监听」那颗按钮走，见 renderControlled。

    // ① 连接方式：选走哪条路（直连 / 信令服务器）。这一页**只**摆当前那一组。
    val modeCard = ui.card("连接方式")
    controlledSegmented = ui.segmented(
        listOf(ConnectScreen.Mode.DIRECT.label, ConnectScreen.Mode.SIGNALING.label),
    ) { index ->
        controlledMode = if (index == 0) ConnectScreen.Mode.DIRECT else ConnectScreen.Mode.SIGNALING
        hostEngine.clearFailure()
        renderScreen()
    }
    modeCard.body.addView(controlledSegmented, ui.matchWrap())
    controlledNotice = ui.notice("").apply { visibility = View.GONE }
    modeCard.body.addView(controlledNotice, ui.matchWrap().apply { topMargin = dp(8) })

    controlledDirectGroup = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    controlledPortInput = ui.field(
        controlledDirectGroup,
        HostTexts.PORT_LABEL,
        HostTexts.PORT_HINT,
    ).apply {
        isSingleLine = true
        inputType = android.text.InputType.TYPE_CLASS_NUMBER
        setText(HostSession.DEFAULT_PORT.toString())
        addTextChangedListener(AfterTextChanged { onControlledInputEdited() })
    }
    controlledDirectGroup.addView(ui.label(HostTexts.FINGERPRINT_LABEL))
    controlledFingerprint = ui.text(
        "读取中…",
        R.dimen.nyc_text_small,
        R.color.nyc_text_muted,
    ).apply {
        typeface = Typeface.MONOSPACE
        setTextIsSelectable(true)
    }
    controlledDirectGroup.addView(controlledFingerprint)
    controlledDirectGroup.addView(ui.hint(HostTexts.FINGERPRINT_HINT))
    modeCard.body.addView(controlledDirectGroup)

    controlledSignalingGroup = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    // 一台服务器的下拉 + 旁边的添加/编辑/删除（用户 2026-12-18：列表改成下拉，
    // 上次用的那台就是合上时显示的那一台）。判据全在 ServerListModel.dropdown。
    controlledSignalingGroup.addView(ui.label("信令服务器"))
    controlledServerDropdown = DropdownPicker(
        this,
        onPick = ::pickServer,
        onAdd = { showServerFormDialog(editAddr = null) },
        onEdit = { serverBook.selectedServer()?.let { showServerFormDialog(editAddr = it.addr) } },
        onDelete = ::deleteSelectedServer,
    )
    controlledSignalingGroup.addView(controlledServerDropdown, ui.matchWrap())
    controlledRegistrationLine = ui.hint("注册状态：未开始").apply {
        setTextIsSelectable(true)
    }
    controlledSignalingGroup.addView(controlledRegistrationLine)
    controlledSignalingGroup.addView(
        ui.hint("没选中任何一台时只有直连可用；监听起来之后才会注册，断开即撤掉。"),
    )
    modeCard.body.addView(controlledSignalingGroup)

    // 「主控端（桌面或另一台手机）用『直连』填这台手机的地址、端口与配对码」删掉：
    // 同屏已经显示端口、配对码与三态按钮，这句只是把它们再念一遍（三问答不全「必须」）。
    col.addView(modeCard.root, ui.cardParams())

    // ② 开启监听：配对码 → 三态按钮 → 这一轮的说明（与桌面端同序，用户 2026-12-18 定）。
    //
    // 三态按钮只说宿主真实状态：未监听=蓝「开启监听」、监听中无连接=红「等待连接」、
    // 有连接=绿「连接中」（颜色见 hostButtonKind，文字见 HostTexts.buttonLabel）。
    // 再点一次 = 停止监听（[onControlledPrimary]），宿主与注入能力一起收掉。
    val listenCard = ui.card("开启监听")
    // 「直连只打开本机端口；信令服务器还会把本机注册到上面选中的那台。两种方式都要配对码。」
    // 与桌面端同步删除（桌面同一句是用户点名删的那段「两条路同时成立」）：
    // 分段控件已经选定了方式，下面那格就是配对码 —— 行为不需要用一句话再解释一遍。
    listenCard.body.addView(controlledLampRow(), ui.matchWrap().apply { topMargin = dp(4) })
    controlledPairCodeInput = ui.field(
        listenCard.body,
        HostTexts.PAIR_CODE_LABEL,
        HostTexts.PAIR_CODE_HINT,
    ).apply {
        typeface = Typeface.MONOSPACE
        setText(HostPairCode.generate())
        addTextChangedListener(AfterTextChanged { onControlledInputEdited() })
    }
    listenCard.body.addView(
        ui.hint("配对码只在这台手机上显示，主控端要用它认证；断开后重新开始会换一个新码。"),
    )
    controlledStartButton = ui.button(HostTexts.BUTTON_START, Ui.Kind.PRIMARY) {
        onControlledPrimary()
    }
    listenCard.body.addView(controlledStartButton, ui.matchWrap().apply { topMargin = dp(10) })
    controlledSessionHint = ui.hint("")
    listenCard.body.addView(controlledSessionHint, ui.matchWrap().apply { topMargin = dp(6) })
    controlledNotificationAction = ui.action("打开通知设置") {
        try {
            startActivity(
                Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS)
                    .putExtra(Settings.EXTRA_APP_PACKAGE, packageName),
            )
        } catch (e: Exception) {
            Toast.makeText(this, "打不开通知设置：${e.message}", Toast.LENGTH_LONG).show()
        }
    }.apply { visibility = View.GONE }
    listenCard.body.addView(controlledNotificationAction, ui.matchWrap())
    col.addView(listenCard.root, ui.cardParams())

    // 入站连接历史：这一版还没有落盘记录（授权只在本进程生命周期内有效），
    // 所以用「被控已支持」的空态，而不是「本端暂不支持」——后者现在是假话。
    val inboundCard = ui.card("入站连接历史", null)
    val inbound = ConnectionHistoryModel.inbound(emptyList(), System.currentTimeMillis(), supported = true)
    inboundCard.body.addView(ui.emptyLine(inbound.emptyText))
    col.addView(inboundCard.root, ui.cardParams())

    val netCard = ui.card()
    val netSection = ui.collapsible("本机网络地址", false)
    localNetworkText = ui.text("读取中…", R.dimen.nyc_text_small, R.color.nyc_text_muted).apply {
        typeface = Typeface.MONOSPACE
    }
    netSection.body.addView(localNetworkText)
    netCard.body.addView(netSection)
    col.addView(netCard.root, ui.cardParams())

    val logCard = ui.card("连接日志", "只在本机内存里")
    val logBox = ui.logBox("最近记录")
    logBox.addHeaderAction(LogBoxActions.VIEW_ALL_TEXT) { showLogPage() }
    logBox.addHeaderAction(LogBoxActions.CLEAR_TEXT) { clearConnectLog() }
    logBoxes.add(logBox)
    logCard.body.addView(logBox.view)
    logCard.body.addView(ui.hint(LogBoxActions.CLEAR_NOTE))
    col.addView(logCard.root, ui.cardParams())
    return scroll
}

// ---------- 被控端（NYCD-191） ----------

/** 端口/配对码被用户编辑：上一次启动失败的原因不再对应当前输入，清掉再重画。 */
internal fun MainActivity.onControlledInputEdited() {
    if (!suppressControlledEditClear) hostEngine.clearFailure()
    renderControlled()
}

/** 程序写配对码（换新码 / 锁成当前码）：不算用户编辑，不能清掉刚留下的失败原因。 */
internal fun MainActivity.setControlledPairCodeText(value: String) {
    if (controlledPairCodeInput.text?.toString() == value) return
    suppressControlledEditClear = true
    try {
        controlledPairCodeInput.setText(value)
    } finally {
        suppressControlledEditClear = false
    }
}

/** 用户点「允许被控 / 断开被控」：状态机决定这一步做什么，界面不自己猜。 */
internal fun MainActivity.onControlledPrimary() {
    when (hostEngine.snapshot().state) {
        HostUiController.State.IDLE -> beginHostAllowed()
        HostUiController.State.WAITING, HostUiController.State.CONTROLLING -> {
            note("被控：用户断开")
            hostEngine.stopByUser()
        }
        else -> Unit
    }
}

/**
 * 启动被控前的三道闸：配对码/端口合法 → 通知权限（不阻塞）→ 屏幕录制授权（需要时）。
 *
 * 缺权限时一律**把原因写在按钮下面**并留在本页，不静默失败，也不假装已经启动。
 */
@Suppress("TooGenericExceptionCaught") // 打不开屏幕录制授权要回退到可见提示，平台异常统一转成取消结果。
internal fun MainActivity.beginHostAllowed() {
    val portText = controlledPortInput.text?.toString().orEmpty()
    val codeText = controlledPairCodeInput.text?.toString().orEmpty()
    val block = HostUiController.startBlock(codeText, portText)
    if (block != null) {
        controlledNotice.text = block
        controlledNotice.visibility = View.VISIBLE
        renderControlled()
        return
    }
    val port = portText.trim().toInt()
    requestNotificationPermission()

    if (hostEngine.needsProjectionConsent()) {
        if (!hostEngine.requestConsent()) return
        pendingHostStart = port to codeText
        val manager = getSystemService(MediaProjectionManager::class.java)
        if (manager == null) {
            pendingHostStart = null
            hostEngine.onProjectionResult(Activity.RESULT_CANCELED, null)
            return
        }
        try {
            // 要看请求的范围：Android 14+ 不带 config 的对话框默认选「单个应用」（NYCD-197）。
            val request = ScreenCaptureConsent.request(manager)
            captureScope = request.scope
            startActivityForResult(request.intent, REQ_MEDIA_PROJECTION)
        } catch (e: Exception) {
            pendingHostStart = null
            captureScope = null
            hostEngine.onProjectionResult(Activity.RESULT_CANCELED, null)
            note("被控：打不开屏幕录制授权（${e.message}）")
        }
        return
    }

    hostEngine.start(
        port,
        codeText,
        hostMediaCameraAllowed(),
        hostMediaMicAllowed(),
        // 本版未交付：被控端麦克风/摄像头链路未接线，能力位恒 false（如实上报，不要改成 true）。
        cameraSupported = AndroidFrameSource.CAMERA_SUPPORTED,
        audioSupported = AndroidFrameSource.AUDIO_SUPPORTED,
    )
    note("被控：开始监听端口 $port")
}

// 被控端媒体授权恒定开启（用户 2026-12-10：「摄像头、麦克风和输入三项全部默认开启。
// 不设置关闭选项，如果我需要的话会要求你重新设置。」）。旧版本写进 prefs 的
// `media_allow_*` 一律不再读 —— 留着读会让升级上来的机器继续按旧值拒绝。
internal fun MainActivity.hostMediaCameraAllowed(): Boolean = true

internal fun MainActivity.hostMediaMicAllowed(): Boolean = true

/**
 * 被控三态的唯一文案与颜色：底部状态条「被控」段、被控页按钮与说明都从这里取。
 *
 * `isHostEngineInitialized()` 这道闸是必须的：`renderStatus()` 在页面建好之后就会跑，
 * 而引擎在 `onCreate` 里才赋值 —— 少这一道，任何更早的一次刷新就是
 * `UninitializedPropertyAccessException`（原来的 `hostStatusShort()` 里就有这道闸）。
 */
internal fun MainActivity.hostBadgeState(): Pair<String, AppShell.Tone> {
    if (!isHostEngineInitialized()) return "未开启" to AppShell.Tone.NEUTRAL
    return when (hostEngine.snapshot().state) {
        HostUiController.State.WAITING -> "等待连接" to AppShell.Tone.PRIMARY
        HostUiController.State.CONTROLLING -> "被控中" to AppShell.Tone.SUCCESS
        HostUiController.State.STOPPING -> "正在断开" to AppShell.Tone.PRIMARY
        HostUiController.State.CONSENT -> "等授权" to AppShell.Tone.PRIMARY
        HostUiController.State.IDLE -> "未开启" to AppShell.Tone.NEUTRAL
    }
}

@Suppress("CyclomaticComplexMethod") // 被控页状态要同时映射按钮/灯/注册行/提示，分支集中在一处才能保证状态一致。
internal fun MainActivity.renderControlled() {
    if (!isControlledStartButtonInitialized() ||
        !isControlledSessionHintInitialized() ||
        !isControlledNotificationActionInitialized()
    ) {
        return
    }
    val snapshot = hostEngine.snapshot()

    // 断开即失效：下一次「允许被控」必须是**新**配对码，否则旧码在用户以为已断开之后
    // 仍然能开门（这是"授权只在本机、本进程生命周期内有效"的执行点）。
    // 先记下新状态再改文本框：setText 会同步触发 afterTextChanged → renderControlled，
    // 如果状态还没落账，这个分支会在重入时再次成立，一直递归到 StackOverflow（模拟机实测）。
    val previousState = renderedHostState
    renderedHostState = snapshot.state
    if (previousState != null &&
        previousState != HostUiController.State.IDLE &&
        snapshot.state == HostUiController.State.IDLE
    ) {
        setControlledPairCodeText(HostPairCode.generate())
        // 会话结束就没有「当前」范围了；下一次授权会重新记。
        captureScope = null
    }

    val locked = snapshot.state != HostUiController.State.IDLE
    controlledPortInput.isEnabled = !locked
    controlledPairCodeInput.isEnabled = !locked
    snapshot.activePairCode?.let { active -> setControlledPairCodeText(active) }
    if (!locked && controlledPairCodeInput.text.isNullOrBlank()) {
        setControlledPairCodeText(HostPairCode.generate())
    }
    controlledFingerprint.text = snapshot.fingerprintHex.ifEmpty {
        "读取中…（首次启动会生成一张自签证书）"
    }

    // 红绿灯：灰=未监听、黄=监听等待（含等系统授权）、绿=已连接、红=失败或正在收尾。
    // 用起来只有一处赋值，判据只有这一份 —— 灯的更新时间与按钮在同一次 renderControlled 里，
    // 所以两者不可能各说一件事（用户 2026-12-18 的"不重复造状态"）。
    if (isControlledLampLabelInitialized()) {
        val failed = HostTexts.lampFailed(snapshot)
        controlledLampLabel.text = HostTexts.lampLabel(snapshot)
        (controlledLampDot.background?.mutate() as? GradientDrawable)?.setColor(lampColor(snapshot, failed))
        val failure = HostTexts.lampReason(snapshot)
        controlledLampReason.text = failure.orEmpty()
        controlledLampReason.visibility = if (failure == null) View.GONE else View.VISIBLE
    }

    controlledStartButton.text = HostTexts.buttonLabel(snapshot)
    // 读屏要按得懂（人审 finding 4）：三态按钮只换颜色与字，得有人把"这次按下去发生什么"说出来。
    controlledStartButton.contentDescription = HostTexts.buttonDescription(snapshot)
    // 同一个控件换色换字（蓝 → 红 → 绿）：三处各建一颗按钮的话，任何一处漏判都会同时出现两个主操作。
    ui.restyleButton(controlledStartButton, hostButtonKind(snapshot))
    controlledStartButton.isEnabled = hostButtonEnabled()
    controlledStartButton.alpha = if (controlledStartButton.isEnabled) 1f else 0.5f

    // 两种模式的"按钮为什么灰"都在这里给，与启动闸门同一句话，不另写一套。
    val reason = when {
        controlledMode == ConnectScreen.Mode.DIRECT && snapshot.state == HostUiController.State.IDLE ->
            HostUiController.startBlock(
                controlledPairCodeInput.text?.toString().orEmpty(),
                controlledPortInput.text?.toString().orEmpty(),
            )
        controlledMode == ConnectScreen.Mode.DIRECT -> snapshot.failure
        snapshot.state == HostUiController.State.IDLE -> signalingStartBlock(snapshot)
        else -> (hostRegistrationState as? HostRegistration.State.Refused)?.let {
            "注册被拒（${it.code}）：${it.reason}"
        } ?: snapshot.failure
    }
    controlledNotice.text = reason ?: ""
    controlledNotice.visibility = if (reason == null) View.GONE else View.VISIBLE

    if (isControlledRegistrationLineInitialized()) {
        controlledRegistrationLine.text = hostRegistrationText()
    }

    controlledSessionHint.text = buildString {
        // 三态按钮的说明放在最前：它回答"再点一次会发生什么"，其余三行是环境/权限条件。
        append(HostTexts.listenHint(snapshot)).append("\n")
        // 捕获范围跟着「允许被控」那颗按钮走（NYCD-197）：Android 14 的系统对话框默认
        // 只录一个 App，主控端看到的是「连上了但画面不动」。它原来在被控页顶部那行
        // 「状态：…」里；那行的状态词已删（归底部状态条），范围这一条留在这里。
        CaptureScope.scopeLine(captureScope)?.let { append(it).append('\n') }
        hostEngine.inputUnavailableReason()?.let { append("输入：").append(it).append("\n") }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            append("通知权限未开：断开入口只在 App 内可见（通知栏没有「点按断开」）。")
        }
    }.trim()
    controlledSessionHint.visibility =
        if (controlledSessionHint.text.isNullOrEmpty()) View.GONE else View.VISIBLE

    syncHostRegistration(snapshot)
}

/**
 * 信令模式的启动闸门：注册对象是「服务器 + 配对码 + 会话证书」，缺一条都不许开始。
 *
 * 与直连模式分开是因为两者缺的东西不同：直连只缺端口/码，信令还缺一台**带 pin** 的服务器
 * （没有 pin 的条目可以存，但不能拿来注册 —— 那等于把配对码入口交给陌生人）。
 */
internal fun MainActivity.signalingStartBlock(snapshot: HostUiController.Snapshot): String? {
    if (controlledMode != ConnectScreen.Mode.SIGNALING) return null
    val server = serverBook.selectedServer()
    if (server == null) return "先在下面的「信令服务器」下拉里选一台（或点「添加」）"
    if (server.pin.isNullOrBlank()) return "这台服务器还没有 pin：先核对并保存它的证书指纹"
    if (snapshot.state == HostUiController.State.IDLE) {
        return HostUiController.startBlock(
            controlledPairCodeInput.text?.toString().orEmpty(),
            controlledPortInput.text?.toString().orEmpty(),
        )
    }
    return null
}

/** 会话监听起来之后才注册；断开、切回直连、进程退出一律撤掉，不留一条幽灵注册。 */
@Suppress("ComplexCondition") // 注册状态要同时判模式/活跃/服务器/端口，拆开会让「何时注销」的判据散掉。
internal fun MainActivity.syncHostRegistration(snapshot: HostUiController.Snapshot) {
    val active = snapshot.state == HostUiController.State.WAITING ||
        snapshot.state == HostUiController.State.CONTROLLING
    val server = serverBook.selectedServer()
    val port = snapshot.listeningPort
    if (controlledMode != ConnectScreen.Mode.SIGNALING || !active || server == null || port == null) {
        if (hostRegistrationKey != null) {
            hostRegistrationKey = null
            hostRegistration.stop()
            hostRegistrationState = HostRegistration.State.Stopped
        }
        return
    }
    val code = snapshot.activePairCode ?: controlledPairCodeInput.text?.toString().orEmpty()
    val key = server.addr + "|" + port + "|" + code
    if (hostRegistrationKey == key) return
    hostRegistrationKey = key
    runCatching {
        hostRegistration.start(
            HostRegistration.Request(
                server = server,
                pairCode = code,
                listenPort = port,
                sessionPin = snapshot.fingerprintHex.takeIf { it.isNotEmpty() },
                // 192 报 camera=0、音频无 AAC，所以只报真的交付了的；剪贴板默认开启。
                capabilities = listOf("input", "video", "clipboard"),
            ),
        )
    }.onFailure {
        hostRegistrationState = HostRegistration.State.Refused(
            server.addr,
            "REGISTRATION_ERROR",
            it.message ?: it.javaClass.simpleName,
        )
    }
}

internal fun MainActivity.hostRegistrationText(): String = when (val state = hostRegistrationState) {
    is HostRegistration.State.Idle ->
        if (controlledMode == ConnectScreen.Mode.SIGNALING) {
            "注册状态：未开始（点「允许被控」并等监听起来后自动注册）"
        } else {
            "注册状态：未开始"
        }
    is HostRegistration.State.Stopped -> "注册状态：已停止"
    is HostRegistration.State.Connecting ->
        "注册中：${state.server}（第 ${state.attempt} 次）"
    is HostRegistration.State.Online -> buildString {
        append("已注册：").append(state.server)
        append("\n配对码：").append(state.pairCode)
        if (state.addresses.isNotEmpty()) {
            append("\n地址：").append(state.addresses.joinToString("、"))
        }
        state.note?.let { append("\n").append(it) }
    }
    is HostRegistration.State.Reconnecting ->
        "重连中（第 ${state.attempt} 次，${state.retryInMs}ms 后重试）：${state.reason}"
    is HostRegistration.State.Refused ->
        "注册被拒（${state.code}）：${state.reason}"
}

/** 三态按钮的色调：未监听=主色（蓝）、等待中=危险（红）、有连接=成功（绿）。 */
/**
 * 连接红绿灯那一行（用户 2026-12-18）：与三态按钮读**同一个** snapshot.state，只换颜色与说法。
 *
 * 放在按钮上面而不是页头：它说的是"这一次监听现在处于什么相位"，与那颗按钮是一件事。
 * 单独一个函数而不是在 buildControlledPage 里内联：那一页本就够长（detekt 的圈复杂度
 * 盯着它），控件装配搬出来之后两边都更好读。
 */
internal fun MainActivity.controlledLampRow(): View {
    val row = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
    }
    controlledLampDot = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(dp(10), dp(10))
        background = GradientDrawable().apply {
            shape = GradientDrawable.OVAL
            setColor(ui.color(R.color.nyc_text_weak))
        }
    }
    controlledLampLabel = ui.hint(HostTexts.LAMP_IDLE)
    row.addView(controlledLampDot)
    row.addView(
        controlledLampLabel,
        LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.WRAP_CONTENT,
            LinearLayout.LayoutParams.WRAP_CONTENT,
        ).apply { leftMargin = dp(6) },
    )
    controlledLampReason = ui.text("", R.dimen.nyc_text_small, R.color.nyc_danger).apply {
        maxLines = 1
        ellipsize = TextUtils.TruncateAt.END
        visibility = View.GONE
    }
    row.addView(
        controlledLampReason,
        LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
            leftMargin = dp(6)
        },
    )
    return row
}

/** 灯的四种颜色：灰（未监听）/ 黄（等待）/ 绿（已连接）/ 红（失败或正在收尾）。 */
internal fun MainActivity.lampColor(snapshot: HostUiController.Snapshot, failed: Boolean): Int = when {
    failed -> ui.color(R.color.nyc_danger)
    snapshot.state == HostUiController.State.IDLE -> ui.color(R.color.nyc_text_weak)
    snapshot.state == HostUiController.State.WAITING ||
        snapshot.state == HostUiController.State.CONSENT -> ui.color(R.color.nyc_warning)
    snapshot.state == HostUiController.State.CONTROLLING -> ui.color(R.color.nyc_success)
    else -> ui.color(R.color.nyc_danger)
}

internal fun MainActivity.hostButtonKind(snapshot: HostUiController.Snapshot): Ui.Kind = when (snapshot.state) {
    HostUiController.State.IDLE -> Ui.Kind.PRIMARY
    HostUiController.State.WAITING -> Ui.Kind.DANGER
    HostUiController.State.CONTROLLING -> Ui.Kind.SUCCESS
    HostUiController.State.CONSENT, HostUiController.State.STOPPING -> Ui.Kind.SECONDARY
}

internal fun MainActivity.hostButtonEnabled(): Boolean {
    val snapshot = hostEngine.snapshot()
    return when (snapshot.state) {
        HostUiController.State.IDLE ->
            signalingStartBlock(snapshot) == null &&
                HostUiController.startBlock(
                    controlledPairCodeInput.text?.toString().orEmpty(),
                    controlledPortInput.text?.toString().orEmpty(),
                ) == null
        HostUiController.State.WAITING, HostUiController.State.CONTROLLING ->
            signalingStartBlock(snapshot) == null
        else -> false
    }
}

/**
 * 设置页（NYCD-186 收口）：**只留「通用」**，第一张卡是「设备信息」。
 *
 * 用户 2026-12-08 原话：三张角色卡「连同内容整张删除」—— 不是折叠、不是灰掉。
 * 它们的内容现在在各自的页面上就地：信令服务器/直连目标在主控页的下拉 + 三按钮，
 * 连接历史在主控页与被控页，设备信息只在这里出现一次。
 *
 * 行与分组的清单来自 [SettingsCatalog]（断言钉住「旧 id 不在清单里」与「三张卡不存在」），
 * 这里只负责摆。
 */
@Suppress("EmptyFunctionBlock") // 设置页的空 lambda 是系统回调占位（开关/滑杆），不是漏实现。
internal fun MainActivity.buildSettingsPage(): View {
    val scroll = ui.page()
    val col = ui.column(scroll)
    // 页名只在顶栏说一次（同主控页）。
    settingsValues = mutableMapOf()

    fun section(card: Ui.Card, title: String) {
        card.body.addView(
            ui.text(title, R.dimen.nyc_text_small, R.color.nyc_text_muted).apply {
                setTypeface(Typeface.DEFAULT_BOLD)
                setPadding(0, dp(12), 0, dp(2))
            },
        )
    }

    // ① 设备信息（通用组的第一张卡）：设备 ID / 指纹两行可复制 + 一行身份状态。
    // 只读：私钥在 AndroidKeyStore 里，这一页不提供任何修改入口。
    val deviceCard = ui.card(SettingsCatalog.item(SettingsCatalog.GENERAL_DEVICE_INFO)?.title ?: "设备信息")
    settingsDeviceIdRow = ui.row("读取中…", "被控端在会话里用它认出这台手机")
    settingsFingerprintRow = ui.row("读取中…", "设备公钥的缩写；身份变了会被对端拒绝")
    settingsIdentityStatus = ui.hint("")
    deviceCard.body.addView(settingsDeviceIdRow.row)
    deviceCard.body.addView(settingsFingerprintRow.row)
    deviceCard.body.addView(settingsIdentityStatus)
    col.addView(deviceCard.root, ui.cardParams())

    // ② 通用：安全与身份 / 媒体 / 远程解锁服务 / 外观与操作 / 诊断 / 关于。
    // 「启动」段删掉了（NYCD-186 简化）：Android 端没有开机自启、也没有最小化到托盘，
    // 那一段只是一句自述，既不能点、也改变不了任何东西。
    //
    // 2026-12-18 桌面端加了「开机自启 + 监听自启」两个开关，Android **不跟着加**，两条理由都是
    // 平台事实、不是没做完（用户 2026-12-18 的原话是「不要硬塞」）：
    //   * 开机自启：要 BOOT_COMPLETED 广播 + 国内 ROM（本机就是 MIUI）默认禁止自启，
    //     用户还得在系统设置里手动放行——App 内的开关写不了那个许可，做了也只是假开关；
    //   * 监听自启：每次开始监听都必须拿到屏幕录制授权（beginHostAllowed 里的
    //     REQ_MEDIA_PROJECTION，Android 14+ 每次会话都会重新询问），
    //     也就是「启动即监听」必然停在系统对话框上等用户点一下，叫「自启」是骗人。
    val general = ui.card(SettingsCatalog.Group.GENERAL.title)
    col.addView(general.root, ui.cardParams())

    section(general, SettingsCatalog.IDENTITY)
    sessionPinInput = ui.field(
        general.body,
        "会话 pin（被控端证书 SPKI SHA-256，64 位 hex）",
        "来自端点配置；留空则由 lookup 下发的身份兜底",
    )
    general.body.addView(settingsAction(SettingsCatalog.GENERAL_CLEAR_SESSION_PIN, "清除") {
        clearSavedSessionPin(notify = true)
        refreshSettings()
    })
    general.body.addView(settingsAction(SettingsCatalog.GENERAL_CLEAR_DIRECT, "清除") {
        clearDirectIdentities()
    })
    general.body.addView(settingsAction(SettingsCatalog.GENERAL_CLEAR_TOFU, "清除") { clearTofu() })

    section(general, SettingsCatalog.UNLOCK)
    general.body.addView(settingsRow(SettingsCatalog.GENERAL_UNLOCK, "由被控端提供"))
    val (rememberRow, _) = unlockRememberRow()
    general.body.addView(rememberRow)

    section(general, SettingsCatalog.LOOK)
    val orientationRow = settingsRow(SettingsCatalog.GENERAL_ORIENTATION, "—")
    orientationRow.addView(ui.action("旋转") {
        rotateOrientation()
        refreshSettings()
    })
    orientationRow.addView(ui.action("锁定") {
        toggleOrientationLock()
        refreshSettings()
    })
    general.body.addView(orientationRow)

    val wheelBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    wheelBox.addView(ui.label(SettingsCatalog.item(SettingsCatalog.GENERAL_WHEEL)?.title ?: "滚轮灵敏度"))
    settingsWheelLabel = ui.hint("")
    wheelBox.addView(settingsWheelLabel)
    settingsWheelBar = SeekBar(this).apply {
        max = ((WheelFeel.MAX_WHEEL_SENSITIVITY -
            WheelFeel.MIN_WHEEL_SENSITIVITY) * SENSITIVITY_STEPS_PER_UNIT).toInt()
        progress = ((wheelSensitivity - WheelFeel.MIN_WHEEL_SENSITIVITY) *
            SENSITIVITY_STEPS_PER_UNIT).toInt()
        contentDescription = "滚轮灵敏度"
        setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                if (fromUser) {
                    setWheelSensitivity(
                        WheelFeel.MIN_WHEEL_SENSITIVITY +
                            progress.toFloat() / SENSITIVITY_STEPS_PER_UNIT,
                    )
                }
            }

            override fun onStartTrackingTouch(bar: SeekBar?) {}

            override fun onStopTrackingTouch(bar: SeekBar?) {}
        })
    }
    wheelBox.addView(settingsWheelBar)
    wheelBox.addView(ui.hint(SettingsCatalog.item(SettingsCatalog.GENERAL_WHEEL)?.note ?: ""))
    general.body.addView(wheelBox)

    section(general, SettingsCatalog.DIAG)
    val diagRow = settingsRow(SettingsCatalog.GENERAL_DIAG, "—")
    // 界面预览（模拟）从主控页那张「详情」卡搬到这里：联调入口留在诊断下面，
    // 主控页不摆一个用户永远不该点的按钮。
    previewButton = ui.action("界面预览") { attemptConnect(simulated = true) }
    diagRow.addView(previewButton)
    diagRow.addView(ui.action("切换") {
        toggleDiag()
        refreshSettings()
    })
    general.body.addView(diagRow)

    section(general, SettingsCatalog.ABOUT)
    general.body.addView(settingsRow(SettingsCatalog.GENERAL_VERSION, appVersion))
    general.body.addView(settingsRow(SettingsCatalog.GENERAL_BUILD, buildType()))
    general.body.addView(settingsRow(SettingsCatalog.GENERAL_LICENSE, "见仓库根 LICENSE"))

    renderDeviceInfo()
    refreshSettings()
    return scroll
}

/** 设置页的一行：标题 + 说明 + 当前值（表里没有的 id 直接报错，漏一行比写错字号更难发现）。 */
internal fun MainActivity.settingsRow(id: String, initial: String): LinearLayout {
    val item = requireNotNull(SettingsCatalog.item(id)) { "设置项未登记：$id" }
    // note 为空 = 只留标题（删掉说明之后不留一条空行：空副标题会撑出一道空洞）。
    val row = ui.row(item.title, item.note.ifBlank { null })
    val value = ui.text(initial, R.dimen.nyc_text_small, R.color.nyc_text_muted)
    row.row.addView(
        value,
        LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { marginEnd = dp(2) },
    )
    settingsValues[id] = value
    return row.row
}

/** 设置页的一个动作行（清除类）：后果写在行下方的说明里，按钮只写动作。 */
internal fun MainActivity.settingsAction(id: String, actionLabel: String, onClick: () -> Unit): View {
    val item = requireNotNull(SettingsCatalog.item(id)) { "设置项未登记：$id" }
    val row = ui.row(item.title, item.note)
    row.row.addView(ui.action(actionLabel, danger = true) { onClick() })
    return row.row
}

/**
 * 整页日志（规格 §4.5）：等宽、可滚动；入口在两个日志盒的标题行。
 *
 * 这一页的出口必须**看得见**（NYCD-196）：标题行最左是页内关闭控件，系统返回落同一处
 * （[handleBack] → [closeLogPage]），两条路都回到打开它的那一页，不会触发退出确认。
 * 它借走的是页面区域而不是浮层，所以没有「点外面关掉」这种形态（见报告）。
 */
internal fun MainActivity.buildLogPage(): View {
    val scroll = ui.page()
    val col = ui.column(scroll)
    val head = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(0, 0, 0, dp(12))
    }
    head.addView(
        ui.action(LogBoxActions.CLOSE_TEXT) { closeLogPage() }.apply {
            contentDescription = LogBoxActions.CLOSE_DESC
        },
    )
    head.addView(
        ui.text(AppShell.LOG_TITLE, R.dimen.nyc_text_page, R.color.nyc_text).apply {
            setTypeface(Typeface.DEFAULT_BOLD)
            setPadding(dp(8), 0, 0, 0)
        },
        LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
    )
    // 这里原来挂了一个状态徽标：它没有任何一处更新它，于是永远写着初值「未连接」——
    // 一个**过期**的状态标识比没有更糟（2026-12-13 随徽标一起去掉）。
    col.addView(head, ui.matchWrap())
    val card = ui.card("连接日志", "只在本机内存里")
    val box = ScrollView(this).apply {
        setBackgroundColor(ui.color(R.color.nyc_log_bg))
    }
    fullLogText = TextView(this).apply {
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
        setTextColor(ui.color(R.color.nyc_log_ink))
        typeface = Typeface.MONOSPACE
        setPadding(dp(8), dp(8), dp(8), dp(8))
    }
    box.addView(fullLogText)
    card.body.addView(
        box,
        LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(320)),
    )
    card.body.addView(ui.action("清空日志") {
        clearConnectLog()
    }, ui.matchWrap())
    col.addView(card.root, ui.cardParams())
    return scroll
}

/**
 * 日志页：从日志盒的「查看全部」进来。它不改变当前角色，只借走页面区域 ——
 * 所以打开时记下来源页，关闭时回到那里（[closeLogPage]）。
 */
internal fun MainActivity.showLogPage() {
    logReturnPage = currentPage
    for (page in listOf(pageRole, pageController, pageControlled, pageSettings)) {
        page.visibility = View.GONE
    }
    pageLog.visibility = View.VISIBLE
    topBarTitle.text = AppShell.LOG_TITLE
    for ((page, item) in navItems) {
        item.isSelected = false
        navIcons[page]?.setColorFilter(ui.color(R.color.nyc_text_muted), PorterDuff.Mode.SRC_IN)
        (item.tag as? TextView)?.setTextColor(ui.color(R.color.nyc_text_muted))
    }
    refreshLog()
    renderStatus()
}

/** 切换页面：页面可见性、顶栏标题、导航选中态与状态条都只在这里改。 */
internal fun MainActivity.showPage(page: AppShell.Page) {
    if (!isPageHostInitialized()) return
    currentPage = page
    for ((candidate, view) in mapOf(
        AppShell.Page.ROLE to pageRole,
        AppShell.Page.CONTROLLER to pageController,
        AppShell.Page.CONTROLLED to pageControlled,
        AppShell.Page.SETTINGS to pageSettings,
    )) {
        view.visibility = if (candidate == page) View.VISIBLE else View.GONE
    }
    pageLog.visibility = View.GONE
    topBarTitle.text = page.title
    for ((candidate, item) in navItems) {
        val on = candidate == page
        item.isSelected = on
        navIcons[candidate]?.setColorFilter(
            ui.color(if (on) R.color.nyc_primary else R.color.nyc_text_muted),
            PorterDuff.Mode.SRC_IN,
        )
        (item.tag as? TextView)?.setTextColor(
            ui.color(if (on) R.color.nyc_primary else R.color.nyc_text_muted),
        )
    }
    if (page == AppShell.Page.CONTROLLER || page == AppShell.Page.CONTROLLED) renderScreen()
    if (page == AppShell.Page.SETTINGS) refreshSettings()
    renderStatus()
}

/**
 * 会话页：**画面与输入面合成一块**。
 *
 * z 序自下而上（stage 铺满整个主控区）：
 *
 *   stage（FrameLayout）
 *     ├ videoSurface     —— 按 contain 摆进「画面内容矩形」，黑边留在 stage 底色上
 *     ├ videoPlaceholder —— 首帧前的 PARTIAL 提示（不拦触摸）
 *     ├ inputPad         —— 透明输入面，铺满 stage，几何与视频共用同一个 viewport
 *     ├ statusStrip      —— 顶部细条：画面尺寸/缩放 + 收帧计数（调试读数，默认 GONE）
 *     ├ wheelBar         —— 半透明滚轮条：贴右缘中段，只在自己矩形内吃触摸（面板/底栏/键盘之下）
 *     ├ moreSheet        ┐
 *     ├ detailSheet      │ 四块面板，共用一块几何（[SessionDockLayout.sheet]），
 *     ├ filePanel        │ 同一时刻最多一块可见（[SessionOverlay]）
 *     ├ keyboardPanel    ┘（键盘面板也在这层，但位置由它自己的锚点决定）
 *     ├ mousePanel       —— 浮动鼠标面板（唯一可拖动的一块，位置走 ToolbarAnchor）
 *     ├ dock + dockCollapse —— 常驻底栏（第一行 7 槽 + 第二行 5 快捷动作，可折叠）+ 32dp 折叠钮
 *     └ droppedOverlay   —— 断线浮层
 *
 * 浮动覆盖层的两条约束：它的测量不参与 stage 的尺寸，所以**不影响**视频内容矩形与黑边；
 * 位置按 stage 的归一化中心算，转屏/换分辨率后重新夹进可视区。
 *
 * 为什么输入面铺满 stage 而不是只铺内容矩形：几何上完全等价（归一化以内容矩形为基准，
 * 黑边里的点夹到边缘），但省掉了「每次几何变化都要同步改输入面 layoutParams」这条
 * 隐形耦合 —— 两块面板时代最容易错的正是这里：视频摆到了内容矩形，输入面却还是全幅。
 *
 * 没有独立的面板框、没有边距：输入面是透明的，画面就在它下面。
 */
@Suppress("LongMethod") // 画面页是一整页控件树，拆开会让控件创建顺序与字段赋值散掉。
internal fun MainActivity.buildSessionPane(): View {
    val matched = ViewGroup.LayoutParams.MATCH_PARENT
    val wrap = ViewGroup.LayoutParams.WRAP_CONTENT

    val stage = FrameLayout(this).apply {
        setBackgroundColor(Color.parseColor("#010409"))
    }
    this.stage = stage
    // 尺寸一变（转屏 / 缩放 / 分辨率变化 / 输入法弹出把 stage 压矮）就重算画面内容矩形，
    // 否则黑边会停在旧比例上；底栏与面板也按新尺寸重摆一次（竖屏贴底、横屏贴右）。
    stage.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
        applyVideoGeometry()
        placeSheet()
        // 鼠标面板仍是归一化锚点：转屏/换尺寸都要按新行程重新夹一次，否则会跑到屏外。
        placeMousePanel()
        // 滚轮条贴右缘中段：转屏/尺寸变化后按新 stage 重算矩形（40dp 宽、45% 高、边界夹取）。
        placeWheelBar()
        // 直连修饰键条贴在底栏上方：底栏高度随布局变，键条跟着夹一次。
        placeDirectBar()
        // 转屏/分屏之后「可视区」变了：不上报，被控端会继续按旧窗口裁剪，
        // 表现为"转屏后画面还是竖屏那块、旁边空一条"。
        requestViewportReport()
    }

    videoSurface = SurfaceView(this).apply {
        // 主桌面视频保持在媒体 Surface 层；摄像头 TextureView/控制浮窗属于应用窗口层，
        // 必须能覆盖它。仅调 View.bringToFront() 无法改变 SurfaceView 的独立合成层级。
        setZOrderOnTop(false)
        setZOrderMediaOverlay(true)
        layoutParams = FrameLayout.LayoutParams(matched, matched)
    }
    // Surface 可能被系统重建（转屏、切后台回来）。回调里换掉解码器，
    // 否则旧解码器绑在已销毁的 Surface 上，用户看到的是「画面冻在最后一帧」。
    videoSurface.holder.addCallback(object : SurfaceHolder.Callback {
        override fun surfaceCreated(holder: SurfaceHolder) = launchDecoder(holder.surface)
        override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
            // surface 重建（转屏/切后台回来）之后缓冲的钉法要重新落一次：`setFixedSize`
            // 是绑在 Surface 上的，新 Surface 不会继承旧的那一份。
            pinSurfaceBuffer()
        }
        override fun surfaceDestroyed(holder: SurfaceHolder) {
            // 按 surface 身份拆，不按「当前解码器」拆：换 surface 时新的 created 可能
            // 先于旧的 destroyed 投递，无条件关闭会把刚建好的解码器一起拆掉。
            videoPath.onSurfaceGone(holder.surface)
        }
    })
    stage.addView(videoSurface)

    // 光标层：压在视频面上、输入面之下。它不吃触摸（输入面在上面），
    // 所以在哪儿点都还是落在输入面上。
    cursorOverlay = CursorOverlayView(this).apply {
        layoutParams = FrameLayout.LayoutParams(matched, matched)
    }
    stage.addView(cursorOverlay)

    videoPlaceholder = TextView(this).apply {
        // 未连接时就是原文；会话建立后由 updateVideoPlaceholder() 每秒补一行读数。
        text = PARTIAL_HEADER
        textSize = 14f
        gravity = Gravity.CENTER
        setTextColor(Color.parseColor("#D29922"))
        setBackgroundColor(Color.parseColor("#AA010409")) // 半透明压在 Surface 上
        layoutParams = FrameLayout.LayoutParams(matched, matched)
        isClickable = false
    }
    stage.addView(videoPlaceholder)

    // 输入面：透明、无框、无内边距 —— 画面就是它。
    val pad = InputPadView(this).apply {
        layoutParams = FrameLayout.LayoutParams(matched, matched)
        // 无障碍描述：自定义 View 对读屏软件是「空白控件」，加一句人话是必要的；
        // 同时给自动化一个稳定标识（E2E 按 content-desc 找输入面，不靠类型/尺寸猜）。
        contentDescription = "输入采集板"
        isClickable = true
        isFocusable = false
    }
    stage.addView(pad)
    inputPad = pad
    // 摄像头画布不在这里：它是控制页通道卡的一块（见 buildCameraCanvas）。
    // 2026-12-14 之前这里还挂着第二块浮动小窗，两处都能接流，已整段删除。
    // 双指只做本端缩放 + 平移：1x 时宿主 applyPan 返回 false（无效果、不发包），
    // 放大后平移视口。滚轮走半透明滚轮条（下方 buildWheelBar），不再由输入面发出。

    // 倍率读数改住在底栏「画面」槽的小字里（[updateDockStates]）：那一枚既是读数，
    // 也是「点一下回到整幅适应并居中」的入口 —— 于是专门显示倍数的浮动胶囊可以不要了，
    // 画面上又少一块会挡东西的矩形。

    // 顶部状态条：把「真实帧尺寸」和「本地缩放」摆在明面上——这两项是几何验收的对象，
    // 不能只靠目测。做成细条且不拦触摸，压的一般是黑边。
    val strip = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setBackgroundColor(Color.parseColor("#99010409"))
        setPadding(dp(10), dp(2), dp(10), dp(2))
        isClickable = false
        isFocusable = false
    }
    geometryLabel = TextView(this).apply {
        textSize = 11f
        setTextColor(Color.parseColor("#8B949E"))
    }
    videoStats = TextView(this).apply {
        text = ""
        textSize = 11f
        setTextColor(Color.parseColor("#58A6FF"))
        gravity = Gravity.END
        visibility = View.GONE
    }
    strip.addView(geometryLabel, LinearLayout.LayoutParams(0, wrap, 1f))
    strip.addView(videoStats, LinearLayout.LayoutParams(wrap, wrap))
    // 默认 GONE 而不是 INVISIBLE：这条只有调试价值（帧尺寸/缩放倍数/收帧与丢弃计数），
    // 常驻会占掉画面最上面一条、还压着黑边；用户 2026-11-28 要求「取消或隐藏」。
    // 跟手势诊断同一个开关 —— 两者都是「看判定与读数」，没有理由让用户分两处去找。
    // 显隐由 applyDiagReadout() 按「诊断读数」开关（与 debug 的手势开关）决定，
    // 建的时候先收起来，免得建完到应用之间闪一下。
    statusStrip = strip.apply { visibility = View.GONE }

    // 远端控制状态条（锁屏 / 隐私屏，schema_rev 12）：贴在顶部状态条**下面**一行。
    //
    // 为什么必须有这一条：锁屏之后画面会切到 Windows 安全桌面（登录界面），用户容易
    // 把它当成「画面坏了/断线了」。功能 2 之后这张画面**可看也可输入**：可以直接在画面里
    // 输密码，也可以点「远程解锁」让被控端代输。重连不会绕过锁屏（它是 Winlogon 的事实）。
    // 点一下收起：提示条长期压在画面上会挡内容，但它会在下一次状态变化时回来。
    remoteNotice = TextView(this).apply {
        textSize = 11f
        setTextColor(Color.parseColor("#F0F6FC"))
        setPadding(dp(10), dp(4), dp(10), dp(4))
        visibility = View.GONE
        isClickable = true
        isFocusable = true
        contentDescription = "远端锁屏/隐私屏状态（点一下收起这条提示）"
        setOnClickListener {
            remoteControl.dismissBanner()
            applyRemoteControlUi()
        }
    }

    // 顶部竖排：几何状态条 + 远端控制提示。分成一列而不是两块各自绝对定位，
    // 否则提示条出现时会压在状态条上（高度是文字撑出来的，写死 dp 迟早对不齐）。
    val topStack = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        layoutParams = FrameLayout.LayoutParams(matched, wrap).apply { gravity = Gravity.TOP }
        isClickable = false
        isFocusable = false
    }
    topStack.addView(strip, LinearLayout.LayoutParams(matched, wrap))
    topStack.addView(remoteNotice, LinearLayout.LayoutParams(matched, wrap))
    stage.addView(topStack)

    // 「未加密」常驻标识：只在调试明文会话里显示。
    //
    // 为什么必须常驻而不是一条状态文案：状态条那一行会被收帧/坐标等统计整行覆盖，
    // 而来解锁用的那次会话里，用户输入的是 Windows 密码 —— 这条提醒一旦被冲掉，
    // 就等于没有任何人告诉过他「密码正以明文流过去」。
    // 不拦触摸（非 clickable/focusable），否则它会吃掉画面下半部的单指手势。
    unencryptedBadge = TextView(this).apply {
        text = ""
        textSize = 12f
        gravity = Gravity.CENTER
        setTextColor(Color.parseColor("#0D1117"))
        setBackgroundColor(Color.parseColor("#F85149"))
        setPadding(dp(10), dp(3), dp(10), dp(3))
        visibility = View.GONE
        isClickable = false
        isFocusable = false
        contentDescription = "传输未加密提示"
        layoutParams = FrameLayout.LayoutParams(wrap, wrap).apply {
            gravity = Gravity.TOP or Gravity.CENTER_HORIZONTAL
            topMargin = dp(26)
        }
    }
    stage.addView(unencryptedBadge)

    // 半透明滚轮条（NYCD-485）：压在输入面之上、面板/底栏/键盘之下 ——
    // 只在自身矩形内吃触摸，其余区域照常落到输入面；被面板/底栏/键盘压住时让它们先拿事件。
    stage.addView(buildWheelBar())

    // ---- 面板与底栏（NYCD-142）----
    //
    // z 序（自下而上）：四块面板 → 鼠标面板 → 常驻底栏 → 断线浮层。
    // 底栏在面板之上：它是**常驻**入口，如果会被自己的面板压住，用户就再也关不掉那块面板。
    // 同一时刻只有一块面板可见（[SessionOverlay]），所以「面板互相遮挡」在结构上不存在。
    val more = buildMoreSheet()
    stage.addView(more)
    val detail = buildDetailSheet()
    stage.addView(detail)
    val fileWindow = filePane.buildSheet()
    stage.addView(fileWindow)
    stage.addView(buildKeyboardPanel())

    stage.addView(buildMousePanel())

    // 底栏最后加（底栏 + 折叠钮一起进 stage）：它永远是所有面板上面那一块。
    buildDock()

    // 灵敏度滑杆与判定器在这里对齐一次（滑杆随「更多」抽屉一起建好）。
    setWheelSensitivity(loadWheelSensitivity(), persist = false)

    // 直连文本输入（缺省开，2026-12-30 起）：隐形落点 + 键条在断线浮层之前建好，开合见 MainActivityDirect。
    buildDirectIme()

    // 断线浮层压在最上层：铺满 stage 并吃掉触摸 —— 会话已经死了，再往关闭的 socket 写
    // 输入只会抛异常；它同时也是「画面为什么停住」的唯一解释。
    droppedOverlay = buildDroppedOverlay()
    stage.addView(droppedOverlay)

    // 进场初始化：诊断开关（跨会话记住）、方向与指针模式的当前值、远端控制行的可用性。
    // 全部走「从状态机推」这一条路，界面不自己攒第二份状态。
    diagReadout = loadDiagReadout()
    applyDiagReadout()
    applyWheelBarVisibility()
    refreshModeLabel()
    refreshOrientationLabels()
    applyRemoteControlUi()
    updateDockStates()
    return stage
}

/**
 * 断线浮层：会话死了但界面还停在会话页时，把原因和下一步摆在用户面前。
 *
 * 为什么不用 Toast：Toast 自己会消失，而「画面定格」是一个持续状态，用户需要一个能
 * 反复读的说明。为什么铺满整个 stage：它同时要拦住输入。
 */
internal fun MainActivity.buildDroppedOverlay(): View {
    val panel = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(20), dp(20), dp(20), dp(20))
        background = roundedBox(Color.parseColor("#F0161B22"))
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply {
            gravity = Gravity.CENTER
            setMargins(dp(20), dp(20), dp(20), dp(20))
        }
    }
    droppedTitle = TextView(this).apply {
        text = "会话已断开"
        textSize = 18f
        setTextColor(Color.parseColor("#F85149"))
    }
    panel.addView(droppedTitle)
    droppedReason = TextView(this).apply {
        textSize = 13f
        setTextColor(Color.parseColor("#C9D1D9"))
        setPadding(0, dp(8), 0, 0)
    }
    panel.addView(droppedReason)
    // 「接下来怎么办」按断线原因分开写（见 SessionDropNotice）：一句通稿在这个产品里
    // 必然至少对一半用户是错的，而错的处置建议比没有建议更贵。
    droppedGuidance = TextView(this).apply {
        textSize = 12f
        setTextColor(Color.parseColor("#8B949E"))
        setPadding(0, dp(10), 0, dp(12))
    }
    panel.addView(droppedGuidance)
    // 用户 2026-12-16：「退回到主控端页面后会自动重连成功」——说明重连本身可用，
    // 只是这张弹窗之前只给「返回连接页」。这里把主按钮换成**立即重连**（原地重拨，
    // 不回到连接页、不重新做信令确认），「返回连接页」降为次要按钮。
    panel.addView(Button(this).apply {
        text = "立即重连"
        isAllCaps = false
        textSize = 14f
        setOnClickListener {
            droppedOverlay.visibility = View.GONE
            attemptConnect(simulated = false)
        }
    })
    panel.addView(Button(this).apply {
        text = "返回连接页"
        isAllCaps = false
        textSize = 13f
        setOnClickListener { leaveSession() }
    })
    return FrameLayout(this).apply {
        setBackgroundColor(Color.parseColor("#CC010409"))
        // 吃掉触摸：会话已死，任何输入都不该再往 socket 里写。
        setOnClickListener { }
        isClickable = true
        addView(panel)
        visibility = View.GONE
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.MATCH_PARENT,
        )
    }
}

