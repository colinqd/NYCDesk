package com.nycdesk.app.input

import com.nycdesk.app.view.LetterboxFit


/**
 * 单指位移 → 远端输入帧的换算（纯 Kotlin，零 `android.*` 依赖）。
 *
 * 为什么要有这一层：手势判定（[TouchGestureTracker]）只认「手指走了多少本端像素」，
 * 而真正要发出去的东西有两种互斥的语义——
 *
 *   - **绝对**（[Mode.Absolute]）：指尖在画面上的位置就是远端光标的位置。画面与输入面
 *     合成一块之后这是默认语义，用户的原话是「手指落在画面上就是我手指的位置」。
 *   - **相对**（[Mode.Incremental]）：位移乘增益换成远端物理像素，远端光标位置由远端维护。
 *     手机屏只有几英寸却要看管 1920/4K 宽的桌面时，只有相对位移能点中小目标。
 *
 * 两种语义的**单位与坐标系完全不同**（一个是要落到的点，一个是要走的距离），
 * 混着用就会得到「光标不跟手、越点越偏」这类只能靠手感发现、却查不到根因的 bug。
 * 所以换算只在这里做，调用方拿到的永远是已经标注了单位的类型。
 */
class PointerMotionPlanner {
    /** 输入语义。见类注释。 */
    enum class Mode { Absolute, Incremental }

    /**
     * 当前语义。
     *
     * 默认绝对：输入面已经与画面合成一块，手指按在哪就该指到哪——这是用户对「一块屏」的
     * 直觉；相对语义退化成需要显式开启的精细档。
     */
    var mode: Mode = Mode.Absolute

    /** 相对模式的灵敏度：手指每走 1 本端像素，远端光标走多少物理像素。 */
    var gain: Double = DEFAULT_GAIN

    /**
     * 误差扩散的两个余量（像素，坐标系同远端物理像素）。
     *
     * 慢速移动每帧只有亚像素位移，逐帧取整会把它们全部舍成 0，天平上就是「手指在动、
     * 光标不动」。余量留在这里由下一帧一起结算，累计位移才等于真实位移。
     */
    private var remainderX = 0.0
    private var remainderY = 0.0

    /** 上一次真正发出的绝对落点；用来吞掉同一归一化格内的重复帧。 */
    private var lastX = -1
    private var lastY = -1

    /**
     * 清零换算状态（余量与去重基准）。
     *
     * 手势结束、切换语义、画面几何变化时都要调：余量属于「上一段手势」，留着会让下一段
     * 起步多/少一个像素；去重基准不清则「手指回到同一落点」会被误判成没动。
     */
    fun reset() {
        remainderX = 0.0
        remainderY = 0.0
        lastX = -1
        lastY = -1
    }

    /**
     * 绝对语义：指尖位置（本端像素）→ 归一化落点（0..10000）。
     *
     * [fit] 必须是**画面内容矩形**（`LetterboxFit`），不是控件全幅：黑边存在时两者差一段
     * 黑边宽度，按控件归一化会让离中心越远偏得越多。黑边里的点由 [LetterboxFit.normalize]
     * 夹到边缘（用户点黑边通常是想点画面最边上那个东西）。
     *
     * 返回 null = 这一帧与上一次发出的落点相同。同一个归一化格内的抖动在远端不可见，
     * 发出去只白占带宽与 seq。
     */
    fun absolutePosition(fit: LetterboxFit, xPx: Float, yPx: Float): NormalizedPoint? {
        if (fit.isEmpty) return null
        val (nx, ny) = fit.normalize(xPx.toDouble(), yPx.toDouble())
        if (nx == lastX && ny == lastY) return null
        lastX = nx
        lastY = ny
        return NormalizedPoint(nx, ny)
    }

