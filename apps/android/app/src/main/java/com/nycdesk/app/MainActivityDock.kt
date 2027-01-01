@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.app.*
import android.content.*
import android.graphics.*
import android.graphics.drawable.*
import android.text.*
import android.util.Log
import android.util.TypedValue
import android.view.*
import android.view.animation.*
import android.view.inputmethod.*
import android.widget.*
import com.nycdesk.app.input.*
import com.nycdesk.app.net.*
import com.nycdesk.app.session.*
import com.nycdesk.app.session.state.*
import com.nycdesk.app.view.*
import java.util.*
import kotlin.math.*

/**
 * 归一化锚点拖动的**唯一**安装器（鼠标面板与底栏共用）。
 *
 * 手势：按下跟手移动，松手**停在放手的地方**（离边缘 8dp 以内才吸边），并把结果归一化后
 * 交给调用方落盘。位移按 rawX/rawY 算（屏幕坐标），不按 View 内坐标：拖动过程中 View 自己
 * 在动，用它自己的坐标系算会让「手指不动、面板自己滑走」—— 位移与位置互为参照的经典自激。
 *
 * [startDelayMs] 决定**怎么起步**，两条路各有理由：
 *   * 鼠标面板传 0：越过 slop 就拖。它有一块明显的掌托空白，按在控件上是点击、按在空白上
 *     是拖动，两者不打架。
 *   * 底栏传 [ViewConfiguration.getLongPressTimeout]：**长按起步**。底栏每一个像素都是按钮
 *     （7 枚槽位 + 内部 padding），普通按下即拖会让「手抖 10dp」变成「工具条挪了位、按钮没
 *     点到」；而 360dp 宽的竖屏也再塞不下一条专门的拖动手柄（7×48dp 已占满，见
 *     [SessionDock.SLOT_MAX]）。
 *
 * [onTap] 是轻点（长按没触发、也没移动）时的回调；返回 true 表示这一下已经被它吃掉，
 * 否则交给控件自己的 click（底栏的点击只写在 OnClickListener 一处，这里再切一次就会「点一下又弹回去」）。
 */
@Suppress("LongParameterList") // 拖动/吸边/轻点三套回调与锚点读写一起注入，拆参数只会把同一个面板状态拆散。
internal fun MainActivity.installAnchoredDrag(
    handle: View,
    target: () -> View?,
    anchorRead: () -> ToolbarAnchor,
    anchorWrite: (ToolbarAnchor) -> Unit,
    place: () -> Unit,
    draggingWrite: (Boolean) -> Unit,
    startDelayMs: Long,
    onTap: ((Float, Float) -> Boolean)? = null,
) {
    var downRawX = 0f
    var downRawY = 0f
    var startLeft = 0
    var startTop = 0
    var moving = false
    var started = false
    val slop = dp(DRAG_SLOP_DP).toFloat()
    val arm = Runnable {
        started = true
        draggingWrite(true)
        handle.performHapticFeedback(android.view.HapticFeedbackConstants.LONG_PRESS)
    }
    handle.setOnTouchListener { v, event ->
        val host = target() ?: return@setOnTouchListener false
        val lp = host.layoutParams as? FrameLayout.LayoutParams
            ?: return@setOnTouchListener false
        when (event.actionMasked) {
            android.view.MotionEvent.ACTION_DOWN -> {
                downRawX = event.rawX
                downRawY = event.rawY
                startLeft = lp.leftMargin
                startTop = lp.topMargin
                moving = false
                started = false
                if (startDelayMs <= 0) {
                    started = true
                    draggingWrite(true)
                } else {
                    handle.postDelayed(arm, startDelayMs)
                }
                true
            }
            android.view.MotionEvent.ACTION_MOVE -> {
                val dx = event.rawX - downRawX
                val dy = event.rawY - downRawY
                if (started && !moving && hypot(dx, dy) > slop) moving = true
                if (moving) {
                    // 拖动全程只夹在 stage 内：松手位置就是最终位置（8dp 内才吸边）。
                    // 夹取按 host（整条底栏）算，不按手柄 v 算 —— 从任一小按钮拖都不许把整条拖出屏。
                    val hostW = maxOf(host.width, v.width)
                    val hostH = maxOf(host.height, v.height)
                    lp.leftMargin = (startLeft + dx).roundToInt()
                        .coerceIn(0, (stage.width - hostW).coerceAtLeast(0))
                    lp.topMargin = (startTop + dy).roundToInt()
                        .coerceIn(0, (stage.height - hostH).coerceAtLeast(0))
                    host.layoutParams = lp
                }
                true
            }
            android.view.MotionEvent.ACTION_UP -> {
                handle.removeCallbacks(arm)
                draggingWrite(false)
                if (moving && host.width > 0 && host.height > 0) {
                    anchorWrite(
                        FloatingToolbar.normalize(
                            lp.leftMargin + host.width / 2,
                            lp.topMargin + host.height / 2,
                            host.width, host.height, stage.width, stage.height,
                            dp(UiPalette.MARGIN_DP), dp(TOOLBAR_SNAP_DP), anchorRead(),
                        ),
                    )
                    place()
                } else if (onTap?.invoke(event.x, event.y) != true) {
                    // 轻点一律交回控件自己：状态切换只写在 OnClickListener 一处。
                    v.performClick()
                }
                true
            }
            android.view.MotionEvent.ACTION_CANCEL -> {
                handle.removeCallbacks(arm)
                draggingWrite(false)
                if (moving) place()
                true
            }
            else -> false
        }
    }
}

/**
 * 浮动鼠标控制器：一只画出来的小鼠标（形状与面积见 [MousePanelLayout]）。
 *
 * 三颗按键走**同一个** [toggleMouseButton]（同一个 ButtonLatch），所以面板与抽屉里的
 * 锁存行天然一致；中缝的 ▲/▼ 是滚轮，走 [SessionClient.sendWheel] —— 与手势滚轮同一条
 * 通道、同一份格宽，落点是光标当前所在的归一化坐标。它是唯一还浮着的一块（可拖）。
 */
internal fun MainActivity.buildMousePanel(): MousePanelView {
    panelAnchor = loadPanelAnchor()
    val panel = MousePanelView(this).apply {
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { gravity = Gravity.TOP or Gravity.START }
        contentDescription = "鼠标控制面板"
        visibility = View.GONE
        onToggleButton = { button -> toggleMouseButton(button) }
        onClose = { closeMousePanel() }
        onWheelNotch = { direction -> sendPanelWheel(direction) }
    }
    mousePanel = panel
    panel.renderLatched(mouseButtons.held)

    // 拖动：三颗键与两个箭头各自吃点/吃按住，按在掌托与中缝空白处才移动面板
    // （子控件先拿到触摸，所以「控件可点、空白可拖」互不抢手势）。
    panel.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeMousePanel() }
    installAnchoredDrag(
        handle = panel,
        target = { mousePanel },
        anchorRead = { panelAnchor },
        anchorWrite = { next ->
            panelAnchor = next
            if (panel.width > 0 && panel.height > 0) {
                panelWidth = panel.width
                panelHeight = panel.height
            }
            persistPanelAnchor()
        },
        place = { placeMousePanel() },
        draggingWrite = { panelDragging = it },
        startDelayMs = 0,
        onTap = { x, y -> panel.tryBackgroundTap(x, y) },
    )
    panel.post { placeMousePanel() }
    return panel
}

/**
 * 中缝箭头出的一格滚轮：与手势滚轮同一条 [SessionClient.sendWheel]，只是方向由按钮给定。
 *
 * 落点用 [lastPoint]（输入面每次落点/移动都会更新它）—— 那正是「光标当前在哪」，
 * 而滚轮的语义是「滚光标底下的那块内容」，不是滚面板。
 */
internal fun MainActivity.sendPanelWheel(direction: Int) {
    val delta = WheelFeel.notchDelta(direction)
    Log.i(
        "NYCDESK",
        "panel_out=wheel dir=" + (if (direction > 0) "up" else "down") +
            " delta=" + delta + " at=" + lastPoint.x + "," + lastPoint.y,
    )
    verticalWheel(delta, lastPoint.x, lastPoint.y)
}

/** 面板的显示/隐藏：与工具条的收起态一样是持久化的（用户不想每次都重新打开）。 */
/**
 * 面板上的 ✕：**先松开所有被锁存的键，再收起面板**。
 *
 * 顺序不能反：面板一收起，锁存状态就没有任何界面上还能用它，远端会留着一个永远按着的键。
 * 松手是幂等的，没锁存时什么都不发。
 */
internal fun MainActivity.closeMousePanel() {
    releaseMouseButtons("panel_close")
    applyOverlay(SessionOverlay.NONE, "close_mouse")
}

/** 按锚点把面板摆进 stage（与工具条同一套几何，只是尺寸不同）。 */
internal fun MainActivity.placeMousePanel() {
    val panel = mousePanel ?: return
    if (!isStageInitialized()) return
    if (panelDragging) return
    if (panel.width > 0 && panel.height > 0) {
        panelWidth = panel.width
        panelHeight = panel.height
    }
    if (panelWidth <= 0 || panelHeight <= 0) return
    if (stage.width <= 0 || stage.height <= 0) return
    val pos = FloatingToolbar.place(
        panelAnchor, panelWidth, panelHeight,
        stage.width, stage.height, dp(UiPalette.MARGIN_DP),
    )
    val lp = panel.layoutParams as? FrameLayout.LayoutParams ?: return
    if (lp.leftMargin == pos.left && lp.topMargin == pos.top) return
    lp.leftMargin = pos.left
    lp.topMargin = pos.top
    panel.layoutParams = lp
    Log.i(
        "NYCDESK",
        "panel_rect=" + pos.left + "," + pos.top + "," + panelWidth + "x" + panelHeight +
            " anchor=" + panelAnchor.xFraction + "," + panelAnchor.yFraction +
            " open=" + !panelAnchor.collapsed + " stage=" + stage.width + "x" + stage.height,
    )
}

