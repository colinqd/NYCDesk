package com.nycdesk.server

import android.app.*
import android.content.Context
import android.content.Intent
import android.net.ConnectivityManager
import android.net.Network
import android.net.wifi.WifiManager
import android.os.*
import com.nycdesk.server.core.PlatformCompat
import com.nycdesk.server.core.ServerLock
import com.nycdesk.server.core.ServerLocks
import com.nycdesk.server.core.ServerState
import com.nycdesk.server.core.StartOutcome

/**
 * 承载三个 Go 进程的前台服务。
 *
 * 为什么必须是前台服务：Android 会在后台几分钟内冻结甚至杀掉普通进程，而「手机当服务器」
 * 的全部价值就在于它在你不用手机的时候仍然在线。前台服务 + 常驻通知是系统唯一认可的长跑形态。
 *
 * 抗休眠的四层（2026-12-06 现场「周期性掉线」之后补齐）：
 *   1. 前台服务 + 常驻通知：进程不被冻结（本类）；
 *   2. `PARTIAL_WAKE_LOCK`：锁屏后 CPU 不睡（[ServerLocks]）；
 *   3. `WIFI_MODE_FULL_HIGH_PERF`：Wi-Fi 射频不休眠 —— 只持 CPU 锁时，射频照样会在
 *      DTIM 间隙省电，路由器那一侧的 NAT 表项会过期，外面看到的是「连接被拒」（路由器回 RST），
 *      而手机上的服务其实一直活着；
 *   4. `START_STICKY` + `onTaskRemoved` 里的一次延时自重启：被系统/用户划掉后尽量自己爬起来。
 *
 * 这一层只做「活着」这件事；服务器逻辑在 [ServerRuntime] 与 core/ 里。
 */
class ServerService : Service() {

    private val handler = Handler(Looper.getMainLooper())
    private val locks = ServerLocks { line -> ServerRuntime.log.append("lock", line) }
    private val opLock = Any()
    private var startWorker: Thread? = null
    private var stopWorker: Thread? = null

