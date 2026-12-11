package com.nycdesk.app.view

import android.view.View
import android.widget.FrameLayout

/**
 * 键盘面板的摆放与量测：两处「把 [KeyboardShelf] 的结论落到 View 上」的换算。
 *
 * 单独成文件是为了让面板类只回答「长什么样、点了做什么」，也守住 detekt 的单文件函数上限。
 */

/**
 * 按给定宽度量一次内容高度（AT_MOST：内容不该超过可视区，量准之后才谈按比例再夹一次）。
 */
internal fun measurePanelContent(panel: View, widthPx: Int, maxHeightPx: Int): Int {
    panel.measure(
        View.MeasureSpec.makeMeasureSpec(widthPx, View.MeasureSpec.EXACTLY),
        View.MeasureSpec.makeMeasureSpec(maxHeightPx.coerceAtLeast(0), View.MeasureSpec.AT_MOST),
    )
    return panel.measuredHeight
}

/**
 * 拖动中的落点：按父容器的当前尺寸夹取，所以面板拖不出屏幕。
 *
 * 父容器就是 stage：Activity 是 adjustResize，输入法弹出时它已经变矮，拿到的是**当下**的可视区。
 */
internal fun movePanelInParent(panel: View, wantLeft: Int, wantTop: Int) {
    val parent = panel.parent as? View ?: return
    val lp = panel.layoutParams as? FrameLayout.LayoutParams ?: return
    if (parent.width <= 0 || parent.height <= 0) return
    val density = panel.resources.displayMetrics.density
    val bounds = KeyboardShelf.Area(
        parent.width,
        parent.height,
        UiPalette.px(KeyboardShelf.MIN_VISIBLE_DP, density),
        KeyboardShelf.bottomInsetPx(density),
    )
    val box = KeyboardShelf.Box(panel.width, panel.height)
    val horizontal = KeyboardShelf.horizontalRange(box, bounds)
    val vertical = KeyboardShelf.verticalRange(box, bounds)
    lp.leftMargin = wantLeft.coerceIn(horizontal.low, horizontal.high)
    lp.topMargin = wantTop.coerceIn(vertical.low, vertical.high)
    panel.layoutParams = lp
}