internal fun MainActivity.loadPanelAnchor(): ToolbarAnchor {
    val raw = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).getString(KEY_MOUSE_PANEL_ANCHOR, null)
        ?: return PANEL_ANCHOR_DEFAULT
    return ToolbarAnchor.decode(raw)
}

internal fun MainActivity.persistPanelAnchor() {
    prefs().edit().putString(KEY_MOUSE_PANEL_ANCHOR, panelAnchor.encode()).apply()
}

// ---------- 常驻底栏与四块面板（NYCD-142：重建归类与布局） ----------

/**
 * 建常驻底栏：尺寸由形状决定（[SessionDockLayout.bar]），位置由 [dockAnchor] 决定（默认右下）。
 *
 * 第一行 7 枚槽位由 [SessionDock.slots] 决定（顺序、图标、读屏文案、上限都在那边，有单测）；
 * 第二行 5 枚快捷动作由 [SessionDock.quickActions] 决定（与抽屉同一分发），可整行折叠
 * （默认展开，状态记在 prefs）。折叠钮是独立的 32dp 小钮，不占槽位格。
 *
 * 拖动：每一枚槽位 / 快捷动作 / 折叠钮都**长按起步**（见 [installAnchoredDrag]）把整条底栏
 * 挪走。整条可拖、但必须长按，是因为底栏上没有任何空白区域可以当手柄。
 *
 * 底栏与折叠钮一起进 stage（折叠钮后加、在底栏之上，断线浮层再压在它们之上）。
 */
internal fun MainActivity.buildDock() {
    val bar = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        background = surfaceBackground(UiPalette.RADIUS_DP)
        clipToOutline = true
        contentDescription = "会话底栏（长按任意按钮可拖动整条底栏）"
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { gravity = Gravity.TOP or Gravity.START }
    }
    dockAnchor = loadDockAnchor()
    dockQuickExpanded = loadDockQuickFold().expanded
    dock = bar
    rebuildDockSlots(bar)
    val collapse = buildDockCollapse()
    dockCollapse = collapse
    bar.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
        placeDockCollapse()
        placeDirectBar()
    }
    stage.addView(bar)
    stage.addView(collapse)
    updateDockCollapse()
}

/**
 * 按当前方向重建底栏两行（竖屏两行横排、横屏两列竖排）。
 *
 * 为什么整排重建而不是只改 orientation：槽位的宽度分配在两个方向上是两种 layoutParams
 * （横排是 weight 撑宽、竖排是 weight 撑高），只改方向会让「竖屏横排的那套尺寸」留在
 * 竖排里，结果是一列很宽的方块。第二行 5 枚固定 48dp 格居中（不参与 weight），
 * 折叠钮是 stage 上的独立小钮（见 [buildDockCollapse]），位置由 [placeDockCollapse] 摆。
 */
internal fun MainActivity.rebuildDockSlots(bar: LinearLayout) {
    val portrait = portrait()
    val density = resources.displayMetrics.density
    bar.orientation = if (portrait) LinearLayout.VERTICAL else LinearLayout.HORIZONTAL
    bar.removeAllViews()
    dockSlots.clear()
    dockSlotLabels.clear()
    dockSlotIcons.clear()
    dockQuickTiles.clear()
    dockQuickValues.clear()
    val primary = LinearLayout(this).apply {
        orientation = if (portrait) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
        layoutParams = if (portrait) {
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        } else {
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
        }
    }
    for (slot in SessionDock.slots(unlockLabel = remoteUnlock.gateLabel())) {
        val tile = buildDockSlot(slot)
        val lp = if (portrait) {
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
        } else {
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        primary.addView(tile, lp)
    }
    bar.addView(primary)
    val quickRow = LinearLayout(this).apply {
        orientation = if (portrait) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
        gravity = Gravity.CENTER
        layoutParams = if (portrait) {
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        } else {
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
        }
    }
    val cell = UiPalette.px(UiPalette.SLOT_DP, density)
    for (action in SessionDock.quickActions()) {
        val tile = buildDockQuickTile(action)
        val lp = if (portrait) {
            LinearLayout.LayoutParams(cell, ViewGroup.LayoutParams.MATCH_PARENT)
        } else {
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, cell)
        }
        quickRow.addView(tile, lp)
    }
    bar.addView(quickRow)
    dockQuickRow = quickRow
    quickRow.visibility = if (dockQuickExpanded) View.VISIBLE else View.GONE
    // 转屏重建底栏时，抽屉行里已经投影好的当前值/读屏描述/忙态是唯一真相，直接抄给新块。
    for (action in SessionDock.quickActions()) {
        dockQuickValues[action.id]?.text = dockRowValues[action.id]?.text ?: ""
        dockQuickTiles[action.id]?.contentDescription =
            dockRows[action.id]?.contentDescription ?: action.description
        dockRows[action.id]?.alpha?.let { dockQuickTiles[action.id]?.alpha = it }
    }
    updateDockStates()
}

/**
 * 一枚槽位：图标为主、下面一行小字（用户 2026-12-04 的原话是「图标为主、文字为辅」）。
 *
 * 整块就是按钮 —— 点击目标不小于 [UiPalette.TOUCH_DP]，读屏读的是
 * [SessionDock.Slot.description]（图标与字都标成不入无障碍树，免得同一句话被念两遍）。
 */
internal fun MainActivity.buildDockSlot(slot: SessionDock.Slot): View {
    val tile = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        gravity = Gravity.CENTER
        background = dockTileBackground(active = false)
        contentDescription = slot.description
        isClickable = true
        isFocusable = true
    }
    val icon = ImageView(this).apply {
        setImageResource(iconRes(slot.icon))
        setColorFilter(UiPalette.INK_ARGB, PorterDuff.Mode.SRC_IN)
        importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        layoutParams = LinearLayout.LayoutParams(dp(20), dp(20))
    }
    val label = TextView(this).apply {
        text = slot.label
        textSize = 9f
        gravity = Gravity.CENTER
        setTextColor(UiPalette.INK_MUTED_ARGB)
        importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        setPadding(0, dp(2), 0, 0)
    }
    tile.addView(icon)
    tile.addView(label)
    tile.setOnClickListener { onDockSlotTapped(slot.id) }
    installDockDrag(tile)
    dockSlots[slot.id] = tile
    dockSlotIcons[slot.id] = icon
    dockSlotLabels[slot.id] = label
    return tile
}

/**
 * 底栏上任一按钮的长按拖动（槽位 / 快捷动作 / 折叠钮共用）：长按起步把整条底栏挪走。
 * 底栏上没有空白可以当手柄（每一枚都是按钮），长按起步避免「手抖 10dp 变拖走」。
 */
internal fun MainActivity.installDockDrag(handle: View) {
    installAnchoredDrag(
        handle = handle,
        target = { dock },
        anchorRead = { dockAnchor },
        anchorWrite = { next ->
            dockAnchor = next
            persistDockAnchor()
        },
        place = { placeSheet() },
        draggingWrite = { dockDragging = it },
        startDelayMs = ViewConfiguration.getLongPressTimeout().toLong(),
    )
}

/**
 * 第二行的一枚快捷动作：点击走与「更多」抽屉**同一份**分发 [onDrawerRowTapped]，
 * 状态小字/读屏描述由 [setDockRowValue] / [setDockRowContentDescription] 同步，
 * 高亮由 [refreshQuickStates] 从状态机推。长按同样拖动整条底栏。
 */
internal fun MainActivity.buildDockQuickTile(action: SessionDock.QuickAction): View {
    val tile = QuickDockTile(this, action).apply {
        contentDescription = action.description
        background = dockTileBackground(active = false)
        setOnClickListener {
            Log.i("NYCDESK", "quick_action=" + action.id)
            onDrawerRowTapped(action.id)
        }
    }
    installDockDrag(tile)
    dockQuickTiles[action.id] = tile
    dockQuickValues[action.id] = tile.valueView
    return tile
}

/**
 * 第二行快捷动作块：名字 10sp + 当前值 8sp 上下两行，48dp × 48dp 格（[UiPalette.SLOT_DP]）。
 * 名字与抽屉行同源；当前值与高亮由 [render] 落字/上色（状态机是唯一真相）。
 */
class QuickDockTile(context: Context, action: SessionDock.QuickAction) : LinearLayout(context) {
    val labelView: TextView = TextView(context)
    val valueView: TextView = TextView(context)

