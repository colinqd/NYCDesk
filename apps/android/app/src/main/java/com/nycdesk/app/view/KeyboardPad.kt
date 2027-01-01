package com.nycdesk.app.view

import com.nycdesk.app.input.ScanCodes

/**
 * 键盘面板的键位表与几何：纯 Kotlin，零 `android.*` 依赖。
 *
 * 表与渲染只许有一份：改前 `SPECIAL_KEYS` 与 `index % 5` 的排布是两处，于是「表里加了键、
 * 屏上没有」只能靠肉眼发现。这里顺序、跨列数、读屏文案、扫描码收成一张表，行由 [rows]
 * 推出来，渲染只遍历 [SPECIAL_ROWS]，单测再数一遍屏上的按钮。
 *
 * 8 列是 360dp 竖屏的实测折中：面板 344dp、每格约 37.5dp，`Home`/`PgUp` 排得下。高度取
 * [UiPalette.CONTROL_DP] 而不是 TOUCH_DP —— 8 列 × 48dp 会把画面顶掉一大半，见
 * [KeyboardPanelRenderTest] 量出来的数字。
 */
object KeyboardPad {

    /** 键位网格的列数。改它会同时改每行的键数与标签可用宽度。 */
    const val COLUMNS = 8

    /** 键位之间的缝（4dp 网格）。 */
    const val GAP_DP = 4

    /** 键区左右内边距。 */
    const val PAD_DP = 8

    /** 键位标签字号。系统大字号（fontScale）会把它放大，布局跟着测，放不下就按比例缩。 */
    const val LABEL_SP = 11f

    /** 标签缩小的下限：1.5 倍字号下 4 个字母在 37.5dp 里放不下，缩到 9.5sp 刚好；再小就读不动了。 */
    const val MIN_LABEL_SP = 8f

    /** 键位标签的左右内边距：1dp。多一分都会让 4 个字母在大字号下放不下。 */
    const val LABEL_PAD_DP = 1

    /** 面板宽度的上限：再宽就回到「又大又稀」，而且拖不动（横屏大屏上才用得到）。 */
    const val WIDTH_DP = 360

    /**
     * 面板整体高度上限（占**当下**可视区的比例）。
     *
     * 与 `SessionDockLayout.sheet` 的 55% 同值：用户的判据是同一句「键盘不许把画面顶没」。
     * 比例按「键盘上方可见区」（stage 高度扣掉系统 IME 浮层覆盖）算，不是整块 stage/屏幕：
     * 沉浸式下 IME 浮在 stage 上时可见区变小，系统压矮 stage 时覆盖为 0，两种行为一致。
     */
    const val MAX_HEIGHT_FRACTION = 0.55f

    /** 输入框最少一行、最多三行的行数。再多就把画面挤没了（滚动由面板整体负责）。 */
    const val FIELD_MIN_LINES = 1
    const val FIELD_MAX_LINES = 3

    /** 「发送」按钮的高度：比按键高一档（它是面板上唯一的主动作），仍在 4dp 网格上。 */
    const val SEND_DP = 36

    /** 拖动条的高度：够手指按住，又不占掉一行按键的位置。 */
    const val HANDLE_DP = 20

    /** 面板固定 chrome：拖动条 20 + 标题行 32 + 底内边距 8 = 60dp。高度低于它时滚动区被压成 0。 */
    const val CHROME_DP = HANDLE_DP + UiPalette.CONTROL_DP + PAD_DP

    /** 极矮可见区的兜底：chrome + 一行键位（含行上缝），滚动区至少完整露出一行。 */
    const val MIN_PANEL_DP = CHROME_DP + UiPalette.CONTROL_DP + GAP_DP

    /** 分页开关缩字下限：窄屏 + 2.0 倍字号下「功能键 F1–F12 ▾」缩到 7sp 仍放得下。 */
    const val MIN_TOGGLE_SP = 7f

