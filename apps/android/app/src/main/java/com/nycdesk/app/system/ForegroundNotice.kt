package com.nycdesk.app.system

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.os.Build
import com.nycdesk.app.R

/**
 * 前台服务的通知样板。
 *
 * 被控端（[com.nycdesk.app.net.host.HostService]）与会话保活
 * （[com.nycdesk.app.session.SessionForegroundService]）只在文案、渠道 id 与「点按去哪里」上不同：
 * 建一条常驻状态通知、按 Q 分档调 `startForeground`、登记一个低重要度渠道，这三段是同一件事。
 *
 * 为什么抽出来：分档判断是平台契约，两处各写一遍就各自演进过（漏掉 Android 14 的类型参数
 * 是启动即崩）；契约只留一处，分档不会再分叉。文案与点按动作仍是各自的，因为那是语义。
 */
object ForegroundNotice {

    /** 状态型通知：常驻、不响、不显示时间；点按动作由调用方给。 */
    fun build(
        context: Context,
        channelId: String,
        title: String,
        text: String,
        contentIntent: PendingIntent,
    ): Notification {
        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(context, channelId)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(context)
        }
        return builder
            .setSmallIcon(R.drawable.ic_session)
            .setContentTitle(title)
            .setContentText(text)
            .setOngoing(true)
            .setShowWhen(false)
            .setCategory(Notification.CATEGORY_SERVICE)
            .setContentIntent(contentIntent)
            .build()
    }

    /** Q 起前台服务必须声明类型；更老的系统没有这个参数。 */
    fun start(service: Service, notificationId: Int, notification: Notification, foregroundType: Int) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            service.startForeground(notificationId, notification, foregroundType)
        } else {
            service.startForeground(notificationId, notification)
        }
    }

    /** 状态显示用渠道：LOW、无铃声、无振动、无角标。同 id 的渠道由系统幂等处理。 */
    fun ensureChannel(context: Context, id: String, name: String, description: String) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val manager = context.getSystemService(NotificationManager::class.java) ?: return
        val channel = NotificationChannel(id, name, NotificationManager.IMPORTANCE_LOW).apply {
            this.description = description
            setShowBadge(false)
            enableVibration(false)
            setSound(null, null)
        }
        manager.createNotificationChannel(channel)
    }
}