    init {
        orientation = VERTICAL
        gravity = Gravity.CENTER
        isClickable = true
        isFocusable = true
        labelView.apply {
            text = action.label
            textSize = 10f
            gravity = Gravity.CENTER
            setTextColor(UiPalette.INK_ARGB)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        valueView.apply {
            text = ""
            textSize = 8f
            gravity = Gravity.CENTER
            setTextColor(UiPalette.INK_MUTED_ARGB)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        addView(labelView, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        addView(valueView, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
    }

    /** 当前值与高亮一起落地：小字写状态，高亮用强调色（描边底由调用方换）。 */
    fun render(value: String, active: Boolean) {
        valueView.text = value
        labelView.setTextColor(if (active) UiPalette.ACCENT_ARGB else UiPalette.INK_ARGB)
        valueView.setTextColor(if (active) UiPalette.ACCENT_ARGB else UiPalette.INK_MUTED_ARGB)
    }
}

/** 折叠钮：32dp 小钮（[UiPalette.CONTROL_DP]），不是 slot、不占 48dp 格；位置由 [placeDockCollapse] 摆。 */
internal fun MainActivity.buildDockCollapse(): TextView {
    val size = UiPalette.px(UiPalette.CONTROL_DP, resources.displayMetrics.density)
    val button = TextView(this).apply {
        textSize = 14f
        gravity = Gravity.CENTER
        setTextColor(UiPalette.INK_ARGB)
        background = surfaceBackground(UiPalette.RADIUS_TILE_DP)
        isClickable = true
        isFocusable = true
        layoutParams = FrameLayout.LayoutParams(size, size).apply { gravity = Gravity.TOP or Gravity.START }
        setOnClickListener { toggleDockQuickRow() }
    }
    installDockDrag(button)
    return button
}

/** 第二行折叠状态：从 prefs 读回（没存过 → 默认展开）。 */
internal fun MainActivity.loadDockQuickFold(): SessionDock.QuickFold =
    SessionDock.QuickFold.decode(
        if (prefs().contains(KEY_DOCK_QUICK_EXPANDED)) {
            prefs().getBoolean(KEY_DOCK_QUICK_EXPANDED, SessionDock.QuickFold.DEFAULT_EXPANDED)
        } else {
            null
        },
    )

/** 点折叠钮：切换第二行、写 prefs、重排底栏与抽屉几何。 */
internal fun MainActivity.toggleDockQuickRow() {
    val next = SessionDock.QuickFold(dockQuickExpanded).toggled()
    dockQuickExpanded = next.expanded
    prefs().edit().putBoolean(KEY_DOCK_QUICK_EXPANDED, next.expanded).apply()
    applyDockQuickExpanded()
    Log.i("NYCDESK", "dock_quick_expanded=" + next.expanded)
}

/** 把第二行的显隐落到视图并重排（底栏变单行/两行，抽屉几何跟着变）。 */
internal fun MainActivity.applyDockQuickExpanded() {
    dockQuickRow?.visibility = if (dockQuickExpanded) View.VISIBLE else View.GONE
    updateDockCollapse()
    placeSheet()
}

/** 折叠钮的箭头与读屏文案：竖屏上下收展、横屏左右收展。 */
internal fun MainActivity.updateDockCollapse() {
    val button = dockCollapse ?: return
    val portrait = portrait()
    button.text = when {
        portrait && dockQuickExpanded -> "▴"
        portrait -> "▾"
        dockQuickExpanded -> "◂"
        else -> "▸"
    }
    button.contentDescription = if (dockQuickExpanded) "收起第二行快捷动作" else "展开第二行快捷动作"
}

/** 按底栏矩形摆折叠钮（展开时在第二行端头，折叠时贴底栏角、落在抽屉那一侧）。 */
@Suppress("ComplexCondition") // 同 placeSheet：四边与尺寸一起判，避免只改一边时漏排。
internal fun MainActivity.placeDockCollapse(bar: DockRect) {
    val button = dockCollapse ?: return
    val density = resources.displayMetrics.density
    val rect = SessionDockLayout.collapse(stage.width, stage.height, density, bar, dockShape())
    val lp = button.layoutParams as? FrameLayout.LayoutParams ?: return
    if (lp.width != rect.width || lp.height != rect.height ||
        lp.leftMargin != rect.left || lp.topMargin != rect.top
    ) {
        lp.width = rect.width
        lp.height = rect.height
        lp.leftMargin = rect.left
        lp.topMargin = rect.top
        button.layoutParams = lp
    }
    updateDockCollapse()
}

/** 底栏拖动时（layout 回调）按底栏当下位置重摆折叠钮，折叠钮跟着整条走。 */
internal fun MainActivity.placeDockCollapse() {
    val view = dock ?: return
    val lp = view.layoutParams as? FrameLayout.LayoutParams ?: return
    if (view.width <= 0 || view.height <= 0) return
    placeDockCollapse(
        DockRect(lp.leftMargin, lp.topMargin, lp.leftMargin + view.width, lp.topMargin + view.height),
    )
}

/** 当前底栏形状：第一行 7 槽 + 第二行 5 快捷动作（展开/折叠由 [dockQuickExpanded] 决定）。 */
internal fun MainActivity.dockShape(): DockShape = DockShape(
    slots = SessionDock.slots().size,
    quickActions = SessionDock.QUICK_IDS.size,
    expanded = dockQuickExpanded,
)

/**
 * 底栏槽位被点：键盘 / 文件 / 鼠标 / 声音 / 摄像头 / 解锁 / 更多各自一件事，**点一次就到位**。
 *
 * 三个开关里有两条是「立即执行的一次性动作」，不是面板：
 *   * 声音 / 摄像头：发控制消息，状态只认回执（见 [MediaSwitches]）；
 *   * 解锁：不可用时**当场说原因**（[RemoteUnlockState.gateReason]），不静默压灰 ——
 *     用户 2026-12-05 的原话是「服务不可用时按钮要显式说明原因而不是静默变灰」。
 */
internal fun MainActivity.onDockSlotTapped(id: String) {
    when (id) {
        // 用户 2026-12-15：这三枚要放进浮动工具条里，且点了必须有实际动作。
        SessionDock.SCREENSHOT -> captureRemoteScreenshot()
        SessionDock.RECORD -> toggleScreenRecording()
        SessionDock.LOCK_SCREEN -> onLockScreenTapped()
        SessionDock.UNLOCK -> onUnlockSlotTapped()
        // 直连开着时这一枚是模式开关的另一头：退直连、回缓冲面板（面板头部的「直连」是另一半）。
        SessionDock.KEYBOARD -> if (keyboardDirect) {
            // 直连开着：这一枚只管把 IME 拉起来（模式不变）；回缓冲走键条标签上的「直连」。
            showDirectIme("dock_keyboard")
        } else {
            applyOverlay(overlay.tap(id), "dock_" + id)
        }
        else -> applyOverlay(overlay.tap(id), "dock_" + id)
    }
}

/**
 * 面板可见性的**唯一**落地点：从 [SessionOverlay] 推出来，五块一起摆。
 *
 * 一次点击只改这一处状态，界面就不会出现「两块同时开着」或「按钮说不开、其实开着」。
 * 收起键盘时顺手清焦点、收输入法、抬起远端按键；收起鼠标面板时松开锁存键 ——
 * 这两条收尾与改前逐字节相同，只是入口从「各自的开合函数」收成了这一个。
 */
internal fun MainActivity.applyOverlay(next: SessionOverlay, reason: String) {
    val previous = overlay
    overlay = next
    if (previous.keyboard && !next.keyboard) {
        keyboardPanel?.field?.clearFocus()
        hideIme()
        // 收起时特殊键行一起藏起来：锁存的 Ctrl/Alt 不再有任何地方显示它，
        // 留着就是「看不见但按着」（COL-86 的同一条理由）。
        releaseAllKeys("keyboard_closed")
    }
    if (previous.mouse && !next.mouse) releaseMouseButtons("panel_close")

    showSheet(moreSheet, SessionDock.MORE)
    showSheet(detailSheet, SessionDock.DETAIL)
    showSheet(keyboardPanel, SessionDock.KEYBOARD)

    mousePanel?.let { panel ->
        panelAnchor = panelAnchor.withCollapsed(!next.mouse)
        panel.visibility = if (next.mouse) View.VISIBLE else View.GONE
        if (next.mouse) panel.post { placeMousePanel() }
    }

    if (next.detail) {
        refreshInfoPanel()
        startInfoTicker()
    } else if (previous.detail) {
        // 读数随面板一起停：后台每 1Hz 刷一块看不见的文字只是白烧电。
        stopInfoTicker()
    }
    if (next.keyboard) keyboardPanel?.post { focusKeyboardField() }

    updateDockStates()
    placeSheet()
    Log.i("NYCDESK", "overlay open=" + (overlay.openId ?: "none") + " reason=" + reason)
}

/**
 * 让某一块面板「该可见就淡入、该收起就淡出」。进出都 [UiPalette.ANIM_MS]，
 * 缓动是 ease-out（`DecelerateInterpolator` / `AccelerateInterpolator`），**不过冲** ——
 * 用户明说不要弹跳。
 */
internal fun MainActivity.showSheet(sheet: View?, id: String) {
    if (sheet == null) return
    if (overlay.isOpen(id)) {
        if (sheet.visibility == View.VISIBLE) return
        sheet.animate().cancel()
        val offset = dp(UiPalette.SHEET_GAP_DP).toFloat()
        sheet.alpha = 0f
        sheet.translationY = if (portrait()) offset else 0f
        sheet.translationX = if (portrait()) 0f else offset
        sheet.visibility = View.VISIBLE
        sheet.animate()
            .alpha(1f)
            .translationY(0f)
            .translationX(0f)
            .setDuration(UiPalette.ANIM_MS)
            .setInterpolator(DecelerateInterpolator())
            .start()
    } else if (sheet.visibility == View.VISIBLE) {
        sheet.animate().cancel()
        sheet.animate()
            .alpha(0f)
            .setDuration(UiPalette.ANIM_MS)
            .setInterpolator(AccelerateInterpolator())
            .withEndAction {
                // 淡出这 200ms 里用户可能又点开了它：那时 alpha 已经被新的一次淡入接管。
                if (!overlay.isOpen(id)) {
                    sheet.visibility = View.GONE
                    sheet.alpha = 1f
                }
            }
            .start()
    }
}

/** 「文件管理…」入口：全屏页由 Activity 打开（它管页面 z 序与返回键）。 */
internal fun MainActivity.openFileManager() {
    fileManagerPage.openManager()
}

/** 底栏的状态投影：哪一枚生效中（强调色 + 描边）、文件活动计数、三个开关的小字、第二行快捷动作高亮。 */
internal fun MainActivity.updateDockStates() {
    setSlotActive(SessionDock.KEYBOARD, overlay.keyboard)
    setSlotActive(SessionDock.MOUSE, overlay.mouse || mouseButtons.held != null)
    setSlotActive(SessionDock.MORE, overlay.more)
    // 倍数读数落在「适应屏幕」这一行（抽屉行与第二行快捷动作的小字同一份值）。
    setDockRowValue(SessionDock.ROW_FIT, currentZoomLabel())
    refreshQuickStates()
    applyUnlockUi()
    applyMediaUi()
    recorderHost.renderScreenRecord()
}

/** 底栏「录像」槽的状态投影：录制中 = 红色停止方块 + 红字/红边，空闲恢复原图标与说明。 */
internal fun MainActivity.applyScreenRecordUi(ui: SessionDock.RecordUi) {
    val slot = dockSlots[SessionDock.RECORD] ?: return
    val icon = dockSlotIcons[SessionDock.RECORD]
    icon?.setImageResource(iconRes(ui.icon))
    icon?.setColorFilter(ui.colorArgb, PorterDuff.Mode.SRC_IN)
    dockSlotLabels[SessionDock.RECORD]?.setTextColor(if (ui.recording) ui.colorArgb else UiPalette.INK_MUTED_ARGB)
    slot.background = dockTileBackground(ui.recording, if (ui.recording) UiPalette.DANGER_ARGB else UiPalette.ACCENT_ARGB)
    slot.contentDescription = ui.description
}

/** 一枚槽位的两种外观：生效中 = 强调色图标 + 描边；其余 = 前景色 + 透明底。 */
internal fun MainActivity.setSlotActive(id: String, active: Boolean) {
    dockSlots[id]?.background = dockTileBackground(active)
    val color = if (active) UiPalette.ACCENT_ARGB else UiPalette.INK_ARGB
    dockSlotIcons[id]?.setColorFilter(color, PorterDuff.Mode.SRC_IN)
    dockSlotLabels[id]?.setTextColor(if (active) UiPalette.ACCENT_ARGB else UiPalette.INK_MUTED_ARGB)
}

/** 第二行快捷动作的外观：生效中 = 强调色小字 + 描边底；其余 = 前景色 + 透明底。 */
internal fun MainActivity.setQuickActive(id: String, active: Boolean) {
    val tile = dockQuickTiles[id] ?: return
    tile.background = dockTileBackground(active)
    (tile as? QuickDockTile)?.render(dockQuickValues[id]?.text?.toString().orEmpty(), active)
}

/** 第二行快捷动作的状态刷新（[updateDockStates] 与状态 setter 共用同一入口）。 */
internal fun MainActivity.refreshQuickStates() {
    for (id in SessionDock.QUICK_IDS) setQuickActive(id, quickActiveFor(id))
    setDockRowValue(
        SessionDock.ROW_LATCH_LEFT,
        if (mouseButtons.held == MouseButtons.LEFT) "按着" else "松开",
    )
    setDockRowValue(
        SessionDock.ROW_LATCH_MIDDLE,
        if (mouseButtons.held == MouseButtons.MIDDLE) "按着" else "松开",
    )
}

/** 快捷动作高亮的状态来源：隐私屏 on / 左键与中键 latched。 */
internal fun MainActivity.quickActiveFor(id: String): Boolean = SessionDock.quickActionActive(
    id,
    privacyOn = remoteControl.snapshot().privacyOn,
    leftLatched = mouseButtons.held == MouseButtons.LEFT,
    middleLatched = mouseButtons.held == MouseButtons.MIDDLE,
)

/** 当前倍数，两位小数：`1.00x` 与 `1.40x` 的差别必须看得出来（.1f 会把它抹平）。 */
internal fun MainActivity.currentZoomLabel(): String = String.format(Locale.US, "%.2fx", viewport.scale)

/** 竖屏（高 ≥ 宽）—— 底栏贴底；横屏贴右侧。stage 还没测量时按竖屏算。 */
internal fun MainActivity.portrait(): Boolean =
    !isStageInitialized() || stage.width <= 0 ||
        SessionDockLayout.isPortrait(stage.width, stage.height)

/**
 * 底栏与四块面板落位。
 *
 * 底栏：尺寸只由形状决定（[SessionDockLayout.bar]：7 槽 + 可折叠第二行），位置由 [dockAnchor] 算
 * （[FloatingToolbar.place]，与鼠标面板同一套）。转屏、换尺寸（含系统把 stage 压矮）都走
 * 这一条 —— 归一化锚点在这里自动重新展开成像素。沉浸式下 IME 浮在 stage 上、不压矮
 * stage：键盘面板与直连键条由 [placeKeyboardPanel] / [placeDirectBar] 按 IME 浮层单独重摆。
 * 拖动过程中跳过重排：否则 stage 的 layout 回调会在每个 MOVE 之后把底栏拽回原位。
 * 折叠钮按底栏矩形单独摆（[placeDockCollapse]）；抽屉按 [SessionDockLayout.footprint]
 * （底栏 + 折叠钮）避让，展开/折叠都压不住它们。
 */
@Suppress("ComplexCondition") // 四边与尺寸同时相等才跳过重排，拆开会让「只改了一边」漏掉。
internal fun MainActivity.placeSheet() {
    if (!isStageInitialized()) return
    val stageW = stage.width
    val stageH = stage.height
    if (stageW <= 0 || stageH <= 0) return
    val density = resources.displayMetrics.density
    val shape = dockShape()
    val size = SessionDockLayout.bar(stageW, stageH, density, shape)
    val margin = dp(UiPalette.MARGIN_DP)
    val pos = FloatingToolbar.place(dockAnchor, size.width, size.height, stageW, stageH, margin)
    val bar = DockRect(pos.left, pos.top, pos.left + size.width, pos.top + size.height)
    dock?.let { view ->
        val wantPortrait = SessionDockLayout.isPortrait(stageW, stageH)
        val outer = if (wantPortrait) LinearLayout.VERTICAL else LinearLayout.HORIZONTAL
        if (view.orientation != outer) rebuildDockSlots(view)
        val lp = view.layoutParams as? FrameLayout.LayoutParams ?: return@let
        if (dockDragging) return@let
        if (lp.width != bar.width || lp.height != bar.height ||
            lp.leftMargin != bar.left || lp.topMargin != bar.top
        ) {
            lp.width = bar.width
            lp.height = bar.height
            lp.leftMargin = bar.left
            lp.topMargin = bar.top
            view.layoutParams = lp
        }
        Log.i(
            "NYCDESK",
            "dock_rect=" + bar.left + "," + bar.top + "," + bar.width + "x" + bar.height +
                " anchor=" + dockAnchor.xFraction + "," + dockAnchor.yFraction +
                " stage=" + stageW + "x" + stageH,
        )
    }
    if (dockDragging) placeDockCollapse() else placeDockCollapse(bar)
    val footprint = SessionDockLayout.footprint(
        bar,
        SessionDockLayout.collapse(stageW, stageH, density, bar, shape),
    )
    placeOneSheet(moreSheet, SessionDock.MORE, footprint, MORE_SHEET_HEIGHT_DP)
    placeOneSheet(detailSheet, SessionDock.DETAIL, footprint, DETAIL_SHEET_HEIGHT_DP)
    // 键盘面板不跟底栏走：它有自己的锚点（可拖到任意位置），见 [placeKeyboardPanel]。
    placeKeyboardPanel()
}

internal fun MainActivity.loadDockAnchor(): ToolbarAnchor {
    val raw = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).getString(KEY_DOCK_ANCHOR, null)
        ?: return DOCK_ANCHOR_DEFAULT
    return ToolbarAnchor.decode(raw)
}

internal fun MainActivity.persistDockAnchor() {
    prefs().edit().putString(KEY_DOCK_ANCHOR, dockAnchor.encode()).apply()
}

/** 一块面板：宽「能用多少用多少」，高度取它想要的内容高度，再被可用区域夹一次。 */
@Suppress("ComplexCondition") // 同 placeSheet：四边与尺寸一起判，避免只改一边时漏排。
internal fun MainActivity.placeOneSheet(sheet: View?, id: String, bar: DockRect, heightDp: Int) {
    if (sheet == null) return
    val rect = SessionDockLayout.sheet(
        stage.width, stage.height, resources.displayMetrics.density, bar, 0, heightDp,
    )
    val lp = sheet.layoutParams as? FrameLayout.LayoutParams ?: return
    if (lp.width == rect.width && lp.height == rect.height &&
        lp.leftMargin == rect.left && lp.topMargin == rect.top
    ) {
        return
    }
    lp.width = rect.width
    lp.height = rect.height
    lp.leftMargin = rect.left
    lp.topMargin = rect.top
    sheet.layoutParams = lp
    Log.i(
        "NYCDESK",
        "sheet_rect=" + id + "," + rect.left + "," + rect.top + "," + rect.width + "x" + rect.height,
    )
}

/** 面板外壳：统一底色 + 1dp 边框 + 表头（标题 + 关闭）。四块面板共用，样式因此天然一致。 */
internal fun MainActivity.sheetContainer(title: String, closeDescription: String): LinearLayout {
    val sheet = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        background = surfaceBackground(UiPalette.RADIUS_DP)
        visibility = View.GONE
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { gravity = Gravity.TOP or Gravity.START }
        contentDescription = title
    }
    sheet.addView(
        buildSheetHeader(title, closeDescription) {
            applyOverlay(SessionOverlay.NONE, "close_" + title)
        },
    )
    return sheet
}

internal fun MainActivity.buildSheetHeader(title: String, closeDescription: String, onClose: () -> Unit): View =
    LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(12), dp(4), dp(4), 0)
        addView(
            TextView(this@buildSheetHeader).apply {
                text = title
                textSize = 13f
                setTextColor(UiPalette.INK_ARGB)
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            },
        )
        addView(barButton("✕", onClose).apply { contentDescription = closeDescription })
    }

