@file:Suppress("TooManyFunctions") // 面板 + 键位区 + 直连修饰键条三块控件按内聚同居一个文件，超过单文件 11 个函数的上限。

package com.nycdesk.app.view

import android.content.Context
import android.graphics.Rect
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.graphics.Color
import android.os.Build
import android.text.Editable
import android.text.InputType
import android.text.Spanned
import android.text.TextUtils
import android.text.TextWatcher
import android.util.Log
import android.util.TypedValue
import android.view.Choreographer
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import com.nycdesk.app.input.KeyboardComposer

/** 一行输入框 + 发送键的产物。拆出来只是为了让面板类少一个「建控件」的函数。 */
private class EntryRow(val row: LinearLayout, val field: EditText, val sendButton: TextView)

/**
 * 面板的滚动容器：展开区（字母页 / 功能键）变可见后，在**同一帧布局完成**把它滚进视口。
 *
 * 为什么不能在点击回调里立刻滚：刚变 VISIBLE 的展开区还没量测/布局（高度是 0 或旧值）；
 * 而面板高度被 [KeyboardPad.MAX_HEIGHT_FRACTION] 夹住时，展开区整块落在视口之外 —— 用户
 * 只看到开关文字变了、下面一片空白（NYCD-513）。在 onLayout 里按布局后的真实矩形滚，一帧到位。
 */
private class PanelScrollView(context: Context) : ScrollView(context) {
    private var pendingReveal: View? = null

    /**
     * 揭示的同帧忽略焦点/光标触发的非立即滚动。
     *
     * 真机复验（Android 13）：展开区布局后输入框的 `TextView.onPreDraw → bringPointIntoView`
     * 会对光标矩形发 `requestChildRectangleOnScreen(immediate = false)`，`OverScroller` 平滑滚回
     * 顶部，把刚揭示的 F7–F12 又推回视口外（Robolectric 不跑 preDraw/动画，单测抓不到）。
     * 只压这一帧；Choreographer 下一帧回调里恢复，用户点输入框/打字时的光标跟随滚动照常。
     */
    private var ignoreFocusScroll = false

    override fun requestChildRectangleOnScreen(child: View, rectangle: Rect, immediate: Boolean): Boolean {
        if (!immediate && ignoreFocusScroll) return false
        return super.requestChildRectangleOnScreen(child, rectangle, immediate)
    }

    fun reveal(target: View) {
        pendingReveal = target
        requestLayout()
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        super.onLayout(changed, l, t, r, b)
        val target = pendingReveal ?: return
        pendingReveal = null
        if (target.visibility == VISIBLE && target.width > 0 && target.height > 0) {
            ignoreFocusScroll = true
            target.requestRectangleOnScreen(Rect(0, 0, target.width, target.height), true)
            Choreographer.getInstance().postFrameCallback { ignoreFocusScroll = false }
        }
    }
}

/**
 * 键盘输入面板：多行输入框 + [发送] + 特殊键（[KeyboardPadView]）+ 折叠的 F1–F12。
 *
 * 三处与改前不同：输入框多行（回车是换行，不再被 IME 当 action 吞掉）；键位密了（每行 8 格、
 * 行高 [UiPalette.CONTROL_DP]）；面板能拖（越过触摸阈值接管，阈值以内还是点按键）。
 *
 * 草稿（[KeyboardComposer]）放在面板里是刻意的：「编辑期零发送 / 点发送才发 / 成功清空 /
 * 失败保留」是一段时序，和按钮放在一起才可能用「点一下按钮」的测试钉死。宿主只提供两件
 * 面板不该知道的事：怎么写进 socket（[Host.onDeliverChunk]）与跑在哪个线程（[runOnIo]/[runOnUi]）。
 */
class KeyboardPanelView(context: Context) : LinearLayout(context) {

    /** 面板与 Activity 之间的接线：发包与落盘在宿主，草稿与发送结局在面板自己手里。 */
    interface Host {
        /** 把一块文本写进远端；抛异常 = 这一块没发出去（[KeyboardComposer] 据此保留剩余文字并提示）。 */
        fun onDeliverChunk(chunk: KeyboardComposer.Chunk)

        /** 用户按了一颗特殊键（单次击键）。 */
        fun onActionKey(key: KeyboardPad.Key)

        /** 用户按了粘滞修饰键（Ctrl/Alt/Shift）：锁存状态由宿主维护。 */
        fun onToggleKey(key: KeyboardPad.Key)

        /** 用户点了「直连」开关：true 进直连（系统键盘直发），false 回缓冲面板。 */
        fun onDirectMode(enabled: Boolean)

        fun onClose()

        /** 复位到默认位置。 */
        fun onResetPosition()

        /** 拖动结束，报告面板左上角（宿主据此反解锚点并落盘）。 */
        fun onDragged(left: Int, top: Int)
    }

    var host: Host? = null

    /**
     * 锁存中的修饰键（Ctrl/Alt/Shift）：每次发送取实时值。
     *
     * 做成回调而不是构造时快照：锁存随时会变，快照会让「点了 Ctrl 之后发的字」仍然不带 Ctrl。
     */
    var lockedModifiers: () -> Set<Int> = { emptySet() }

    /** 投递线程与回 UI 的注入点：视图不认识 `Executor`/`Handler`，真机上由 Activity 注入。 */
    var runOnIo: (block: () -> Unit) -> Unit = { it() }
    var runOnUi: (block: () -> Unit) -> Unit = { it() }

