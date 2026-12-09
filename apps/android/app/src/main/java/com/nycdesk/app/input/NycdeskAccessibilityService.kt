package com.nycdesk.app.input

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.AccessibilityServiceInfo
import android.content.Context
import android.content.Intent
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityManager

/**
 * 被控端的无障碍服务：**只**申请注入必需的两种能力。
 *
 * 为什么是这两个：
 *   - `canPerformGestures`：点击/滑动/长按的唯一非 root 通道（`dispatchGesture`）；
 *   - `canRetrieveWindowContent`：`ACTION_SET_TEXT` 需要先拿到焦点输入框节点。
 *     没有它就只能点、不能打字，而「一台不能打字的被控手机」等于半残。
 *
 * 不申请 `FLAG_REPORT_VIEW_IDS` / `FLAG_RETRIEVE_INTERACTIVE_WINDOWS` / 触摸探索等任何额外能力：
 * 每一项都会扩大「这个服务能看到什么」，而注入只需要上两项。`flags` 保持 0。
 *
 * 断开语义：`onUnbind`/`onDestroy` 立刻把 [connected] 置空。注入侧每次调用前都读它
 * （见 [AccessibilityInputSink.isReady]），所以服务一断就**立刻**拒绝注入 —— 不存在
 * 「服务没了但缓存还认为能注入」的窗口。
 *
 * 清单与配置由 191 加（本文件的作者不动 `AndroidManifest.xml`），需要的内容见 NYCD-193 报告。
 */
class NycdeskAccessibilityService : AccessibilityService() {

    override fun onServiceConnected() {
        connectedService = this
        serviceInfo = (serviceInfo ?: AccessibilityServiceInfo()).apply {
            // 只关心窗口切换：注入不需要读事件流，只需要知道"现在哪个窗口有焦点"。
            eventTypes = AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED
            feedbackType = AccessibilityServiceInfo.FEEDBACK_GENERIC
            notificationTimeout = 100
            // 0 = 不申请任何额外能力（裸服务只做 canPerformGestures / 节点读取）。
            flags = 0
        }
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {
        // 注入是"拉"模型（用的时候去取焦点节点），不在这里攒事件。
    }

    override fun onInterrupt() {
        // 系统要求实现；没有正在进行的注入需要中断。
    }

    override fun onUnbind(intent: Intent?): Boolean {
        if (connectedService === this) connectedService = null
        return super.onUnbind(intent)
    }

    override fun onDestroy() {
        if (connectedService === this) connectedService = null
        super.onDestroy()
    }

    companion object {
        /**
         * 当前连着的服务实例；null = 没开/被系统关了。
         *
         * `@Volatile` 是必需的：写发生在系统回调（主线程），读发生在注入线程（会话线程）。
         * 少了它，注入线程可能一直读到旧值 —— 表现正是「服务已经关了，注入还在假装成功」。
         */
        @Volatile
        private var connectedService: NycdeskAccessibilityService? = null

        val connected: NycdeskAccessibilityService? get() = connectedService

        /**
         * 服务是否在系统设置里被勾选（不代表此刻已连上）。
         *
         * 用来给用户一句准确的话：没勾 = 「去设置里打开」，勾了但没连上 = 「服务被系统停了，
         * 重新打开一次」。两者处置不同，文案不能合并。
         */
        fun isEnabled(context: Context): Boolean {
            val manager = context.getSystemService(Context.ACCESSIBILITY_SERVICE) as? AccessibilityManager
                ?: return false
            @Suppress("DEPRECATION")
            val enabled = manager.getEnabledAccessibilityServiceList(AccessibilityServiceInfo.FEEDBACK_ALL_MASK)
            val expected = "${context.packageName}/${NycdeskAccessibilityService::class.java.name}"
            return enabled.any { info ->
                val service = info.resolveInfo?.serviceInfo ?: return@any false
                "${service.packageName}/${service.name}" == expected
            }
        }

        /** 打开系统「无障碍」设置页的 Intent（不指定包名：各 ROM 的入口不同，指定了反而打不开）。 */
        fun settingsIntent(): Intent =
            Intent(android.provider.Settings.ACTION_ACCESSIBILITY_SETTINGS)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
    }
}