/** 面板正文：内容长了就滚，而不是把面板撑出屏幕。 */
internal fun MainActivity.scrollBody(content: View): ScrollView = ScrollView(this).apply {
    isFillViewport = false
    addView(content, ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
}

internal fun MainActivity.groupHeader(name: String): View = TextView(this).apply {
    text = name
    textSize = 11f
    setTextColor(UiPalette.INK_MUTED_ARGB)
    setPadding(dp(4), dp(8), dp(4), 0)
}

/**
 * 「更多」抽屉：断开 + 显示 + 输入/方向 + 远端 + 设置，分组由 [SessionDock.rows] 决定。
 *
 * 为什么低频动作全在这一层而不是再开一层：抽屉本身就是一级入口（底栏「更多」），
 * 进来之后一行一件事，**不再有第二个折叠层** —— 改前「展开工具条 → 更多 → 面板」那串
 * 就死在这儿。危险动作单独一行、红字红边、摆在最上面（它是要命的那一件）。
 *
 * 2026-12-30（用户 08:13 指示）：显示 / 输入 / 远端三组改成紧凑按钮并排（按可用宽度每行
 * 2–3 枚，见 [CompactGridLayout] 与 [SessionDock.RowLayout]）；断开、详情、灵敏度仍是整宽行。
 * 锁屏远端与远程解锁两行已删 —— 底栏「锁屏」「解锁」就是同一个动作，抽屉里不再重复。
 */
internal fun MainActivity.buildMoreSheet(): LinearLayout {
    val sheet = sheetContainer("更多", "关闭更多")
    val body = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        val pad = dp(CompactDockGrid.SHEET_BODY_PADDING_DP)
        setPadding(pad, 0, pad, dp(12))
    }
    var group = ""
    var compactRows = ArrayList<SessionDock.Row>()
    fun flushCompact() {
        if (compactRows.isEmpty()) return
        body.addView(buildCompactGrid(compactRows))
        compactRows = ArrayList()
    }
    for (row in SessionDock.rows()) {
        if (row.group != group) {
            flushCompact()
            group = row.group
            body.addView(groupHeader(group))
        }
        if (row.layout == SessionDock.RowLayout.COMPACT) {
            compactRows.add(row)
            continue
        }
        flushCompact()
        when (row.id) {
            SessionDock.ROW_SENSITIVITY -> body.addView(buildSensitivityRow())
            else -> body.addView(buildDrawerRow(row))
        }
    }
    flushCompact()
    sheet.addView(scrollBody(body), LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f,
    ))
    moreSheet = sheet
    return sheet
}

