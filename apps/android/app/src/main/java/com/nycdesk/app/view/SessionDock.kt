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
 *  1. **一个**底栏，第一行**槽位不超过 [SLOT_MAX] 个**；它不再贴死某条边，位置由用户拖（见
 *     [FloatingToolbar]），尺寸只由形状决定（[SessionDockLayout.bar]）。
 *  2. 槽位按功能归类，顺序固定（用户的位置记忆不会跳）：键盘(输入) → 文件(传输) →
 *     鼠标(输入) → 声音(输入/同意) → 摄像头(显示) → 远程解锁(信息) → 更多(系统)。
 *  3. **键盘与文件是一级**：点一次就到位，不许经过任何抽屉。其余入口也都是一级，
 *     只是它们的动作（断开、旋转、隐私屏…）收在「更多」里。
 *  4. **同一时刻只有一个面板**（见 [com.nycdesk.app.session.state.SessionOverlay]）：抽屉 / 详情 /
 *     文件 / 输入区共用同一块几何（[SessionDockLayout.sheet]），所以它们不可能互相遮挡 ——
 *     这是「减少锚点」的直接结果，不是又加了一条摆放规则。
 *  5. 「详情」**不在底栏**（用户 2026-12-05：「详情按钮改为远程解锁按钮，详情放到更多菜单里」）：
 *     它的位置由远程解锁顶上，抽屉入口变成 [ROW_DETAIL]。
 *  6. 「摄像头」「声音」是两条独立的同意开关（用户 2026-12-05）：只开声音不开画面是合理需求，
 *     所以它们各占一格，**不互相替换**。
 *  7. **第二行快捷动作**（2026-12-30 用户拍板「按你的建议来」）：把「更多」抽屉里最高频的 5 件事
 *     （[QUICK_IDS]：适应屏幕 / 旋转方向 / 隐私屏 / 按住左键 / 按住中键）摆在第二行，**不是槽位**
 *     （不参与 [SLOT_MAX]、不进 [LEVEL_ONE]、没有分组），可整行折叠（[QuickFold]，默认展开）。
 *     点击与抽屉走同一份动作分发，状态小字/高亮也由同一组 setter 刷新。
 *     **「指针模式」不进第二行**（NYCD-488）：一点即静默改变输入语义、紧挨常驻底栏极易误触，
 *     两次「鼠标失灵」都是它被误触后触摸板模式只发按键帧、光标不动；它留在抽屉输入组里。
 *
 * 图标为什么用自绘 vector：仓库没有任何图标库，引一个依赖只为几枚图标不合算；而文字
 * （「⌨ 键盘输入」那类）在 360dp 宽的竖屏上根本排不下 7 个，正是改前常驻条撑出屏幕的原因。
 */
object SessionDock {

    // ---------------- 槽位 id（界面与单测共用同一组字符串） ----------------

    const val KEYBOARD = "keyboard"
    const val FILE = "file"
    const val MOUSE = "mouse"
    /** 声音开关（NYCD-156）：开关，不是面板；点了立刻开/关被控端麦克风。 */
    const val AUDIO = "audio"
    /** 摄像头开关（NYCD-156）：与 [AUDIO] 独立，只开声音不开画面是合理需求。 */
    const val CAMERA = "camera"
    /** 远程解锁（用户 2026-12-05：取代「详情」占用底栏那一格；2026-12-30 起「更多」里不再重复一行）。 */
    const val UNLOCK = "unlock"
    /** 详情抽屉的 id：**不再是槽位**，入口在「更多」抽屉里（[ROW_DETAIL]）。 */
    const val DETAIL = "detail"
    const val MORE = "more"
    /** 截图（远端桌面）：直接截一张，不进任何面板。 */
    const val SCREENSHOT = "screenshot"
    /** 录屏（远端桌面）：开始/停止，按钮文字随状态变。 */
    const val RECORD = "record"
    /** 锁屏远端：二次确认后锁定被控端桌面（一级入口；2026-12-30 起「更多」里不再重复一行）。 */
    const val LOCK_SCREEN = "lock_screen"

