package com.nycdesk.app.net.host

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import com.nycdesk.app.R

/**
 * 被控中的前台服务：`mediaProjection` + `dataSync` 两种类型。
 *
 * 为什么必须是前台服务：
 * - 被控时要持续采集/推流，进程一旦被系统当后台进程回收，主控端看到的是"画面冻住"；
 * - Android 14 起，`getMediaProjection()` 的调用方必须有一个 `mediaProjection` 类型的
 *   前台服务在跑，否则系统直接拒绝（192 的采集实现依赖这一条）。
 *
 * `dataSync` 是"维持一条到远端设备的数据长连接"这一档；两种类型都不改变网络行为，
 * 只影响系统对进程的记账。权限在 `AndroidManifest.xml` 里逐条声明。
 *
 * 通知不是装饰：它是用户**唯一能在不回到 App 的情况下断开被控**的入口。
 * 所以通知本体点下去就是断开（标题原文「NYCDesk 被控中 · 点按断开」），
 * 而不是"打开 App 再看"——被控端主人看到通知时，想做的动作通常是立刻停。
 *
 * `START_NOT_STICKY`：进程被杀说明会话已经不在了，重启一个空壳服务只会留一条假通知。
 */
class HostService : Service() {

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        createChannel()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_DISCONNECT) {
            HostEngine.get(this).stopByUser(HostTexts.BUTTON_STOP)
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
            return START_NOT_STICKY
        }
        val projectionGranted = intent?.getBooleanExtra(EXTRA_PROJECTION, false) ?: false
        val port = intent?.getIntExtra(EXTRA_PORT, HostSession.DEFAULT_PORT) ?: HostSession.DEFAULT_PORT
        startForegroundCompat(projectionGranted, port)
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        // 服务被系统/用户划掉而销毁时，端口与注入能力必须一起消失：留着监听端口而通知没了，
        // 用户就失去了"我还被控着"的唯一可见信号。
        HostEngine.get(this).stopByUser("被控服务已停止")
        stopForeground(STOP_FOREGROUND_REMOVE)
        super.onDestroy()
    }

    private fun startForegroundCompat(projectionGranted: Boolean, port: Int) {
        val notification = buildNotification(port)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val type = ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC or
                (if (projectionGranted) ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION else 0)
            startForeground(NOTIFICATION_ID, notification, type)
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
    }

    private fun buildNotification(port: Int): Notification {
        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }
        return builder
            .setSmallIcon(R.drawable.ic_session)
            .setContentTitle(HostTexts.NOTIFICATION_TITLE)
            .setContentText(HostTexts.notificationText(port))
            .setOngoing(true)
            .setShowWhen(false)
            .setCategory(Notification.CATEGORY_SERVICE)
            .setContentIntent(disconnectIntent())
            .build()
    }

    /** 点通知 = 断开。用 getService 而不是 getActivity：不需要把用户带回任何界面。 */
    private fun disconnectIntent(): PendingIntent {
        val intent = Intent(this, HostService::class.java).apply {
            action = ACTION_DISCONNECT
        }
        return PendingIntent.getService(
            this,
            REQUEST_DISCONNECT,
            intent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
    }

    /**
     * 被控端自己的通知渠道（与主控端"会话保活"分渠道：两条通知的语义相反，
     * 用户关掉一条不该连带关掉另一条）。LOW：状态显示，不响铃、不弹窗。
     */
    private fun createChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val manager = getSystemService(NotificationManager::class.java) ?: return
        val channel = NotificationChannel(
            HostTexts.NOTIFICATION_CHANNEL_ID,
            HostTexts.NOTIFICATION_CHANNEL_NAME,
            NotificationManager.IMPORTANCE_LOW,
        )
        channel.description = "手机作为被控端时显示；点按通知即可断开"
        channel.setShowBadge(false)
        channel.enableVibration(false)
        channel.setSound(null, null)
        manager.createNotificationChannel(channel)
    }

    companion object {
        private const val CHANNEL_ID = HostTexts.NOTIFICATION_CHANNEL_ID
        private const val NOTIFICATION_ID = 0x4E5948
        private const val REQUEST_DISCONNECT = 0x4E5A
        private const val EXTRA_PROJECTION = "nycdesk.host.projection"
        private const val EXTRA_PORT = "nycdesk.host.port"
        private const val ACTION_DISCONNECT = "com.nycdesk.app.host.DISCONNECT"

        /**
         * 启动/刷新被控服务。
         *
         * 只允许在 Activity 可见时调用（Android 12 起后台启动前台服务会抛异常）；
         * 本项目的调用点就是用户点「允许被控」那一刻。
         */
        fun start(context: Context, projectionGranted: Boolean, port: Int) {
            val intent = Intent(context, HostService::class.java)
                .putExtra(EXTRA_PROJECTION, projectionGranted)
                .putExtra(EXTRA_PORT, port)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                context.startForegroundService(intent)
            } else {
                context.startService(intent)
            }
        }

        fun stop(context: Context) {
            context.stopService(Intent(context, HostService::class.java))
        }
    }
}