/**
 * 一组紧凑行（显示 / 输入 / 远端）并排成网格：列数由量到的宽度决定（2–3 列），
 * 行内等宽铺满、行高取本行最高的一枚。开关类两行也是网格里的普通一格（见 [buildPrivacySwitchRow]）。
 */
internal fun MainActivity.buildCompactGrid(rows: List<SessionDock.Row>): View {
    val grid = CompactGridLayout(this).apply {
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { topMargin = dp(UiPalette.GRID_DP) }
    }
    for (row in rows) {
        val tile = when (row.id) {
            SessionDock.ROW_PRIVACY_BLOCK_INPUT -> buildPrivacySwitchRow(row) { onPrivacyBlockInputToggled(it) }
            SessionDock.ROW_PRIVACY_MUTE_LINK -> buildPrivacySwitchRow(row) { onPrivacyMuteLinkToggled(it) }
            else -> buildCompactButton(row)
        }
        grid.addView(tile)
    }
    return grid
}

/** 紧凑按钮：名字 12sp + 当前值 11sp 上下两行，最小高度 [UiPalette.TOUCH_DP]。 */
internal fun MainActivity.buildCompactButton(row: SessionDock.Row): View {
    val tile = CompactDockButton(this, row.label, withSwitch = false).apply {
        contentDescription = row.description
        background = barButtonBackground()
        setOnClickListener { onDrawerRowTapped(row.id) }
    }
    dockRows[row.id] = tile
    dockRowValues[row.id] = tile.value
    return tile
}

/**
 * 抽屉里的整宽行（断开连接 / 详情）：左边名字、右边当前值。整行可点，高度 [UiPalette.TOUCH_DP]。
 *
 * [SessionDock.Row.description] 是稳定的人话（含状态时见 [setDockRowValue]），
 * 自动化与读屏都靠它定位，不靠行号或文字猜。紧凑组（显示 / 输入 / 远端）走
 * [buildCompactGrid] / [buildCompactButton]，不经过这里。
 */
internal fun MainActivity.buildDrawerRow(row: SessionDock.Row): View {
    val container = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(12), 0, dp(12), 0)
        isClickable = true
        isFocusable = true
        contentDescription = row.description
        background = if (row.danger) dangerRowBackground() else barButtonBackground()
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(UiPalette.TOUCH_DP),
        ).apply { topMargin = dp(UiPalette.GRID_DP) }
        setOnClickListener { onDrawerRowTapped(row.id) }
    }
    if (row.danger) {
        container.addView(ImageView(this).apply {
            setImageResource(R.drawable.ic_dock_power)
            setColorFilter(UiPalette.DANGER_INK_ARGB, PorterDuff.Mode.SRC_IN)
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            layoutParams = LinearLayout.LayoutParams(dp(18), dp(18)).apply { rightMargin = dp(8) }
        })
    }
    container.addView(TextView(this).apply {
        text = row.label
        textSize = 13f
        setTextColor(if (row.danger) UiPalette.DANGER_INK_ARGB else UiPalette.INK_ARGB)
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
    })
    val value = TextView(this).apply {
        text = ""
        textSize = 12f
        setTextColor(UiPalette.INK_MUTED_ARGB)
        gravity = Gravity.END
    }
    container.addView(value)
    dockRows[row.id] = container
    dockRowValues[row.id] = value
    return container
}

/**
 * 隐私屏区的开关格（NYCD-468；2026-12-30 紧凑化）：名字 + 状态 + 系统开关，作为网格里的一格。
 * 整格可点（开关自己不接监听），`privacyBlockInputSwitch` / `privacyMuteLinkSwitch` 语义不变。
 */
internal fun MainActivity.buildPrivacySwitchRow(
    row: SessionDock.Row,
    onToggle: (Boolean) -> Unit,
): View {
    val tile = CompactDockButton(this, row.label, withSwitch = true).apply {
        contentDescription = row.description
        background = barButtonBackground()
    }
    val toggle = tile.toggle
    requireNotNull(toggle) { "开关行缺少开关：${row.id}" }
    toggle.isChecked = when (row.id) {
        SessionDock.ROW_PRIVACY_BLOCK_INPUT -> remoteControl.blockInputEnabled
        else -> sessionControl.muteLink.enabled
    }
    when (row.id) {
        SessionDock.ROW_PRIVACY_BLOCK_INPUT -> privacyBlockInputSwitch = toggle
        SessionDock.ROW_PRIVACY_MUTE_LINK -> privacyMuteLinkSwitch = toggle
    }
    dockRows[row.id] = tile
    dockRowValues[row.id] = tile.value
    tile.setOnClickListener {
        toggle.isChecked = !toggle.isChecked
        onToggle(toggle.isChecked)
    }
    return tile
}

/**
 * 抽屉里的紧凑按钮（显示 / 输入 / 远端三组）：名字 12sp + 当前值 11sp。
 *
 * [withSwitch] 为 true 时是开关格（禁用本地键鼠 / 隐私屏时静音被控端）：左边名字 + 状态、
 * 右边系统开关；整格可点，开关自己不接监听（沿用 NYCD-468 的语义）。最小高度恒为
 * [UiPalette.TOUCH_DP]，宽度由 [CompactGridLayout] 按可用宽度等分（≥48dp，见单测）。
 */
class CompactDockButton(
    context: Context,
    label: String,
    withSwitch: Boolean,
) : LinearLayout(context) {
    /** 当前值：`setDockRowValue` 落字的唯一目标（与整宽行的右侧值同一口径）。 */
    val value: TextView = TextView(context)

    /** 开关格里的系统开关；普通紧凑按钮为 null。 */
    val toggle: android.widget.Switch? = if (withSwitch) android.widget.Switch(context) else null

    /** 名字行（12sp）。 */
    val labelView: TextView = TextView(context)

    init {
        isClickable = true
        isFocusable = true
        minimumHeight = UiPalette.px(UiPalette.TOUCH_DP, resources.displayMetrics.density)
        setPadding(dp(6), dp(4), dp(6), dp(4))
        labelView.apply {
            text = label
            textSize = 12f
            setTextColor(UiPalette.INK_ARGB)
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
        }
        value.apply {
            text = ""
            textSize = 11f
            setTextColor(UiPalette.INK_MUTED_ARGB)
            maxLines = if (withSwitch) 3 else 2
            ellipsize = TextUtils.TruncateAt.END
        }
        if (withSwitch) {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            val textColumn = LinearLayout(context).apply {
                orientation = VERTICAL
                gravity = Gravity.CENTER_VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            labelView.gravity = Gravity.START
            labelView.layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            )
            value.gravity = Gravity.START
            value.layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { topMargin = dp(2) }
            textColumn.addView(labelView)
            textColumn.addView(value)
            addView(textColumn)
            toggle?.let { sw ->
                sw.isClickable = false
                sw.isFocusable = false
                sw.minimumWidth = 0
                sw.minWidth = 0
                sw.setPadding(0, 0, 0, 0)
                addView(sw, LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                ).apply {
                    marginStart = dp(4)
                    gravity = Gravity.CENTER_VERTICAL
                })
            }
        } else {
            orientation = VERTICAL
            gravity = Gravity.CENTER
            labelView.gravity = Gravity.CENTER
            labelView.layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            )
            value.gravity = Gravity.CENTER
            value.layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { topMargin = dp(1) }
            addView(labelView)
            addView(value)
        }
    }

    private fun dp(value: Int): Int = UiPalette.px(value, resources.displayMetrics.density)
}

/**
 * 紧凑按钮网格：按量到的可用宽度决定每行 2–3 枚（[CompactDockGrid.columns]），
 * 行内等宽铺满、行高取本行最高的一枚（同一行底边对齐）；行枚数由
 * [CompactDockGrid.rowSizes] 均分（5 枚 3 列 → 3+2，4 枚 3 列 → 2+2）。
 */
class CompactGridLayout(context: Context) : ViewGroup(context) {
    private val gapPx = UiPalette.px(
        CompactDockGrid.GAP_DP, resources.displayMetrics.density,
    )
    private var rowSizes: List<Int> = emptyList()
    private var rowHeights: IntArray = IntArray(0)
    private var rowCellWidths: IntArray = IntArray(0)

