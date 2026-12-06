package com.nycdesk.server.core

/**
 * 按 Android API 级别分叉的那些决定。
 *
 * 为什么要有这个文件（而不是在调用点各写一遍 `if (SDK_INT >= N)`）：
 * - **一处定义阈值**：同一个数字同时用于「生产代码的版本门」与「单测的期望表」；
 * - **可测**：这些函数只吃一个 `sdk: Int`，JVM 单测可以按 21/23/26/33/35 逐档断言，
 *   不必等真机；
 * - **lint 的 NewApi 仍然管调用点**：真正调用某个 26+ API 的地方，必须有编译器能静态
 *   证明的版本门（`if (Build.VERSION.SDK_INT >= PlatformCompat.MIN_SDK_…)`），
 *   这个常量就是那扇门 —— 两边取同一个 `const val`，不会各写一个数字然后漂移。
 *
 * 21 是 AGP 8.x 的下界，也是本卡（用户 2026-12-06 要给老手机装）的目标：
 * 21-25 没有通知渠道、没有 `startForegroundService`、没有运行时权限。
 */
object PlatformCompat {
    /** 通知渠道（`NotificationChannel`）从 26 开始存在；更低的系统上「渠道」这个概念不存在。 */
    const val MIN_SDK_NOTIFICATION_CHANNEL = 26

    /** `Context.startForegroundService` 从 26 开始存在；21-25 只能 `startService`。 */
    const val MIN_SDK_FOREGROUND_SERVICE = 26

    /** 运行时权限（`checkSelfPermission` / `requestPermissions`）从 23 开始。 */
    const val MIN_SDK_RUNTIME_PERMISSIONS = 23

    /** `PowerManager.isIgnoringBatteryOptimizations` 与那个设置页从 23 开始。 */
    const val MIN_SDK_BATTERY_OPTIMIZATION = 23

    /** `PendingIntent.FLAG_IMMUTABLE` 从 23 开始；21-22 必须传 0（没有可变性概念）。 */
    const val MIN_SDK_PENDING_INTENT_IMMUTABLE = 23

    /** `Service.STOP_FOREGROUND_REMOVE`（以及带参数的 `stopForeground`）从 24 开始。 */
    const val MIN_SDK_STOP_FOREGROUND_REMOVE = 24

    /** `POST_NOTIFICATIONS` 运行时权限从 33 开始。 */
    const val MIN_SDK_POST_NOTIFICATIONS = 33

    /**
     * `PendingIntent.FLAG_IMMUTABLE` 的数值**在这里重写一份**：直接引用平台字段会让 lint
     * 报「字段需要 API 23」（它不接受"这个值从 API 1 起就等于 0x04000000"），
     * 而这个值本身就是稳定的 ABI 常量。单测钉住它与 AOSP 一致。
     */
    const val FLAG_IMMUTABLE = 0x04000000

    /** 建通知时要不要走 `Notification.Builder(context, channelId)`。 */
    fun needsNotificationChannel(sdk: Int): Boolean = sdk >= MIN_SDK_NOTIFICATION_CHANNEL

    /** 启动前台服务时要用哪个入口（26+ 用 `startForegroundService`，否则 `startService`）。 */
    enum class ServiceStart { START_SERVICE, START_FOREGROUND_SERVICE }

    fun serviceStart(sdk: Int): ServiceStart =
        if (sdk >= MIN_SDK_FOREGROUND_SERVICE) ServiceStart.START_FOREGROUND_SERVICE else ServiceStart.START_SERVICE

    /** `PendingIntent.getActivity` 的 flag 位：21-22 传 0。 */
    fun pendingIntentFlags(sdk: Int): Int =
        if (sdk >= MIN_SDK_PENDING_INTENT_IMMUTABLE) FLAG_IMMUTABLE else 0

    /** 前台服务撤销时能不能用 `stopForeground(int)`；不能就退回 `stopForeground(true)`。 */
    fun usesStopForegroundFlags(sdk: Int): Boolean = sdk >= MIN_SDK_STOP_FOREGROUND_REMOVE

    /** 要不要申请「忽略电池优化」：21-22 没有这个机制，只能在设置里手动加白名单。 */
    fun supportsBatteryOptimizationExemption(sdk: Int): Boolean = sdk >= MIN_SDK_BATTERY_OPTIMIZATION

    /** 要不要申请通知运行时权限（33+ 才有）。 */
    fun needsPostNotificationsPermission(sdk: Int): Boolean = sdk >= MIN_SDK_POST_NOTIFICATIONS

    /** 需不需要走运行时权限 API（21-22 的权限全在安装时给）。 */
    fun usesRuntimePermissions(sdk: Int): Boolean = sdk >= MIN_SDK_RUNTIME_PERMISSIONS
}
