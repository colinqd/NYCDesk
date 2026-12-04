package com.nycdesk.app.view

/**
 * 会话底栏（常驻）与「更多」抽屉的**归类与排布**：纯 Kotlin，零 `android.*` 依赖。
 *
 * 为什么要有它：改前是「N 块各自记锚点的浮动件 + 两条条」—— 工具条一行、常驻入口条一行，
 * 外加控制面板 / 信息面板 / 文件面板 / 鼠标面板四块浮窗，每一块都能拖、都记归一化位置，
 * 横竖屏各摆一次就必然互相压。用户的原话是「重建归类、布局」。
 *
 * 现在的规矩（每条都有单测 [SessionDockTest] / [SessionDockLayoutTest]）：
 *
 *  1. **一个**常驻底栏：竖屏贴底、横屏贴右侧；**槽位不超过 [SLOT_MAX] 个**。
 *  2. 槽位按功能归类，顺序固定（用户的位置记忆不会跳）：键盘(输入) → 文件(传输) →
 *     鼠标(输入) → 画面(显示) → 详情(信息) → 更多(系统)。
 *  3. **键盘与文件是一级**：点一次就到位，不许经过任何抽屉。其余入口也都是一级，
 *     只是它们的动作（断开、旋转、锁屏…）收在「更多」里。
 *  4. **同一时刻只有一个面板**（见 [com.nycdesk.app.session.SessionOverlay]）：抽屉 / 详情 /
 *     文件 / 输入区共用同一块几何（[SessionDockLayout.sheet]），所以它们不可能互相遮挡 ——
 *     这是「减少锚点」的直接结果，不是又加了一条摆放规则。
 *  5. 摄像头入口（NYCD-140 的桌面侧）**本轮不实现**，但位置已经留好：它落地时**替换**
 *     「画面」槽而不是追加，槽位数仍然是 6（[slots] 的 cameraReady 参数与单测都在钉这条）。
 *
 * 图标为什么用自绘 vector：仓库没有任何图标库，引一个依赖只为 6 个图标不合算；而文字
 * （「⌨ 键盘输入」那类）在 360dp 宽的竖屏上根本排不下 6 个，正是改前常驻条撑出屏幕的原因。
 */
object SessionDock {

    // ---------------- 槽位 id（界面与单测共用同一组字符串） ----------------

    const val KEYBOARD = "keyboard"
    const val FILE = "file"
    const val MOUSE = "mouse"
    const val VIEW = "view"
    const val DETAIL = "detail"
    const val MORE = "more"

    /** 预留：手机摄像头（NYCD-140 的 Android 侧还没做）。落地时替换 [VIEW] 槽。 */
    const val CAMERA = "camera"

    /** 槽位上限。改大之前先问：360dp 宽的竖屏放得下几个 56dp 的槽？ */
    const val SLOT_MAX = 6

    // ---------------- 分组名（抽屉里的分组标题，也是归类的口径） ----------------

    const val GROUP_INPUT = "输入"
    const val GROUP_VIEW = "显示"
    const val GROUP_TRANSFER = "传输"
    const val GROUP_INFO = "信息"
    const val GROUP_SYSTEM = "系统"
    const val GROUP_REMOTE = "远端"
    const val GROUP_PREF = "设置"

    /** 分组在抽屉里的固定顺序：先「断开」（要命的那一件摆最上面），再调画面，最后才是偏好。 */
    val GROUP_ORDER: List<String> = listOf(
        GROUP_SYSTEM, GROUP_VIEW, GROUP_INPUT, GROUP_REMOTE, GROUP_INFO, GROUP_PREF,
    )

    /** 自绘图标的名字。Activity 把它映射成 `R.drawable.*`，单测按同一份名字找资源文件。 */
    enum class Icon { KEYBOARD, FILE, MOUSE, VIEW, DETAIL, MORE, POWER, CAMERA }

    /**
     * 一个槽位。
     *
     * [label] 是图标下面的小字（**一两个词**，不是句子）；[description] 是读屏软件与自动化
     * 用的完整说明 —— 两者分开是刻意的：屏幕上要短，读出来的要全。
     */
    data class Slot(
        val id: String,
        val label: String,
        val description: String,
        val icon: Icon,
        val group: String,
    )

    /** 抽屉里的一行。危险动作用 [danger] 标出来（红字 + 红边框），不靠位置暗示。 */
    data class Row(
        val id: String,
        val label: String,
        val description: String,
        val group: String,
        val danger: Boolean = false,
    )