    override fun generateDefaultLayoutParams(): LayoutParams =
        LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT)

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val available = if (MeasureSpec.getMode(widthMeasureSpec) == MeasureSpec.UNSPECIFIED) {
            0
        } else {
            MeasureSpec.getSize(widthMeasureSpec)
        }
        val density = resources.displayMetrics.density
        val columns = CompactDockGrid.columns(available, density)
        rowSizes = CompactDockGrid.rowSizes(childCount, columns)
        rowHeights = IntArray(rowSizes.size)
        rowCellWidths = IntArray(rowSizes.size)
        var total = 0
        var index = 0
        for ((row, count) in rowSizes.withIndex()) {
            // 最后一行只剩一枚时不拉成整宽条（否则在 320dp 小屏上又变回一行一个），按列宽对齐。
            val span = if (count == 1 && rowSizes.size > 1) columns else count
            val cellWidth = CompactDockGrid.cellWidth(available, span, density)
            rowCellWidths[row] = cellWidth
            var rowHeight = 0
            for (i in 0 until count) {
                val child = getChildAt(index++)
                child.measure(
                    MeasureSpec.makeMeasureSpec(cellWidth, MeasureSpec.EXACTLY),
                    MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED),
                )
                rowHeight = maxOf(rowHeight, child.measuredHeight)
            }
            rowHeights[row] = rowHeight
            total += rowHeight + if (row > 0) gapPx else 0
        }
        setMeasuredDimension(
            resolveSize(available, widthMeasureSpec),
            resolveSize(total, heightMeasureSpec),
        )
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        var y = paddingTop
        var index = 0
        for ((row, count) in rowSizes.withIndex()) {
            val cellWidth = rowCellWidths[row]
            var x = paddingLeft
            for (i in 0 until count) {
                val child = getChildAt(index++)
                child.layout(x, y, x + cellWidth, y + rowHeights[row])
                x += cellWidth + gapPx
            }
            y += rowHeights[row] + gapPx
        }
    }
}

/** 滚轮灵敏度：读数 + 滑杆。落盘规则没变（只有 fromUser 才写），只是搬进了抽屉。 */
internal fun MainActivity.buildSensitivityRow(): View {
    val row = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(12), 0, dp(12), 0)
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(UiPalette.TOUCH_DP),
        )
    }
    sensitivityLabel = TextView(this).apply {
        textSize = 12f
        setTextColor(UiPalette.INK_MUTED_ARGB)
    }
    row.addView(sensitivityLabel)
    sensitivityBar = SeekBar(this).apply {
        max = ((WheelFeel.MAX_WHEEL_SENSITIVITY -
            WheelFeel.MIN_WHEEL_SENSITIVITY) * SENSITIVITY_STEPS_PER_UNIT).toInt()
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        contentDescription = "滚轮灵敏度"
        setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                // fromUser 才落盘：程序化的 setProgress（进会话/还原）不该反过来改写配置。
                if (!fromUser) return
                setWheelSensitivity(
                    WheelFeel.MIN_WHEEL_SENSITIVITY +
                        progress.toFloat() / SENSITIVITY_STEPS_PER_UNIT,
                )
            }
            override fun onStartTrackingTouch(bar: SeekBar?) = Unit
            override fun onStopTrackingTouch(bar: SeekBar?) = Unit
        })
    }
    row.addView(sensitivityBar)
    return row
}

/**
 * 抽屉里的一行被点。
 *
 * 每一行只做一件事，而且**都不关抽屉**（除了断开）：用户常常要连着调两项
 * （放大一档再看诊断读数），每点一次就收起来是最烦的一种交互。
 */
internal fun MainActivity.onDrawerRowTapped(id: String) {
    when (id) {
        SessionDock.ROW_DISCONNECT -> confirmDisconnect()
        SessionDock.ROW_FIT -> resetZoomToFit()
        SessionDock.ROW_ACTUAL -> zoomToActualSize()
        SessionDock.ROW_ZOOM_IN -> zoomStep(ZOOM_STEP_FACTOR)
        SessionDock.ROW_ZOOM_OUT -> zoomStep(1.0 / ZOOM_STEP_FACTOR)
        SessionDock.ROW_DIAG -> toggleDiag()
        SessionDock.ROW_ROTATE -> rotateOrientation()
        SessionDock.ROW_LOCK -> toggleOrientationLock()
        SessionDock.ROW_LATCH_LEFT -> toggleMouseButton(MouseButtons.LEFT)
        SessionDock.ROW_LATCH_MIDDLE -> toggleMouseButton(MouseButtons.MIDDLE)
        SessionDock.ROW_MODE -> applyInputMode(
            if (inputMode == PointerMotionPlanner.Mode.Absolute) {
                PointerMotionPlanner.Mode.Incremental
            } else {
                PointerMotionPlanner.Mode.Absolute
            },
        )
        SessionDock.ROW_WHEEL_BAR -> toggleWheelBar()
        SessionDock.ROW_PRIVACY -> onPrivacyScreenTapped()
        SessionDock.ROW_UNLOCK_SERVICE -> onUnlockServiceTapped()
        // 详情从底栏搬到了这里（用户 2026-12-05）：它是「看读数」，与解锁是两件事。
        SessionDock.ROW_DETAIL -> applyOverlay(overlay.tap(SessionDock.DETAIL), "row_detail")
    }
    Log.i("NYCDESK", "drawer_row=" + id)
}

/**
 * 一行「当前值」的唯一落字点：读到的人与读屏软件看到的是同一句。
 * 第二行快捷动作是同一批 id 的另一块界面（小字与高亮），这里一起刷新。
 */
internal fun MainActivity.setDockRowValue(id: String, value: String) {
    dockRowValues[id]?.text = value
    dockQuickValues[id]?.text = value
    if (dockQuickTiles.containsKey(id)) setQuickActive(id, quickActiveFor(id))
}

/** 一行的可用性：不可点时压透明度 —— 自绘行没有 disabled 态，「按不动」与「没反应」得分开。 */
internal fun MainActivity.setDockRowEnabled(id: String, enabled: Boolean) {
    dockRows[id]?.let { row ->
        row.isEnabled = enabled
        row.isClickable = enabled
        row.alpha = if (enabled) 1f else 0.45f
    }
    dockQuickTiles[id]?.let { tile ->
        tile.isEnabled = enabled
        tile.isClickable = enabled
        tile.alpha = if (enabled) 1f else 0.45f
    }
}

/**
 * 隐私屏行「忙但可点」：busy 时保留压暗的禁用外观，但仍接收点击。
 *
 * 不能用 [setDockRowEnabled] 关掉可点性：Android 在 `isClickable=false`（或 disabled）时
 * 根本不会把点击送进 `onDrawerRowTapped`，用户看到的还是「点了没反应」，也打不出
 * `privacy_tap ... busy=true` 的日志。防重复发送由状态机的 pending 判定兜底。
 */
internal fun MainActivity.setDockRowBusyClickable(id: String, busy: Boolean) {
    dockRows[id]?.let { row ->
        row.isEnabled = true
        row.isClickable = true
        row.alpha = if (busy) 0.45f else 1f
    }
    dockQuickTiles[id]?.let { tile ->
        tile.isEnabled = true
        tile.isClickable = true
        tile.alpha = if (busy) 0.45f else 1f
    }
}

/** 一行「当前值」的语义变化（锁存中 / 方向已锁定）要能读出来，不只是颜色变。 */
internal fun MainActivity.setDockRowContentDescription(id: String, text: String) {
    dockRows[id]?.contentDescription = text
    dockQuickTiles[id]?.contentDescription = text
}

/**
 * 详情抽屉：目标屏 + 画面 / 链路 / 丢弃 + 连接详情（诊断块）。
 *
 * 它把改前**两块**浮窗（控制面板、「信息」面板）合成一块 —— 它们本来就是同一类东西
 * （这条连接现在怎么样），分开只是多一个锚点、多一个遮挡源。诊断块仍按 [diagReadout]
 * 单独开关：排查时打开、平时嫌它吵的那条需求没变。
 */
internal fun MainActivity.buildDetailSheet(): LinearLayout {
    val sheet = sheetContainer("详情", "关闭详情")
    val body = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(12), dp(4), dp(12), dp(12))
    }
    body.addView(buildDisplayPicker())
    infoText = TextView(this).apply {
        textSize = 11f
        setTextColor(UiPalette.INK_ARGB)
        // 逐行读数对齐；等宽字体让「fps / kbps / 丢弃」三行一眼扫得下来。
        typeface = Typeface.MONOSPACE
        text = SessionInfoText.compose(SessionInfoState(connected = false))
        setPadding(0, dp(8), 0, dp(8))
    }
    body.addView(infoText)

    // 连接详情（信令 / IP / 坐标 / 回包）：与「画面读数」是两个开关，见 [diagReadout]。
    val diagBlock = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    sessionMeta = TextView(this).apply {
        textSize = 11f
        setTextColor(UiPalette.INK_MUTED_ARGB)
    }
    diagBlock.addView(sessionMeta)
    coordReadout = TextView(this).apply {
        text = "坐标：—  ·  状态：未捕获"
        textSize = 11f
        setTextColor(UiPalette.ACCENT_ARGB)
        setPadding(0, dp(4), 0, 0)
    }
    diagBlock.addView(coordReadout)
    diagInfoBlock = diagBlock
    body.addView(diagBlock)

    sheet.addView(scrollBody(body), LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f,
    ))
    detailSheet = sheet
    return sheet
}

/**
 * 目标屏选择器（多屏）：屏表 ≤1 时整行隐藏 —— 绝大多数用户是单屏，
 * 不该为了一个用不到的功能多出两行控件。芯片横向滚动，避免窄屏换行。
 */
