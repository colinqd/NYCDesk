package com.nycdesk.server

import android.content.Context
import android.os.Build
import com.nycdesk.server.core.CertificateStore
import com.nycdesk.server.core.LaunchPlans
import com.nycdesk.server.core.LogRing
import com.nycdesk.server.core.NativeBinaries
import com.nycdesk.server.core.NetworkAddresses
import com.nycdesk.server.core.ProcessIdent
import com.nycdesk.server.core.RelayAdvertisement
import com.nycdesk.server.core.RelaySecret
import com.nycdesk.server.core.RelaySelfCheck
import com.nycdesk.server.core.RuntimeProcessRunner
import com.nycdesk.server.core.ServerController
import com.nycdesk.server.core.ServerLaunch
import com.nycdesk.server.core.ServerPaths
import com.nycdesk.server.core.ServerPorts
import com.nycdesk.server.core.ServerState
import com.nycdesk.server.core.StartOutcome
import com.nycdesk.server.core.SystemPortProbe
import java.io.File
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.ServerSocket

/**
 * 进程内的服务器门面：界面与服务共用同一份状态。
 *
 * 为什么是 object 而不是「Activity 持有 + 服务再持有一份」：前台服务可能比界面活得久
 * （用户切走、旋屏、锁屏），状态必须有一个不随 Activity 销毁的地方；反过来界面要能看到
 * 服务里那份状态，两边指向同一个对象最省事。
 *
 * 所有方法里只有 [start] 会阻塞（起进程 + 等就绪，最多几秒），调用方必须放到后台线程。
 */
object ServerRuntime {
    private const val PREFS = "nycdesk_server"

    val log = LogRing(LogRing.DEFAULT_CAPACITY)

    @Volatile
    private var appContext: Context? = null
    private var binaries: NativeBinaries? = null
    private var paths: ServerPaths? = null
    private var controller: ServerController? = null

    @Volatile
    var ports: ServerPorts = ServerPorts()
        private set

    /** 用户手填的对外地址（空 = 自动挑一个）。 */
    @Volatile
    var advertisedHostOverride: String = ""
        private set

    @Volatile
    var pin: String? = null
        private set

    /** 本次运行新建了证书（指纹变了，要提醒用户重配客户端）。 */
    @Volatile
    var certificateRegenerated: Boolean = false
        private set

    @Volatile
    var addresses: List<String> = emptyList()
        private set

    @Volatile
    var lastError: String? = null
        private set

    /** 前台服务第一次 onCreate 的时间（用于「连续运行 X 分钟」）。 */
    @Volatile
    private var serviceStartedAt: Long = 0L

    /** 服务被系统重建（START_STICKY）或任务被划掉后自重启的次数。 */
    @Volatile
    var serviceRestarts: Int = 0
        private set

    @Volatile
    private var deviceInfoLogged = false

    /** 证书/日志里的补充说明（例如 pin 文件按 ca.pem 重算）。 */
    @Volatile
    var notes: List<String> = emptyList()
        private set

    val state: ServerState
        get() = controller?.state ?: ServerState.Stopped

    /** 服务已连续运行的分钟数（没启动过就是 0）。这是「掉线窗口里服务还在不在」的唯一判据。 */
    fun uptimeMinutes(): Long {
        val started = serviceStartedAt
        if (started <= 0L) return 0L
        return (System.currentTimeMillis() - started) / 60_000L
    }

    @Synchronized
    fun onServiceCreated() {
        if (serviceStartedAt == 0L) {
            serviceStartedAt = System.currentTimeMillis()
        }
        logDeviceInfoOnce()
    }

    @Synchronized
    fun onServiceDestroyed() {
        serviceStartedAt = 0L
    }

    @Synchronized
    fun noteServiceRecreated() {
        serviceStartedAt = System.currentTimeMillis()
        serviceRestarts += 1
    }