    /** 底部让位（像素）：真机注入 Activity 的「底栏与系统输入法浮层取大者」，独立视图默认只让底栏。 */
    var bottomInsetPx: () -> Int = { KeyboardShelf.bottomInsetPx(resources.displayMetrics.density) }

    /** 展开/收起分页后内容高度变了：宿主据此重新量高度并落位（真机注入 [placeKeyboardPanel]）。 */
    var onContentChanged: (() -> Unit)? = null

    lateinit var field: EditText
        private set

    lateinit var sendButton: TextView
        private set

    lateinit var notice: TextView
        private set

    /** 键位区（首页三行 + 折叠的 F1–F12）：键位表与渲染的对应关系全在它里面。 */
    val pad: KeyboardPadView

    /** 滚动容器（[buildBody] 里创建）：宿主高度变化后把展开页重新滚进视口。 */
    private var bodyScroll: PanelScrollView? = null

    /** 首页每颗键的按钮（id → 控件），单测与自动化按 id 定位，不靠位置猜。 */
    val keyButtons: Map<String, TextView> get() = pad.keyButtons

    /** 功能键的按钮。 */
    val functionButtons: Map<String, TextView> get() = pad.functionButtons

    /** 首页每一行的容器：渲染测试用它量「整行是否铺满键区」。 */
    val keyRows: List<LinearLayout> get() = pad.keyRows

    /** 本地草稿与发送结局（编辑期不发包，只有 [sendDraft] 走到 [Host.onDeliverChunk]）。 */
    private val composer = KeyboardComposer()

    /** 程序化改文本（发送成功清空、断开清空）时静音，避免又回灌一次草稿。 */
    private var muted = false

    private val drag = KeyboardDrag(ViewConfiguration.get(context).scaledTouchSlop.toFloat())

