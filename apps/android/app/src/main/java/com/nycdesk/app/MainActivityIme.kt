package com.nycdesk.app

import android.annotation.TargetApi
import android.graphics.Rect
import android.os.Build
import android.util.Log
import android.view.WindowInsets
import android.view.WindowInsetsAnimation
import com.nycdesk.app.view.ImeLift
import java.util.Locale
import kotlin.math.roundToInt

// ---------- 系统输入法（IME）避让（NYCD-481，方案 B）----------
//
// 键盘弹出时不改缩放：把画面整体上移，让「关注点」（最后一次点击/远端光标）落在键盘
// 上方可见区（留 ~1 行余量）；键盘收起时上移量清零。几何全部记在 RemoteViewport 里
// （绘制与触控读同一份 fit），这里只负责读 IME 高度并喂给 [RemoteViewport.setKeyboardLift]。
//
// 读高度：API 30+ 用 WindowInsets.Type.ime()，并用 WindowInsetsAnimation.Callback 让
// 上移与键盘动画逐帧同步；低版本/拿不到时用 getWindowVisibleDisplayFrame 高度差兜底。
// 本 App 零 androidx 依赖，所以直接用平台 API（与 ViewCompat / WindowInsetsCompat /
// WindowInsetsAnimationCompat 同义）。

/** 收起后兜底复位检查的延迟：系统收起动画结束后仍残留 lift 就强制清零。 */
private const val IME_RESIDUAL_CHECK_MS = 450L

/** 安装 IME 监听（wireEvents 调一次；重复调用无害）。 */
@Suppress("DEPRECATION") // API <30 的 systemWindowInsetBottom 兜底
internal fun MainActivity.installImeLiftWatcher() {
    if (imeWatcherInstalled || !isStageInitialized()) return
    imeWatcherInstalled = true
    stage.setOnApplyWindowInsetsListener { _, insets ->
        val height = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            if (insets.isVisible(WindowInsets.Type.ime())) {
                insets.getInsets(WindowInsets.Type.ime()).bottom.coerceAtLeast(0)
            } else {
                0
            }
        } else {
            // 低版本：systemWindowInsetBottom 在沉浸全屏下就是 IME 高度；拿不到时用可见区兜底。
            val rootHeight = stage.rootView.height
            val minPx = (rootHeight * ImeLift.VISIBLE_FRAME_MIN_FRACTION).toInt()
            val fromInset = insets.systemWindowInsetBottom.coerceAtLeast(0)
            val insetOk = if (fromInset >= minPx) fromInset else 0
            maxOf(insetOk, visibleFrameImeHeight())
        }
        imeTargetHeightPx = height
        if (!imeAnimating) applyImeHeight(height, animated = false)
        insets
    }
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
        installImeAnimationCallback()
    } else {
        // Android 10 及以下全屏标志下 IME insets 可能不派发：布局变化时用可见区高度差兜底。
        stage.viewTreeObserver.addOnGlobalLayoutListener {
            if (!imeWatcherInstalled) return@addOnGlobalLayoutListener
            val fromFrame = visibleFrameImeHeight()
            if (fromFrame != imeTargetHeightPx) {
                imeTargetHeightPx = fromFrame
                applyImeHeight(fromFrame, animated = false)
            }
        }
    }
    // 转屏 / 分屏 / adjustResize 压矮 stage 之后：按新的 stage 尺寸重算完整/可见高度与上移量。
    stage.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
        onStageLayoutForIme()
    }
}