    /**
     * 把设备与省电状态记一次：排查「周期性掉线」时，这几行决定了下一步查哪儿
     * （厂商省电策略 / 电池优化豁免 / Wi-Fi 射频）。
     */
    private fun logDeviceInfoOnce() {
        if (deviceInfoLogged) return
        deviceInfoLogged = true
        val context = appContext ?: return
        val power = context.getSystemService(Context.POWER_SERVICE) as? android.os.PowerManager
        val ignoring = if (Build.VERSION.SDK_INT >= 23 && power != null) {
            runCatching { power.isIgnoringBatteryOptimizations(context.packageName) }.getOrDefault(false)
        } else {
            false
        }
        log.append(
            "app",
            "event=device_info sdk=${Build.VERSION.SDK_INT} model=${Build.MODEL} " +
                "brand=${Build.BRAND} battery_optimization_exempt=$ignoring",
        )
    }

    fun init(context: Context) {
        if (controller != null) {
            return
        }
        val app = context.applicationContext
        appContext = app
        binaries = NativeBinaries(File(app.applicationInfo.nativeLibraryDir))
        paths = ServerPaths(app.filesDir)
        val prefs = app.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        ports = ServerPorts(
            entry = prefs.getInt(KEY_ENTRY, ServerPorts.DEFAULT_ENTRY),
            signaling = prefs.getInt(KEY_SIGNALING, ServerPorts.DEFAULT_SIGNALING),
            relay = prefs.getInt(KEY_RELAY, ServerPorts.DEFAULT_RELAY),
            stun = prefs.getInt(KEY_STUN, ServerPorts.DEFAULT_STUN),
        )
        advertisedHostOverride = prefs.getString(KEY_ADVERTISE, "").orEmpty()
        refreshNetwork()
        controller?.stop()
        controller = ServerController(RuntimeProcessRunner(killHard = ::killHard), SystemPortProbe, log)
        pin = certificateStore().currentPin()
    }

    fun bind(context: Context) {
        init(context)
    }

    fun components(): Map<String, Boolean> = controller?.components().orEmpty()

    /**
     * 宽限期过了还没退出的进程怎么强杀。
     *
     * `Process.destroyForcibly()` 是 API 26 才有的；21-25 只能按 pid 调
     * `android.os.Process.killProcess`（API 1 就有）。pid 拿不到时退回再 `destroy()`
     * 一次 —— 能做的都做了，日志里会写明是「强制杀掉」还是「仍然在跑」。
     */
    private fun killHard(process: Process) {
        if (Build.VERSION.SDK_INT >= 26) {
            process.destroyForcibly()
            return
        }
        val pid = ProcessIdent.pidOf(process)
        if (pid > 0) {
            android.os.Process.killProcess(pid.toInt())
        } else {
            process.destroy()
        }
    }

    fun updatePorts(next: ServerPorts): List<String> {
        if (state is ServerState.Running || state is ServerState.Starting) {
            return listOf("服务器正在运行：先停止才能改端口（端口一改，客户端要填的地址也跟着变）")
        }
        val problems = next.problems()
        if (problems.isNotEmpty()) {
            return problems
        }
        ports = next
        persist()
        log.append("app", "端口已改为 入口=${next.entry} 信令=${next.signaling} 中继=${next.relay} STUN=${next.stun}")
        return emptyList()
    }

    fun updateAdvertisedHost(text: String) {
        advertisedHostOverride = text.trim()
        persist()
    }

    /** 重新枚举本机地址（网络切换后调用）。 */
    fun refreshNetwork() {
        addresses = NetworkAddresses.rank(collectAddresses())
    }

    /**
     * 中继广告地址的判定（**只认用户配置的对外入口**）。
     *
     * 为什么会这样改（2026-12-07 现场）：上一版在没配置时自动挑「最像对外的本机地址」，
     * 于是把手机自己的全局 IPv6 下发给了客户端，从 5G 拨它直接 NoRouteToHost。
     * 本机地址不是别人能拨到的地址 —— 没配就关掉中继，而不是猜一个。
     */
    fun relayDecision(): RelayAdvertisement.Decision =
        RelayAdvertisement.resolve(advertisedHostOverride, addresses, ports.entry)

    /** 界面上「中继广告地址」那一行的文字。 */
    fun relayAdvertisementText(): String = when (val decision = relayDecision()) {
        is RelayAdvertisement.Decision.Advertise ->
            "${decision.host}:${decision.port}（${decision.warnings.size} 条提示）"
        is RelayAdvertisement.Decision.Disabled -> "未配置（中继关闭）"
    }