    /** 空白格：只占位、不发键。十字方向簇靠它把 ↑ 顶到上一行的最后一格。 */
    const val ID_BLANK = "blank"

    /**
     * 一颗键：屏上的 [label] + 读屏用的 [description]（两者分开，符号键 ⌫/↑ 才不会对读屏用户消失）。
     *
     * [span] 是跨几列，[toggle] 标记粘滞修饰键（按一下锁存、再按一下释放，本身不发包）。
     */
    data class Key(
        val id: String,
        val label: String,
        val description: String,
        val scanCode: Int = 0,
        val toggle: Boolean = false,
        val span: Int = 1,
        /**
         * 这一键要按 Shift 才产出标签上的字符（`!` `(` `{` 这类）。
         *
         * 为什么由键自己带着而不是当场查表：同一颗扫描码在不同布局上是两个字符（`1` 与 `!`），
         * 面板画的是什么就必须发什么 —— 两处各查一次必然走样，而走样表现为「按 ! 出来 1」，
         * 那种错肉眼很难发现。
         */
        val needsShift: Boolean = false,
    ) {
        val blank: Boolean get() = id == ID_BLANK
    }

    private fun key(id: String, label: String, description: String, span: Int = 1): Key =
        Key(id, label, description, span = span)

    /**
     * 首页键位（顺序即屏上顺序，按 [COLUMNS] 累加成行）：
     *
     * ```
     * Ctrl  Alt  Esc  Tab  Win  Del  ⌫⌫
     * Home  End  PgUp PgDn Ins  ·  ↑  ·
     * ⏎     ⇧  Space Space Space  ←  ↓  →
     * ```
     *
     * `·` 是留白格：十字簇占最后三列，↑ 落在倒 T 的正中（正对 ↓），每行键数 7 / 6 / 6。
     */
    val SPECIAL_KEYS: List<Key> = listOf(
        Key("ctrl", "Ctrl", "Ctrl 粘滞锁存（按一下按住，再按一下松开）", ScanCodes.LEFT_CTRL, toggle = true),
        Key("alt", "Alt", "Alt 粘滞锁存（按一下按住，再按一下松开）", ScanCodes.LEFT_ALT, toggle = true),
        Key("esc", "Esc", "Esc 键", ScanCodes.ESCAPE),
        Key("tab", "Tab", "Tab 键", ScanCodes.TAB),
        // Win 也必须能锁存：Win+R / Win+E / Win+D 是组合键，单点一下 Win 只会弹出开始菜单。
        Key("win", "Win", "Win 粘滞锁存（按一下按住，再按一下松开）", ScanCodes.LEFT_WIN, toggle = true),
        Key("del", "Del", "Delete 键：删掉光标后的字符", ScanCodes.DELETE),
        Key("backspace", "⌫", "Backspace 退格键", ScanCodes.BACKSPACE, span = 2),
        Key("home", "Home", "Home 键：行首／文档开头", ScanCodes.HOME),
        Key("end", "End", "End 键：行尾／文档结尾", ScanCodes.END),
        Key("pgup", "PgUp", "PageUp 键：上一页", ScanCodes.PAGE_UP),
        Key("pgdn", "PgDn", "PageDown 键：下一页", ScanCodes.PAGE_DOWN),
        Key("ins", "Ins", "Insert 键：插入／改写切换", ScanCodes.INSERT),
        key(ID_BLANK, "", ""),
        Key("up", "↑", "方向上", ScanCodes.ARROW_UP),
        key(ID_BLANK, "", ""),
        Key("enter", "⏎", "回车键 Enter", ScanCodes.ENTER),
        // Shift 用 ⇧ 而不是字母：5 个字母在 37.5dp 的格子里，大字号下无论怎么缩都放不下。
        Key("shift", "⇧", "Shift 粘滞锁存（按一下按住，再按一下松开）", ScanCodes.LEFT_SHIFT, toggle = true),
        Key("space", "Space", "空格键", ScanCodes.SPACE, span = 3),
        Key("left", "←", "方向左", ScanCodes.ARROW_LEFT),
        Key("down", "↓", "方向下", ScanCodes.ARROW_DOWN),
        Key("right", "→", "方向右", ScanCodes.ARROW_RIGHT),
    )