    /**
     * 底栏**第一行**槽位上限。
     *
     * 360dp 竖屏下每枚 ≥48dp，7 枚 × 48dp = 336dp 加两侧 8dp 边距正好 352dp ≤ 360dp，
     * 已经是能放下的极限。上限**不跟着当前布局降**——它是「放得下」的天花板，不是快照。
     * 2026-12-30 的第二行快捷动作**不是槽位**，走 [QUICK_MAX]，不许把这里改成 12 糊过去。
     */
    const val SLOT_MAX = 7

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
    enum class Icon { KEYBOARD, FILE, MOUSE, AUDIO, CAMERA, UNLOCK, DETAIL, MORE, POWER, STOP }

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

    /** 抽屉行的排布口径：整宽行（危险动作 / 详情 / 滑杆）或紧凑按钮（并排、按宽度每行 2–3 枚）。 */
    enum class RowLayout { FULL, COMPACT }

    /** 抽屉里的一行。危险动作用 [danger] 标出来（红字 + 红边框），不靠位置暗示。 */
    data class Row(
        val id: String,
        val label: String,
        val description: String,
        val group: String,
        val danger: Boolean = false,
        val layout: RowLayout = RowLayout.FULL,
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
    const val ROW_WHEEL_BAR = "wheel_bar"
    const val ROW_PRIVACY = "privacy"
    const val ROW_PRIVACY_BLOCK_INPUT = "privacy_block_input"
    const val ROW_PRIVACY_MUTE_LINK = "privacy_mute_link"
    const val ROW_UNLOCK_SERVICE = "unlock_service"
    const val ROW_SENSITIVITY = "sensitivity"

    /** 详情抽屉的入口（用户 2026-12-05：从底栏搬进「更多」）。 */
    const val ROW_DETAIL = "detail_panel"

    /**
     * 底栏槽位（一级入口）。
     *
     * 解锁的小字由调用方传进来，因为它**只认回执**：`unlock_service_state` 的 running/available
     * 才决定写「停 / 无人」。在这里默认写死一个「可用」，界面就会在服务没跑的时候显示得跟跑着
     * 一样 —— 那正是用户 2026-12-05 说的「不要静默变灰」的反面。
     *
     * 摄像头与声音的小字**不再有参数**：2026-12-12 起这两条通道不在底栏（在会话控制页），
     * 传进来也没人用。留着参数只会让下一个读代码的人以为这里还画着它们的状态。
     */
    fun slots(
        unlockLabel: String = "解锁",
    ): List<Slot> = listOf(
        Slot(
            KEYBOARD, "键盘", "键盘输入：点一下弹出缓冲输入面板；直连开着时点一下切回面板",
            Icon.KEYBOARD, GROUP_INPUT,
        ),
        Slot(
            MOUSE, "鼠标", "鼠标面板：左 / 中 / 右键锁存与滚轮（按住左键才能拖窗口、拖选）",
            Icon.MOUSE, GROUP_INPUT,
        ),
        Slot(
            UNLOCK, unlockLabel,
            "远程解锁：$unlockLabel —— 向被控端输入 Windows 口令（只在其锁屏时可用；" +
                "不可用时会说明原因）",
            Icon.UNLOCK, GROUP_INFO,
        ),
        Slot(
            SCREENSHOT, "截图", "截图：把远端桌面当前这一帧存成 PNG（相册 Pictures/NYCDesk）",
            Icon.CAMERA, GROUP_VIEW,
        ),
        Slot(
            RECORD, "录像", recordUi(false).description,
            recordUi(false).icon, GROUP_VIEW,
        ),
        Slot(
            LOCK_SCREEN, "锁屏", "锁屏远端：二次确认后锁定被控端桌面",
            Icon.UNLOCK, GROUP_VIEW,
        ),
        Slot(
            MORE, "更多",
            "更多：断开连接、旋转与锁定、缩放档位、诊断、详情、隐私屏与解锁服务、灵敏度",
            Icon.MORE, GROUP_SYSTEM,
        ),
    ).also { require(it.size <= SLOT_MAX) { "槽位超过 $SLOT_MAX 个：${it.map { slot -> slot.id }}" } }

    /**
     * 远端桌面录像槽的投影（NYCD-495）：图标、颜色与读屏说明都由录制状态推。
     * 录制中 = 红色停止方块（[Icon.STOP] + [UiPalette.DANGER_INK_ARGB]）；空闲恢复原图标与说明。
     */
    data class RecordUi(val recording: Boolean, val icon: Icon, val colorArgb: Int, val description: String)

    fun recordUi(recording: Boolean): RecordUi {
        val description = if (recording) "停止录像：正在录制远端桌面（点一下停止并保存到 Movies/NYCDesk）" else "录像：开始录制远端桌面（视频存 Movies/NYCDesk）"
        return RecordUi(recording, if (recording) Icon.STOP else Icon.POWER, if (recording) UiPalette.DANGER_INK_ARGB else UiPalette.INK_ARGB, description)
    }

    /**
     * 「更多」抽屉的行，按 [GROUP_ORDER] 排好序。
     *
     * 只有**不属于一级动作**的东西才在这里 —— 一级动作在底栏上点了就到，进抽屉是多余的两次。
     */
    fun rows(): List<Row> {
        // 分组顺序由 [GROUP_ORDER] 决定，**逐组取**而不是最后 sort 一把：
        // 「先按书写顺序列全部、再 sortBy 分组」在多轮构建里出现过「分组 key 正确但顺序没变」的
        // 现象（key 打印出来是 0/1/4/2…，列表却还是书写顺序，重编与清增量缓存都不变）。
        // 逐组 flatMap 的意图是结构性的：先所有「系统」行，再「显示」行……与比较器实现无关。
        val all = listOf(
            Row(
                ROW_DISCONNECT, "断开连接",
                "断开当前会话：连接立刻停止，被控端回到等待状态；要再连得重新发起",
                GROUP_SYSTEM, danger = true,
            ),
            Row(ROW_FIT, "适应屏幕", "整幅画面完整可见并居中", GROUP_VIEW, layout = RowLayout.COMPACT),
            Row(ROW_ACTUAL, "100%", "1 个远端像素对 1 个设备像素（不是 1.0x 的整幅适应）", GROUP_VIEW, layout = RowLayout.COMPACT),
            Row(ROW_ZOOM_IN, "放大", "以画面中心为锚放大一档（1.25×）", GROUP_VIEW, layout = RowLayout.COMPACT),
            Row(ROW_ZOOM_OUT, "缩小", "以画面中心为锚缩小一档（0.8×）", GROUP_VIEW, layout = RowLayout.COMPACT),
            Row(ROW_DIAG, "诊断读数", "顶上那条调试读数（帧尺寸 / 缩放 / 回包）与本抽屉的详情块", GROUP_VIEW, layout = RowLayout.COMPACT),
            // 详情（用户 2026-12-05：详情按钮放到更多菜单里面）。它与底栏那枚「解锁」互不相干：
            // 一个是看读数，一个是开锁，混成一格会让「点开锁却弹出读数」这种事真的发生。
            Row(ROW_DETAIL, "详情", "详情：目标屏 / 画面 / 链路 / 丢弃 / 被控端（点一次就打开）", GROUP_INFO),
            Row(ROW_ROTATE, "旋转方向", "目标方向：跟随系统 → 横屏 → 竖屏，点一次转一档", GROUP_INPUT, layout = RowLayout.COMPACT),
            Row(ROW_LOCK, "锁定方向", "把当前方向钉住，转屏时不再跟着系统走", GROUP_INPUT, layout = RowLayout.COMPACT),
            Row(ROW_LATCH_LEFT, "按住左键", "按下锁存左键，再按一次松开（拖窗口 / 拖选文本 / 拖文件）", GROUP_INPUT, layout = RowLayout.COMPACT),
            Row(ROW_LATCH_MIDDLE, "按住中键", "按下锁存中键，再按一次松开（3D 旋转 / 画布拖拽）", GROUP_INPUT, layout = RowLayout.COMPACT),
            Row(ROW_MODE, "指针模式", "绝对定位（指哪打哪）与触摸板（手指走多少光标走多少）", GROUP_INPUT, layout = RowLayout.COMPACT),
            Row(
                ROW_WHEEL_BAR,
                "滚轮条",
                "贴右缘的半透明滚轮条：上下拖动滚动页面，点上半上滚一格、点下半下滚一格（默认开）",
                GROUP_INPUT,
                layout = RowLayout.COMPACT,
            ),
            // 锁屏远端与远程解锁已经是底栏一级槽位（LOCK_SCREEN / UNLOCK），抽屉里不再重复两行。
            Row(ROW_PRIVACY, "隐私屏", "被控端本地屏幕变黑，远端画面不受影响", GROUP_REMOTE, layout = RowLayout.COMPACT),
            Row(
                ROW_PRIVACY_BLOCK_INPUT,
                "禁用本地键鼠",
                "隐私屏开启时禁用被控端本地键盘与鼠标（远程操作照常）；默认开启",
                GROUP_REMOTE,
                layout = RowLayout.COMPACT,
            ),
            Row(
                ROW_PRIVACY_MUTE_LINK,
                "隐私屏时静音被控端",
                "隐私屏开启时自动静音被控端扬声器，关闭隐私屏后恢复；只恢复本端联动静音的；默认开启",
                GROUP_REMOTE,
                layout = RowLayout.COMPACT,
            ),
            Row(ROW_UNLOCK_SERVICE, "解锁服务", "启停被控端的远程解锁服务（需要安装时已授予该账户权限）", GROUP_REMOTE, layout = RowLayout.COMPACT),
            Row(ROW_SENSITIVITY, "滚轮灵敏度", "一根手指划过画面时，远端滚多少格", GROUP_PREF),
        )
        // 表里没有的分组排在最后（新增一行忘了登记分组时，它不会插到别的分组中间去）。
        val ordered = GROUP_ORDER.flatMap { group -> all.filter { row -> row.group == group } }
        return ordered + all.filter { row -> !GROUP_ORDER.contains(row.group) }
    }

    // ---------------- 第二行快捷动作（不是槽位） ----------------

    /**
     * 第二行快捷动作上限：360dp 竖屏上 5 枚 × 48dp = 240dp 居中放在 336dp 里，端头还留得下
     * 32dp 折叠钮；第 6 枚就排不进第二行的 48dp 格了。与 [SLOT_MAX] 是两套口径。
     */
    const val QUICK_MAX = 5

    /**
     * 第二行固定顺序：适应屏幕 → 旋转方向 → 隐私屏 → 按住左键 → 按住中键。
     *
     * 第 5 枚是「按住中键」而不是「指针模式」（NYCD-488）：快捷动作一点即生效，而指针模式
     * 改的是**输入语义**（绝对定位 ⇄ 触摸板），误触后轻点画面不再移动光标，看起来就是
     * 「鼠标失灵」。中键与左键成对、有高亮状态、不改任何语义。指针模式仍在抽屉输入组里。
     */
    val QUICK_IDS: List<String> = listOf(ROW_FIT, ROW_ROTATE, ROW_PRIVACY, ROW_LATCH_LEFT, ROW_LATCH_MIDDLE)

    /**
     * 第二行的一枚快捷动作：不是 [Slot]（不参与 [SLOT_MAX]、没有分组与图标），
     * 但 id / 文案 / 读屏说明与「更多」抽屉里同一行同源，点击也走同一个分发。
     */
    data class QuickAction(
        val id: String,
        val label: String,
        val description: String,
    )

    /**
     * 第二行快捷动作表：顺序固定，文案与说明直接取自 [rows] 的同 id 行（同一份真相）。
     * 超过 [QUICK_MAX] 直接抛错 —— 第二行放不下第 6 枚。
     */
    fun quickActions(): List<QuickAction> {
        val byId = rows().associateBy { it.id }
        return QUICK_IDS.map { id ->
            val row = requireNotNull(byId[id]) { "快捷动作 $id 不在抽屉行里" }
            QuickAction(row.id, row.label, row.description)
        }.also { require(it.size <= QUICK_MAX) { "快捷动作超过 $QUICK_MAX 个：${it.map { q -> q.id }}" } }
    }

    /**
     * 第二行快捷动作的折叠状态：默认展开，状态由 prefs 记忆（键在 MainActivityConstants）。
     * 纯状态迁移放这里，界面只负责读写 prefs 与重排。
     */
    data class QuickFold(val expanded: Boolean = DEFAULT_EXPANDED) {
        fun toggled(): QuickFold = copy(expanded = !expanded)

        companion object {
            const val DEFAULT_EXPANDED: Boolean = true

            /** 没存过（null）按默认展开；存过就照存的来。 */
            fun decode(stored: Boolean?): QuickFold = QuickFold(stored ?: DEFAULT_EXPANDED)
        }
    }

    /**
     * 快捷动作当前是否高亮：隐私屏 on、按住左键 / 按住中键 latched。
     * 其余两枚（适应屏幕 / 旋转方向）只显示当前值，不靠高亮表达状态。
     */
    fun quickActionActive(
        id: String,
        privacyOn: Boolean,
        leftLatched: Boolean,
        middleLatched: Boolean,
    ): Boolean = when (id) {
        ROW_PRIVACY -> privacyOn
        ROW_LATCH_LEFT -> leftLatched
        ROW_LATCH_MIDDLE -> middleLatched
        else -> false
    }

    /** 必须一级可见的入口：点一次就到位，任何一层抽屉里出现它们都算错。 */
    val LEVEL_ONE: List<String> = listOf(KEYBOARD)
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
 * 底栏形状：第一行 [slots] 枚槽位（≤ [SessionDock.SLOT_MAX]），第二行 [quickActions] 枚快捷动作
 * （[expanded] 时展开；折叠或没有快捷动作时只有一行）。竖屏 [rows] 是行数，横屏是列数。
 */
data class DockShape(
    val slots: Int,
    val quickActions: Int = 0,
    val expanded: Boolean = false,
) {
    val rows: Int get() = if (quickActions > 0 && expanded) 2 else 1
}

/**
 * 底栏 / 抽屉 / 面板的摆放数学。
 *
 * 底栏**不再贴在固定的一条边上**（用户 2026-12-05：「1页面的菜单栏应该可以随意拖动」）：
 * 它的**尺寸**只由形状决定（[bar]：第一行槽位 × [UiPalette.SLOT_DP]，展开时两行），
 * **位置**由归一化锚点算（[FloatingToolbar.place]，与鼠标面板同一套 `ToolbarAnchor`）。
 * 所以这一层只回答两件事：底栏多大、抽屉开在哪。
 *
 * 抽屉（更多 / 详情 / 文件 / 输入区）与底栏**永远不重叠**：抽屉开在底栏所在一侧**之外**的
 * 那一半（底栏在下半屏就往上方开，在上半屏就往下方开；横屏同理左右），并且按 [footprint]
 * 一起避开折叠钮。这一条是几何上成立的，不是摆放顺序凑出来的 —— 单测按 1080×2400 与
 * 2400×1080、11 个拖动位置、展开/折叠各算一遍。
 *
 * 为什么不是「抽屉固定在屏幕底边」：底栏拖到屏幕正中时，固定的抽屉会正好压住它，用户就没法
 * 用同一枚按钮把抽屉收回去。跟着底栏开则永远不会挡住它 —— 代价是抽屉的位置会随底栏移动，
 * 但那是用户自己刚拖出来的位置，不意外。
 */
object SessionDockLayout {

    /** 底栏厚度（px）：dp 只是名义值，真实厚度按屏幕密度算。 */
    private fun dockPx(density: Float): Int = UiPalette.px(UiPalette.DOCK_DP, density)

    private fun marginPx(density: Float): Int = UiPalette.px(UiPalette.MARGIN_DP, density)

    private fun gapPx(density: Float): Int = UiPalette.px(UiPalette.SHEET_GAP_DP, density)

    fun isPortrait(stageWidth: Int, stageHeight: Int): Boolean = stageHeight >= stageWidth

    /**
     * 底栏尺寸（左上角恒为 (0,0)）：竖屏横排、横屏竖排，长度 = 槽位数 × [UiPalette.SLOT_DP]，
     * 厚度 = 行数 × [UiPalette.DOCK_DP]（展开两行、折叠回单行），两个方向都被「屏内 + 两侧边距」夹一次。
     *
     * 为什么返回的是尺寸而不是坐标：底栏现在可以拖到任意位置，坐标由锚点算
     * （见 [FloatingToolbar.place]）。把小屏夹取留在这里，是因为「放不下的那部分」是屏幕事实，
     * 与用户拖到哪儿无关 —— 调用方只拿尺寸去摆，不会各写一份夹取。
     */
    fun bar(stageWidth: Int, stageHeight: Int, density: Float, shape: DockShape): DockRect {
        val margin = marginPx(density)
        val thickness = dockPx(density)
        val slots = UiPalette.px(UiPalette.SLOT_DP, density) * shape.slots.coerceAtLeast(1)
        return if (isPortrait(stageWidth, stageHeight)) {
            val width = minOf(slots, (stageWidth - 2 * margin).coerceAtLeast(thickness))
            DockRect(0, 0, width, minOf(thickness * shape.rows, stageHeight))
        } else {
            val height = minOf(slots, (stageHeight - 2 * margin).coerceAtLeast(thickness))
            DockRect(0, 0, minOf(thickness * shape.rows, stageWidth), height)
        }
    }

    /**
     * 第一行槽位沿底栏**等分**（竖屏横排、横屏竖排），最后一枚吃掉除不尽的余数。
     *
     * 为什么是等分而不是固定 56dp：屏幕宽度有 320dp 也有 411dp，固定宽度在小屏上会把
     * 最右那几枚挤出底栏（NYCD-126 的老毛病）。等分之后每枚 = 底栏长 / 槽位数，
     * 360dp 竖屏是 48dp/枚、320dp 竖屏是 43dp/枚（小屏物理限制，见 [bar]）。
     * 展开时第一行只占底栏厚度的一半（另一行是 [quickActions]）。
     */
    fun slots(bar: DockRect, shape: DockShape): List<DockRect> {
        val count = shape.slots
        if (count <= 0) return emptyList()
        val portrait = bar.width >= bar.height
        return if (portrait) {
            val rowHeight = bar.height / shape.rows
            val step = bar.width / count
            (0 until count).map { index ->
                val left = bar.left + step * index
                val right = if (index == count - 1) bar.right else bar.left + step * (index + 1)
                DockRect(left, bar.top, right, bar.top + rowHeight)
            }
        } else {
            val colWidth = bar.width / shape.rows
            val step = bar.height / count
            (0 until count).map { index ->
                val top = bar.top + step * index
                val bottom = if (index == count - 1) bar.bottom else bar.top + step * (index + 1)
                DockRect(bar.left, top, bar.left + colWidth, bottom)
            }
        }
    }

    /**
     * 第二行快捷动作：5 枚 × 48dp **整体居中**在底栏长度里（竖屏第二行、横屏第二列），
     * 端头两侧各留出一块给 [collapse]（360dp 竖屏每侧 48dp，折叠钮 32dp 不抢格）。
     * 折叠或没有快捷动作时返回空表。
     *
     * 屏幕窄到 5 × 48dp + 两侧折叠钮放不下时（< 304dp），格子按可用宽度等比缩，
     * 始终不与折叠钮重叠；320dp 小屏仍正好是 5 × 48dp。
     */
    fun quickActions(bar: DockRect, shape: DockShape, density: Float): List<DockRect> {
        if (shape.rows < 2) return emptyList()
        val count = shape.quickActions
        val slot = UiPalette.px(UiPalette.SLOT_DP, density)
        val control = UiPalette.px(UiPalette.CONTROL_DP, density)
        return if (bar.width >= bar.height) {
            val rowHeight = bar.height / 2
            val top = bar.top + bar.height - rowHeight
            val cell = minOf(slot, ((bar.width - 2 * control).coerceAtLeast(0)) / count)
            val total = cell * count
            val start = bar.left + (bar.width - total) / 2
            (0 until count).map { index ->
                DockRect(start + index * cell, top, start + (index + 1) * cell, bar.bottom)
            }
        } else {
            val colWidth = bar.width / 2
            val left = bar.left + bar.width - colWidth
            val cell = minOf(slot, ((bar.height - 2 * control).coerceAtLeast(0)) / count)
            val total = cell * count
            val start = bar.top + (bar.height - total) / 2
            (0 until count).map { index ->
                DockRect(left, start + index * cell, bar.right, start + (index + 1) * cell)
            }
        }
    }

    /**
     * 折叠钮矩形（[UiPalette.CONTROL_DP] = 32dp，不是槽位、不占 48dp 格）：
     *  * 展开时贴在第二行端头（竖屏第二行右端、横屏第二列底端），落在第二行两侧留白里；
     *  * 收起后贴在底栏角、落在抽屉开的那一侧（与 [sheet] 选边同一判据），既不压槽位，
     *    也不会跑到屏外；抽屉按 [footprint] 避让它。
     */
    fun collapse(stageWidth: Int, stageHeight: Int, density: Float, bar: DockRect, shape: DockShape): DockRect {
        val size = UiPalette.px(UiPalette.CONTROL_DP, density)
        val portrait = isPortrait(stageWidth, stageHeight)
        if (shape.rows >= 2) {
            return if (portrait) {
                val rowHeight = bar.height / 2
                val top = bar.top + bar.height - rowHeight + ((rowHeight - size).coerceAtLeast(0)) / 2
                DockRect(bar.right - size, top, bar.right, top + size)
            } else {
                val colWidth = bar.width / 2
                val left = bar.left + bar.width - colWidth + ((colWidth - size).coerceAtLeast(0)) / 2
                DockRect(left, bar.bottom - size, left + size, bar.bottom)
            }
        }
        val margin = marginPx(density)
        val gap = gapPx(density)
        return if (portrait) {
            val above = (bar.top - gap - margin).coerceAtLeast(0)
            val below = (stageHeight - margin - (bar.bottom + gap)).coerceAtLeast(0)
            val rawTop = if (below > above) bar.bottom else bar.top - size
            val top = rawTop.coerceIn(0, (stageHeight - size).coerceAtLeast(0))
            DockRect(bar.right - size, top, bar.right, top + size)
        } else {
            val toLeft = (bar.left - gap - margin).coerceAtLeast(0)
            val toRight = (stageWidth - margin - (bar.right + gap)).coerceAtLeast(0)
            val rawLeft = if (toRight > toLeft) bar.right else bar.left - size
            val left = rawLeft.coerceIn(0, (stageWidth - size).coerceAtLeast(0))
            DockRect(left, bar.bottom - size, left + size, bar.bottom)
        }
    }

    /** 底栏（含折叠钮）的整体矩形：抽屉要避开的是它，不只是槽位条。 */
    fun footprint(bar: DockRect, collapse: DockRect): DockRect = DockRect(
        minOf(bar.left, collapse.left),
        minOf(bar.top, collapse.top),
        maxOf(bar.right, collapse.right),
        maxOf(bar.bottom, collapse.bottom),
    )

    /**
     * 抽屉 / 面板的矩形：开在底栏**空间更大的那一侧**，与底栏之间留 `gap`。
     *
     * 竖屏：底栏在下半屏 → 抽屉在它上方；底栏在上半屏 → 抽屉在它下方（否则抽屉会被顶出屏幕）。
     * 横屏同理左右。抽屉的长度方向仍然占满可用宽度/高度，因为它是「表格式的一列行」。
     *
     * [bar] 传底栏的避让矩形：展开时就是槽位条，收起时用 [footprint] 把贴在底栏角的折叠钮
     * 一起包进来 —— 抽屉既不会压住底栏，也不会压住展开/收起的那枚小钮。
     *
     * [widthDp]、[heightDp] 是内容想要的名义尺寸；实际尺寸还要被「可用区域」夹一次：
     * 一是那一侧真的有多少空间，二是「最多占画面多少」（竖屏 0.55），保证抽屉打开时画面还看得见。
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
            val above = (bar.top - gap - margin).coerceAtLeast(0)
            val below = (stageHeight - margin - (bar.bottom + gap)).coerceAtLeast(0)
            val openBelow = below > above
            val room = if (openBelow) below else above
            val cap = ((stageHeight - bar.height - gap - 2 * margin) * 0.55).toInt().coerceAtLeast(0)
            val wanted = if (heightDp <= 0) cap else UiPalette.px(heightDp, density)
            val height = minOf(wanted, cap, room)
            val rawTop = if (openBelow) bar.bottom + gap else bar.top - gap - height
            val sheetTop = rawTop.coerceIn(0, (stageHeight - height).coerceAtLeast(0))
            DockRect(left, sheetTop, right, sheetTop + height)
        } else {
            val top = margin
            val bottom = (stageHeight - margin).coerceAtLeast(top)
            val toLeft = (bar.left - gap - margin).coerceAtLeast(0)
            val toRight = (stageWidth - margin - (bar.right + gap)).coerceAtLeast(0)
            val openRight = toRight > toLeft
            val room = if (openRight) toRight else toLeft
            // widthDp = 0 表示「能用多少用多少」：横屏里就是底栏那一侧剩下来的那块。
            val cap = (stageWidth * 3 / 4).coerceAtLeast(0)
            val wanted = if (widthDp <= 0) room else UiPalette.px(widthDp, density)
            val width = minOf(wanted, cap, room)
            val rawLeft = if (openRight) bar.right + gap else bar.left - gap - width
            val sheetLeft = rawLeft.coerceIn(0, (stageWidth - width).coerceAtLeast(0))
            DockRect(sheetLeft, top, sheetLeft + width, bottom)
        }
    }
}

/**
 * 「更多」抽屉紧凑按钮网格的纯几何（零 `android.*`）：按可用宽度每行 2–3 枚、行内等宽铺满、
 * 行枚数均分。界面在 [com.nycdesk.app.CompactGridLayout] 里量测与摆放，单测在
 * [SessionDockLayoutTest] 与 [com.nycdesk.app.view.MoreSheetCompactLayoutTest]。
 */
object CompactDockGrid {

    /**
     * 紧凑按钮的最小宽度（dp）：窄于它就换行。360dp 竖屏正文可用 320dp → 3 枚（约 104dp/枚）；
     * 320dp 小屏正文可用 280dp → 2 枚（约 138dp/枚），两种都在 48dp 触摸下限之上。
     */
    const val MIN_WIDTH_DP: Int = 96

    /** 紧凑按钮每行最多几枚：再宽也不摊成一行五枚（文字会被拉得太散、视线要横跨整屏）。 */
    const val MAX_COLUMNS: Int = 3

    /** 紧凑按钮之间的缝（与 4dp 网格同值）。 */
    const val GAP_DP: Int = UiPalette.GRID_DP

    /** 「更多」抽屉正文左右内边距（dp）：紧凑网格的可用宽度 = 抽屉宽 − 2 × 此值。 */
    const val SHEET_BODY_PADDING_DP: Int = 12

    /**
     * 给定可用内容宽度（px）算一行最多放几枚紧凑按钮：夹在 2–3 枚。
     *
     * 为什么下限是 2 而不是 1：一行一枚就退回改前的整宽行，紧凑化失去意义；宽度不够时
     * 宁可每枚窄一点（320dp 小屏 2 枚仍有 138dp/枚）。[availableWidthPx] ≤ 0（尚未量到宽度）
     * 时取上限 3，让第一次量测后由真实宽度决定。
     */
    fun columns(availableWidthPx: Int, density: Float): Int {
        if (availableWidthPx <= 0) return MAX_COLUMNS
        val minPx = UiPalette.px(MIN_WIDTH_DP, density)
        val gap = UiPalette.px(GAP_DP, density)
        return ((availableWidthPx + gap) / (minPx + gap)).coerceIn(2, MAX_COLUMNS)
    }

    /**
     * 一行紧凑按钮的等分宽度（px）：同一行内等宽铺满可用宽度。
     *
     * 为什么同一行铺满而不是固定列宽：远端组 4 行按 2+2 排时每枚能有 158dp（360dp 竖屏），
     * 「隐私屏时静音被控端」这类长标签才不必挤成两行；显示 / 输入组的第二行 2 枚也会跟着
     * 变宽，不留右边一块空洞。
     */
    fun cellWidth(availableWidthPx: Int, rowCount: Int, density: Float): Int {
        val count = rowCount.coerceAtLeast(1)
        val gap = UiPalette.px(GAP_DP, density)
        return ((availableWidthPx - gap * (count - 1)).coerceAtLeast(0)) / count
    }

    /**
     * 把 [count] 枚紧凑按钮均分成视觉行（每行不超过 [columns] 枚）。
     *
     * 均分而不是简单 `chunked(columns)`：5 枚 3 列是 3+2、4 枚 3 列是 2+2，而不是 3+1
     * （最后一行只剩一枚会显得像漏了一项）。5 枚 2 列时只能 2+2+1，这是 2 列宽度的物理限制。
     */
    fun rowSizes(count: Int, columns: Int): List<Int> {
        if (count <= 0) return emptyList()
        val cols = columns.coerceAtLeast(1)
        val rowCount = (count + cols - 1) / cols
        val base = count / rowCount
        val extra = count % rowCount
        return (0 until rowCount).map { index -> base + if (index < extra) 1 else 0 }
    }
}
