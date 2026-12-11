package com.nycdesk.app.view

/**
 * 全端统一的视觉语言：一套颜色、一套圆角、一个 4dp 网格、一个触摸目标下限、一种缓动。
 * 纯 Kotlin，零 `android.*` 依赖。
 *
 * 为什么要有这一块：改前每一块浮窗（工具条 / 控制面板 / 信息面板 / 文件面板 / 输入条）各自
 * `Color.parseColor("#F0161B22")`、各自 `setPadding(dp(8), dp(4), dp(8), 0)`、各自定圆角，
 * 于是同一个 App 里出现了五种底色深浅、四种内边距、三种圆角。用户的原话是「重建归类、布局」，
 * 而**归类之前先得有一套共同的量尺** —— 否则"统一"只能靠下一次再调一遍颜色。
 *
 * 判据（单测 [UiPaletteTest]）：凡是承载文字的色对对两种极端背景（白色远端画面 / 纯黑区域）
 * 都要 ≥ 4.5:1（WCAG 2.1 1.4.3）。面板是**半透明**的，只算一种背景，另一种上就会糊 ——
 * 这正是用户上一版抱怨「太暗、分不清」的成因，[MousePanelPalette] 已经吃过一次这个亏。
 * 对比度数学复用它（同一个包、同一份实现），不另抄一份。
 */
object UiPalette {

    // ---------------- 底与面 ----------------

    /** 面板 / 底栏底色：94% 不透明 —— 远端画面透得出来，字还读得清。 */
    const val SURFACE_ARGB: Int = 0xF0161B22.toInt()

    /** 输入框 / 凹槽底：比面板再深一档，靠明度差区分「能打字的地方」与「只是显示的地方」。 */
    const val SINK_ARGB: Int = 0xFF0D1117.toInt()

    /** 槽位 / 按钮常态底（12% 白，压在任意画面上都是一块浅淡的砖）。 */
    const val TILE_ARGB: Int = 0x1FFFFFFF

    /** 按下 / 选中态：亮到一眼看得出手指落在哪。 */
    const val TILE_PRESSED_ARGB: Int = 0x40FFFFFF

    /** 1dp 细边框：给半透明面板一条明确的边，否则压在浅色画面上会「化开」。 */
    const val STROKE_ARGB: Int = 0x33FFFFFF

    // ---------------- 字与状态色 ----------------

    /** 主前景（沿用既有 #E6EDF3）。 */
    const val INK_ARGB: Int = 0xFFE6EDF3.toInt()

    /** 次要前景（状态值、分组标题、说明）。**没有第三档更暗的字**：再暗一档就过不了 4.5:1。 */
    const val INK_MUTED_ARGB: Int = 0xFF8B949E.toInt()

    /** 强调色：选中、可点、当前生效。 */
    const val ACCENT_ARGB: Int = 0xFF58A6FF.toInt()

    /** 压在强调色**填充**上的字（强调色太亮，浅字压上去只有 2.1:1）。 */
    const val ON_ACCENT_INK_ARGB: Int = 0xFF0D1117.toInt()

    /** 危险填充（断开这类不可逆动作）。 */
    const val DANGER_ARGB: Int = 0xFFF85149.toInt()

    /** 危险**文字/图标**：#F85149 压在 94% 面板上只有 4.47:1，差一点点就不过，所以另取一档更亮的。 */
    const val DANGER_INK_ARGB: Int = 0xFFFF7B72.toInt()

    // ---------------- 圆角 / 网格 / 尺寸 ----------------

    /** 面板与抽屉的圆角（12dp 量级，与改前工具条的 12dp 对齐）。 */
    const val RADIUS_DP: Int = 12

    /** 按钮 / 槽位内部的小圆角。 */
    const val RADIUS_TILE_DP: Int = 8

    /** 细边框宽度：再细（0.5dp）在 2.75 密度上会被抗锯齿糊成一条淡影。 */
    const val STROKE_DP: Int = 1

    /** 一切间距都是它的整数倍（4dp 网格）。 */
    const val GRID_DP: Int = 4

    /** 触摸目标下限（Material 与 WCAG 2.5.8 都取 48）。 */
    const val TOUCH_DP: Int = 48

    /**
     * 小控件档（COL-265，在 4dp 网格上）：密集键位条用它，**不要**用 [TOUCH_DP]。
     *
     * 键盘面板一排放 8 颗键，行高若取 48dp，三行按键加输入框就吃掉 360dp×640dp 竖屏的一半
     * 以上 —— 用户的原话是「把画面顶没」。按得准不准由**列宽**（≈37.5dp）与 4dp 缝决定，
     * 行高只决定手指有没有按错行。
     */
    const val CONTROL_DP: Int = 32

    /**
     * 底栏单个槽位与条目按钮的边长：**恰好**等于触摸下限。
     *
     * 2026-12-05（NYCD-156）从 56 缩到 48：用户要求「整体按钮缩小一档」，而 48dp 是
     * Material 与 WCAG 2.5.8 的触摸下限，再小就只能靠加大命中区去凑（那会互相压住）。
     * 48 也是 7 枚能同时站在 360dp 竖屏上的唯一取值：7×48 + 2×8 边距 = 352dp ≤ 360dp。
     */
    const val SLOT_DP: Int = 48

    /** 底栏厚度（竖屏是高度、横屏是宽度）：与一个槽位同边，工具条才是个正方的条。 */
    const val DOCK_DP: Int = 48

    /** 底栏与抽屉之间的缝：贴着画会分不清「抽屉从哪里开始」。 */
    const val SHEET_GAP_DP: Int = 8

    /** 底栏与画面边缘的留白。 */
    const val MARGIN_DP: Int = 8

    // ---------------- 动效 ----------------

    /** 抽屉进出时长（ms）。上下限都在单测里钉住：低于 120 看不见，高于 280 显得迟钝。 */
    const val ANIM_MS: Long = 200L

    /** 缓动：ease-out cubic —— 起步快、收尾稳，**不过冲**（用户明说不要弹跳）。 */
    fun easeOutCubic(t: Float): Float {
        val clamped = t.coerceIn(0f, 1f)
        val u = 1f - clamped
        return 1f - u * u * u
    }

    /** dp → px，四舍五入（与 MainActivity.dp 同一口径）。 */
    fun px(dp: Int, density: Float): Int = (dp * density + 0.5f).toInt()
}