    init {
        orientation = VERTICAL
        background = panelSurface(context)
        contentDescription = "键盘输入"
        setPadding(0, 0, 0, dp(context, KeyboardPad.PAD_DP))
        pad = KeyboardPadView(context).apply {
            onKey = { key ->
                val h = host
                if (h != null) {
                    when {
                        key.toggle -> h.onToggleKey(key)
                        // ⌫/⏎ 草稿非空 = 只编辑本地草稿（KeyboardComposer.editKey），不发包。
                        composer.editKey(key.id) -> applyComposerState()
                        else -> h.onActionKey(key)
                    }
                }
            }
        }
        addView(handleStrip(context))
        addView(
            headerRow(
                context,
                onReset = { host?.onResetPosition() },
                onDirect = { host?.onDirectMode(true) },
                onClose = { host?.onClose() },
            ),
        )
        addView(buildBody(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
    }

    // ---------- 结构 ----------

    private fun buildBody(): View = PanelScrollView(context).apply {
        bodyScroll = this
        isFillViewport = false
        isVerticalScrollBarEnabled = false
        pad.revealRequest = { target ->
            reveal(target)
            onContentChanged?.invoke()
        }
        addView(
            LinearLayout(context).apply {
                orientation = VERTICAL
                setPadding(dp(context, KeyboardPad.PAD_DP), 0, dp(context, KeyboardPad.PAD_DP), 0)
                val entry = entryRow(
                    context,
                    isMuted = { muted },
                    onDraft = { text: String -> composer.edit(text) },
                    onSend = { sendDraft() },
                )
                field = entry.field
                sendButton = entry.sendButton
                addView(entry.row)
                notice = noticeView(context)
                addView(notice)
                addView(pad)
            },
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        )
    }

    // ---------- 发送 ----------

    /**
     * 点「发送」的唯一落地点：在 IO 线程逐块投递，回到 UI 线程把结局画到面板上。
     *
     * 四个不变量都在这里：
     *  * 编辑期一个字符都不发（本函数是唯一的投递入口）；
     *  * 组词（composing）未上屏不发：那些字还没有最终形态，发出去就是把「nihao」
     *    当正文发走——2026-12-21 的重复提交正是这一类。对齐桌面 #221 的语义：
     *    composing 不算草稿，点候选上屏之后才进正文；
     *  * 顺序 = 文本顺序（[KeyboardComposer.chunks] 按字符切）；
     *  * **成功才清空**、失败只保留没发出去的那部分并给出可见提示。
     */
    private fun sendDraft() {
        // 组词（composing）区间在场 = 还有没上屏的拼音：那些字没有最终形态，直接发出去
        // 就是把「nihao」当正文发走——2026-12-21 的重复提交正是这一类。对齐桌面 #221 的
        // 语义：composing 不算草稿，点候选上屏之后才进正文。
        val spanned = field.text as? Spanned
        val composing = spanned != null && spanned.getSpans(0, spanned.length, Any::class.java)
            .any { spanned.getSpanFlags(it) and Spanned.SPAN_COMPOSING != 0 }
        if (composing) {
            // 提示直接写在面板上而不走 [KeyboardComposer]：组词状态属于输入法/视图层，
            // 不是草稿状态机的一部分，composer 不知道也不该知道输入法的存在。
            notice.text = "输入法还在组词：先点候选上屏（或按回车确认），再点发送"
            notice.setTextColor(UiPalette.INK_MUTED_ARGB)
            notice.visibility = View.VISIBLE
            Log.i("NYCDESK", "kb_send_result=blocked reason=composing")
            return
        }
        val locked = lockedModifiers()
        val chars = composer.draft.length
        runOnIo {
            val result = composer.send(locked) { chunk -> host?.onDeliverChunk(chunk) }
            runOnUi {
                applyComposerState()
                when (result) {
                    is KeyboardComposer.Result.Sent ->
                        Log.i("NYCDESK", "kb_send_result=sent chars=" + result.chars)
                    is KeyboardComposer.Result.Failed ->
                        Log.i(
                            "NYCDESK",
                            "kb_send_result=failed sent=" + result.sentChars + " remaining=" + result.remainingChars,
                        )
                    else -> Log.i("NYCDESK", "kb_send_result=empty draft_chars=" + chars)
                }
            }
        }
    }

    /** 把草稿与结局画到面板上：写入输入框（静音）并显示状态行。 */
    private fun applyComposerState() {
        muted = true
        try {
            field.setText(composer.draft)
            if (composer.draft.isNotEmpty()) field.setSelection(composer.draft.length)
        } finally {
            muted = false
        }
        notice.text = composer.notice
        notice.setTextColor(
            if (composer.failed) UiPalette.DANGER_INK_ARGB else UiPalette.INK_MUTED_ARGB,
        )
        notice.visibility = if (composer.notice.isNullOrEmpty()) View.GONE else View.VISIBLE
    }

    /** 清空本地草稿（断开 / 收起面板时）。草稿从来没到过远端，所以这里也不发包。 */
    fun clearDraft() {
        composer.clear()
        applyComposerState()
    }

    // ---------- 对外接口（宿主调用） ----------

    /** 拿焦点（弹输入法由宿主负责：它才知道窗口是不是已经可见）。 */
    fun focusField() {
        field.requestFocus()
    }

    fun draftText(): String = composer.draft

    /** 按给定宽度量一次内容高度（宿主用它把面板高度夹进可视区），见文件末尾的扩展函数。 */
    fun contentHeightFor(widthPx: Int, maxHeightPx: Int): Int = measurePanelContent(this, widthPx, maxHeightPx)

    /** 拖动中的落点（按当前可视区夹取），见文件末尾的扩展函数。 */
    fun movePanelTo(wantLeft: Int, wantTop: Int) =
        movePanelInParent(this, wantLeft, wantTop, bottomInsetPx())

    /**
     * 面板高度变化（IME 弹出/收起、转屏）后把当前展开页重新滚进视口。
     *
     * 展开功能键时 IME 弹出：面板从内容高度被夹到 55% 上限，视口变矮后展开区会再次落到
     * 视口外；这里不改变分页状态，只让 [PanelScrollView] 在下一帧布局后重新对齐展开区。
     */
    fun revealVisiblePage() {
        val target = pad.visiblePage() ?: return
        bodyScroll?.reveal(target)
    }

    // ---------- 拖动 ----------

    /** 越过触摸阈值才接管：阈值以内原样交给按键，越过之后整块面板跟手（见 [KeyboardDrag]）。 */
    override fun onInterceptTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val lp = layoutParams as? FrameLayout.LayoutParams
                if (lp == null) drag.cancel() else drag.down(event.rawX, event.rawY, lp.leftMargin, lp.topMargin)
                return false
            }
            MotionEvent.ACTION_MOVE -> return drag.justExceeded(event.rawX, event.rawY)
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                drag.cancel()
                return false
            }
        }
        return false
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_MOVE -> {
                val (wantLeft, wantTop) = drag.position(event.rawX, event.rawY)
                movePanelTo(wantLeft, wantTop)
                return true
            }
            MotionEvent.ACTION_UP -> {
                val moved = drag.up()
                if (moved) {
                    val lp = layoutParams as? FrameLayout.LayoutParams
                    host?.onDragged(lp?.leftMargin ?: 0, lp?.topMargin ?: 0)
                }
                return true
            }
            MotionEvent.ACTION_CANCEL -> {
                drag.cancel()
                return true
            }
        }
        return true
    }
}

/**
 * 键位区：首页三行 + 折叠的 F1–F12。
 *
 * 只遍历 [KeyboardPad.SPECIAL_ROWS] / [KeyboardPad.FUNCTION_ROWS]，不自己排一遍 —— 渲染测试
 * 再数一遍屏上的按钮，两边对不上就红。
 */
class KeyboardPadView(context: Context) : LinearLayout(context) {

    /** 用户按了一颗键（锁存键与普通键由面板分流）。 */
    var onKey: ((KeyboardPad.Key) -> Unit)? = null

    /** 展开区需要滚进视口时回调（由面板的 [PanelScrollView] 注入；独立视图没有滚动容器时为 null）。 */
    var revealRequest: ((View) -> Unit)? = null

    val keyButtons = LinkedHashMap<String, TextView>()
    val functionButtons = LinkedHashMap<String, TextView>()
    val keyRows = ArrayList<LinearLayout>()

    private val functionBox: LinearLayout
    private val functionToggle: TextView

    /** 字母数字页（COL-278）。与功能键区互斥展开：两页同时摊开会把画面顶没。 */
    private val textBox: LinearLayout
    private val textToggle: TextView

    /** 字母页的按钮（与首页 [keyButtons] 分开：`shift` 两页同名，共用一张表会互相覆盖）。 */
    val textButtons = LinkedHashMap<String, TextView>()