internal fun MainActivity.buildDisplayPicker(): View {
    val pickerRow = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        visibility = View.GONE
        setPadding(0, dp(4), 0, dp(4))
    }
    pickerRow.addView(TextView(this).apply {
        text = "目标屏"
        textSize = 12f
        setTextColor(UiPalette.INK_MUTED_ARGB)
        setPadding(0, 0, dp(8), 0)
    })
    val chipScroller = HorizontalScrollView(this).apply { isHorizontalScrollBarEnabled = false }
    val chipRow = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        // contentDescription 给的是一个**稳定标识**：自动化按它定位，不靠控件高度猜。
        contentDescription = "目标屏选择器"
    }
    chipScroller.addView(chipRow, ViewGroup.LayoutParams(
        ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
    ))
    pickerRow.addView(chipScroller, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
    displayRow = pickerRow
    displayChipRow = chipRow
    return pickerRow
}

/**
 * 键盘面板（底栏「键盘」槽展开的那块，COL-265）。
 *
 * 点一次就进「能打字」：面板出现 + 拿焦点 + 请求输入法（见 [applyOverlay] 与
 * [focusKeyboardField]）。面板自己的结构、键位与拖动在 [KeyboardPanelView] 里，这里
 * 只负责两件它不该知道的事：把面板摆到**用户上次放的位置**，以及把事件接回发包路径。
 *
 * 位置不再跟着底栏走：用户 2026-12-11 要求「能整体拖到屏幕任意位置，并记住」。
 * 于是它与抽屉分开摆（[placeKeyboardPanel]），锚点存 [KEY_KEYBOARD_PANEL_ANCHOR]。
 */
internal fun MainActivity.buildKeyboardPanel(): KeyboardPanelView {
    keyboardAnchor = loadKeyboardAnchor()
    val panel = KeyboardPanelView(this).apply {
        host = keyboardHost
        lockedModifiers = { modifierState.lockedScanCodes }
        // 投递走与特殊键同一个单线程：两条通道各有独立 seq，必须按用户顺序发出。
        runOnIo = { block -> inputExecutor.execute(block) }
        runOnUi = { block -> runOnUiThread(block) }
        // 拖动夹取与落位用同一份底部让位（底栏与系统输入法浮层取大者）。
        bottomInsetPx = { keyboardBottomInsetPx() }
        // 展开/收起字母页或功能键页会改内容高度：重算面板高度并落位（不再只在面板外框变化时才量）。
        onContentChanged = { placeKeyboardPanel() }
        visibility = View.GONE
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { gravity = Gravity.TOP or Gravity.START }
    }
    keyboardPanel = panel
    panel.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeKeyboardPanel() }
    panel.post { placeKeyboardPanel() }
    refreshLatchedKeys()
    return panel
}

/**
 * 键盘面板落位：宽度「能用多少用多少」（上限 [KeyboardPad.WIDTH_DP]），高度取内容
 * 高度再被可视区的 [KeyboardPad.MAX_HEIGHT_FRACTION] 夹一次，位置由归一化锚点反解。
 *
 * 每次 stage 布局（转屏、尺寸变化）都会走到这里，IME 高度变化由 applyImeHeight 直接调用。
 * 高度上限按 [keyboardVisibleHeightPx]（stage 高度扣掉 IME 浮层覆盖）算：系统压矮 stage 时
 * 覆盖为 0，沉浸式下 IME 浮在 stage 上时按浮层高度扣，两种行为得到同一个可见区；高度变化后
 * 把展开页重新滚进视口，避免 IME 弹出把展开的功能键挤出视口。
 */
internal fun MainActivity.placeKeyboardPanel() {
    val panel = keyboardPanel ?: return
    if (!isStageInitialized()) return
    val stageW = stage.width
    val stageH = stage.height
    if (stageW <= 0 || stageH <= 0) return
    val density = resources.displayMetrics.density
    val margin = dp(UiPalette.MARGIN_DP)
    val width = minOf(
        (stageW - 2 * margin).coerceAtLeast(0),
        UiPalette.px(KeyboardPad.WIDTH_DP, density),
    )
    if (width <= 0) return
    val lp = panel.layoutParams as? FrameLayout.LayoutParams ?: return
    val visibleHeight = keyboardVisibleHeightPx()
    val contentHeight = panel.contentHeightFor(width, visibleHeight)
    val height = KeyboardPad.panelHeightPx(contentHeight, visibleHeight, density)
    if (lp.width == width && lp.height == height) {
        // 尺寸没变也要重算位置：转屏后同一个锚点落在另一个像素上。
        applyKeyboardPosition(panel, width, height)
        return
    }
    lp.width = width
    lp.height = height
    panel.layoutParams = lp
    panel.revealVisiblePage()
    applyKeyboardPosition(panel, width, height)
}

/** 按锚点算出左上角并落到 layoutParams（真实像素记进日志，真机验收读它）。 */
internal fun MainActivity.applyKeyboardPosition(panel: KeyboardPanelView, width: Int, height: Int) {
    val lp = panel.layoutParams as? FrameLayout.LayoutParams ?: return
    val pos = KeyboardShelf.place(
        keyboardAnchor,
        KeyboardShelf.Box(width, height),
        keyboardArea(),
    )
    if (lp.leftMargin == pos.left && lp.topMargin == pos.top) return
    lp.leftMargin = pos.left
    lp.topMargin = pos.top
    panel.layoutParams = lp
    Log.i(
        "NYCDESK",
        "keyboard_panel_rect=" + pos.left + "," + pos.top + "," + width + "x" + height +
            " anchor=" + keyboardAnchor.xFraction + "," + keyboardAnchor.yFraction +
            " stage=" + stage.width + "x" + stage.height +
            " ime=" + imeOverlapPx() + " visible=" + keyboardVisibleHeightPx(),
    )
}

/**
 * 键盘面板当前的可见区：底部让位取「底栏占位」与「系统输入法浮层盖住的高度」较大者。
 *
 * 沉浸式下 adjustResize 不压矮 stage，IME 浮在 stage 上；只让底栏会让面板落进 IME 后面。
 */
internal fun MainActivity.keyboardArea(): KeyboardShelf.Area = KeyboardShelf.Area(
    width = stage.width,
    height = stage.height,
    minVisiblePx = dp(KeyboardShelf.MIN_VISIBLE_DP),
    bottomInsetPx = keyboardBottomInsetPx(),
)

/**
 * stage 底部被系统输入法浮层盖住的像素数。
 *
 * 沉浸式（`setDecorFitsSystemWindows(false)`）下 adjustResize 不压矮 stage，IME 直接浮在
 * stage 上：此时返回 IME 高度；系统把 stage 压矮时按几何差算出 0。键盘面板与直连键条都
 * 必须让开这一段，否则会整块藏进系统键盘后面（NYCD-513）。
 */
internal fun MainActivity.imeOverlapPx(): Int {
    if (!isStageInitialized() || stage.height <= 0 || imeHeightPx <= 0) return 0
    val loc = IntArray(2)
    stage.getLocationOnScreen(loc)
    val screen = maxOf(resources.displayMetrics.heightPixels, stage.rootView.height)
    return ImeLift.keyboardBox(
        stage.height.toDouble(), loc[1].toDouble(), screen.toDouble(), imeHeightPx.toDouble(),
    ).overlapPx.roundToInt().coerceIn(0, stage.height)
}

/** 键盘面板/直连键条底部要让出的高度：底栏占位与系统输入法浮层取大者。 */
internal fun MainActivity.keyboardBottomInsetPx(): Int =
    KeyboardShelf.bottomInsetPx(dockKeyboardInsetPx(), imeOverlapPx())

/** 键盘上方的可见区高度：面板内容量测与 55% 高度上限都以它为基准。 */
internal fun MainActivity.keyboardVisibleHeightPx(): Int =
    KeyboardShelf.visibleHeightPx(stage.height, imeOverlapPx())

/**
 * 键盘面板默认位置要给底栏让出的高度：展开两行 96dp + 缝；折叠时是单行 48dp + 贴在底栏角的
 * 折叠钮 32dp + 缝。底栏从单行变两行后还按旧的 56dp 让位会让面板压住第二行。
 */
internal fun MainActivity.dockKeyboardInsetPx(): Int {
    val rows = if (dockQuickExpanded) 2 else 1
    val tab = if (dockQuickExpanded) 0 else UiPalette.CONTROL_DP
    return dp(UiPalette.DOCK_DP * rows + tab + UiPalette.SHEET_GAP_DP)
}

internal fun MainActivity.loadKeyboardAnchor(): ToolbarAnchor {
    val raw = prefs().getString(KEY_KEYBOARD_PANEL_ANCHOR, null)
        ?: return KeyboardShelf.DEFAULT
    return KeyboardShelf.decode(raw)
}

internal fun MainActivity.persistKeyboardAnchor() {
    prefs().edit().putString(KEY_KEYBOARD_PANEL_ANCHOR, keyboardAnchor.encode()).apply()
}

/**
 * 拿焦点 + 弹输入法。放在 post 里是因为面板刚刚从 GONE 变成 VISIBLE：
 * 不可见的 EditText 拿不到焦点，而同一帧里请求输入法会被系统当成「窗口还没准备好」忽略。
 */
internal fun MainActivity.focusKeyboardField() {
    // 连点两下时，同步执行的那次「收起」可能已经先于这条 post 落地：
    // 此刻再去拿焦点就会留下一个「键盘面板已藏起来、输入法却还弹着」的状态。
    if (!overlay.keyboard) return
    val panel = keyboardPanel ?: return
    panel.focusField()
    val manager = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
    manager?.showSoftInput(panel.field, InputMethodManager.SHOW_IMPLICIT)
    // 真机验收读这一行：hasFocus=1 且 ime=requested 才算「点一下就进了输入态」。
    Log.i("NYCDESK", "keyboard_input focus=" + (if (panel.field.hasFocus()) 1 else 0) + " ime=requested")
}

/**
 * 「断开连接」的二次确认。
 *
 * 它现在在抽屉里、挨着一堆其它行，误触的代价却是整条会话 —— 改前它在一排按钮里挨着
 * 「最小化」，点错只是收起工具条；位置变了，防护也得跟着变。
 */