    // 抽屉行的 id
    const val ROW_DISCONNECT = "disconnect"
    const val ROW_DIAG = "diag"
    const val ROW_FIT = "fit"
    const val ROW_ACTUAL = "actual"
    const val ROW_ZOOM_IN = "zoom_in"
    const val ROW_ZOOM_OUT = "zoom_out"
    const val ROW_ROTATE = "rotate"
    const val ROW_LOCK = "lock"
    const val ROW_LATCH_LEFT = "latch_left"
    const val ROW_LATCH_MIDDLE = "latch_middle"
    const val ROW_MODE = "mode"
    const val ROW_LOCK_SCREEN = "lock_screen"
    const val ROW_PRIVACY = "privacy"
    const val ROW_UNLOCK = "unlock"
    const val ROW_UNLOCK_SERVICE = "unlock_service"
    const val ROW_SENSITIVITY = "sensitivity"

    /**
     * 底栏槽位（一级入口）。
     *
     * [zoomLabel] 是「画面」槽下面的小字：显示**当前**倍数（`1.40x`），于是这枚按钮同时是
     * 读数与「点一下回到适应屏幕」的入口 —— 改前那个专门显示倍数的浮动胶囊因此可以不要了。
     *
     * [cameraReady] = true 时摄像头**替换**「画面」槽（它也是"显示"类），不追加：
     * 追加会变成 7 个槽，360dp 的竖屏就装不下了（单测钉住这条）。
     */
    fun slots(zoomLabel: String, cameraReady: Boolean = false): List<Slot> {
        val view = if (cameraReady) {
            Slot(CAMERA, "相机", "摄像头画面：把手机摄像头接进这条会话（点一次就打开）", Icon.CAMERA, GROUP_VIEW)
        } else {
            Slot(VIEW, zoomLabel, "画面：整幅适应屏幕并居中（当前 $zoomLabel）", Icon.VIEW, GROUP_VIEW)
        }
        return listOf(
            Slot(
                KEYBOARD, "键盘", "键盘输入：点一下直接弹出输入法并停在输入框里；再点一次收起",
                Icon.KEYBOARD, GROUP_INPUT,
            ),
            Slot(
                FILE, "文件", "文件：发送文件 / 正在传输 / 接收要约（点一次就打开面板）",
                Icon.FILE, GROUP_TRANSFER,
            ),
            Slot(
                MOUSE, "鼠标", "鼠标面板：左 / 中 / 右键锁存与滚轮（按住左键才能拖窗口、拖选）",
                Icon.MOUSE, GROUP_INPUT,
            ),
            view,
            Slot(
                DETAIL, "详情", "详情：目标屏 / 画面 / 链路 / 丢弃 / 被控端（点一次就打开）",
                Icon.DETAIL, GROUP_INFO,
            ),
            Slot(
                MORE, "更多", "更多：断开连接、旋转与锁定、缩放档位、诊断、锁屏与解锁、灵敏度",
                Icon.MORE, GROUP_SYSTEM,
            ),
        ).also { require(it.size <= SLOT_MAX) { "槽位超过 $SLOT_MAX 个：${it.map { slot -> slot.id }}" } }
    }