    init {
        orientation = VERTICAL
        contentDescription = "特殊键"
        for (row in KeyboardPad.SPECIAL_ROWS) {
            val rowView = buildRow(row, keyButtons)
            keyRows.add(rowView)
            addView(rowView)
        }
        textToggle = buildToggle("字母键盘 ⌨ ▾", "展开字母键盘") { toggleTextPage() }
        functionToggle = buildFunctionToggle()
        addView(pageToggleRow(textToggle, functionToggle))
        textBox = LinearLayout(context).apply {
            orientation = VERTICAL
            visibility = View.GONE
            for (row in KeyboardPad.TEXT_ROWS) addView(buildRow(row, textButtons))
        }
        addView(textBox)
        functionBox = LinearLayout(context).apply {
            orientation = VERTICAL
            visibility = View.GONE
            for (row in KeyboardPad.FUNCTION_ROWS) addView(buildRow(row, functionButtons))
        }
        addView(functionBox)
    }

    /**
     * 两个分页开关并排一行：省下一整行高度，面板被 [KeyboardPad.MAX_HEIGHT_FRACTION]
     * 夹住时「功能键 F1–F12 ▾」才完整露得出来（NYCD-513）。
     */
    private fun pageToggleRow(text: TextView, function: TextView): LinearLayout =
        LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(context, KeyboardPad.GAP_DP), 0, 0)
            val height = dp(context, UiPalette.CONTROL_DP)
            addView(
                text,
                LinearLayout.LayoutParams(0, height, 1f).apply { marginEnd = dp(context, KeyboardPad.GAP_DP) },
            )
            addView(function, LinearLayout.LayoutParams(0, height, 1f))
        }

    /**
     * 一行键：按列数均分，跨度 2 的键占两格（`weight` 就是 span）。
     *
     * 缝挂在每个视图尾部（空白格也挂）、行尾不挂，于是「缝数 = 视图数 − 1」，与
     * [KeyboardPad.keyWidthDp] 逐像素一致。
     */
    private fun buildRow(keys: List<KeyboardPad.Key>, into: MutableMap<String, TextView>): LinearLayout =
        LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(context, KeyboardPad.GAP_DP), 0, 0)
            for ((index, key) in keys.withIndex()) {
                val gap = if (index == keys.lastIndex) 0 else dp(context, KeyboardPad.GAP_DP)
                if (key.blank) {
                    addView(
                        View(context),
                        LinearLayout.LayoutParams(0, dp(context, UiPalette.CONTROL_DP), key.span.toFloat())
                            .apply { marginEnd = gap },
                    )
                    continue
                }
                val button = keyButton(key, gap)
                into[key.id] = button
                addView(button)
            }
        }

    private fun keyButton(key: KeyboardPad.Key, gapPx: Int): TextView =
        padKeyButton(context, key, gapPx) { onKey?.invoke(it) }

    /**
     * 一个分页开关（字母页与功能键区共用同一套外观）。
     *
     * 抽出来是因为两枚开关除了文案之外**逐字相同**：各写一份的话，改动只会落在其中一份上，
     * 用户看到的是「两个按钮长得不一样」。
     */
    private fun buildToggle(text: String, description: String, onClick: () -> Unit): TextView =
        TextView(context).apply {
            this.text = text
            textSize = KeyboardPad.LABEL_SP
            gravity = Gravity.CENTER
            // 不能 isSingleLine：那会打开 horizontallyScrolling，autoSize 拿到的可用宽度是 1M px、永远不缩。
            maxLines = 1
            includeFontPadding = false
            fitToggleLabel()
            setTextColor(UiPalette.INK_MUTED_ARGB)
            background = keyTile(false, dp(context, UiPalette.RADIUS_TILE_DP))
            isClickable = true
            isFocusable = true
            contentDescription = description
            setOnClickListener { onClick() }
        }

    /**
     * 分页开关的文字适配：两枚开关并排各占半行，窄屏 + 大字号下「功能键 F1–F12 ▾」放不下。
     * API 26+ 用 autoSize 均匀缩到 [KeyboardPad.MIN_TOGGLE_SP]（保留全称，不丢 F1–F12）；
     * 缩到下限仍放不下（或 API < 26）时用省略号收尾，至少不静默裁字。
     */
    private fun TextView.fitToggleLabel() {
        ellipsize = TextUtils.TruncateAt.END
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            setAutoSizeTextTypeUniformWithConfiguration(
                KeyboardPad.MIN_TOGGLE_SP.toInt(),
                KeyboardPad.LABEL_SP.toInt(),
                1,
                TypedValue.COMPLEX_UNIT_SP,
            )
        }
    }

    private fun buildFunctionToggle(): TextView =
        buildToggle("功能键 F1–F12 ▾", "展开功能键 F1–F12") { toggleFunctionPage() }

    /**
     * 展开/收起字母数字页。
     *
     * 与功能键区**互斥**：两页同时展开会把面板撑到盖住画面（用户在远控时最不想要的就是
     * 「点了键盘，画面没了」）。展开这一页时把那一页收起来。
     */
    fun toggleTextPage() {
        val show = textBox.visibility != VISIBLE
        textBox.visibility = if (show) VISIBLE else GONE
        textToggle.text = if (show) "收起字母键盘 ▴" else "字母键盘 ⌨ ▾"
        textToggle.contentDescription = if (show) "收起字母键盘" else "展开字母键盘"
        if (show && functionBox.visibility == VISIBLE) {
            functionBox.visibility = GONE
            functionToggle.text = "功能键 F1–F12 ▾"
            functionToggle.contentDescription = "展开功能键 F1–F12"
        }
        revealPage(textBox)
    }

    /** 展开/收起 F1–F12（自动化与单测用它一次看到 12 个功能键）。 */
    fun toggleFunctionPage() {
        val show = functionBox.visibility != VISIBLE
        functionBox.visibility = if (show) VISIBLE else GONE
        if (show && textBox.visibility == VISIBLE) {
            textBox.visibility = GONE
            textToggle.text = "字母键盘 ⌨ ▾"
            textToggle.contentDescription = "展开字母键盘"
        }
        functionToggle.text = if (show) "收起功能键 ▴" else "功能键 F1–F12 ▾"
        functionToggle.contentDescription = if (show) "收起功能键" else "展开功能键 F1–F12"
        revealPage(functionBox)
    }

    /** 分页切换后：宿主重算高度，展开区在下一帧布局完成后滚进视口（被高度上限夹住时它在视口外）。 */
    private fun revealPage(box: View) {
        revealRequest?.invoke(box)
    }

    fun functionPageShown(): Boolean = functionBox.visibility == VISIBLE

    /** 当前展开的分页容器（都没展开时为 null）：面板高度变化后据此重新滚进视口。 */
    fun visiblePage(): View? = when {
        functionBox.visibility == VISIBLE -> functionBox
        textBox.visibility == VISIBLE -> textBox
        else -> null
    }

    /** 锁存高亮：锁存的修饰键填充强调色，其余常态底（与改前 `refreshModifierButtons` 同外观）。 */
    fun refreshLatches(locked: Set<Int>) {
        for (key in KeyboardPad.SPECIAL_KEYS) {
            if (!key.toggle) continue
            val button = keyButtons[key.id] ?: continue
            paintLatch(button, key.scanCode in locked, dp(context, UiPalette.RADIUS_TILE_DP))
        }
    }

    /**
     * 某颗键当前生效的标签字号（sp）—— 渲染测试用它区分「本来就放得下」与「缩过了」。
     *
     * 除以 `scaledDensity` 而不是 density：后者会把「用户调大了字号」误读成「标签缩了」。
     */
    fun labelSp(id: String): Float {
        val button = keyButtons[id] ?: functionButtons[id] ?: return 0f
        return button.textSize / resources.displayMetrics.scaledDensity
    }
}