@TargetApi(Build.VERSION_CODES.R)
private fun MainActivity.installImeAnimationCallback() {
    stage.setWindowInsetsAnimationCallback(
        object : WindowInsetsAnimation.Callback(
            WindowInsetsAnimation.Callback.DISPATCH_MODE_CONTINUE_ON_SUBTREE,
        ) {
            override fun onPrepare(animation: WindowInsetsAnimation) {
                if (animation.typeMask and WindowInsets.Type.ime() != 0) imeAnimating = true
            }

            override fun onProgress(
                insets: WindowInsets,
                runningAnimations: MutableList<WindowInsetsAnimation>,
            ): WindowInsets {
                if (runningAnimations.any { it.typeMask and WindowInsets.Type.ime() != 0 }) {
                    val height = insets.getInsets(WindowInsets.Type.ime()).bottom.coerceAtLeast(0)
                    applyImeHeight(height, animated = true)
                }
                return insets
            }

            override fun onEnd(animation: WindowInsetsAnimation) {
                if (animation.typeMask and WindowInsets.Type.ime() == 0) return
                imeAnimating = false
                // 收尾必须按最终状态落定（收起时 lift 精确清零），不能只停在最后一帧动画。
                // 目标高度来自 insets（收起时为 0）；根窗口 insets 说已经不可见时也按 0 收。
                val rootInsets = stage.rootWindowInsets
                val rootVisible = rootInsets != null && rootInsets.isVisible(WindowInsets.Type.ime())
                val finalHeight = if (imeTargetHeightPx <= 0 || (rootInsets != null && !rootVisible)) {
                    0
                } else {
                    imeTargetHeightPx
                }
                imeTargetHeightPx = finalHeight
                applyImeHeight(finalHeight, animated = false)
                refreshGeometry()
            }
        },
    )
}

/** 可见区高度差兜底：屏幕高度 - getWindowVisibleDisplayFrame().bottom，低于阈值当没弹键盘。 */
internal fun MainActivity.visibleFrameImeHeight(): Int {
    if (!isStageInitialized()) return 0
    val rect = Rect()
    stage.getWindowVisibleDisplayFrame(rect)
    val screenHeight = maxOf(resources.displayMetrics.heightPixels, stage.rootView.height)
    if (screenHeight <= 0 || rect.bottom <= 0) return 0
    val raw = (screenHeight - rect.bottom).coerceAtLeast(0)
    if (raw < (screenHeight * ImeLift.VISIBLE_FRAME_MIN_FRACTION).toInt()) return 0
    return raw
}

/**
 * 键盘高度变化（insets 落定或动画逐帧）：记录并落到几何。
 *
 * [animated] = true 只用于 API 30+ 的键盘动画帧（不写读数文本、不刷日志）；
 * false 是最终状态，收起时 [RemoteViewport.clearKeyboard] 会把 lift 精确清零。
 */
internal fun MainActivity.applyImeHeight(heightPx: Int, animated: Boolean) {
    val h = heightPx.coerceAtLeast(0)
    if (animated && h == imeHeightPx) return
    val wasHidden = imeHeightPx <= 0
    imeHeightPx = h
    if (wasHidden && h > 0) {
        // 键盘出现那一刻的关注点 = 最后一次点击/远端光标位置（缺省 5000,5000 视口中心）。
        keyboardFocusV = lastPoint.y.coerceIn(0, 10000) / 10000.0
    }
    syncImeLift(animated)
    // 动画帧不重摆（NYCD-488：逐帧重排会把布局与读数刷新翻倍）；落定后按最终高度让开 IME 浮层。
    if (!animated) {
        placeDirectBar()
        placeKeyboardPanel()
    }
}

/**
 * 按当前 IME 高度与 stage 尺寸重算避让并落进几何（同源：写 [viewport]，绘制与触控都读 fit）。
 *
 * 返回 true = fit 几何变了（已 reset planner 并重排画面）。
 */