    /**
     * 字母数字页的列数：10。
     *
     * 与首页的 8 列**不同**是刻意的：首页放的是 Ctrl / Home / PgUp 这类宽标签，8 列才塞得下；
     * 字母页全是单字符，10 列才是 QWERTY 的常规手感，也正好放下 0-9 与 q-p。
     */
    const val TEXT_COLUMNS = 10

    /**
     * 字母数字页（COL-278）。
     *
     * 用户 2026-12-11 原话：「远控画面中键盘输入的按键数量不够，我没法发送组合键，给我更好的
     * 优化方案或者全键盘」。改前面板只有修饰键与导航键，**一个字母都没有** —— 所以 Ctrl+C
     * 这类组合根本发不出来。那不是键少，是缺一整块字母数字区。
     *
     * 排布（10 列 × 5 行，与真键盘同序）：
     * ```
     * 1 2 3 4 5 6 7 8 9 0
     * q w e r t y u i o p
     * a s d f g h j k l ;
     * ⇧ z x c v b n m , .
     * - = [ ] / ' \ ⌫ ⏎ Space
     * ```
     * ⇧ 在第四行首（与真键盘同位置），粘滞锁存与首页那颗**是同一个键**（同 id、同扫描码），
     * 所以从哪一页锁存都一样。
     */
    val TEXT_KEYS: List<Key> = buildList {
        for (ch in "1234567890") add(charKey(ch))
        for (ch in "qwertyuiop") add(charKey(ch))
        for (ch in "asdfghjkl;") add(charKey(ch))
        add(Key("shift", "⇧", "Shift 粘滞锁存（按一下按住，再按一下松开）", ScanCodes.LEFT_SHIFT, toggle = true))
        for (ch in "zxcvbnm") add(charKey(ch))
        add(charKey(','))
        add(charKey('.'))
        for (ch in "-=[]/'") add(charKey(ch))
        add(charKey('\\'))
        add(Key("backspace", "⌫", "Backspace 退格键", ScanCodes.BACKSPACE))
        add(Key("enter", "⏎", "回车键 Enter", ScanCodes.ENTER))
        add(Key("space", "Space", "空格键", ScanCodes.SPACE))
    }

    /** 字母数字页的行（[TEXT_COLUMNS] 列）。渲染只许遍历它。 */
    val TEXT_ROWS: List<List<Key>> = rows(TEXT_KEYS, TEXT_COLUMNS)

    /**
     * 一个字符键：扫描码与「要不要 Shift」都取自 [ScanCodes] 那张**唯一**的表。
     * 这里不另写一份映射 —— 两份映射漂移的表现是「按 ! 出来 1」，肉眼很难发现。
     */
    private fun charKey(ch: Char): Key {
        val entry = requireNotNull(ScanCodes.forChar(ch)) { "字符 $ch 没有扫描码，不该放进按键页" }
        return Key(
            id = "ch_$ch",
            label = ch.toString(),
            description = "字符 $ch",
            scanCode = entry.first,
            needsShift = entry.second,
        )
    }

    /** 功能键 F1–F12：收在折叠区（12 个键会长出两整行，频次却远低于方向键与退格）。 */
    val FUNCTION_KEYS: List<Key> = (1..12).map { number ->
        Key("f$number", "F$number", "F$number 功能键", ScanCodes.function(number))
    }

    /** 功能键区一行几颗：12 个 F 键按 8 列会剩 4 颗残行（每颗被撑成两倍宽），按 6 列正好两整行。 */
    const val FUNCTION_COLUMNS = 6

    /** 首页的行（按 [COLUMNS] 与跨列数累加），渲染只许遍历它。 */
    val SPECIAL_ROWS: List<List<Key>> = rows(SPECIAL_KEYS)