/**
 * 键位标签：放不下就按比例缩字号，绝不留省略号（「PgUp」变「Pg…」等于丢一半信息）。
 *
 * 定字号必须在**测量**里：布局阶段改字号会触发 `requestLayout` 重跑布局，而那次重跑会把后面
 * 的兄弟视图留在「没布局」的状态（实测第二行起的键 `layout == null`）。
 */
private class FittingLabel(context: Context, label: CharSequence, padPx: Int) : TextView(context) {

    init {
        text = label
        setPadding(padPx, 0, padPx, 0)
        isSingleLine = true
        includeFontPadding = false
        maxLines = 1
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val width = MeasureSpec.getSize(widthMeasureSpec)
        if (MeasureSpec.getMode(widthMeasureSpec) == MeasureSpec.EXACTLY && width > 0) {
            val room = width - paddingLeft - paddingRight
            val label = text.toString()
            var size = KeyboardPad.LABEL_SP
            while (size > KeyboardPad.MIN_LABEL_SP) {
                setTextSize(TypedValue.COMPLEX_UNIT_SP, size)
                if (paint.measureText(label) <= room) break
                size -= 0.5f
            }
            if (size <= KeyboardPad.MIN_LABEL_SP) {
                setTextSize(TypedValue.COMPLEX_UNIT_SP, KeyboardPad.MIN_LABEL_SP)
            }
        }
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }
}

// ---------- 文件级助手：面板与键位区共用的建控件/几何 ----------

private fun dp(context: Context, value: Int): Int = UiPalette.px(value, context.resources.displayMetrics.density)

/** 面板底：94% 深色 + 1dp 描边 + 12dp 圆角（与其它浮窗同一套 `UiPalette`）。 */
private fun panelSurface(context: Context): Drawable = GradientDrawable().apply {
    shape = GradientDrawable.RECTANGLE
    setColor(UiPalette.SURFACE_ARGB)
    setStroke(dp(context, UiPalette.STROKE_DP), UiPalette.STROKE_ARGB)
    cornerRadius = dp(context, UiPalette.RADIUS_DP).toFloat()
}

/** 键位底的两态：按下亮一档；锁存时填充强调色。 */
private fun keyTile(latched: Boolean, radiusPx: Int): Drawable = StateListDrawable().apply {
    addState(intArrayOf(android.R.attr.state_pressed), rounded(UiPalette.TILE_PRESSED_ARGB, radiusPx))
    addState(
        intArrayOf(),
        rounded(if (latched) UiPalette.ACCENT_ARGB else UiPalette.TILE_ARGB, radiusPx),
    )
}

private fun rounded(color: Int, radiusPx: Int): Drawable = GradientDrawable().apply {
    setColor(color)
    cornerRadius = radiusPx.toFloat()
}

/**
 * 一颗键位按钮的公共外观（键位区 [KeyboardPadView] 与直连修饰键条 [ModifierBarView] 共用）：
 * 标签、两态底、读屏文案与点击都从这一份出。
 */