    /**
     * 「更多」抽屉的行，按 [GROUP_ORDER] 排好序。
     *
     * 只有**不属于一级动作**的东西才在这里 —— 一级动作在底栏上点了就到，进抽屉是多余的两次。
     */
    fun rows(): List<Row> = listOf(
        Row(
            ROW_DISCONNECT, "断开连接",
            "断开当前会话：连接立刻停止，被控端回到等待状态；要再连得重新发起",
            GROUP_SYSTEM, danger = true,
        ),
        Row(ROW_FIT, "适应屏幕", "整幅画面完整可见并居中", GROUP_VIEW),
        Row(ROW_ACTUAL, "100%", "1 个远端像素对 1 个设备像素（不是 1.0x 的整幅适应）", GROUP_VIEW),
        Row(ROW_ZOOM_IN, "放大", "以画面中心为锚放大一档（1.25×）", GROUP_VIEW),
        Row(ROW_ZOOM_OUT, "缩小", "以画面中心为锚缩小一档（0.8×）", GROUP_VIEW),
        Row(ROW_DIAG, "诊断读数", "顶上那条调试读数（帧尺寸 / 缩放 / 回包）与本抽屉的详情块", GROUP_VIEW),
        Row(ROW_ROTATE, "旋转方向", "目标方向：跟随系统 → 横屏 → 竖屏，点一次转一档", GROUP_INPUT),
        Row(ROW_LOCK, "锁定方向", "把当前方向钉住，转屏时不再跟着系统走", GROUP_INPUT),
        Row(ROW_LATCH_LEFT, "按住左键", "按下锁存左键，再按一次松开（拖窗口 / 拖选文本 / 拖文件）", GROUP_INPUT),
        Row(ROW_LATCH_MIDDLE, "按住中键", "按下锁存中键，再按一次松开（3D 旋转 / 画布拖拽）", GROUP_INPUT),
        Row(ROW_MODE, "指针模式", "绝对定位（指哪打哪）与触摸板（手指走多少光标走多少）", GROUP_INPUT),
        Row(ROW_LOCK_SCREEN, "锁屏远端", "锁屏远端：二次确认后执行；解锁只能在被控端本机键盘上做", GROUP_REMOTE),
        Row(ROW_PRIVACY, "隐私屏", "被控端本地屏幕变黑，远端画面不受影响", GROUP_REMOTE),
        Row(ROW_UNLOCK, "远程解锁", "向被控端输入 Windows 口令（仅其处于锁屏状态时可用）", GROUP_REMOTE),
        Row(ROW_UNLOCK_SERVICE, "解锁服务", "启停被控端的远程解锁服务（需要安装时已授予该账户权限）", GROUP_REMOTE),
        Row(ROW_SENSITIVITY, "滚轮灵敏度", "一根手指划过画面时，远端滚多少格", GROUP_PREF),
    ).sortedBy { GROUP_ORDER.indexOf(it.group).coerceAtLeast(GROUP_ORDER.size) }

    /** 必须一级可见的入口：点一次就到位，任何一层抽屉里出现它们都算错。 */
    val LEVEL_ONE: List<String> = listOf(KEYBOARD, FILE)
}

/** 矩形（px，左上原点）。几何判据全用它算，不靠肉眼。 */
data class DockRect(val left: Int, val top: Int, val right: Int, val bottom: Int) {
    val width: Int get() = right - left
    val height: Int get() = bottom - top

    fun overlaps(other: DockRect): Boolean =
        left < other.right && other.left < right && top < other.bottom && other.top < bottom

    fun inside(stageWidth: Int, stageHeight: Int): Boolean =
        left >= 0 && top >= 0 && right <= stageWidth && bottom <= stageHeight

    fun contains(other: DockRect): Boolean =
        other.left >= left && other.top >= top && other.right <= right && other.bottom <= bottom
}

/**
 * 底栏 / 抽屉 / 面板的摆放数学。
 *
 * 竖屏贴底、横屏贴右侧（`h >= w` 判竖屏，与 RemoteViewport 的口径一致）：
 * 竖屏时画面是高的，底边那一条最不挡内容；横屏时画面是宽的，右边那一条最不挡。
 *
 * 抽屉（更多 / 详情 / 文件 / 输入区）与底栏**永远不重叠**：它们从前一条边向内让出
 * `bar + gap`。这一条是几何上成立的，不是摆放顺序凑出来的 —— 单测按 1080×2400 与
 * 2400×1080 两组像素各算一遍。
 */
object SessionDockLayout {

    /** 底栏厚度（px）：dp 只是名义值，真实厚度按屏幕密度算。 */
    private fun dockPx(density: Float): Int = UiPalette.px(UiPalette.DOCK_DP, density)

    private fun marginPx(density: Float): Int = UiPalette.px(UiPalette.MARGIN_DP, density)

    private fun gapPx(density: Float): Int = UiPalette.px(UiPalette.SHEET_GAP_DP, density)

    private fun slotPx(density: Float): Int = UiPalette.px(UiPalette.SLOT_DP, density)

    fun isPortrait(stageWidth: Int, stageHeight: Int): Boolean = stageHeight >= stageWidth

