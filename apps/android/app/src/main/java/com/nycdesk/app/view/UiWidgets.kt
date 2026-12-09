package com.nycdesk.app.view

import android.content.Context
import android.graphics.PorterDuff
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import com.nycdesk.app.R

/**
 * ycdesk 设计令牌的 Android 实现（规格 §1 / §3）。
 *
 * 为什么所有页面控件都从这里造：改前每个页面各自 `setTextColor(Color.parseColor("#…"))`、
 * 各自定 padding 与圆角，于是同一个 App 里出现了五种灰、四种圆角。页面只描述**结构**
 * （卡片、分段、折叠、行），颜色/尺寸/字号一律来自 `res/values/{colors,dimens}.xml` ——
 * 这样「页面里不许写死十六进制」不靠评审记性，而是靠这里没有第二处入口。
 *
 * 会话内浮层（视频上的底栏/面板）不经过这里：它们的底是远端画面，用的是 `UiPalette` 那套深色。
 */
class Ui(private val ctx: Context) {

    fun dp(value: Int): Int = (value * ctx.resources.displayMetrics.density).toInt()

    fun px(dimen: Int): Int = ctx.resources.getDimensionPixelSize(dimen)

    fun color(colorRes: Int): Int = ctx.getColor(colorRes)

    // ---------------- 结构 ----------------