internal fun padKeyButton(
    context: Context,
    key: KeyboardPad.Key,
    gapPx: Int,
    onClick: (KeyboardPad.Key) -> Unit,
): TextView = FittingLabel(context, key.label, dp(context, KeyboardPad.LABEL_PAD_DP)).apply {
    setTextSize(TypedValue.COMPLEX_UNIT_SP, KeyboardPad.LABEL_SP)
    gravity = Gravity.CENTER
    setTextColor(UiPalette.INK_ARGB)
    background = keyTile(false, dp(context, UiPalette.RADIUS_TILE_DP))
    isClickable = true
    isFocusable = true
    contentDescription = key.description
    tag = key.id
    layoutParams = LinearLayout.LayoutParams(
        0, dp(context, UiPalette.CONTROL_DP), key.span.toFloat(),
    ).apply { marginEnd = gapPx }
    setOnClickListener { onClick(key) }
}

/** 锁存高亮：锁存的修饰键填充强调色，其余常态底（面板与直连条读同一份投影）。 */
internal fun paintLatch(button: TextView, latched: Boolean, radiusPx: Int) {
    button.background = keyTile(latched, radiusPx)
    button.setTextColor(if (latched) UiPalette.ON_ACCENT_INK_ARGB else UiPalette.INK_ARGB)
}

/** 顶部拖动条：一根 32×4dp 的横线，看得见「这里能拖」。 */
private fun handleStrip(context: Context): View = FrameLayout(context).apply {
    contentDescription = "拖动手柄：按住面板任意处可把键盘面板拖到屏幕上任意位置"
    layoutParams = LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT, dp(context, KeyboardPad.HANDLE_DP),
    )
    addView(
        View(context).apply {
            background = rounded(Color.parseColor("#4D8B949E"), dp(context, 2))
            layoutParams = FrameLayout.LayoutParams(dp(context, 32), dp(context, 4), Gravity.CENTER)
        },
    )
}

private fun headerRow(
    context: Context,
    onReset: () -> Unit,
    onDirect: () -> Unit,
    onClose: () -> Unit,
): View =
    LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(context, KeyboardPad.PAD_DP), 0, dp(context, KeyboardPad.GAP_DP), 0)
        addView(
            TextView(context).apply {
                text = "键盘输入"
                textSize = 13f
                isSingleLine = true
                includeFontPadding = false
                setTextColor(UiPalette.INK_ARGB)
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            },
        )
        addView(smallButton(context, "复位", "复位键盘面板位置：回到屏幕底部居中", onReset))
        // 模式开关的一头：面板 → 直连。另一头在底栏「键盘」槽（直连开着时点它回面板）。
        addView(smallButton(context, "直连", "切换直连输入：点远端画面弹系统键盘，上屏一个字发一个字", onDirect))
        addView(smallButton(context, "✕", "收起键盘面板", onClose))
    }

private fun smallButton(context: Context, label: String, description: String, onClick: () -> Unit): TextView =
    TextView(context).apply {
        text = label
        textSize = 12f
        gravity = Gravity.CENTER
        isSingleLine = true
        includeFontPadding = false
        minWidth = dp(context, UiPalette.CONTROL_DP)
        setTextColor(UiPalette.INK_ARGB)
        setPadding(dp(context, 8), 0, dp(context, 8), 0)
        background = keyTile(false, dp(context, UiPalette.RADIUS_TILE_DP))
        isClickable = true
        isFocusable = true
        contentDescription = description
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, dp(context, UiPalette.CONTROL_DP),
        )
        setOnClickListener { onClick() }
    }

/** 发送键：面板上唯一的强调色控件（它也是唯一的主动作）。 */
private fun accentButton(context: Context, label: String, description: String, onClick: () -> Unit): TextView =
    TextView(context).apply {
        text = label
        textSize = 13f
        gravity = Gravity.CENTER
        isSingleLine = true
        includeFontPadding = false
        setTextColor(UiPalette.ON_ACCENT_INK_ARGB)
        setPadding(dp(context, 12), 0, dp(context, 12), 0)
        background = rounded(UiPalette.ACCENT_ARGB, dp(context, UiPalette.RADIUS_TILE_DP))
        isClickable = true
        isFocusable = true
        contentDescription = description
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, dp(context, KeyboardPad.SEND_DP),
        )
        setOnClickListener { onClick() }
    }

private fun noticeView(context: Context): TextView = TextView(context).apply {
    textSize = 11f
    setTextColor(UiPalette.DANGER_INK_ARGB)
    visibility = View.GONE
    setPadding(0, dp(context, KeyboardPad.GAP_DP), 0, 0)
    contentDescription = "发送状态"
}

