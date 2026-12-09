package com.nycdesk.app.media

import android.content.Intent
import android.media.projection.MediaProjectionConfig
import android.media.projection.MediaProjectionManager
import android.os.Build

/**
 * 屏幕录制授权：弹哪个系统对话框、以及它请求的范围。
 *
 * 根因（NYCD-197）：不带 config 的 `createScreenCaptureIntent()` 在 Android 14+ 上让系统
 * **默认选中「单个应用」**（对话框里是一个 Spinner，直接点「下一步」就进应用选择列表）。
 * 对桌面端/旧系统这条路径无所谓，对**被控端**就是错的默认：被控端要的是整台手机的屏幕。
 * 平台的正确做法是给对话框一个默认显示器的配置 —— `createConfigForDefaultDisplay()` 一传，
 * 系统就不再问模式，直接确认即可整屏捕获。API < 34 没有这个配置，也没有「单个应用」这一项，
 * 走原来的 `createScreenCaptureIntent()` 就是整屏。
 *
 * 兜底不丢：配置建不起来或系统不认时，退回原来那个带模式选择的对话框，会话照跑，
 * 只是范围要如实标成 [CaptureScope.SystemChoice]（见 [ConsentPlan]）。
 */
object ScreenCaptureConsent {

    /**
     * 默认显示器配置与「单个应用」那一项都是 Android 14（API 34）才进来的。
     * 写死 34 而不是引 `Build.VERSION_CODES.UPSIDE_DOWN_CAKE`：判断表要在 JVM 单测里跑，
     * 而它是纯逻辑、不该拖进 `android.os.Build`。
     */
    internal const val DEFAULT_DISPLAY_SDK = 34

    /** 一次授权请求的两半：要弹的 Intent + 它请求的范围（范围跟着 Intent 走，不许分开传）。 */
    class Request(val intent: Intent, val scope: CaptureScope)

    /**
     * 弹对话框用这个。[manager] 取不到时由调用方按原有方式失败，这里不兜。
     *
     * 内部一律 `runCatching`：`createScreenCaptureIntent` 的异常不该把「被控」按钮打成崩溃。
     */
    fun request(
        manager: MediaProjectionManager,
        sdkInt: Int = Build.VERSION.SDK_INT,
    ): Request {
        val built = ConsentPlan(
            sdkInt = sdkInt,
            newDefaultDisplayConfig = { MediaProjectionConfig.createConfigForDefaultDisplay() },
            newIntentWithConfig = { config -> manager.createScreenCaptureIntent(config) },
            newUserChoiceIntent = { manager.createScreenCaptureIntent() },
        ).build()
        return Request(built.intent, built.scope)
    }
}

/** [ConsentPlan] 的产物：要弹的 Intent 与它对应的范围。 */
internal class ConsentBuild<TIntent>(val intent: TIntent, val scope: CaptureScope)

/**
 * 「弹哪个 Intent、范围算哪种」的判断表。纯逻辑（不碰 Android 框架），两条规则都在这里：
 *
 *   * API >= 34：先要默认显示器整屏的配置。拿到了 → 对话框不再问模式，范围就是[CaptureScope.WholeScreen]。
 *   * 配置建不起来 / 系统不认 / API < 34：退回 `createScreenCaptureIntent()`。API 34+ 时那个对话框
 *     带「单个应用」选项、用户选了什么我们读不回来，所以标[CaptureScope.SystemChoice]；
 *     API < 34 时系统只有整屏一种，标[CaptureScope.WholeScreen]。
 *
 * 泛型是为了让 JVM 单测能塞假 Intent/假配置进来（真 `MediaProjectionManager` 没法在单测里造）。
 */
internal class ConsentPlan<TConfig : Any, TIntent>(
    private val sdkInt: Int,
    private val newDefaultDisplayConfig: () -> TConfig?,
    private val newIntentWithConfig: (TConfig) -> TIntent?,
    private val newUserChoiceIntent: () -> TIntent,
) {
    fun build(): ConsentBuild<TIntent> {
        if (sdkInt >= ScreenCaptureConsent.DEFAULT_DISPLAY_SDK) {
            val config = runCatching { newDefaultDisplayConfig() }.getOrNull()
            val whole = config?.let { runCatching { newIntentWithConfig(it) }.getOrNull() }
            if (whole != null) return ConsentBuild(whole, CaptureScope.WholeScreen)
            return ConsentBuild(newUserChoiceIntent(), CaptureScope.SystemChoice)
        }
        return ConsentBuild(newUserChoiceIntent(), CaptureScope.WholeScreen)
    }
}
