package com.nycdesk.app.session

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.IBinder
import android.util.Log
import com.nycdesk.app.MainActivity
import com.nycdesk.app.R

/**
 * 会话保活前台服务。
 *
 * 为什么需要它：MIUI（以及各家的省电策略）在 App 切到后台几秒内就会冻结进程，冻结之后
 * 心跳线程不再发帧，宿主按「任意字节刷新存活」的判据判死连接，于是用户切出去看一眼消息
 * 回来就发现会话没了。前台服务把进程钉在「有前台服务」这一档，进程不被冻结，心跳照发。
 *
 * 为什么类型是 connectedDevice：这不是媒体播放，也不是定位，而是「维持一条到远端机器的
 * 长连接」。Android 14 起前台服务必须声明类型，ServiceInfo 里的 CONNECTED_DEVICE 正是
 * 这一类；类型只影响系统对进程的记账，不改变任何网络行为。
 *
 * 通知本身不是目的：它是前台服务的强制配套（用户有权知道哪个 App 在后台占着一条连接），
 * 同时也是「会话还在跑」的可见凭据 —— 会话结束必须撤掉，否则会误导用户。
 */
class SessionForegroundService : Service() {

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        createChannel()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        // 幂等：重复 start 只是刷新通知文案，不会叠出第二个服务实例。
        val text = intent?.getStringExtra(EXTRA_TEXT).orEmpty()
        val foreground = startForegroundCompat(text)
        // 这一行是「握手期到底有没有保活」的唯一现场证据：界面在切走/锁屏时看不到任何字。
        Log.i(TAG, "fgs.foreground type=connected_device ok=$foreground text=$text")
        // 类型权限被收回、或 ROM 拒绝这一档保活时，宁可退成一次没有保活的会话，
        // 也不要让异常从 onStartCommand 冒出去把整个进程带崩（那样连失败文案都看不到）。
        if (!foreground) stopSelf()
        // NOT_STICKY：进程被杀说明会话已经没了，重启一个空壳服务只会留一条假通知。
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        // 撤通知是硬要求：留着一条「会话进行中」而会话已经结束，比不通知更糟。
        stopForeground(STOP_FOREGROUND_REMOVE)
        super.onDestroy()
    }

    /** @return false = 这一次没有真的升成前台服务（原因已进日志），调用方按降级处理。 */
    private fun startForegroundCompat(text: String): Boolean = try {
        val notification = buildNotification(text)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIFICATION_ID, notification, FOREGROUND_TYPE)
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
        true
    } catch (e: SecurityException) {
        // 类型权限被收回 / 声明缺失（Android 14+ 每种类型都要有同名权限）。
        Log.w(TAG, "fgs.foreground_refused cause=${e.javaClass.simpleName}: ${e.message}")
        false
    } catch (e: IllegalStateException) {
        // ServiceStartNotAllowedException（Android 12+ 从后台启动）与
        // MissingForegroundServiceTypeException 都是 IllegalStateException 的子类。
        Log.w(TAG, "fgs.foreground_refused cause=${e.javaClass.simpleName}: ${e.message}")
        false
    }

    private fun buildNotification(text: String): Notification {
        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }
        return builder
            .setSmallIcon(R.drawable.ic_session)
            .setContentTitle("NYCDesk 会话进行中")
            .setContentText(text)
            .setOngoing(true)
            .setShowWhen(false)
            .setCategory(Notification.CATEGORY_SERVICE)
            .setContentIntent(openAppIntent())
            .build()
    }

    /** 点通知回到会话：会话正在跑的时候，用户想要的下一步就是看画面。 */
    private fun openAppIntent(): PendingIntent {
        val intent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_NEW_TASK
        }
        return PendingIntent.getActivity(
            this,
            REQUEST_OPEN_APP,
            intent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
    }

    private fun createChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val manager = getSystemService(NotificationManager::class.java) ?: return
        if (manager.getNotificationChannel(CHANNEL_ID) != null) return
        val channel = NotificationChannel(
            CHANNEL_ID,
            "会话保活",
            // LOW：保活通知不该响铃、不该弹窗，它只是「会话还在跑」的状态显示。
            NotificationManager.IMPORTANCE_LOW,
        ).apply {
            description = "远程桌面会话进行中时显示，断开后自动消失"
            setShowBadge(false)
            enableVibration(false)
            setSound(null, null)
        }
        manager.createNotificationChannel(channel)
    }

    companion object {
        private const val TAG = "NycDeskFgs"
        private const val CHANNEL_ID = "nycdesk.session"
        private const val NOTIFICATION_ID = 0x4E5943
        private const val REQUEST_OPEN_APP = 0x4E59
        private const val EXTRA_TEXT = "nycdesk.session.text"

        /** 前台服务类型：维持一条到远端设备的长连接（Android 14 起必须声明）。 */
        private val FOREGROUND_TYPE = android.content.pm.ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE

        /**
         * 启动/刷新保活服务。[text] 是通知副标题，通常是「host:port」。
         *
         * 调用方保证只在 Activity 还可见时调用（状态机在 CONNECTING 阶段就返回
         * StartKeepAlive），因为 Android 12 起后台启动前台服务会抛
         * ForegroundServiceStartNotAllowedException。
         *
         * @return false = 系统当场拒绝了这次启动（原因已进日志）。调用方照常继续握手，
         * 但这一次没有保活 —— 切走就可能被冻结，这一点必须能从日志里查出来。
         */
        fun start(context: Context, text: String): Boolean {
            val intent = Intent(context, SessionForegroundService::class.java)
                .putExtra(EXTRA_TEXT, text)
            return try {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    context.startForegroundService(intent)
                } else {
                    context.startService(intent)
                }
                true
            } catch (e: IllegalStateException) {
                // ForegroundServiceStartNotAllowedException：Activity 已经不满足「可见」条件。
                Log.w(TAG, "fgs.start_refused cause=${e.javaClass.simpleName}: ${e.message}")
                false
            } catch (e: SecurityException) {
                Log.w(TAG, "fgs.start_refused cause=${e.javaClass.simpleName}: ${e.message}")
                false
            }
        }

        /** 停止服务并撤通知。会话结束、断开、断线都要调。 */
        fun stop(context: Context) {
            context.stopService(Intent(context, SessionForegroundService::class.java))
        }
    }
}