/** 输入框 + 发送：同一行。输入框是多行的，回车只会换行。 */
private fun entryRow(
    context: Context,
    isMuted: () -> Boolean,
    onDraft: (String) -> Unit,
    onSend: () -> Unit,
): EntryRow {
    val row = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.BOTTOM
    }
    val field = EditText(context).apply {
        hint = "在这里写要输入到远端的文字，回车换行，写完点「发送」"
        textSize = 14f
        setTextColor(UiPalette.INK_ARGB)
        setHintTextColor(UiPalette.INK_MUTED_ARGB)
        setBackgroundColor(UiPalette.SINK_ARGB)
        setPadding(dp(context, 8), dp(context, 4), dp(context, 8), dp(context, 4))
        // 多行 + 禁止 IME 把回车当 action：这才是「回车 = 换行」。
        //
        // NO_SUGGESTIONS 只关掉英文的联想/纠错改写（2026-12-21 撇号分词的教训）。
        // **不能**再上 VISIBLE_PASSWORD：密码变体会让输入法按密码框处理——不组词、
        // 不给候选、连中/英切换项都收掉（2026-12-28 真机：搜狗只剩字母直上，中文必死）。
        // 组词的保护在 sendDraft：composing 区间未上屏就不发（对齐桌面 #221 的语义）。
        inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or
            InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        imeOptions = EditorInfo.IME_FLAG_NO_ENTER_ACTION
        isSingleLine = false
        minLines = KeyboardPad.FIELD_MIN_LINES
        maxLines = KeyboardPad.FIELD_MAX_LINES
        gravity = Gravity.TOP or Gravity.START
        setHorizontallyScrolling(false)
        contentDescription = "输入框（多行）：本地编辑，点「发送」才送到远端"
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
            marginEnd = dp(context, KeyboardPad.GAP_DP)
        }
        addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
            override fun afterTextChanged(s: Editable?) {
                // 只把用户的字记进本地草稿。这里**没有**任何发包入口 ——
                // 「本地缓冲期零发送」是结构上的事实，不是某个 if 分支。
                if (isMuted()) return
                onDraft(s?.toString() ?: "")
            }
        })
    }
    val send = accentButton(
        context,
        "发送",
        "发送：把输入框里的整段文字按顺序输入到远端（成功后清空输入框）",
        onSend,
    )
    row.addView(field)
    row.addView(send)
    return EntryRow(row, field, send)
}

/**
 * 直连模式的常驻键条（C 融合第二步 + NYCD-484）：粘滞修饰键 Ctrl/Win/Alt/Shift + 常用特殊键
 * Esc/Tab/←↑↓→/Home/End/PgUp/PgDn/Del，外加「键位」展开区（F1–F12、Ins、⏎、⌫、Space）。
 *
 * 系统键盘弹着的时候它也必须够得着：贴在「底栏与系统 IME 浮层较高者」上面 —— 沉浸式下
 * IME 浮在 stage 上时由 keyboardBottomInsetPx() 让出浮层高度，系统压矮 stage 时让位自然回到
 * 底栏，这一条始终悬在输入法上沿（Win 组合、Esc/方向这类 IME 发不出的键全靠它）。键位表、
 * 外观、锁存高亮全部复用面板那一套：这里没有第二份键位定义，直连与缓冲锁的是同一份
 * [com.nycdesk.app.input.ModifierState]。
 *
 * 两条硬约束：
 *  * **不许抢走隐形输入框焦点 / 收起系统 IME**：整条 [FOCUS_BLOCK_DESCENDANTS] 且每颗按钮
 *    `isFocusable = false`，点键条后焦点仍留在落点上；
 *  * **竖屏 360dp 不压画面**：主行（15 颗常驻键 + 直连 + 键位）放进横滑条，收起时只有一行
 *    [UiPalette.CONTROL_DP]；展开区默认 GONE，用完可收起。
 */
class ModifierBarView(context: Context) : LinearLayout(context) {

    /** 用户按了一颗键：锁存键（[KeyboardPad.Key.toggle]）与特殊键都从这一条走。 */
    var onKey: ((KeyboardPad.Key) -> Unit)? = null

    /** 用户点了「直连」标签：切回缓冲面板（模式开关的另一头，见 KeyboardPanelView 头部的「直连」）。 */
    var onSwitchBack: (() -> Unit)? = null

    /** 四颗粘滞修饰键的按钮（id → 控件），测试与自动化按 id 定位。 */
    val buttons = LinkedHashMap<String, TextView>()

    /** 特殊键与「键位」展开区的按钮（id → 控件）：Esc/Tab/方向/Home/End/PgUp/PgDn/Del/Ins/⏎/⌫/Space/F1–F12。 */
    val specialButtons = LinkedHashMap<String, TextView>()

    private val moreBox: LinearLayout
    private val moreToggle: TextView

    init {
        orientation = VERTICAL
        contentDescription = "直连输入键条"
        background = panelSurface(context)
        setPadding(dp(context, KeyboardPad.PAD_DP), dp(context, KeyboardPad.GAP_DP), dp(context, KeyboardPad.PAD_DP), dp(context, KeyboardPad.GAP_DP))
        // 点键条不许抢走隐形输入框的焦点、不许收起系统 IME：整条及其子孙都不可获焦。
        isFocusable = false
        isFocusableInTouchMode = false
        descendantFocusability = ViewGroup.FOCUS_BLOCK_DESCENDANTS

        val row = LinearLayout(context).apply {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            isFocusable = false
        }
        // 标签兼状态与开关：直连开着它就在，点一下回缓冲面板（与面板头部的「直连」互为一对）。
        row.addView(barTextButton(context, "直连", "回到缓冲模式面板（暂存+发送）") { onSwitchBack?.invoke() })
        for (id in BAR_KEY_IDS) {
            val key = KeyboardPad.SPECIAL_KEYS.first { it.id == id }
            val button = barKeyButton(context, key) { onKey?.invoke(it) }
            buttons[key.id] = button
            row.addView(button)
        }
        for (id in BAR_SPECIAL_KEY_IDS) {
            val key = KeyboardPad.SPECIAL_KEYS.first { it.id == id }
            val button = barKeyButton(context, key) { onKey?.invoke(it) }
            specialButtons[key.id] = button
            row.addView(button)
        }
        moreToggle = barTextButton(context, "键位 ▾", "展开更多键位：F1–F12、Ins、回车、退格、空格") { toggleMore() }
        row.addView(moreToggle)
        addView(
            HorizontalScrollView(context).apply {
                isHorizontalScrollBarEnabled = false
                isFocusable = false
                isFocusableInTouchMode = false
                addView(row)
            },
        )
        moreBox = LinearLayout(context).apply {
            orientation = VERTICAL
            visibility = GONE
            isFocusable = false
            addView(moreRow(BAR_MORE_KEY_IDS))
            for (functionRow in KeyboardPad.rows(KeyboardPad.FUNCTION_KEYS, KeyboardPad.FUNCTION_COLUMNS)) {
                addView(moreRow(functionRow.map { it.id }))
            }
        }
        addView(moreBox)
    }

