package com.nycdesk.app.view

import kotlin.math.max
import kotlin.math.min

/**
 * 系统输入法（IME）弹出时的视口避让几何（NYCD-481，方案 B：不改缩放，只上移）。
 *
 * 为什么单独抽成纯函数：键盘高度、stage 是否被 adjustResize 压矮、关注点在哪，
 * 三件事都来自 Android 平台；但「上移多少、什么时候退回整幅 fit」是纯数学。放在这里
 * 之后 JVM 单测能直接穷举（[RemoteViewport] 只负责把它并进同一份 fit）。
 *
 * 口径（全部是像素，同一个 stage 坐标系）：
 *   * `fullHeight`    键盘收起时的完整盒子高度；
 *   * `visibleHeight` 键盘上沿以上的可见高度（<= fullHeight）；
 *   * 关注点 = 画面里归一化纵坐标 [focusV]（最后一次点击/远端光标/视口中心）。
 *
 * 三条约束：
 *   1. **不改缩放**：上移只挪 offsetY，内容宽高不动；
 *   2. **关注点落在键盘上方**：目标 y = `visibleHeight - marginPx`（留约一行余量）；
 *      关注点本来就在目标之上就不动（lift = 0）；
 *   3. **clamp**：整幅画面放得进键盘上方时，不把画面顶部顶出屏幕；任何情况下
 *      不把画面底边抬过「键盘上沿 - 余量」（上移量不超过内容在可见区上方的余量）。
 *
 * 键盘盖住盒子高度一半以上（[FALLBACK_IME_FRACTION]）时退回「按可见区重新 fit」：
 * 横屏/极小屏上键盘太高，整幅可见优先，不再硬把放大画面顶出屏幕。
 *
 * 零 `android.*` 依赖：JVM 单测直接驱动。
 */
object ImeLift {

    /** 关注点与键盘上沿之间留的余量（dp）：约一行文字 + 一点呼吸空间。 */
    const val FOCUS_MARGIN_DP: Double = 24.0

    /** 键盘盖住完整盒子高度的比例达到该值时，退回按可见区重新 fit（整幅可见优先）。 */
    const val FALLBACK_IME_FRACTION: Double = 0.5

    /**
     * 低版本兜底读 `getWindowVisibleDisplayFrame` 高度差时的最低比例：
     * 导航栏约占屏幕 5%，低于 12% 的差值一律当「没弹键盘」，不触发避让。
     */
    const val VISIBLE_FRAME_MIN_FRACTION: Double = 0.12

    /** 余量最多占可见高度的比例：极小可见区里不让余量把目标压到顶上去。 */
    const val MAX_MARGIN_FRACTION: Double = 0.25

    /** 键盘避让用到的盒子高度（stage 坐标，像素）。 */
    data class Box(
        /** 键盘上沿以上的可见高度。 */
        val visibleHeight: Double,
        /** 键盘收起时的完整盒子高度。 */
        val fullHeight: Double,
        /** stage 底部被键盘盖住的像素数（adjustResize 压矮 stage 时为 0）。 */
        val overlapPx: Double,
    )

    /**
     * 由 stage 尺寸、stage 在屏幕上的纵坐标、屏幕高度与 IME 高度，推出盒子几何。
     *
     * 同时兼容两种系统行为：
     *   * 键盘浮在 stage 上（edge-to-edge / 沉浸式，`overlapPx = imeHeight`）：
     *     `fullHeight = stageHeight`，stage 不变矮；
     *   * adjustResize 把 stage 压矮（`overlapPx = 0`）：
     *     `fullHeight = stageHeight + imeHeight`，保持键盘弹出前的缩放基准。
     * 两者算出的 `fullHeight` 都等于「键盘收起时的 stage 高度」。
     */
    fun keyboardBox(
        stageHeight: Double,
        stageTopOnScreen: Double,
        screenHeight: Double,
        imeHeight: Double,
    ): Box {
        val stage = if (stageHeight.isFinite() && stageHeight > 0.0) stageHeight else 0.0
        if (stage <= 0.0) return Box(0.0, 0.0, 0.0)
        val ime = if (imeHeight.isFinite() && imeHeight > 0.0) imeHeight else 0.0
        val screen = if (screenHeight.isFinite() && screenHeight > 0.0) screenHeight else 0.0
        if (ime <= 0.0 || screen <= 0.0) return Box(stage, stage, 0.0)
        val top = if (stageTopOnScreen.isFinite()) stageTopOnScreen.coerceAtLeast(0.0) else 0.0
        val imeTop = screen - ime
        val overlap = (top + stage - imeTop).coerceIn(0.0, stage)
        val visible = stage - overlap
        val available = (screen - top).coerceAtLeast(stage)
        val full = min(visible + ime, available).coerceAtLeast(stage)
        return Box(visible, full, overlap)
    }

    /** 键盘是否高到该退回「按可见区重新 fit」：盖住一半及以上（或可见区为空）。 */
    fun fallbackToVisibleFit(fullHeight: Double, visibleHeight: Double): Boolean {
        if (!(fullHeight > 0.0) || !visibleHeight.isFinite() || visibleHeight <= 0.0) return true
        val ime = fullHeight - visibleHeight
        if (ime <= 0.0) return false
        return ime >= fullHeight * FALLBACK_IME_FRACTION
    }

    /**
     * 上移量（px，>= 0）。
     *
     * @param contentHeight 当前缩放下的画面高度（px）
     * @param contentTop 未上移时画面顶边在完整盒子里的 y（含平移夹取）
     * @param visibleHeight 键盘上沿以上的可见高度（px）
     * @param focusV 关注点在画面里的归一化纵坐标（0..1）
     * @param marginPx 关注点离键盘上沿的余量（px）
     */
    fun liftPx(
        contentHeight: Double,
        contentTop: Double,
        visibleHeight: Double,
        focusV: Double,
        marginPx: Double,
    ): Double {
        if (!contentHeight.isFinite() || contentHeight <= 0.0) return 0.0
        if (!visibleHeight.isFinite() || visibleHeight <= 0.0) return 0.0
        if (!contentTop.isFinite()) return 0.0
        val v = if (focusV.isFinite()) focusV.coerceIn(0.0, 1.0) else 0.5
        val margin = if (marginPx.isFinite()) {
            marginPx.coerceIn(0.0, visibleHeight * MAX_MARGIN_FRACTION)
        } else {
            0.0
        }
        val target = visibleHeight - margin
        val focusY = contentTop + v * contentHeight
        if (focusY <= target) return 0.0
        var lift = focusY - target
        if (contentHeight <= visibleHeight) {
            // 整幅放得进键盘上方：顶部不许被顶出屏幕（lift <= contentTop）。
            lift = min(lift, max(0.0, contentTop))
        }
        // 底边不许抬过「键盘上沿 - 余量」：上移量不超过画面在可见区上方的余量。
        lift = min(lift, max(0.0, contentTop + contentHeight - target))
        return max(0.0, lift)
    }
}