    /**
     * 用户已经按了停止：排队等上一次停止收尾的启动线程看到它就不许再起。
     *
     * 为什么需要它：stop→start 连点时，新的启动线程要等停止线程把进程收干净再起；
     * 这期间用户又按了停止，如果启动线程不看这个标志，就会在停止之后把服务器拉起来。
     */
    @Volatile
    private var stopRequested = false
    private var heartbeat: Runnable? = null
    private var networkCallback: ConnectivityManager.NetworkCallback? = null
    private var networkReceiver: android.content.BroadcastReceiver? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        ServerRuntime.init(this)
        ServerRuntime.onServiceCreated()
        lifecycle(
            "event=service_create sdk=${Build.VERSION.SDK_INT} model=${Build.MODEL} " +
                "brand=${Build.BRAND} manufacturer=${Build.MANUFACTURER}",
        )
        registerLocks()
        createChannel()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val action = intent?.action ?: "null(系统重建)"
        lifecycle(
            "event=service_start_command action=$action startId=$startId flags=$flags " +
                "state=${ServerRuntime.state.label()}",
        )
        when (intent?.action) {
            ACTION_STOP -> stopServer()
            // intent == null：START_STICKY 让系统在我们被杀之后重建服务，此时没有任何 action。
            // 这条路径必须当作「继续提供服务」处理，而不是当成用户点了启动。
            else -> startServer(recreated = intent == null)
        }
        // START_STICKY：被系统杀掉（低内存/省电策略）之后由系统重建；重建时 intent 为 null，
        // 上面那条分支会把服务器重新拉起来。START_NOT_STICKY 会让「被杀」变成「永久停服」。
        return START_STICKY
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        lifecycle("event=service_task_removed state=${ServerRuntime.state.label()}：用户从最近任务里划掉了")
        scheduleRestart()
        super.onTaskRemoved(rootIntent)
    }

    override fun onDestroy() {
        lifecycle("event=service_destroy state=${ServerRuntime.state.label()} uptime=${ServerRuntime.uptimeMinutes()}min")
        stopHeartbeat()
        locks.releaseAll()
        ServerRuntime.onServiceDestroyed()
        super.onDestroy()
    }

    // --- 启停 ---

    private fun startServer(recreated: Boolean) {
        if (recreated) {
            ServerRuntime.noteServiceRecreated()
            lifecycle("event=service_recreated_by_system（START_STICKY）：重新拉起服务器")
        }
        startForeground(NOTIFICATION_ID, buildNotification("启动中…"))
        if (locks.acquireAll().isEmpty()) {
            lifecycle("event=locks_unavailable：一把锁都没拿到（省电策略可能立刻生效）")
        }
        raisePriority()
        startHeartbeat()
        startNetworkWatch()
        synchronized(opLock) {
            if (startWorker?.isAlive == true) {
                lifecycle("event=server_start_skipped：启动线程已在跑")
                return
            }
            stopRequested = false
            val previousStop = stopWorker
            val thread = Thread({
                // 上一次停止还在收进程：等它收完再起，否则 stop 会把刚拉起的这套又停掉。
                previousStop?.join(STOP_WAIT_MS)
                if (stopRequested) {
                    handler.post {
                        lifecycle("event=server_start_result outcome=Cancelled")
                        if (stopRequested) shutdownSelf()
                    }
                    return@Thread
                }
                val outcome = ServerRuntime.start()
                handler.post {
                    lifecycle("event=server_start_result outcome=${outcome.javaClass.simpleName}")
                    updateNotification()
                    when {
                        outcome is StartOutcome.Started -> Unit
                        // 停止线程会收尾；只有它已经放弃（start 线程还活着时它不 shutdown）才由这里收。
                        outcome is StartOutcome.Cancelled -> if (stopRequested) shutdownSelf()
                        // 重复启动被拒时服务器其实还在跑：不能把前台服务一起停掉。
                        ServerRuntime.state is ServerState.Running -> Unit
                        // 失败时不要留一个「前台服务在跑、服务器没在跑」的空壳：用户看到通知会以为
                        // 服务器还活着。错误本身已经在 App 界面上（ServerRuntime.state 是 Failed）。
                        else -> shutdownSelf()
                    }
                }
            }, "nycdesk-server-start")
            startWorker = thread
            thread.start()
        }
    }

    private fun stopServer() {
        lifecycle("event=server_stop_requested by=$ACTION_STOP")
        // 停止一律放到后台线程：ServerController.stop() 会取消正在等待就绪的启动并等它退出，
        // 在主线程做就是一次 ANR —— 而「点了停止没反应」的用户会去点第二次。
        synchronized(opLock) {
            stopRequested = true
            if (stopWorker?.isAlive == true) {
                lifecycle("event=server_stop_skipped：停止线程已在跑")
                return
            }
            val thread = Thread({
                ServerRuntime.stop()
                handler.post {
                    // 新的启动线程还在排队/启动中时由它自己收尾；已经跑起来（Running）更不能停。
                    val state = ServerRuntime.state
                    if (startWorker?.isAlive != true &&
                        state !is ServerState.Running &&
                        state !is ServerState.Starting
                    ) {
                        shutdownSelf()
                    }
                }
            }, "nycdesk-server-stop")
            stopWorker = thread
            thread.start()
        }
    }

    private fun shutdownSelf() {
        lifecycle("event=service_shutdown（停止服务器并撤掉前台状态）")
        stopHeartbeat()
        stopNetworkWatch()
        locks.releaseAll()
        if (Build.VERSION.SDK_INT >= PlatformCompat.MIN_SDK_STOP_FOREGROUND_REMOVE) {
            stopForeground(Service.STOP_FOREGROUND_REMOVE)
        } else {
            @Suppress("DEPRECATION")
            stopForeground(true)
        }
        stopSelf()
    }

    /**
     * 划掉任务之后的自重启：系统会连进程一起回收，所以用 AlarmManager 留一个延时 PendingIntent
     * （它能跨进程死亡存活），到点由 [RestartReceiver] 再把前台服务拉起来。
     */
    private fun scheduleRestart() {
        runCatching {
            val alarm = getSystemService(Context.ALARM_SERVICE) as? AlarmManager ?: return
            val pending = PendingIntent.getBroadcast(
                this,
                0,
                Intent(this, RestartReceiver::class.java),
                PlatformCompat.pendingIntentFlags(Build.VERSION.SDK_INT),
            )
            alarm.set(AlarmManager.RTC, System.currentTimeMillis() + RESTART_DELAY_MS, pending)
            lifecycle("event=service_restart_scheduled delay_ms=$RESTART_DELAY_MS")
        }.onFailure {
            lifecycle("event=service_restart_schedule_failed error=${it.message}")
        }
    }

    // --- 锁与优先级 ---

    private fun registerLocks() {
        val power = getSystemService(Context.POWER_SERVICE) as? PowerManager
        if (power != null) {
            locks.register(
                object : ServerLock {
                    override val name = "cpu(wake)"
                    private val lock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, WAKE_LOCK_TAG)

                    override fun acquire(): Boolean {
                        lock.setReferenceCounted(false)
                        if (!lock.isHeld) lock.acquire()
                        return lock.isHeld
                    }

                    override fun release() {
                        if (lock.isHeld) lock.release()
                    }

                    override fun isHeld(): Boolean = lock.isHeld
                },
            )
        }
        val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
        if (wifi != null) {
            locks.register(
                object : ServerLock {
                    override val name = "wifi(high_perf)"
                    private val lock = wifi.createWifiLock(
                        WifiManager.WIFI_MODE_FULL_HIGH_PERF,
                        WIFI_LOCK_TAG,
                    )

                    override fun acquire(): Boolean {
                        lock.setReferenceCounted(false)
                        if (!lock.isHeld) lock.acquire()
                        return lock.isHeld
                    }

                    override fun release() {
                        if (lock.isHeld) lock.release()
                    }

                    override fun isHeld(): Boolean = lock.isHeld
                },
            )
        }
    }

    /**
     * 把本线程抬到前台优先级。
     *
     * 这不是决定性的（前台服务的进程本来就有 oom_adj 保护），但它让「服务线程被调度得晚」
     * 这类抖动少一点，而且失败也无害 —— 所以直接吞掉异常。
     */
    private fun raisePriority() {
        runCatching {
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_FOREGROUND)
        }
    }

    // --- 心跳 ---

    private fun startHeartbeat() {
        if (heartbeat != null) {
            return
        }
        val tick = object : Runnable {
            override fun run() {
                lifecycle(
                    "event=service_alive uptime=${ServerRuntime.uptimeMinutes()}min " +
                        "restarts=${ServerRuntime.serviceRestarts} " +
                        "state=${ServerRuntime.state.label()} components=${ServerRuntime.componentsSummary()}",
                )
                handler.postDelayed(this, HEARTBEAT_MS)
            }
        }
        heartbeat = tick
        handler.postDelayed(tick, HEARTBEAT_MS)
    }

    private fun stopHeartbeat() {
        heartbeat?.let { handler.removeCallbacks(it) }
        heartbeat = null
    }

    // --- 网络变化（「周期性掉线」的关键证据）---

    /**
     * 把网络可用/丢失的时刻记进日志。
     *
     * 为什么这条比什么都重要：客户端的 `ECONNREFUSED` 既可能是「服务器没了」，也可能是
     * 「手机不在网上、路由器回 RST」。前者日志里会有 `event=component_exit`，后者会有
     * `event=network_lost` —— 两条一对，8 秒的掉线窗口立刻能归因。
     */
    private fun startNetworkWatch() {
        if (networkCallback != null || networkReceiver != null) return
        val manager = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
        if (Build.VERSION.SDK_INT >= 24) {
            if (manager == null) {
                lifecycle("event=network_watch_unavailable")
                return
            }
            val callback = object : ConnectivityManager.NetworkCallback() {
                override fun onAvailable(network: Network) {
                    ServerRuntime.refreshNetwork()
                    lifecycle("event=network_available net=$network addrs=${ServerRuntime.addresses.joinToString(",")}")
                }

                override fun onLost(network: Network) {
                    lifecycle("event=network_lost net=$network")
                }
            }
            runCatching { manager.registerDefaultNetworkCallback(callback) }
                .onSuccess { networkCallback = callback }
                .onFailure { lifecycle("event=network_watch_failed error=${it.message}") }
            return
        }
        // 21-23 只有这个已废弃的广播能用；它在这些版本上仍然是可靠的通知源。
        val receiver = object : android.content.BroadcastReceiver() {
            override fun onReceive(context: Context?, intent: Intent?) {
                ServerRuntime.refreshNetwork()
                lifecycle("event=network_changed addrs=${ServerRuntime.addresses.joinToString(",")}")
            }
        }
        runCatching {
            registerReceiver(receiver, android.content.IntentFilter(ConnectivityManager.CONNECTIVITY_ACTION))
        }.onSuccess { networkReceiver = receiver }
            .onFailure { lifecycle("event=network_watch_failed error=${it.message}") }
    }

    private fun stopNetworkWatch() {
        networkCallback?.let { callback ->
            runCatching {
                (getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager)
                    ?.unregisterNetworkCallback(callback)
            }
        }
        networkCallback = null
        networkReceiver?.let { receiver -> runCatching { unregisterReceiver(receiver) } }
        networkReceiver = null
    }

    // --- 通知 ---

    private fun lifecycle(line: String) = ServerRuntime.log.append("service", line)

    private fun updateNotification() {
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as? NotificationManager ?: return
        manager.notify(NOTIFICATION_ID, buildNotification(notificationText()))
    }

    private fun notificationText(): String {
        val state = ServerRuntime.state
        return when (state) {
            is ServerState.Running ->
                "运行中 ${ServerRuntime.uptimeMinutes()} 分钟 · 入口 ${ServerRuntime.ports.entry}"
            is ServerState.Failed -> "启动失败：${state.message}"
            else -> state.label()
        }
    }

    @Suppress("DEPRECATION")
    private fun buildNotification(text: String): Notification {
        val builder = if (Build.VERSION.SDK_INT >= PlatformCompat.MIN_SDK_NOTIFICATION_CHANNEL) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            // 21-25：没有渠道，重要度由优先级表达；PRIORITY_LOW 让它不出声、不弹头。
            Notification.Builder(this).setPriority(Notification.PRIORITY_LOW)
        }
        val pending = PendingIntent.getActivity(
            this,
            0,
            Intent(this, MainActivity::class.java),
            PlatformCompat.pendingIntentFlags(Build.VERSION.SDK_INT) or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        return builder
            .setSmallIcon(android.R.drawable.stat_sys_upload)
            .setContentTitle("NYCDesk 服务器")
            .setContentText(text)
            .setOngoing(true)
            .setContentIntent(pending)
            .build()
    }

    private fun createChannel() {
        if (Build.VERSION.SDK_INT < PlatformCompat.MIN_SDK_NOTIFICATION_CHANNEL) {
            return
        }
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as? NotificationManager ?: return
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

    companion object {
        const val ACTION_START = "com.nycdesk.server.START"
        const val ACTION_STOP = "com.nycdesk.server.STOP"

        private const val CHANNEL_ID = "nycdesk_server"
        private const val NOTIFICATION_ID = 4211
        private const val WAKE_LOCK_TAG = "nycdesk:server"
        private const val WIFI_LOCK_TAG = "nycdesk:server:wifi"

        /** 等上一次停止收完进程的上限：3 件 ×（3s 宽限 + 2s 强杀）≈ 15s。 */
        private const val STOP_WAIT_MS = 15_000L
        private const val RESTART_DELAY_MS = 3_000L
        private const val HEARTBEAT_MS = 5 * 60 * 1000L

        fun startIntent(context: Context): Intent =
            Intent(context, ServerService::class.java).setAction(ACTION_START)

        fun stopIntent(context: Context): Intent =
            Intent(context, ServerService::class.java).setAction(ACTION_STOP)

        /**
         * 启动服务的版本分叉：26+ 用 `startForegroundService`（系统给 5 秒窗口去
         * `startForeground`），21-25 只有 `startService`。
         */
        fun startFrom(context: Context) {
            val intent = startIntent(context)
            ServerRuntime.log.append(
                "app",
                "启动服务：${PlatformCompat.serviceStart(Build.VERSION.SDK_INT)}（sdk=${Build.VERSION.SDK_INT}）",
            )
            if (Build.VERSION.SDK_INT >= PlatformCompat.MIN_SDK_FOREGROUND_SERVICE) {
                context.startForegroundService(intent)
            } else {
                context.startService(intent)
            }
        }
    }
}

/**
 * 划掉任务后的自重启接收器。
 *
 * 为什么不是直接 `startService`：从后台启动前台服务在 Android 12+ 会被
 * `ForegroundServiceStartNotAllowedException` 拒掉。这里**允许失败**，但把失败原样写进日志 ——
 * 下次掉线时，「自重启被系统拒绝」和「自重启根本没触发」是两条完全不同的排查路径。
 */
class RestartReceiver : android.content.BroadcastReceiver() {
    override fun onReceive(context: android.content.Context, intent: android.content.Intent?) {
        ServerRuntime.log.append("service", "event=service_restart_fired")
        runCatching { ServerService.startFrom(context) }
            .onFailure {
                ServerRuntime.log.append(
                    "service",
                    "event=service_restart_failed error=${it.javaClass.simpleName}: ${it.message}",
                )
            }
    }
}