    /** 可纵向滚动的页面：内容区左右 16、卡片间距 12（规格 §2 的 Material 版）。 */
    fun page(): ScrollView = ScrollView(ctx).apply {
        isFillViewport = true
        setBackgroundColor(color(R.color.nyc_bg))
        addView(
            LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(
                    px(R.dimen.nyc_space_page),
                    px(R.dimen.nyc_space_card),
                    px(R.dimen.nyc_space_page),
                    px(R.dimen.nyc_space_page),
                )
            },
            ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
            ),
        )
    }

    /** 页面内容列（page() 的唯一子节点）。 */
    fun column(scroll: ScrollView): LinearLayout = scroll.getChildAt(0) as LinearLayout

    /**
     * 一张卡片：白底、圆角 10、内边距 16、卡片间距 12。
     *
     * 返回的 [Card.body] 是内容列；标题行由 [Card.title] 加在最上面（与正文同一列，
     * 于是「标题 + 说明 + 控件」天然对齐）。
     */
    fun card(title: String? = null, hint: String? = null): Card {
        val root = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            background = ctx.getDrawable(R.drawable.bg_card)
            setPadding(
                px(R.dimen.nyc_space_card_pad),
                px(R.dimen.nyc_space_card_pad),
                px(R.dimen.nyc_space_card_pad),
                px(R.dimen.nyc_space_card_pad),
            )
            // 阴影交给平台：bg_card 只画形状，elevation 才画阴影（两者都画会糊成一圈边）。
            elevation = dp(1).toFloat()
        }
        val body = LinearLayout(ctx).apply { orientation = LinearLayout.VERTICAL }
        root.addView(body, matchWrap())
        val card = Card(root, body)
        if (title != null) card.title(title, hint)
        return card
    }

    /** 卡片加入页面时的布局参数（撑满宽度 + 卡片间距）。 */
    fun cardParams(): LinearLayout.LayoutParams = LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT,
        ViewGroup.LayoutParams.WRAP_CONTENT,
    ).apply { bottomMargin = px(R.dimen.nyc_space_card) }

    fun matchWrap(): LinearLayout.LayoutParams = LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT,
        ViewGroup.LayoutParams.WRAP_CONTENT,
    )

    /** page-top：页标题 + 右侧状态徽标（规格 §2）。 */
    fun pageTop(parent: LinearLayout, title: String): StatusBadge {
        val row = LinearLayout(ctx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, px(R.dimen.nyc_space_card))
        }
        row.addView(
            text(title, R.dimen.nyc_text_page, R.color.nyc_text).apply {
                setTypeface(Typeface.DEFAULT_BOLD)
            },
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        val badge = StatusBadge(ctx)
        row.addView(badge, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ))
        parent.addView(row, matchWrap())
        return badge
    }

    // ---------------- 文本 ----------------

    fun text(
        value: String,
        sizeRes: Int = R.dimen.nyc_text_body,
        colorRes: Int = R.color.nyc_text,
    ): TextView = TextView(ctx).apply {
        text = value
        setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(sizeRes))
        setTextColor(color(colorRes))
    }

    /** 小标签（输入框上方、卡片头）：12sp、次要色。 */
    fun label(value: String): TextView = text(value, R.dimen.nyc_text_small, R.color.nyc_text_muted)

    /** 说明 / 提示行：12sp、弱色。解释为什么，不承担动作。 */
    fun hint(value: String): TextView = text(value, R.dimen.nyc_text_small, R.color.nyc_text_weak).apply {
        setPadding(0, dp(2), 0, dp(2))
    }

    /** 浅主色提示条（规格 §3 `notice`）：解释性文字只在这里，不藏在开关后面。 */
    fun notice(value: String): TextView = text(value, R.dimen.nyc_text_small, R.color.nyc_primary).apply {
        background = ctx.getDrawable(R.drawable.bg_notice)
        setPadding(dp(10), dp(8), dp(10), dp(8))
    }

    // ---------------- 控件 ----------------

    /** 输入框：标签在上，框高 38、底 #F7F8FA、圆角 6、描边 #E2E8F0（规格 §3 `input`）。 */
    fun field(parent: LinearLayout, label: String, hintText: String): EditText {
        parent.addView(label(label))
        return EditText(ctx).apply {
            hint = hintText
            setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_body))
            setTextColor(color(R.color.nyc_text))
            setHintTextColor(color(R.color.nyc_text_weak))
            isSingleLine = true
            background = ctx.getDrawable(R.drawable.bg_field)
            setPadding(dp(10), dp(8), dp(10), dp(8))
            minHeight = px(R.dimen.nyc_field_height)
            parent.addView(
                this,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                ).apply { setMargins(0, dp(2), 0, dp(8)) },
            )
        }
    }

    /** 按钮：高 40（触摸下限 44 由 minHeight 兜住）、圆角 6。primary / secondary / danger 三种。 */
    fun button(
        label: String,
        kind: Kind = Kind.PRIMARY,
        onClick: (() -> Unit)? = null,
    ): TextView = TextView(ctx).apply {
        text = label
        gravity = Gravity.CENTER
        setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_title))
        minHeight = px(R.dimen.nyc_touch)
        setPadding(dp(12), dp(10), dp(12), dp(10))
        background = buttonBackground(kind)
        when (kind) {
            Kind.SECONDARY -> setTextColor(color(R.color.nyc_primary))
            else -> setTextColor(color(R.color.nyc_surface))
        }
        isClickable = onClick != null
        isFocusable = onClick != null
        if (onClick != null) setOnClickListener { if (isEnabled) onClick() }
    }

    enum class Kind { PRIMARY, SECONDARY, DANGER }

    /** 分段控件（规格 §3 `segmented-control`）：胶囊容器 + 等宽两段，选中段主色白字。 */
    fun segmented(labels: List<String>, onPick: (Int) -> Unit): Segmented =
        Segmented(ctx, labels, onPick)

    fun badge(): StatusBadge = StatusBadge(ctx)

    /** 可折叠区块（规格 §3 `collapsible-section`）。 */
    fun collapsible(title: String, open: Boolean = false): Collapsible =
        Collapsible(ctx, title, open, toggled = null)

    /** 日志盒（规格 §3 `log-box`）：等宽、深色底、固定两行预览。 */
    fun logBox(title: String): LogBox = LogBox(ctx, title)

    /** 列表行：左图标 + 主副标题 + 右侧行内动作（规格 §3 `history-list`）。 */
    fun row(title: String, subtitle: String? = null, iconRes: Int? = null): RowView {
        val row = LinearLayout(ctx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = px(R.dimen.nyc_touch)
            setPadding(dp(2), dp(6), dp(2), dp(6))
        }
        if (iconRes != null) {
            row.addView(icon(iconRes), LinearLayout.LayoutParams(dp(20), dp(20)).apply { rightMargin = dp(8) })
        }
        val texts = LinearLayout(ctx).apply { orientation = LinearLayout.VERTICAL }
        val titleView = text(title, R.dimen.nyc_text_title, R.color.nyc_text)
        val subtitleView = hint(subtitle ?: "").apply {
            visibility = if (subtitle == null) View.GONE else View.VISIBLE
        }
        texts.addView(titleView)
        texts.addView(subtitleView)
        row.addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        return RowView(row, texts, titleView, subtitleView)
    }

    /** 行内小动作（选择 / 编辑 / 删除）：12sp，高 36，触摸区不挤占主标题。 */
    fun action(label: String, danger: Boolean = false, onClick: () -> Unit): TextView = TextView(ctx).apply {
        text = label
        setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_small))
        setTextColor(color(if (danger) R.color.nyc_danger else R.color.nyc_primary))
        setPadding(dp(8), dp(6), dp(8), dp(6))
        minHeight = dp(36)
        minWidth = dp(44)
        gravity = Gravity.CENTER
        background = buttonBackground(Kind.SECONDARY)
        isClickable = true
        isFocusable = true
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { marginStart = dp(6) }
        setOnClickListener { onClick() }
    }

    /** 1dp 分隔线：行与行之间用它，不用额外背景色（列表行本身是白底）。 */
    fun divider(): View = View(ctx).apply {
        setBackgroundColor(color(R.color.nyc_border))
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1))
    }

    fun icon(resId: Int, tintRes: Int = R.color.nyc_primary): ImageView = ImageView(ctx).apply {
        setImageResource(resId)
        setColorFilter(color(tintRes), PorterDuff.Mode.SRC_IN)
        importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    /** 触控目标的空状态行：一句能照做的话，而不是一块空白。 */
    fun emptyLine(value: String): TextView = hint(value)

    private fun buttonBackground(kind: Kind): Drawable {
        val fill = when (kind) {
            Kind.PRIMARY -> color(R.color.nyc_primary)
            Kind.DANGER -> color(R.color.nyc_danger)
            Kind.SECONDARY -> color(R.color.nyc_surface)
        }
        val stroke = if (kind == Kind.SECONDARY) color(R.color.nyc_stroke) else fill
        return GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = ctx.resources.getDimension(R.dimen.nyc_radius_sm)
            setColor(fill)
            setStroke(dp(1), stroke)
        }
    }

    // ---------------- 组件类 ----------------

    /** 卡片：[root] 进页面，[body] 放内容。 */
    class Card(val root: LinearLayout, val body: LinearLayout) {
        fun title(text: String, hint: String? = null) {
            val ctx = root.context
            val row = LinearLayout(ctx).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
            val titleView = TextView(ctx).apply {
                this.text = text
                setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_title))
                setTextColor(ctx.getColor(R.color.nyc_text))
                setTypeface(Typeface.DEFAULT_BOLD)
            }
            row.addView(titleView, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            if (hint != null) {
                row.addView(TextView(ctx).apply {
                    this.text = hint
                    setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_small))
                    setTextColor(ctx.getColor(R.color.nyc_text_weak))
                })
            }
            body.addView(row, LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { bottomMargin = 8 })
        }
    }

    /** 一行列表行：主副标题在 [texts] 里，动作加进 [row]。 */
    class RowView(
        val row: LinearLayout,
        val texts: LinearLayout,
        val title: TextView,
        val subtitle: TextView,
    )

    /**
     * 分段控件。选中态用主色填充 + 白字，未选中透明；两段等宽。
     *
     * [select] 是**唯一**的改状态入口：调用方（renderScreen）与点击都走它，
     * 于是「界面显示的选中项」与「连接实际用的方式」不可能各说各的。
     */
    class Segmented internal constructor(
        private val ctx: Context,
        labels: List<String>,
        private val onPick: (Int) -> Unit,
    ) : LinearLayout(ctx) {

        private val chips = mutableListOf<TextView>()
        private var selected = 0

        init {
            orientation = HORIZONTAL
            background = ctx.getDrawable(R.drawable.bg_segment)
            setPadding(ctx.resources.getDimensionPixelSize(R.dimen.nyc_radius_sm), ctx.resources.getDimensionPixelSize(R.dimen.nyc_radius_sm), ctx.resources.getDimensionPixelSize(R.dimen.nyc_radius_sm), ctx.resources.getDimensionPixelSize(R.dimen.nyc_radius_sm))
            labels.forEachIndexed { index, label ->
                val chip = TextView(ctx).apply {
                    text = label
                    gravity = Gravity.CENTER
                    setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_body))
                    minimumHeight = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch)
                    isClickable = true
                    isFocusable = true
                    setOnClickListener {
                        if (selected != index) {
                            select(index)
                            onPick(index)
                        }
                    }
                }
                addView(chip, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))
                chips.add(chip)
            }
            select(0)
        }

        fun select(index: Int) {
            if (index !in chips.indices) return
            selected = index
            chips.forEachIndexed { i, chip ->
                val on = i == index
                chip.background = GradientDrawable().apply {
                    cornerRadius = ctx.resources.getDimension(R.dimen.nyc_radius_sm)
                    setColor(if (on) ctx.getColor(R.color.nyc_primary) else 0x00000000)
                }
                chip.setTextColor(ctx.getColor(if (on) R.color.nyc_surface else R.color.nyc_text_muted))
                chip.isSelected = on
            }
        }

        fun selectedIndex(): Int = selected
    }

    /**
     * 可折叠区块：标题行（文字 + 右侧箭头），点击展开/收起，默认收起。
     *
     * 默认展开的只有「现在要做的那一块」——连接页的信令服务器列表是例外：用户按了「信令服务器」
     * 就是来找它的，再点一次才看见列表等于多一步。
     */
    class Collapsible internal constructor(
        private val ctx: Context,
        private var label: String,
        open: Boolean,
        toggled: ((Boolean) -> Unit)?,
    ) : LinearLayout(ctx) {

        private val header: LinearLayout
        private val titleView: TextView

        /**
         * 标题行最右那个开关：**文字**「收起 / 展开」，不是三角。
         *
         * 原来这里画的是尖角字形（收起/展开各一个），日志盒右侧还并排着「查看全部」「清除」——用户把那个三角
         * 当成又一个「去别处看」的按钮（NYCD-186 现场）。图标表达不了「就地收起」，文字能；
         * 而且它自己就是那个「有展开没有收起」的出口。
         */
        private val toggle: TextView
        val body: LinearLayout

        /** 状态变化回调（日志盒用它把展开态记进界面偏好）。 */
        var toggled: ((Boolean) -> Unit)? = toggled
        var isOpen: Boolean = open
            private set

        init {
            orientation = VERTICAL
            header = LinearLayout(ctx).apply {
                orientation = HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                minimumHeight = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch)
                isClickable = true
                isFocusable = true
                setOnClickListener { setOpen(!isOpen) }
            }
            titleView = TextView(ctx).apply {
                text = label
                setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_title))
                setTextColor(ctx.getColor(R.color.nyc_text))
            }
            toggle = TextView(ctx).apply {
                setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_small))
                setTextColor(ctx.getColor(R.color.nyc_primary))
                gravity = Gravity.CENTER
                minHeight = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch)
                minWidth = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch)
                setPadding(
                    ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap), 0,
                    ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap), 0,
                )
                isClickable = true
                isFocusable = true
                setOnClickListener { setOpen(!isOpen) }
            }
            header.addView(titleView, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))
            header.addView(toggle)
            addView(header, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
            body = LinearLayout(ctx).apply { orientation = VERTICAL }
            addView(body, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
            apply(open)
        }

        fun setTitle(text: String) {
            label = text
            titleView.text = text
        }

        /**
         * 标题行右侧的动作（NYCD-186：日志盒标题行放「查看全部」「清除」）。
         *
         * 加在「收起/展开」**左边**：那个开关的位置是固定的，动作不许把它挤走（否则用户
         * 会在不同页面里找不同的位置）。
         * TextView 自己可点会吃掉点击，不会连带触发展开/收起。
         */
        fun addHeaderAction(text: String, onClick: () -> Unit): TextView {
            val action = TextView(ctx).apply {
                this.text = text
                setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_small))
                setTextColor(ctx.getColor(R.color.nyc_primary))
                gravity = Gravity.CENTER
                minHeight = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch)
                minWidth = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch)
                setPadding(ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap), 0, ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap), 0)
                isClickable = true
                isFocusable = true
                contentDescription = text
                setOnClickListener { onClick() }
            }
            header.addView(
                action,
                header.indexOfChild(toggle),
                LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT),
            )
            return action
        }

        fun setOpen(open: Boolean) {
            if (isOpen == open && body.visibility == (if (open) View.VISIBLE else View.GONE)) return
            isOpen = open
            apply(open)
            toggled?.invoke(open)
        }

        private fun apply(open: Boolean) {
            body.visibility = if (open) View.VISIBLE else View.GONE
            toggle.text = toggleLabel(open)
            toggle.contentDescription = toggleLabel(open) + label
            header.contentDescription = toggleLabel(open) + " " + label
        }

        /** 收起时写「展开」，展开时写「收起」——按钮上永远是**下一步能做的事**。 */
        private fun toggleLabel(open: Boolean): String = if (open) "收起" else "展开"
    }

    /**
     * 日志盒：标题行（标题 + 「查看全部」「清除」）+ 最近两行的固定预览（NYCD-196）。
     *
     * 以前它套着 [Collapsible]，标题行最右还有一个「展开/收起」：那个按钮与「查看全部」是同一件事
     * （都是「多看一点日志」），用户 2026-12-08 报的就是这条重复。现在没有折叠开关，也没有展开态 ——
     * 盒子固定两行，「看全程」只有「查看全部」一条路，于是也不存在「打开了关不掉」的那个状态。
     *
     * 深色底是刻意的：日志是「机器说的话」，与页面上的产品文字要在视觉上分开；
     * 而它压在浅色页面上，深底也让每一行都读得清。
     */
    class LogBox internal constructor(context: Context, title: String) {

        private val ctx: Context = context
        private val root = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        private val header = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = context.resources.getDimensionPixelSize(R.dimen.nyc_touch)
        }
        private val textView = TextView(context).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_PX, context.resources.getDimension(R.dimen.nyc_text_small))
            setTextColor(context.getColor(R.color.nyc_log_ink))
            typeface = Typeface.MONOSPACE
            setPadding(
                context.resources.getDimensionPixelSize(R.dimen.nyc_space_gap),
                context.resources.getDimensionPixelSize(R.dimen.nyc_space_gap),
                context.resources.getDimensionPixelSize(R.dimen.nyc_space_gap),
                context.resources.getDimensionPixelSize(R.dimen.nyc_space_gap),
            )
            setBackgroundColor(context.getColor(R.color.nyc_log_bg))
            maxLines = LogBoxActions.PREVIEW_LINES
            ellipsize = TextUtils.TruncateAt.END
        }
        val view: View get() = root

        init {
            header.addView(
                TextView(context).apply {
                    text = title
                    setTextSize(TypedValue.COMPLEX_UNIT_PX, context.resources.getDimension(R.dimen.nyc_text_title))
                    setTextColor(context.getColor(R.color.nyc_text))
                },
                LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
            )
            root.addView(
                header,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                ),
            )
            root.addView(
                textView,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                ),
            )
        }

        fun setText(text: String) {
            textView.text = text
        }

        /** 标题行右侧的动作：日志盒的「查看全部」「清除」走这里（加在标题右边，位置不变）。 */
        fun addHeaderAction(text: String, onClick: () -> Unit): TextView {
            val action = TextView(ctx).apply {
                this.text = text
                setTextSize(TypedValue.COMPLEX_UNIT_PX, ctx.resources.getDimension(R.dimen.nyc_text_small))
                setTextColor(ctx.getColor(R.color.nyc_primary))
                gravity = Gravity.CENTER
                minHeight = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch)
                minWidth = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch)
                setPadding(ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap), 0, ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap), 0)
                isClickable = true
                isFocusable = true
                contentDescription = text
                setOnClickListener { onClick() }
            }
            header.addView(action, LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT,
            ))
            return action
        }
    }

    /**
     * 状态徽标：圆点 + 12sp 文字，胶囊描边（规格 §3 `status-badge`）。
     *
     * 圆点与文字同一语气：连接中/已连接/失败/未连接各一色。语气由 [AppShell.toneFor] 给，
     * 界面不自己判状态 —— 否则顶部徽标与底部状态条迟早会各说一套。
     */
    class StatusBadge internal constructor(context: Context) : LinearLayout(context) {

        private val ctx: Context = context
        private val dot = View(context)
        private val label = TextView(context)

        init {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = ctx.getDrawable(R.drawable.bg_badge)
            setPadding(
                ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap),
                ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap) / 2,
                ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap),
                ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap) / 2,
            )
            minimumHeight = ctx.resources.getDimensionPixelSize(R.dimen.nyc_touch) - 16
            addView(dot, LayoutParams(
                ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap),
                ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap),
            ).apply { rightMargin = ctx.resources.getDimensionPixelSize(R.dimen.nyc_space_gap) / 2 })
            label.setTextSize(
                TypedValue.COMPLEX_UNIT_PX,
                ctx.resources.getDimension(R.dimen.nyc_text_small),
            )
            addView(label)
            show(AppShell.badgeLabel(ConnectScreen.Phase.IDLE), AppShell.Tone.NEUTRAL)
        }

        fun show(text: String, tone: AppShell.Tone) {
            val toneColor = when (tone) {
                AppShell.Tone.NEUTRAL -> ctx.getColor(R.color.nyc_text_muted)
                AppShell.Tone.PRIMARY -> ctx.getColor(R.color.nyc_primary)
                AppShell.Tone.SUCCESS -> ctx.getColor(R.color.nyc_success)
                AppShell.Tone.DANGER -> ctx.getColor(R.color.nyc_danger)
            }
            label.text = text
            label.setTextColor(
                if (tone == AppShell.Tone.NEUTRAL) ctx.getColor(R.color.nyc_text_muted) else toneColor,
            )
            dot.background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(toneColor)
            }
        }
    }
}