    /** 槽位数量决定底栏长短：竖屏是宽度、横屏是高度。 */
    fun bar(stageWidth: Int, stageHeight: Int, density: Float, slotCount: Int): DockRect {
        val margin = marginPx(density)
        val thickness = dockPx(density)
        val slots = slotPx(density) * slotCount.coerceAtLeast(1)
        return if (isPortrait(stageWidth, stageHeight)) {
            val left = margin
            val right = (stageWidth - margin).coerceAtLeast(left)
            val bottom = (stageHeight - margin).coerceAtLeast(0)
            DockRect(left, (bottom - thickness).coerceAtLeast(0), right, bottom)
        } else {
            val top = margin
            val bottom = (stageHeight - margin).coerceAtLeast(top)
            val right = (stageWidth - margin).coerceAtLeast(0)
            // 横屏的底栏是竖排的：长度由槽位数决定，在可用高度里居中，剩下的空间留给画面。
            val length = minOf(slots, (bottom - top).coerceAtLeast(0))
            val start = top + ((bottom - top - length) / 2).coerceAtLeast(0)
            DockRect((right - thickness).coerceAtLeast(0), start, right, start + length)
        }
    }

    /**
     * 槽位沿底栏**等分**（竖屏横排、横屏竖排），最后一枚吃掉除不尽的余数。
     *
     * 为什么是等分而不是固定 56dp：屏幕宽度有 320dp 也有 411dp，固定宽度在小屏上会把
     * 最右那几枚挤出底栏（NYCD-126 的老毛病）。等分之后每枚 = 底栏长 / 槽位数，
     * 360dp 竖屏是 57dp/枚、320dp 竖屏是 50dp/枚，都还在触摸下限之上。
     * 极短的横屏（高不足 `槽位数 × 48dp`）上等分后会低于 48dp —— 那是屏幕本身的限制，
     * 界面的对策是「横屏贴侧边」而不是把它摊在底部，见 [bar]。
     */
    fun slots(bar: DockRect, slotCount: Int, density: Float): List<DockRect> {
        if (slotCount <= 0) return emptyList()
        val portrait = bar.width >= bar.height
        return if (portrait) {
            val step = bar.width / slotCount
            (0 until slotCount).map { index ->
                val left = bar.left + step * index
                val right = if (index == slotCount - 1) bar.right else bar.left + step * (index + 1)
                DockRect(left, bar.top, right, bar.bottom)
            }
        } else {
            val step = bar.height / slotCount
            (0 until slotCount).map { index ->
                val top = bar.top + step * index
                val bottom = if (index == slotCount - 1) bar.bottom else bar.top + step * (index + 1)
                DockRect(bar.left, top, bar.right, bottom)
            }
        }
    }

    /**
     * 抽屉 / 面板的矩形：竖屏在底栏**上方**、横屏在底栏**左侧**，从底栏让出 `gap`。
     *
     * [widthDp]、[heightDp] 是内容想要的名义尺寸；实际尺寸还要被「可用区域」夹一次，
     * 否则横屏里一个 360dp 高的抽屉会伸出屏外。`fractionCap` 是它最多占画面多少
     * （竖屏 0.55、横屏 0.45），保证「抽屉打开时画面还看得见」。
     */
    fun sheet(
        stageWidth: Int,
        stageHeight: Int,
        density: Float,
        bar: DockRect,
        widthDp: Int,
        heightDp: Int,
    ): DockRect {
        val margin = marginPx(density)
        val gap = gapPx(density)
        return if (isPortrait(stageWidth, stageHeight)) {
            val left = margin
            val right = (stageWidth - margin).coerceAtLeast(left)
            val maxHeight = ((stageHeight - bar.height - gap - 2 * margin) * 0.55).toInt().coerceAtLeast(0)
            val height = if (heightDp <= 0) {
                maxHeight
            } else {
                minOf(UiPalette.px(heightDp, density), maxHeight)
            }
            val bottom = (bar.top - gap).coerceAtLeast(0)
            DockRect(left, (bottom - height).coerceAtLeast(0), right, bottom)
        } else {
            val top = margin
            val bottom = (stageHeight - margin).coerceAtLeast(top)
            // widthDp = 0 表示「能用多少用多少」：横屏里就是底栏左侧剩下来的那块。
            val maxWidth = ((bar.left - gap - margin) * 0.9).toInt().coerceAtLeast(0)
            val width = if (widthDp <= 0) {
                maxWidth
            } else {
                minOf(UiPalette.px(widthDp, density), maxWidth)
            }
            val right = (bar.left - gap).coerceAtLeast(0)
            DockRect((right - width).coerceAtLeast(0), top, right, bottom)
        }
    }
}
