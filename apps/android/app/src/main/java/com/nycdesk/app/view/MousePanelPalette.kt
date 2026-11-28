package com.nycdesk.app.view

/**
 * 浮动鼠标面板的**配色**与它必须满足的对比度判据。纯 Kotlin，无 Android 依赖。
 *
 * 为什么把颜色从视图里搬出来单独钉住：用户上一版的原话是「太暗、对比不明显，分不清按键的边界
 * 和位置」。这类反馈用「看起来亮一点了」来收尾是收不住的 —— 面板是**半透明**浮在远端画面上，
 * 同一块底色压在白色远端与压在全黑区域上是两个颜色，对比度会差一倍。所以这里把每种颜色的
 * 组合与**两种极端背景**都算一遍，判据写进单测（[com.nycdesk.app.view.MousePanelPaletteTest]），
 * 报告里报的也是这些算出来的数。
 *
 * 判据（WCAG 2.1 1.4.3 / 1.4.11）：文字 ≥ 4.5:1，元件边界 ≥ 3:1。
 *
 * 哪些块是实色、哪些是半透明，是算出来的、不是拍出来的：
 *   * 两瓣与中缝**必须是实色**：88% 的 #2F353D 压在白底上会被提亮成 (72,77,84)，
 *     1.5dp 的 #7A8290 分隔线对它只剩 2.20:1（实色时 3.19:1）；
 *   * 机身（轮廓里除两瓣与中缝之外的带子）保持 88% 不透明：远端画面透得出来，
 *     而它上面不写字，所以 4.5:1 那条判据不落到它身上。
 *
 * 锁存态的蓝色 [LATCH_ARGB] 铺满时，标签颜色要**跟着翻转**成 [LATCH_INK_ARGB]：
 * #F0F3F6 压在这个蓝上只有 2.99:1（未达 4.5），深墨压上去是 5.55:1。
 * 「锁存蓝 vs 中性灰 ≥ 3:1」与「浅字 vs 锁存蓝 ≥ 4.5:1」在这档亮度上不可兼得 ——
 * 选了前者（状态一眼可辨），用换字色把后者补回来。
 */
object MousePanelPalette {
    // ---------------- 实色（承载边界判据的块） ----------------

    /** 左右两瓣的填充：比底色亮一档的中性灰，实色。 */
    const val LOBE_ARGB: Int = 0xFF2F353D.toInt()

    /** 中缝滚轮槽的底板：与底色同一个颜色，实色（见类注释里 2.65 → 3.87 那组数）。 */
    const val CHANNEL_ARGB: Int = 0xFF23272E.toInt()

    // ---------------- 机身（半透明） ----------------

    /** 机身底色 #23272E、88% 不透明。 */
    const val BODY_ARGB: Int = 0xE023272E.toInt()

    /** 机身不透明度，与 [BODY_ARGB] 的 alpha 是同一个数（单测钉住两者一致）。 */
    const val BODY_ALPHA: Float = 0.88f

    // ---------------- 线与字 ----------------

    /** 瓣与瓣之间、中缝与按键之间的分隔线。 */
    const val SEPARATOR_ARGB: Int = 0xFF7A8290.toInt()

    /** 分隔线宽度（dp）。太细（1dp 以下）在 2.75 密度上会被抗锯齿糊成一条淡影。 */
    const val SEPARATOR_DP: Float = 1.5f

    /** 标签、箭头图标的颜色。 */
    const val LABEL_ARGB: Int = 0xFFF0F3F6.toInt()

    /** 锁存 / 按下时铺满该块的状态色。 */
    const val LATCH_ARGB: Int = 0xFF3D8BFD.toInt()

    /** 锁存态上的文字：深墨，见类注释里「换字色」那一段。 */
    const val LATCH_INK_ARGB: Int = 0xFF10141A.toInt()

    /** 锁存块的描边：比状态色亮，用来把「亮着的这半边」从相邻的中性灰里再拎出来。 */
    const val LATCH_EDGE_ARGB: Int = 0xFF7DC4FF.toInt()

    /** 外圈描边沿用原来那条 1dp 30% 黑（用户口径：外圈不动）。 */
    const val OUTER_STROKE_ARGB: Int = FloatingToolbar.STROKE_COLOR_ARGB

    // ---------------- 节奏与间距 ----------------

    /** 滚轮槽里图标与中键之间必须留出的辨认间隔（dp）：贴在一起就成了一根长条。 */
    const val ICON_GAP_DP: Int = 2

    // ---------------- 判据 ----------------

    /** 文字判据（WCAG 1.4.3 AA）。 */
    const val TEXT_MIN_RATIO: Double = 4.5

    /** 元件边界判据（WCAG 1.4.11）。 */
    const val BOUNDARY_MIN_RATIO: Double = 3.0

    /**
     * 两种极端背景：远端白底与纯黑区域。
     *
     * 半透明块的实际颜色是「自身色 × alpha + 背景 × (1-alpha)」—— 只算一种背景，
     * 另一种上就可能糊掉，而那正是用户抱怨的现象。
     */
    val BACKDROPS: List<Int> = listOf(0xFFFFFFFF.toInt(), 0xFF000000.toInt())

    fun alphaOf(argb: Int): Int = (argb ushr 24) and 0xFF

    fun redOf(argb: Int): Int = (argb shr 16) and 0xFF

    fun greenOf(argb: Int): Int = (argb shr 8) and 0xFF

    fun blueOf(argb: Int): Int = argb and 0xFF

    /** 半透明前景压在 [backdrop]（不透明）上之后的实际颜色。 */
    fun compositedOver(argb: Int, backdrop: Int): Int {
        val alpha = alphaOf(argb)
        if (alpha == 0xFF) return argb
        fun mix(fg: Int, bg: Int): Int = (fg * alpha + bg * (0xFF - alpha) + 0x7F) / 0xFF
        return (0xFF shl 24) or
            (mix(redOf(argb), redOf(backdrop)) shl 16) or
            (mix(greenOf(argb), greenOf(backdrop)) shl 8) or
            mix(blueOf(argb), blueOf(backdrop))
    }

    /** WCAG 相对亮度（sRGB，先解伽马）。 */
    fun relativeLuminance(argb: Int): Double {
        fun channel(value: Int): Double {
            val c = value / 255.0
            return if (c <= 0.04045) c / 12.92 else Math.pow((c + 0.055) / 1.055, 2.4)
        }
        return 0.2126 * channel(redOf(argb)) +
            0.7152 * channel(greenOf(argb)) +
            0.0722 * channel(blueOf(argb))
    }

    /** 两个不透明颜色的对比度（1.0–21.0）。 */
    fun contrastRatio(a: Int, b: Int): Double {
        val la = relativeLuminance(a)
        val lb = relativeLuminance(b)
        val hi = maxOf(la, lb)
        val lo = minOf(la, lb)
        return (hi + 0.05) / (lo + 0.05)
    }

    /** [color] 压在 [backdrop] 上之后，与 [foreground]（不透明）的对比度。 */
    fun contrastOn(foreground: Int, color: Int, backdrop: Int): Double =
        contrastRatio(foreground, compositedOver(color, backdrop))
}