    fun reachabilityWarning(): String? = NetworkAddresses.reachabilityWarning(addresses)

    fun start(): StartOutcome {
        init(appContext ?: error("ServerRuntime 未初始化"))
        val currentState = state
        if (currentState is ServerState.Running || currentState is ServerState.Starting) {
            return StartOutcome.Failed("服务器已经在运行（${currentState.label()}）")
        }
        lastError = null
        notes = emptyList()
        refreshNetwork()
        val path = paths ?: error("ServerRuntime 未初始化")
        val bin = binaries ?: error("ServerRuntime 未初始化")

        val ipv6 = ipv6WildcardUsable()
        val decision = relayDecision()
        val advertised: RelayAdvertisement.Decision.Advertise? = when (decision) {
            is RelayAdvertisement.Decision.Advertise -> decision
            is RelayAdvertisement.Decision.Disabled -> {
                notes = notes + decision.reason
                log.append("app", "event=relay_disabled reason=${decision.reason}")
                null
            }
        }
        advertised?.warnings?.forEach {
            notes = notes + it
            log.append("app", "event=relay_advertise_warning detail=$it")
        }
        if (advertised != null) {
            log.append(
                "app",
                "event=relay_advertise host=${advertised.host} port=${advertised.port} " +
                    "(source=${if (advertisedHostOverride.isBlank()) "default" else "user"})",
            )
        }

        val missingBinaries = listOf(bin.muxd, bin.signaling, bin.relay, bin.cert)
            .filterNot { File(it).canExecute() }
        if (missingBinaries.isNotEmpty()) {
            val message = "服务器的二进制缺失或不可执行：${missingBinaries.joinToString("、") { File(it).name }}；" +
                "重新安装 App（APK 里没带 arm64 二进制时会这样）"
            lastError = message
            return StartOutcome.Rejected(message)
        }

        val secret = try {
            RelaySecret.ensure(path.relaySecret)
        } catch (error: Exception) {
            val message = "写入中继密钥失败（${error.message}）：应用私有目录不可写，重装 App 再试"
            lastError = message
            return StartOutcome.Rejected(message)
        }

        val certificate = CertificateStore(path) { hosts ->
            generateCertificate(LaunchPlans.certificate(bin, path, hosts))
        }.ensure(LaunchPlans.hostsForCertificate(addresses))
        when (certificate) {
            is CertificateStore.Result.Error -> {
                lastError = certificate.message
                return StartOutcome.Rejected(certificate.message)
            }
            is CertificateStore.Result.Ok -> {
                pin = certificate.pin
                certificateRegenerated = certificate.generated
                certificate.note?.let { notes = notes + it }
                if (certificate.generated) {
                    // 指纹不进日志：它已经显示在界面上，而日志会被复制粘贴到处发。
                    log.append("cert", "新建了服务器证书（客户端要重新填界面上的指纹）")
                }
            }
        }

        val launch = ServerLaunch(
            plan = LaunchPlans.plan(bin, path, ports, advertised?.host, advertised?.port, ipv6),
            ports = ports,
            ipv6 = ipv6,
            workDir = path.workDir,
            env = mapOf(LaunchPlans.RELAY_SECRET_ENV to secret),
            advertisedHost = advertised?.host,
        )
        val outcome = controller?.start(launch) ?: StartOutcome.Failed("控制器未初始化")
        if (outcome is StartOutcome.Rejected) {
            lastError = outcome.message
        } else if (outcome is StartOutcome.Failed) {
            lastError = outcome.message
        }
        return outcome
    }

    fun stop() {
        controller?.stop()
    }

