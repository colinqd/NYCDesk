package com.nycdesk.app.media

/**
 * 被控端这次会话录的是什么范围。
 *
 * 为什么要有这个类型：Android 14（API 34）起，系统对话框默认给的是「单个应用」——
 * 用户直接点「下一步」就进了「选择要分享的应用」列表。被控端的语义却是「把这台手机的
 * 屏幕交给对端」，只录一个 App 时主控端看到的是「连上了但画面不动」，而链路上一个错误
 * 都不会有（NYCD-197 真机实测）。所以授权那一刻请求了什么范围，必须在被控页上写出来。
 *
 * 只有两种取值，因为平台**没有**把授权结果读回来的公开 API：android-34/35/36.1 的
 * `MediaProjection` 只有 `registerCallback`/`createVirtualDisplay`/`stop`，
 * `MediaProjectionConfig` 只有 `createConfigForDefaultDisplay`/`createConfigForUserChoice`
 * 两个工厂（`javap` 实读，见 NYCD-197 报告）。能如实说清的只有两件事：我们请求的是
 * 默认显示器整屏（[WholeScreen]），或者这次的对话框由系统决定、我们没请求到整屏
 * （[SystemChoice]）。编一个「读出来的范围」比不写更糟。
 */
enum class CaptureScope(val label: String) {
    /** 请求的是默认显示器整屏：API 34+ 走 `createConfigForDefaultDisplay()`；API < 34 系统本来只有这一种。 */
    WholeScreen("整个屏幕"),

    /** 默认显示器配置没走通，退回系统原本的对话框；那个对话框里「单个应用 / 整个屏幕」由用户选。 */
    SystemChoice("单个应用或整个屏幕（由系统对话框选择）"),
    ;

    companion object {
        /**
         * 这一行的文案。没有授权（[scope] 为 null：还没弹过对话框，或已回到未开启）时返回 null，
         * 不在没有会话的时候留一句会过期的范围。
         *
         * 只说范围、不带状态词：状态词由底部状态条唯一持有（2026-12-13 去重），
         * 这里多拼一句「状态：被控中」就是同一屏第二个「被控中」。
         */
        fun scopeLine(scope: CaptureScope?): String? =
            scope?.let { "捕获范围：${it.label}" }
    }
}