internal fun MainActivity.confirmDisconnect() {
    AlertDialog.Builder(this)
        .setTitle("断开连接？")
        .setMessage("当前会话会立刻停止，被控端回到等待状态。要再连得重新发起。")
        .setNegativeButton("取消", null)
        .setPositiveButton("断开") { _, _ -> leaveSession() }
        .show()
}

internal fun MainActivity.startInfoTicker() {
    infoTicker.removeCallbacks(infoTickTask)
    infoTicker.postDelayed(infoTickTask, INFO_REFRESH_MS)
}

internal fun MainActivity.stopInfoTicker() {
    infoTicker.removeCallbacks(infoTickTask)
}

/** 把当前会话的真实数字拼进面板。所有字段都取自会话对象，不猜、不留上一次的值。 */
internal fun MainActivity.refreshInfoPanel() {
    infoText?.text = SessionInfoText.compose(infoState())
}

internal fun MainActivity.infoState(): SessionInfoState {
    val sess = session
    val display = displays.firstOrNull {
        (if (it.isPrimary) 0 else it.id) == selectedDisplayId
    } ?: displays.firstOrNull().takeIf { selectedDisplayId == 0 }
    return SessionInfoState(
        connected = sess != null,
        width = display?.width ?: 0,
        height = display?.height ?: 0,
        fpsTenths = (infoRate.fps() * 10).roundToInt(),
        kbps = infoRate.kbps().roundToInt(),
        frames = sess?.frameCount ?: 0,
        tls = sess?.negotiatedProtocol,
        route = sessionRouteKind,
        pathNote = sessionPathNote,
        pinVerified = sess?.verifiedPin != null,
        dropTimeout = sess?.droppedTimeout ?: 0,
        dropMismatch = sess?.droppedMismatch ?: 0,
        dropStream = sess?.droppedStream ?: 0,
        dropOverflow = sess?.droppedOverflow ?: 0,
        dropPending = sess?.pendingDropped ?: 0,
        displayLabel = display?.let {
            if (it.isPrimary) "主屏" else "屏 " + it.id + "（" + it.width + "×" + it.height + "）"
        },
        deviceId = peerDeviceId,
        target = sess?.adaptiveTargets ?: com.nycdesk.app.net.SessionTargets(),
        qos = sess?.sessionQos ?: com.nycdesk.app.net.SessionQos(),
    )
}

/**
 * 诊断读数的开关：顶上那条调试读数 + 详情抽屉里的连接详情块。
 *
 * 它**不改变哪块面板开着**（那是 [SessionOverlay] 的事）：想看读数就开，嫌它吵就关。
 * 改前两者共用一个可见性，于是「想看图就得忍着信息条」—— 这一版把两件事拆干净了。
 */
internal fun MainActivity.toggleDiag() {
    diagReadout = diagReadout.toggled()
    prefs().edit().putBoolean(KEY_DIAG_READOUT, diagReadout.on).apply()
    applyDiagReadout()
    Log.i("NYCDESK", "diag_readout=" + diagReadout.on)
}

/** 诊断读数的落地：调试条与详情块一起跟着这一个状态走，不各记一份。 */
internal fun MainActivity.applyDiagReadout() {
    if (isStatusStripInitialized()) {
        statusStrip.visibility = if (diagReadout.on) View.VISIBLE else View.GONE
    }
    diagInfoBlock?.visibility = if (diagReadout.on) View.VISIBLE else View.GONE
    setDockRowValue(SessionDock.ROW_DIAG, if (diagReadout.on) "开" else "关")
    refreshSettings()
    setDockRowContentDescription(
        SessionDock.ROW_DIAG,
        "诊断读数：顶上那条调试读数与详情里的连接详情（当前" +
            (if (diagReadout.on) "开" else "关") + "，点一下切换）",
    )
}

/** 记住的开关；读坏了就回到默认（开），不让界面因为一条坏配置起不来。 */
internal fun MainActivity.loadDiagReadout(): DiagReadout = DiagReadout(
    prefs().getBoolean(KEY_DIAG_READOUT, DiagReadout().on),
)

/**
 * 工具条按钮：小字号、等分宽度、透明底。
 *
 * 不做成独立的控制面板行：那些行会把画面挤成一条缝，而画面才是这一页的主体。
 */
/**
 * 抽屉 / 面板里的一枚按钮：高度钉在 [UiPalette.TOUCH_DP]（触摸目标下限），宽度由文字决定。
 *
 * 用 TextView + 自绘底而不是平台 Button：Button 的主题里带着 88dp 的最小宽度，
 * wrap_content 于是变成「每个按钮 88dp」（改前工具条被它撑回 1038px，真机实测）。
 */
internal fun MainActivity.barButton(label: String, onClick: () -> Unit): TextView = TextView(this).apply {
    text = label
    textSize = 12f
    gravity = Gravity.CENTER
    setTextColor(UiPalette.INK_ARGB)
    setPadding(dp(12), 0, dp(12), 0)
    background = barButtonBackground()
    isClickable = true
    isFocusable = true
    layoutParams = LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.WRAP_CONTENT,
        dp(UiPalette.TOUCH_DP),
    )
    setOnClickListener { onClick() }
}

/** 按钮的两态底：常态几乎透明、按下亮一点。整个 App 只有这一处画它。 */
internal fun MainActivity.barButtonBackground(): Drawable = StateListDrawable().apply {
    addState(
        intArrayOf(android.R.attr.state_pressed),
        GradientDrawable().apply {
            setColor(UiPalette.TILE_PRESSED_ARGB)
            cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
        },
    )
    addState(
        intArrayOf(),
        GradientDrawable().apply {
            setColor(UiPalette.TILE_ARGB)
            cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
        },
    )
}

/**
 * 面板 / 底栏底：半透明 + 1dp 细边框。
 *
 * 半透明是刻意的（远端画面要透得出来），但**必须有一条边**：不加描边，压在浅色画面上
 * 面板边界会「化开」，用户分不清哪里是自己点到的地方。
 */
internal fun MainActivity.surfaceBackground(cornerDp: Int): Drawable = GradientDrawable().apply {
    shape = GradientDrawable.RECTANGLE
    setColor(UiPalette.SURFACE_ARGB)
    setStroke(dp(UiPalette.STROKE_DP), UiPalette.STROKE_ARGB)
    cornerRadius = dp(cornerDp).toFloat()
}

/** 底栏槽位的底：常态透明（底栏本身够浅了）、按下亮一点、生效中描一圈强调色（录制中可换红色）。 */
internal fun MainActivity.dockTileBackground(active: Boolean, accent: Int = UiPalette.ACCENT_ARGB): Drawable {
    val idle = GradientDrawable().apply {
        cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
        setColor(if (active) UiPalette.TILE_PRESSED_ARGB else Color.TRANSPARENT)
        if (active) setStroke(dp(UiPalette.STROKE_DP), accent)
    }
    return StateListDrawable().apply {
        addState(
            intArrayOf(android.R.attr.state_pressed),
            GradientDrawable().apply {
                setColor(UiPalette.TILE_PRESSED_ARGB)
                cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
            },
        )
        addState(intArrayOf(), idle)
    }
}

/** 危险动作那一行：1dp 红边 + 极淡红底。红字、红边、电源图标，三重标识。 */
internal fun MainActivity.dangerRowBackground(): Drawable = GradientDrawable().apply {
    setColor(0x1AF85149)
    setStroke(dp(UiPalette.STROKE_DP), UiPalette.DANGER_ARGB)
    cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
}

/** 自绘图标 → drawable 资源。模型里只有名字（[SessionDock.Icon]），映射只此一处。 */
internal fun MainActivity.iconRes(icon: SessionDock.Icon): Int = when (icon) {
    SessionDock.Icon.KEYBOARD -> R.drawable.ic_dock_keyboard
    SessionDock.Icon.MOUSE -> R.drawable.ic_dock_mouse
    SessionDock.Icon.AUDIO -> R.drawable.ic_dock_audio
    SessionDock.Icon.CAMERA -> R.drawable.ic_dock_camera
    SessionDock.Icon.UNLOCK -> R.drawable.ic_dock_unlock
    SessionDock.Icon.DETAIL -> R.drawable.ic_dock_detail
    SessionDock.Icon.MORE -> R.drawable.ic_dock_more
    SessionDock.Icon.POWER -> R.drawable.ic_dock_power
    SessionDock.Icon.STOP -> R.drawable.ic_dock_stop
}

/** 带标签的输入框（服务器表单、详情里的框）：与 `ui.field` 同一套令牌，对话框里也是浅色。 */
internal fun MainActivity.labeledInput(parent: LinearLayout, label: String, hint: String): EditText {
    parent.addView(TextView(this).apply {
        text = label
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
        setTextColor(ui.color(R.color.nyc_text_muted))
    })
    return EditText(this).apply {
        this.hint = hint
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_body))
        setTextColor(ui.color(R.color.nyc_text))
        setHintTextColor(ui.color(R.color.nyc_text_weak))
        isSingleLine = true
        background = getDrawable(R.drawable.bg_field)
        setPadding(dp(10), dp(8), dp(10), dp(8))
        minHeight = dp(38)
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { setMargins(0, dp(2), 0, dp(10)) }
        parent.addView(this)
    }
}

internal fun MainActivity.roundedBox(color: Int): android.graphics.drawable.Drawable =
    android.graphics.drawable.GradientDrawable().apply {
        setColor(color)
        cornerRadius = dp(8).toFloat()
        setStroke(dp(1), Color.parseColor("#30363D"))
    }

internal fun MainActivity.dp(value: Int): Int =
    (value * resources.displayMetrics.density).toInt()

/** 只关心 afterTextChanged 的 TextWatcher：三个输入框的 before/onChanged 都是空的。 */
@Suppress("EmptyFunctionBlock") // TextWatcher 三个回调都得实现；before/onChanged 故意留空。
internal class AfterTextChanged(private val action: (Editable?) -> Unit) : TextWatcher {
    override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
    override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
    override fun afterTextChanged(s: Editable?) = action(s)
}