    /**
     * 中继自检：本机 → 入口 → relay，以及 本机 → 公网入口。
     *
     * 两条的目的不同：本机那条只验「muxd 的首字节分流 + relay 进程」；公网那条验整条外网路径。
     * 公网那条从手机内部发起时可能被 NAT 回环（hairpin）挡住而假失败 —— 结论里会写明。
     * 调用方放到后台线程（每条最多 3 秒超时）。
     */
    fun selfCheck(): List<String> {
        init(appContext ?: return listOf("未初始化"))
        val entry = ports.entry
        val check = RelaySelfCheck()
        val lines = mutableListOf<String>()

        val local = check.probe("127.0.0.1", entry)
        lines += "本机 127.0.0.1:$entry → ${local.describe()}"
        log.append("relay", "event=relay_selfcheck target=127.0.0.1:$entry result=${local.describe()}")

        when (val decision = relayDecision()) {
            is RelayAdvertisement.Decision.Advertise -> {
                val public = check.probe(decision.host, decision.port)
                lines += "公网 ${decision.host}:${decision.port} → ${public.describe()}"
                if (!public.succeeded()) {
                    lines += "（公网那条从手机内部发起：部分路由器不支持 NAT 回环，失败不等于外网不可用）"
                }
                log.append(
                    "relay",
                    "event=relay_selfcheck target=${decision.host}:${decision.port} result=${public.describe()}",
                )
            }
            is RelayAdvertisement.Decision.Disabled -> {
                lines += "公网：未配置对外入口，中继关闭（此路不验）"
                log.append("relay", "event=relay_selfcheck_skipped reason=no_advertised_entry")
            }
        }
        return lines
    }

    private fun generateCertificate(argv: List<String>): String? {
        log.append("cert", argv.joinToString(" "))
        return try {
            val builder = java.lang.ProcessBuilder(argv)
                .directory(paths?.workDir ?: File("."))
                .redirectErrorStream(true)
            val process = builder.start()
            val output = process.inputStream.bufferedReader().readText()
            val code = process.waitFor()
            output.lineSequence().filter { it.isNotBlank() }.forEach { log.append("cert", it) }
            if (code == 0) null else "certgen 退出码 $code（$output）"
        } catch (error: Exception) {
            error.message ?: error.javaClass.simpleName
        }
    }

    private fun certificateStore(): CertificateStore {
        val path = paths ?: error("ServerRuntime 未初始化")
        val bin = binaries ?: error("ServerRuntime 未初始化")
        return CertificateStore(path) { hosts ->
            generateCertificate(LaunchPlans.certificate(bin, path, hosts))
        }
    }

    private fun persist() {
        val app = appContext ?: return
        app.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
            .putInt(KEY_ENTRY, ports.entry)
            .putInt(KEY_SIGNALING, ports.signaling)
            .putInt(KEY_RELAY, ports.relay)
            .putInt(KEY_STUN, ports.stun)
            .putString(KEY_ADVERTISE, advertisedHostOverride)
            .apply()
    }

    /** 本机所有非回环地址（链路本地也留着：界面要如实显示「只有链路本地」）。 */
    private fun collectAddresses(): List<String> {
        val result = mutableListOf<String>()
        val interfaces = runCatching { NetworkInterface.getNetworkInterfaces() }.getOrNull() ?: return emptyList()
        for (iface in interfaces) {
            if (!iface.isUp) continue
            for (address in iface.inetAddresses) {
                val host = address.hostAddress ?: continue
                // 去掉 zone id（fe80::1%wlan0）：它不是地址的一部分，填进客户端会直接解析失败。
                val clean = host.substringBefore('%')
                if (clean != "127.0.0.1" && clean != "::1") {
                    result += clean
                }
            }
        }
        return result
    }

    /**
     * 能不能用 `[::]` 绑入口。用临时端口探一次：手机在只有 IPv4 的网络上绑 `[::]` 会失败，
     * 而失败就意味着入口只能用 `0.0.0.0`（IPv6 客户端也就连不进来）。
     */
    private fun ipv6WildcardUsable(): Boolean = try {
        ServerSocket().use { socket ->
            socket.bind(InetSocketAddress(InetAddress.getByName("::"), 0))
        }
        true
    } catch (error: Exception) {
        false
    }

    private const val KEY_ENTRY = "port_entry"
    private const val KEY_SIGNALING = "port_signaling"
    private const val KEY_RELAY = "port_relay"
    private const val KEY_STUN = "port_stun"
    private const val KEY_ADVERTISE = "advertise_host"

    /** 供界面显示「这三个组件现在活着吗」。 */
    fun componentsSummary(): String {
        val alive = components()
        if (alive.isEmpty()) return "未启动"
        return listOf("signaling", "relay", "muxd").joinToString("  ") { name ->
            val ok = alive[name] == true
            "$name ${if (ok) "✓" else "✗"}"
        }
    }
}
