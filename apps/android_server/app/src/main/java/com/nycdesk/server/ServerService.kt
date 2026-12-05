package com.nycdesk.server

import android.app.*
import android.content.Context
import android.content.Intent
import android.os.*
import com.nycdesk.server.core.ServerState
import com.nycdesk.server.core.StartOutcome

/**
 * 承载三个 Go 进程的前台服务。
 *
 * 为什么必须是前台服务：Android 会在后台几分钟内冻结甚至杀掉普通进程，而「手机当服务器」
 * 的全部价值就在于它在你不用手机的时候仍然在线。前台服务 + 常驻通知是系统唯一认可的长跑形态；
 * 再加一把 PARTIAL_WAKE_LOCK，否则锁屏后 CPU 睡下去，进来的包要等到下一次唤醒才被处理
 * （表现是客户端握手超时，而服务器日志里一切正常）。
 *
 * 服务只做三件事：把状态摆在通知里、持有唤醒锁、把 [ServerRuntime] 的启动/停止放到后台线程。
 * 服务器本身的逻辑一律不在这一层（见 core/）。
 */
class ServerService : Service() {

    private val handler = Handler(Looper.getMainLooper())
    private var wakeLock: PowerManager.WakeLock? = null
    private var worker: Thread? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        ServerRuntime.init(this)
        createChannel()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> stopServer()
            else -> startServer()
        }
        // 不粘性：进程被系统杀掉后不要「自己复活却没有用户按过启动」，那会在用户不知情时
        // 重新占用端口与电池。
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        releaseWakeLock()
        super.onDestroy()
    }

    private fun startServer() {
        startForeground(NOTIFICATION_ID, buildNotification("启动中…"))
        acquireWakeLock()
        if (worker?.isAlive == true) {
            return
        }
        worker = Thread({
            val outcome = ServerRuntime.start()
            handler.post {
                updateNotification()
                if (outcome !is StartOutcome.Started) {
                    // 失败时不要留一个「前台服务在跑、服务器没在跑」的空壳：用户看到通知会以为
                    // 服务器还活着。错误本身已经在 App 界面上（ServerRuntime.state 是 Failed）。
                    shutdownSelf()
                }
            }
        }, "nycdesk-server-start").apply { start() }
    }

    private fun stopServer() {
        // 停止一律放到后台线程：启动线程可能还在等就绪行（最多 3 × 8s），
        // 在主线程 join 它就是一次 ANR —— 而「点了停止没反应」的用户会去点第二次。
        val starting = worker
        Thread({
            starting?.join(READY_WAIT_MS)
            ServerRuntime.stop()
            handler.post { shutdownSelf() }
        }, "nycdesk-server-stop").apply { worker = this }.start()
    }

    private fun shutdownSelf() {
        releaseWakeLock()
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    private fun updateNotification() {
        val state = ServerRuntime.state
        val text = when (state) {
            is ServerState.Running -> "运行中 · 入口 ${ServerRuntime.ports.entry} · ${ServerRuntime.componentsSummary()}"
            is ServerState.Failed -> "启动失败：${state.message}"
            else -> state.label()
        }
        val manager = getSystemService(NotificationManager::class.java)
        manager?.notify(NOTIFICATION_ID, buildNotification(text))
    }

    private fun buildNotification(text: String): Notification {
        val pending = PendingIntent.getActivity(
            this,
            0,
            Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        return Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.stat_sys_upload)
            .setContentTitle("NYCDesk 服务器")
            .setContentText(text)
            .setOngoing(true)
            .setContentIntent(pending)
            .build()
    }

    private fun createChannel() {
        val manager = getSystemService(NotificationManager::class.java) ?: return
        val channel = NotificationChannel(
            CHANNEL_ID,
            "服务器状态",
            NotificationManager.IMPORTANCE_LOW,
        ).apply {
            description = "手机端信令/中继服务器的常驻状态"
            setShowBadge(false)
        }
        manager.createNotificationChannel(channel)
    }

    private fun acquireWakeLock() {
        if (wakeLock?.isHeld == true) {
            return
        }
        val power = getSystemService(PowerManager::class.java) ?: return
        wakeLock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, WAKE_LOCK_TAG).apply {
            setReferenceCounted(false)
        }
        wakeLock?.acquire()
    }

    private fun releaseWakeLock() {
        runCatching { if (wakeLock?.isHeld == true) wakeLock?.release() }
        wakeLock = null
    }

    companion object {
        const val ACTION_START = "com.nycdesk.server.START"
        const val ACTION_STOP = "com.nycdesk.server.STOP"

        private const val CHANNEL_ID = "nycdesk_server"
        private const val NOTIFICATION_ID = 4211
        private const val WAKE_LOCK_TAG = "nycdesk:server"
        private const val READY_WAIT_MS = 12_000L

        fun startIntent(context: Context): Intent =
            Intent(context, ServerService::class.java).setAction(ACTION_START)

        fun stopIntent(context: Context): Intent =
            Intent(context, ServerService::class.java).setAction(ACTION_STOP)
    }
}