    /** 展开/收起「键位」区（F1–F12、Ins、⏎、⌫、Space）：默认收起，不占画面。 */
    fun toggleMore() {
        val show = moreBox.visibility != VISIBLE
        moreBox.visibility = if (show) VISIBLE else GONE
        moreToggle.text = if (show) "收起键位 ▴" else "键位 ▾"
        moreToggle.contentDescription = if (show) "收起更多键位" else "展开更多键位：F1–F12、Ins、回车、退格、空格"
    }

    fun moreShown(): Boolean = moreBox.visibility == VISIBLE

    /** 锁存高亮：与面板同一份投影（宿主一个状态喂两处）。 */
    fun refreshLatches(locked: Set<Int>) {
        for (id in BAR_KEY_IDS) {
            val key = KeyboardPad.SPECIAL_KEYS.first { it.id == id }
            paintLatch(buttons.getValue(id), key.scanCode in locked, dp(context, UiPalette.RADIUS_TILE_DP))
        }
    }

    /** 展开区的一行：按 id 从键位表取键，均分铺满一行（不跨列：span 是面板 8 列网格的口径）。 */
    private fun moreRow(ids: List<String>): LinearLayout =
        LinearLayout(context).apply {
            orientation = HORIZONTAL
            isFocusable = false
            setPadding(0, dp(context, KeyboardPad.GAP_DP), 0, 0)
            for ((index, id) in ids.withIndex()) {
                val gap = if (index == ids.lastIndex) 0 else dp(context, KeyboardPad.GAP_DP)
                val button = padKeyButton(context, barKey(id), gap) { onKey?.invoke(it) }
                (button.layoutParams as LinearLayout.LayoutParams).apply {
                    width = 0
                    weight = 1f
                }
                disableFocus(button)
                specialButtons[id] = button
                addView(button)
            }
        }

    companion object {
        /** 条上的粘滞修饰键（顺序即屏上顺序）：Ctrl/Win/Alt/Shift。 */
        val BAR_KEY_IDS = listOf("ctrl", "win", "alt", "shift")

        /** 常驻特殊键（顺序即屏上顺序）：Esc/Tab/方向/Home/End/PgUp/PgDn/Del。 */
        val BAR_SPECIAL_KEY_IDS = listOf(
            "esc", "tab", "left", "up", "down", "right", "home", "end", "pgup", "pgdn", "del",
        )

        /** 「键位」展开区里的非功能键：Ins/退格/回车/空格（F1–F12 由 [KeyboardPad.FUNCTION_KEYS] 推）。 */
        val BAR_MORE_KEY_IDS = listOf("ins", "backspace", "enter", "space")

        /** 横滑主行里一颗键的宽度（dp）：Home/PgUp 这类 4 字母标签在大字号下也放得下。 */
        const val BAR_KEY_WIDTH_DP = 44
    }
}

/** 键位表里按 id 找一颗键（特殊键在 [KeyboardPad.SPECIAL_KEYS]，F1–F12 在 [KeyboardPad.FUNCTION_KEYS]）。 */
private fun barKey(id: String): KeyboardPad.Key =
    KeyboardPad.SPECIAL_KEYS.firstOrNull { it.id == id }
        ?: KeyboardPad.FUNCTION_KEYS.first { it.id == id }

/** 键条按钮一律不可获焦：触屏模式点一下若能把焦点搬走，系统 IME 会跟着收起。 */
private fun disableFocus(button: TextView) {
    button.isFocusable = false
    button.isFocusableInTouchMode = false
}

/** 横滑主行里的一颗固定宽度键（weight 在 ScrollView 里没有意义）。 */
private fun barKeyButton(
    context: Context,
    key: KeyboardPad.Key,
    onClick: (KeyboardPad.Key) -> Unit,
): TextView = padKeyButton(context, key, dp(context, KeyboardPad.GAP_DP), onClick).apply {
    layoutParams = LinearLayout.LayoutParams(
        dp(context, ModifierBarView.BAR_KEY_WIDTH_DP), dp(context, UiPalette.CONTROL_DP),
    ).apply { marginEnd = dp(context, KeyboardPad.GAP_DP) }
    disableFocus(this)
}

/** 键条上的文字按钮（「直连」标签与「键位」开关）：外观复用面板的小按钮，但不可获焦。 */
private fun barTextButton(
    context: Context,
    label: String,
    description: String,
    onClick: () -> Unit,
): TextView = smallButton(context, label, description, onClick).apply {
    layoutParams = LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.WRAP_CONTENT, dp(context, UiPalette.CONTROL_DP),
    ).apply { marginEnd = dp(context, KeyboardPad.GAP_DP) }
    disableFocus(this)
}