    /**
     * 相对语义：本帧指尖位移（本端像素）→ 远端物理像素增量。
     *
     * 两个分量都是 0 表示「这一帧不够一个像素」，余量已留在内部，下一帧继续结算。
     */
    fun relativeStep(dxPx: Float, dyPx: Float): NormalizedDelta {
        val g = if (gain.isFinite() && gain > 0.0) gain else DEFAULT_GAIN
        val targetX = dxPx.toDouble() * g + remainderX
        val targetY = dyPx.toDouble() * g + remainderY
        // 取整用**向零截断**而不是四舍五入：四舍五入配误差扩散会在 0.5 附近自激振荡
        // （0.5→1 留 -0.5，下一帧 0.5→1 又留 -0.5，恒发 1px，整体速度翻倍）。
        // 截断 + 余量才是「不足一像素就攒着」，20 帧 × 0.5px 恰好 10px。
        val outX = truncateTowardZero(targetX)
        val outY = truncateTowardZero(targetY)
        remainderX = clampRemainder(targetX - outX)
        remainderY = clampRemainder(targetY - outY)
        return NormalizedDelta(outX, outY)
    }

    companion object {
        /** 无远端尺寸时的手感兜底值（1080p 手机上约等于「手指走一屏、光标走半屏」）。 */
        const val DEFAULT_GAIN: Double = 1.5

        /** 相对位移意图：手指扫过整幅可见画面 ≈ 光标走过远端桌面宽度的这一比例。 */
        const val TOUCHPAD_SCREEN_RATIO: Double = 0.5

        /** 增益下限：再低就「推不动」，手要拖出屏幕才到屏幕边。 */
        const val MIN_GAIN: Double = 0.25

        /** 增益上限：再高就「太飘」，1px 手抖光标跳十几个像素，点不中。 */
        const val MAX_GAIN: Double = 8.0

        /**
         * 触摸板增益：本端 1px 手指位移 → 远端桌面物理像素。
         *
         * [desktopWidthPx] 是**远端桌面物理宽度**，不是编码帧宽：宿主自适应降分辨率/裁剪时
         * 帧像素会变，而相对位移注入的是桌面像素。拿帧宽算会让灵敏度随宿主缩放漂移
         * （1920 帧 0.79、1216 帧掉到 0.50）。[visibleDesktopWidthPx] 是整块桌面当前显示在
         * 输入面里的像素宽（裁剪帧时 = 帧内容宽 ÷ source.width；放大后随倍数变大 = 放大即减速）。
         */
        fun gainFor(desktopWidthPx: Double, visibleDesktopWidthPx: Double): Double {
            if (!desktopWidthPx.isFinite() || !visibleDesktopWidthPx.isFinite()) return DEFAULT_GAIN
            if (!(desktopWidthPx > 0.0) || !(visibleDesktopWidthPx > 0.0)) return DEFAULT_GAIN
            val raw = desktopWidthPx / visibleDesktopWidthPx * TOUCHPAD_SCREEN_RATIO
            return if (raw.isFinite()) raw.coerceIn(MIN_GAIN, MAX_GAIN) else DEFAULT_GAIN
        }

        /** 单个分量的量级上限，只为挡住 NaN/溢出转 Int 的未定义行为，不是业务阈值。 */
        private const val DELTA_LIMIT: Double = 1_000_000.0

        private fun truncateTowardZero(value: Double): Int {
            if (!value.isFinite()) return 0
            return value.coerceIn(-DELTA_LIMIT, DELTA_LIMIT).toInt()
        }

        /**
         * 夹住误差扩散的余量。
         *
         * 截断后余量的合法区间是 (-1, 1)。越界只有两种来源：输入是 NaN、或位移大到
         * 触发了上面的饱和分支。这两种一律丢弃余量 —— 宁可这一次不精确，
         * 也不能把一个错误的偏移永久扩散到后面每一帧。
         */
        private fun clampRemainder(value: Double): Double {
            if (!(value > -1.0 && value < 1.0)) return 0.0
            return value
        }
    }
}