internal fun MainActivity.syncImeLift(animated: Boolean): Boolean {
    if (!isStageInitialized()) return false
    val stageW = stage.width
    val stageH = stage.height
    if (stageW <= 0 || stageH <= 0) return false
    val h = imeHeightPx
    val changed = if (h <= 0) {
        viewport.clearKeyboard()
    } else {
        val loc = IntArray(2)
        stage.getLocationOnScreen(loc)
        val box = ImeLift.keyboardBox(
            stageHeight = stageH.toDouble(),
            stageTopOnScreen = loc[1].toDouble(),
            screenHeight = maxOf(resources.displayMetrics.heightPixels, stage.rootView.height).toDouble(),
            imeHeight = h.toDouble(),
        )
        viewport.setKeyboardLift(
            boxWidth = stageW.toDouble(),
            fullHeight = box.fullHeight,
            visibleHeight = box.visibleHeight,
            focusV = keyboardFocusV,
            marginPx = ImeLift.FOCUS_MARGIN_DP * density,
        )
    }
    if (!changed) {
        if (!animated) logImeLift(h)
        return false
    }
    planner.reset()
    if (animated) {
        applyVideoGeometry()
        inputPad?.invalidate()
    } else {
        refreshGeometry()
        logImeLift(h)
    }
    return true
}

/** 用户在远端按下（左/右/长按都算）：把关注点更新为这个落点；键盘开着就按新落点重算上移。 */
internal fun MainActivity.onRemoteClickFocus(yNorm: Int) {
    keyboardFocusV = yNorm.coerceIn(0, 10000) / 10000.0
    if (imeHeightPx > 0) syncImeLift(animated = false)
}

/** 离开画面/会话结束：丢掉键盘避让状态（stage 隐藏后不一定还收得到 insets）。 */
internal fun MainActivity.clearImeLift() {
    imeHeightPx = 0
    imeTargetHeightPx = 0
    imeAnimating = false
    if (viewport.clearKeyboard()) {
        planner.reset()
        refreshGeometry()
        logImeLift(0)
    }
    placeDirectBar()
    placeKeyboardPanel()
}

/** 收起键盘后的兜底：系统没派发隐藏事件 / 动画没收到尾巴时，仍把 lift 强制清零。 */
internal fun MainActivity.scheduleImeLiftResidualCheck() {
    if (!isStageInitialized()) return
    stage.postDelayed({
        if (!isStageInitialized()) return@postDelayed
        val stillVisible = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            val root = stage.rootWindowInsets
            root != null && root.isVisible(WindowInsets.Type.ime())
        } else {
            visibleFrameImeHeight() > 0
        }
        if (!stillVisible && (imeHeightPx > 0 || viewport.keyboardActive)) {
            imeTargetHeightPx = 0
            imeHeightPx = 0
            imeAnimating = false
            syncImeLift(animated = false)
            placeDirectBar()
            placeKeyboardPanel()
        }
    }, IME_RESIDUAL_CHECK_MS)
}

private fun MainActivity.onStageLayoutForIme() {
    if (!imeWatcherInstalled) return
    if (imeTargetHeightPx <= 0 && imeHeightPx <= 0) {
        val fromFrame = visibleFrameImeHeight()
        if (fromFrame > 0) {
            imeTargetHeightPx = fromFrame
            applyImeHeight(fromFrame, animated = false)
        }
        return
    }
    if (imeHeightPx <= 0) return
    // 键盘动画期间由 onProgress 逐帧落几何；这里再走一遍 refreshGeometry 只会把每帧的
    // 布局与读数刷新翻倍（NYCD-488：一次弹收 111 次 surfaceview_layout）。onEnd 按终态收口。
    if (imeAnimating) return
    syncImeLift(animated = false)
}

/** 真机验收读这一行：ime_lift h=… visible=… full=… lift=… fallback=… focusV=… scale=…。 */
internal fun MainActivity.logImeLift(h: Int) {
    val visible = viewport.keyboardVisibleHeight?.roundToInt() ?: 0
    val full = viewport.keyboardFullHeight?.roundToInt() ?: 0
    val line = "ime_lift h=$h visible=$visible full=$full" +
        " lift=${viewport.keyboardLiftPx.roundToInt()}" +
        " fallback=${viewport.keyboardFallback}" +
        " focusV=" + String.format(Locale.US, "%.3f", keyboardFocusV) +
        " scale=" + String.format(Locale.US, "%.2f", viewport.scale)
    if (line == loggedImeLift) return
    loggedImeLift = line
    Log.i("NYCDESK", line)
}
