package com.nycdesk.app

import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import com.nycdesk.app.view.SessionDock
import com.nycdesk.app.view.WheelBarLayout
import com.nycdesk.app.view.WheelBarView

/** 半透明滚轮条开关的落盘键（默认开，跨会话记住）。 */
internal const val KEY_WHEEL_BAR = "wheel_bar"

/** 读滚轮条开关；没存过或读坏了都回到默认「开」。 */
internal fun MainActivity.loadWheelBarEnabled(): Boolean = prefs().getBoolean(KEY_WHEEL_BAR, true)

/**
 * 建半透明滚轮条（NYCD-485）：贴右缘中段，只消费自己矩形内的触摸。
 *
 * 发送接现有 [MainActivity.verticalWheel]（= `wheelHandler(horizontal = false)`），
 * 落点用 [MainActivity.lastPoint]（当前远端光标位置）—— 与鼠标面板 ▲/▼ 同一口径，
 * 协议字段与 `gesture_out=wheel` 日志格式不变。
 */
internal fun MainActivity.buildWheelBar(): WheelBarView {
    wheelBarEnabled = loadWheelBarEnabled()
    val sensitivity = wheelSensitivity
    val bar = WheelBarView(this).apply {
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { gravity = Gravity.TOP or Gravity.START }
        visibility = if (wheelBarEnabled) View.VISIBLE else View.GONE
        wheelSensitivity = sensitivity
        onWheel = { delta -> verticalWheel(delta, lastPoint.x, lastPoint.y) }
    }
    wheelBar = bar
    return bar
}

/** 按 stage 当前尺寸重算滚轮条矩形（贴右缘中段、40dp 宽、45% 高；转屏/分屏后重新夹取）。 */
internal fun MainActivity.placeWheelBar() {
    val bar = wheelBar ?: return
    if (!isStageInitialized()) return
    val rect = WheelBarLayout.rect(stage.width, stage.height, density)
    if (rect.width <= 0 || rect.height <= 0) return
    val lp = bar.layoutParams as? FrameLayout.LayoutParams ?: return
    if (lp.width == rect.width && lp.height == rect.height) {
        if (lp.leftMargin == rect.left && lp.topMargin == rect.top) return
    }
    lp.width = rect.width
    lp.height = rect.height
    lp.leftMargin = rect.left
    lp.topMargin = rect.top
    bar.layoutParams = lp
}

/** 「更多」抽屉「滚轮条」行：开/关切换并落盘；隐藏时条 GONE 且不吃触摸。 */
internal fun MainActivity.toggleWheelBar() {
    wheelBarEnabled = !wheelBarEnabled
    prefs().edit().putBoolean(KEY_WHEEL_BAR, wheelBarEnabled).apply()
    applyWheelBarVisibility()
    Log.i("NYCDESK", "wheel_bar=$wheelBarEnabled")
}

/** 把滚轮条开关落到视图与抽屉行：两处永远从同一个布尔推出来，不各记一份。 */
internal fun MainActivity.applyWheelBarVisibility() {
    val bar = wheelBar
    if (bar != null) {
        if (wheelBarEnabled) {
            bar.visibility = View.VISIBLE
            placeWheelBar()
        } else {
            bar.stopInertia()
            bar.visibility = View.GONE
        }
    }
    setDockRowValue(SessionDock.ROW_WHEEL_BAR, if (wheelBarEnabled) "开" else "关")
    setDockRowContentDescription(
        SessionDock.ROW_WHEEL_BAR,
        "滚轮条：贴右缘的半透明滚轮条（当前" + (if (wheelBarEnabled) "开" else "关") + "，点一下切换）",
    )
}