    /** 功能键的行（[FUNCTION_COLUMNS] 列）。 */
    val FUNCTION_ROWS: List<List<Key>> = rows(FUNCTION_KEYS, FUNCTION_COLUMNS)

    /** 真正会被按下、会发包的键（空白格不算）。 */
    val ACTION_KEYS: List<Key> = SPECIAL_KEYS.filterNot { it.blank }

    /** 按跨列数切行；一行跨过 [columns] 或最后一行不满，说明 span 写错了，直接抛（不许悄悄排出界）。 */
    fun rows(keys: List<Key>, columns: Int = COLUMNS): List<List<Key>> {
        val result = ArrayList<List<Key>>()
        var row = ArrayList<Key>(columns)
        var used = 0
        for (key in keys) {
            require(key.span in 1..columns) { "键 ${key.id} 的跨列数 ${key.span} 越界（1..$columns）" }
            if (used + key.span > columns) {
                result.add(row)
                row = ArrayList(columns)
                used = 0
            }
            row.add(key)
            used += key.span
        }
        if (used > 0) {
            require(used == columns) { "最后一行只排了 $used/$columns 格：表的 span 加起来不是整行" }
            result.add(row)
        }
        return result
    }

    /**
     * 一格（span = 1）的宽度：缝按**这一行的视图数**算（空白格也算一个视图）。
     *
     * 按 `COLUMNS − 1` 道缝算会在有空白格的行走偏（实测 76 vs 75px），而「量出来的宽度与
     * 算出来的不等」正是布局测试要抓的东西。
     */
    fun cellWidthDp(availableDp: Float, cellsInRow: Int, columns: Int = COLUMNS, gapDp: Int = GAP_DP): Float =
        (availableDp - gapDp * (cellsInRow - 1).coerceAtLeast(0)) / columns

    /**
     * 一颗键的宽度 = `cell × span`（**不加**内部那道缝：渲染用 weight，缝只出现在相邻视图之间）。
     *
     * [cellsInRow] 是这一行的视图数（键 + 空白格）。
     */
    fun keyWidthDp(
        availableDp: Float,
        span: Int,
        cellsInRow: Int,
        columns: Int = COLUMNS,
        gapDp: Int = GAP_DP,
    ): Float = cellWidthDp(availableDp, cellsInRow, columns, gapDp) * span

    /** 面板高度上限：内容高度与「可视区 × [MAX_HEIGHT_FRACTION]」取小（余下内容由滚动区吃下）。 */
    fun cappedHeight(contentPx: Int, areaHeightPx: Int): Int {
        val cap = (areaHeightPx * MAX_HEIGHT_FRACTION).toInt()
        return minOf(contentPx, cap.coerceAtLeast(0))
    }

    /**
     * 面板最终高度：内容高度与「可见区 × [MAX_HEIGHT_FRACTION]」取小。
     *
     * 可见区极矮（横屏/分屏 + 高输入法）时 55% 会低于固定 chrome（[CHROME_DP]），滚动区被
     * 压成 0px、面板只剩标题栏 —— 兜底为 [MIN_PANEL_DP]（chrome + 一行键位），上限仍不超过
     * 可见区本身。
     */
    fun panelHeightPx(contentPx: Int, visibleHeightPx: Int, density: Float): Int {
        val capped = cappedHeight(contentPx, visibleHeightPx)
        val floor = minOf(
            visibleHeightPx.coerceAtLeast(0),
            UiPalette.px(MIN_PANEL_DP, density),
        )
        return minOf(contentPx, maxOf(capped, floor))
    }

    /** 键区高度：每行 [UiPalette.CONTROL_DP]，行间 [GAP_DP] 缝。 */
    fun keyAreaHeightDp(rowCount: Int): Int =
        if (rowCount <= 0) 0 else rowCount * UiPalette.CONTROL_DP + (rowCount - 1) * GAP_DP
}
