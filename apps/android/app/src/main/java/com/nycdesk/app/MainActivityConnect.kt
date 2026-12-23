@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.app.*
import android.content.*
import android.content.pm.*
import android.content.res.*
import android.graphics.*
import android.graphics.drawable.*
import android.media.*
import android.media.projection.*
import android.net.*
import android.os.*
import android.provider.*
import android.text.*
import android.util.Log
import android.view.*
import android.view.animation.*
import android.view.inputmethod.*
import android.widget.*
import android.window.*
import com.nycdesk.app.capture.*
import com.nycdesk.app.clipboard.*
import com.nycdesk.app.connect.*
import com.nycdesk.app.crypto.*
import com.nycdesk.app.files.*
import com.nycdesk.app.input.*
import com.nycdesk.app.media.*
import com.nycdesk.app.net.*
import com.nycdesk.app.net.host.*
import com.nycdesk.app.protocol.*
import com.nycdesk.app.session.*
import com.nycdesk.app.view.*
import java.io.*
import java.net.*
import java.util.*
import java.util.concurrent.*
import java.util.concurrent.atomic.*
import kotlin.math.*

/**
 * 解析端点：内置默认 < 本地 `filesDir/endpoint.json` < 用户填写（SharedPreferences）。
 *
 * 三层都没有可用值时必须**明确报错**并把地址清空：静默连一个内置的局域网地址，
 * 会让「其实没配置」表现为「连不上某某机器」，排查方向整个跑偏。
 */
@Suppress("TooGenericExceptionCaught") // 端点配置读不出来时回退内置端点，坏数据要留日志。
internal fun MainActivity.loadEndpoint() {
    val prefs = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    // 只为副作用调用（它把结果写进 `trust`）：身份取值必须在端点解析之前完成。
    loadTrust()
    val configFile = File(filesDir, EndpointConfig.CONFIG_FILE_NAME)
    val configText = if (configFile.exists()) runCatching { configFile.readText() }.getOrNull() else null
    try {
        val now = System.currentTimeMillis()
        // 端点只有「内置默认 / 运维下发的 endpoint.json」两层：用户从哪台服务器走，
        // 答案现在只在一处 —— 服务器列表（NYCD-183）。旧版本那条用户层（KEY_USER_ENDPOINT）
        // 因此不再读取：它还留在 prefs 里，但已经压不住运维下发的地址，也不会再被写。
        val resolved = EndpointConfig.resolve(now, configText, configFile.path, null)
        configLayerAddr = resolved.endpoint.addr
        endpoint = resolved
        lastEndpointAddr = resolved.endpoint.addr
        // 旧版本把 pin 与地址分开存，换被控端之后留下了「地址新、pin 旧」，现场表现
        // 就是一条看不出该做什么的 TLS_PIN_MISMATCH。这里按地址对账，对不上就清。
        val pinnedAddr = prefs.getString(KEY_SESSION_PIN_ADDR, null)
        val storedPin = sessionPinInput.text?.toString()?.trim().orEmpty()
        val migratedStalePin = storedPin.isNotEmpty() && pinnedAddr != null &&
            pinnedAddr != resolved.endpoint.addr
        if (migratedStalePin) clearSavedSessionPin(notify = false)
        endpointSummary = buildString {
            append(resolved.originLabel)
            resolved.identityElsewhereNote?.let { append(" · ").append(it) }
            if (migratedStalePin) append(" · 已清除上一台被控端的会话 pin（换被控端必须重新取身份）")
        }
        // 信令身份不再有输入框：它跟着列表的每一条走（[identityPin]），预填这一层只剩会话 pin
        // ——会话 pin **确实**参与会话通道的判定，所以照旧预填。
        resolved.identityElsewhere?.let {
            Log.i(TAG, "endpoint.identity.elsewhere addr=${resolved.endpoint.addr} owner=$it")
        }
        if (sessionPinInput.text.isNullOrBlank()) {
            resolved.endpoint.sessionPins.firstOrNull()?.let {
                sessionPinInput.setText(it)
                autoSessionPin = it.trim()
            }
        }
    } catch (e: Exception) {
        endpoint = null
        configLayerAddr = null
        endpointSummary = EndpointConfig.NO_ENDPOINT_MESSAGE
        showError("${EndpointConfig.NO_ENDPOINT_MESSAGE}（${e.message}）")
    }
}

/**
 * 取服务端身份（W1.5）：只认验签通过的 manifest。
 *
 * 失败时**不填任何 pin**：开发里那条"内置 devcert pin"已经不在了，
 * 而"连不上"比"悄悄用开发身份连上"正确得多——后者会让运维以为生产链路已经通。
 */
internal fun MainActivity.loadTrust(): ManifestTrust.Resolved? {
    // 真机上没有 -D：显式 intent（--ez devtrust true）是唯一能打开开发信任的入口。
    // release 源集里这是空实现，生产不受影响。
    DevTrust.requestFromIntent(intent)
    val devTrust = DevTrust.enabled()
    // 随包内置的 manifest 是「运维没下发之前」的身份来源（`pki/manifest.json` 的副本）。
    // 读不到就是没有内置身份，不是错误——候选/副本两条路仍然可用，最终由 ManifestTrust 报因。
    val bundled = try {
        assets.open(TrustKeys.BUNDLED_MANIFEST_ASSET).use { it.readBytes() }
    } catch (e: IOException) {
        Log.w(TAG, "trust.bundled.missing " + TrustKeys.BUNDLED_MANIFEST_ASSET + ": " + e.message)
        null
    }
    return try {
        val resolved = TrustResolver.resolve(
            filesDir = filesDir,
            nowMs = System.currentTimeMillis(),
            keys = TrustKeys.keySet(),
            devTrust = devTrust,
            bundled = bundled,
        )
        if (resolved.source == ManifestTrust.Source.DEV_TRUST) {
            DevTrust.announce("没有可用的签名 manifest（devtrust 开关已显式打开）")
        }
        Log.i(TAG, "trust.resolved " + TrustResolver.describe(resolved))
        trust = resolved
        resolved
    } catch (e: ManifestTrust.TrustException) {
        // 没有可信身份**不再是错误**（方案 §P0）：留空 pin 走 TOFU，第一次连上就把对端记下来。
        // 这里只留一行日志——再用 NO_TRUST_MESSAGE 报红，用户会以为必须先弄到一份 manifest。
        trust = null
        Log.w(TAG, "trust.unavailable (fallback=tofu) " + e.message)
        null
    }
}

/**
 * 清掉会话 pin（输入框 + 持久化）。
 *
 * 这是「换了被控端」唯一正确的动作：会话证书的 pin 跟着机器走，换机器必然对不上；
 * 而让用户去长按清空一个 64 位 hex 输入框，是没人会做的事（真机上就是这么卡住的）。
 * 清完之后这条会话由 lookup 下发的 pin 兜底（schema_rev 15），不需要用户再抄。
 */
internal fun MainActivity.clearSavedSessionPin(notify: Boolean) {
    sessionPinInput.setText("")
    autoSessionPin = null
    getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
        .remove(KEY_SESSION_PIN)
        .remove(KEY_SESSION_PIN_ADDR)
        .apply()
    if (notify) {
        Toast.makeText(this, "已清除会话 pin：重连时由被控端重新下发", Toast.LENGTH_SHORT).show()
    }
}

/**
 * 本次连接允许使用的配置层会话 pin。
 *
 * 只在「当前地址就是配置层地址」时生效：`session_pins` 描述的是**那台**被控端的证书，
 * 用户改了地址还拿旧 pin 去校验，只会得到一条 TLS_PIN_MISMATCH。
 */
internal fun MainActivity.configuredSessionPins(addr: String): List<String> {
    val pins = endpoint?.endpoint?.sessionPins.orEmpty()
    return if (pins.isNotEmpty() && addr == configLayerAddr) pins else emptyList()
}

/**
 * 把「这次连的是哪台」与它会话 pin 的对账结果落盘。
 *
 * 地址本身不进这里：它只存在于服务器列表（NYCD-183 之后不再有第二个能改它的地方）。
 * 这里只保留会话 pin —— 它属于**被控端那一个地址**，换地址必须跟着清，否则用户会撞上一条
 * 看不懂的 TLS_PIN_MISMATCH（见 [clearSavedSessionPin]）。
 */
internal fun MainActivity.persistSessionPin(addr: String) {
    val prefs = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    val editor = prefs.edit()
    // 会话 pin 跟地址一起存：只存地址而 pin 留在内存里，重装/重启后就会出现
    // 「地址对、身份没了」，表现为一条看不懂的「会话通道没有可信身份」。
    // 反过来，换了地址却留着旧 pin 更糟：那是「身份对不上」，报的是 TLS_PIN_MISMATCH，
    // 而用户不可能想到要去清一个 64 位 hex 输入框。
    val addrChanged = lastEndpointAddr != null && addr != lastEndpointAddr
    val typedSessionPin = sessionPinInput.text.toString().trim()
    val clearedStalePin = addrChanged && typedSessionPin.isNotEmpty() && typedSessionPin == autoSessionPin
    if (clearedStalePin) {
        // 只有「自动填进来的旧值」才清；用户当场手敲的新 pin 是他为这台机器准备的。
        sessionPinInput.setText("")
        autoSessionPin = null
        editor.remove(KEY_SESSION_PIN)
        editor.remove(KEY_SESSION_PIN_ADDR)
    } else if (typedSessionPin.isEmpty()) {
        editor.remove(KEY_SESSION_PIN)
        editor.remove(KEY_SESSION_PIN_ADDR)
    } else {
        editor.putString(KEY_SESSION_PIN, typedSessionPin)
        editor.putString(KEY_SESSION_PIN_ADDR, addr)
        // 故意**不**把它记成 autoSessionPin：那个字段的意思是「应用自己填进框里的值」，
        // 而这里存的是用户手敲的 pin —— 记成 auto 会让它在同一次运行的下一次连接里
        // 被 [PinField] 判成"不是用户填的"，用户刚敲的那个值就等于没说。
    }
    editor.apply()
    lastEndpointAddr = addr
    if (clearedStalePin) {
        Toast.makeText(this, "已清除上一台被控端的会话 pin：重连时由被控端重新下发", Toast.LENGTH_LONG).show()
    }
    val base = endpoint
    if (base != null) {
        // 身份那一栏显示**这次真的会用的**那条（判定刚在 buildTrust 里做完）：
        // 并列「地址来自某处、pin 来自另一处」只会让人以为问题出在自己填的 pin 上。
        val identity = lastIdentity?.takeIf { lastIdentityAddr == addr }?.source
            ?: ServerIdentity.Source.FIRST_USE
        endpointSummary = "端点建议值来源：${base.source.label} · 本次身份：${identity.label} · $addr"
    }
}

/**
 * pin 被拒时的附加诊断：**这条 pin 本来属于谁**。
 *
 * 只报 `TLS_PIN_MISMATCH` 会让运维去查 pin，而真实病根常常是「这条身份本来是另一台机器的」：
 * 旧文案「地址与身份来自不同来源」只是把两层的名字并列，用户读完仍然以为自己填错了 pin。
 * 现在分三种说人话的情形，且**绝不淡化 pin 失败本身**：
 *   - 这次用的是手填值 → 说清「清空 pin 框就按该地址自己的身份走 TOFU」；
 *   - 配置层为别的地址列了身份 → 点名那台地址（这句话是真病根）；
 *   - 都不是 → 不附加（错误本身就是答案：manifest 为**这个地址**签的 pin 与它出示的身份不符）。
 *
 * 「一条 pin 都没有」也走第三支：上面两支都要求**真的有一条 pin 在起作用**（手填/manifest 的
 * Pinned，或配置里另一台的身份），所以配置层与内置层都没给身份时这句话不会出现。
 * 这一点是硬要求：线上一台手机（NYCD-144）就是被一句"地址与身份来自不同来源"把
 * "网络不可达"诊断成了"pin 问题"，方向整个跑偏。
 */
internal fun MainActivity.mismatchHint(host: String, port: Int): String {
    val addr = "$host:$port"
    val parts = mutableListOf<String>()
    val decision = lastIdentity
    if (lastIdentityAddr == addr && decision is ServerIdentity.Decision.Pinned) {
        if (decision.source == ServerIdentity.Source.TYPED) {
            parts += "这次用的是服务器列表里那一条的 pin；在列表里编辑这台就能换掉它"
        } else {
            parts += "这条 pin 来自${decision.source.label}（${decision.from}），它描述的地址就是 $addr"
        }
    }
    endpoint?.identityElsewhere?.let {
        parts += "配置里另有一条身份属于 $it，本次没有使用它（身份只对各自的地址生效）"
    }
    if (parts.isEmpty()) return ""
    return "（" + parts.joinToString("；") + "）"
}

// ---------- UI 构建 ----------

/**
 * 直连（不经信令）的入口：**下拉选中的那一台** + 配对码 → [DirectLink]。
 *
 * 连接目标只有一处来源（NYCD-186 简化：地址/端口输入框已删除）。两个地方描述同一件事时，
 * 用户会以为必须再填一遍，而真正连的又是框里的值 —— 迟早对不上。
 */
@Suppress("TooGenericExceptionCaught") // 直连尝试失败统一转成可见错误，不让一次连接崩掉界面。
internal fun MainActivity.attemptDirectConnect(simulated: Boolean) {
    val target = directBook.selectedTarget()?.asTarget() ?: run {
        showError(
            if (directBook.targets.isEmpty()) {
                DirectTargetListModel.NEED_SAVED
            } else {
                DirectTargetListModel.NEED_SELECTED
            },
        )
        return
    }
    val code = ConnectCode.normalize(directCodeInput.text.toString())
    if (code.isEmpty()) {
        showError("请输入配对码：${ConnectCode.expectedForm()}")
        return
    }
    if (!ConnectCode.isValid(code)) {
        showError("配对码格式不对（${ConnectCode.display(code)}）：${ConnectCode.expectedForm()}")
        return
    }
    directCodeInput.setText(code)
    if (simulated) {
        // 预览同样要有地址可显示：不静默用内置地址顶替。
        enterSimulatedSession(target.host, target.port)
        return
    }
    startDirectConnect(target, code)
}

/**
 * 直连的握手线程：核实身份 → （首次）用户确认 → 建会话。
 *
 * 重试只走白名单（见 [DirectLink.retriable]）：只有超时与不可达会再试一次 —— 现场是宿主
 * 刚重启、监听已经在 listen 但 accept 循环还没回来，第一次连接撞在启动空白里。身份类的
 * 失败（证书变了、pin 不匹配、配对码错）一次都不重试，否则会把它们洗成「连接超时」
 * （NYCD-34 的老病）。
 */
@Suppress("TooGenericExceptionCaught") // 直连建链失败统一转成可见错误，不让一次连接崩掉界面。
internal fun MainActivity.startDirectConnect(target: DirectAddress.Target, code: String) {
    busy = true
    errorText.visibility = View.GONE
    connectStage = ConnectStage.PREPARE
    connectStatus.text = ConnectProgress.progress(ConnectStage.PREPARE, target.addr)
    connectStatus.visibility = View.VISIBLE
    sessionEndpoint = target.addr
    connectWentBackground = false
    // 设置页那张「主控端」卡删掉之后，默认端口改由主控页就地记：这次用的端口就是下次的预填值。
    getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
        .putInt(KEY_DEFAULT_PORT, target.port)
        .apply()
    applyEffects(lifecycle.beginConnect())
    requestNotificationPermission()
    renderState()

    Thread {
        try {
            val outcome = DirectLink.open(
                target,
                code,
                directPins,
                connectFactory,
                onStage = { stage ->
                    setConnectStage(
                        if (stage == DirectLink.Stage.IDENTITY) ConnectStage.IDENTITY else ConnectStage.CHANNEL,
                        target.addr,
                    )
                },
            ) { verdict, addr ->
                askDirectIdentityConfirmation(verdict, addr)
            }
            when (outcome) {
                is DirectLink.Outcome.Refused ->
                    runOnUiThread {
                        failDirectConnect(outcome.message, outcome.detail, outcome.retriable)
                    }

                is DirectLink.Outcome.Connected -> {
                    val opened = outcome.opened
                    setConnectStage(ConnectStage.FIRST_FRAME, target.addr)
                    val echo = opened.client.startEchoLoop(
                        onEcho = { text -> runOnUiThread { onEchoReceived(text) } },
                        onError = { e -> onSessionReadLoopDied("direct session read loop died", e) },
                    )
                    runOnUiThread {
                        rememberConnection(
                            target.addr,
                            ConnectionHistory.Mode.DIRECT,
                            ConnectionHistory.Result.SUCCESS,
                        )
                        signaling = null
                        session = opened.client
                        echoThread = echo
                        attachFileTransfer(opened.client)
                        enterRealSession(
                            target.host,
                            target.port,
                            sig = null,
                            ping = null,
                            lookup = null,
                            candidate = null,
                            directOpened = opened,
                        )
                    }
                }
            }
        } catch (e: Exception) {
            runOnUiThread {
                failDirectConnect(
                    e.message ?: e.javaClass.simpleName,
                    DirectLink.describe(e),
                    isTransientConnectFailure(e),
                )
            }
        }
    }.apply { name = "nycdesk-direct"; isDaemon = true }.start()
}

/** 首次连接的确认框：显示指纹前 8 组，并明写「以后变了就拒绝」。 */
internal fun MainActivity.askDirectIdentityConfirmation(
    verdict: DirectPin.Verdict.FirstUse,
    target: DirectAddress.Target,
): Boolean {
    if (isFinishing || isDestroyed) return false
    val answered = CountDownLatch(1)
    val accepted = AtomicBoolean(false)
    runOnUiThread {
        if (isFinishing || isDestroyed) {
            answered.countDown()
            return@runOnUiThread
        }
        AlertDialog.Builder(this)
            .setTitle("首次连接 ${target.addr}")
            .setMessage(
                DirectPin.firstUseMessage(target.addr, DirectPin.fingerprint(verdict.presented)),
            )
            .setPositiveButton("信任并连接") { _, _ ->
                accepted.set(true)
                answered.countDown()
            }
            .setNegativeButton("取消") { _, _ -> answered.countDown() }
            .setOnCancelListener { answered.countDown() }
            .show()
    }
    // 用户可能锁屏走开：等太久就当取消 —— 握手线程不能永远挂着。
    answered.await(2, TimeUnit.MINUTES)
    return accepted.get()
}

/** 直连失败：主界面只放一句人话，技术细节进连接日志（用户手上没有 logcat）。 */
internal fun MainActivity.failDirectConnect(message: String, detail: String, retriable: Boolean = false) {
    videoPath.release()
    busy = false
    // 失败也记一条：用户回来找「上次连的是谁、为什么没成」时，只有成功记录是不够的。
    if (sessionEndpoint.isNotBlank()) {
        rememberConnection(
            sessionEndpoint,
            ConnectionHistory.Mode.DIRECT,
            ConnectionHistory.Result.FAILED,
        )
    }
    applyEffects(lifecycle.connectFailed())
    // 自动重连撞上宿主重启的 2 秒空白（连接拒绝/超时）：必须按退避链继续烧下一次预算，
    // 否则 1s 后那一次失败就把整条链断掉（与信令路径同一条纪律，NYCD-331/NYCD-345）。
    if (retriable && reconnectPolicy.attempts > 0) {
        maybeAutoReconnect("重连失败", fromFailure = true)
    }
    Log.w(TAG, "direct connect failed: $detail")
    // 路径要写在句子里：`connectStage` 是**整页共用**的一个字段，上一次服务器模式的
    // 「连接信令服务器」会留在这儿 —— 直连失败却报信令，用户会去查一台根本没参与的服务器。
    connectStatus.text = ConnectProgress.failureStatus(connectStage, direct = true)
    connectStatus.visibility = View.VISIBLE
    note("直连失败详情：$detail")
    showError(message)
    renderState()
}

/** 「清除直连身份」：下一次连接重新走首次确认（不是静默重新信任）。 */
internal fun MainActivity.clearDirectIdentities() {
    val count = directPins.size()
    directPins.clear()
    Toast.makeText(
        this,
        if (count == 0) "本来就没有记住任何直连身份" else "已清除 $count 台被控端的直连身份",
        Toast.LENGTH_SHORT,
    ).show()
}

/**
 * 连接入口：先把「一个输入框」解析成（服务器, 配对码），再走既有链路。
 *
 * 解析交给 [ConnectCode]（纯 Kotlin，三种形式 × 规范化都有单测钉住），这里只做三件事：
 *   1) 串里带了服务器就记进服务器列表（方案 §2「并把它记进服务器列表」）；
 *   2) 服务器从哪来只剩两处：串里，或**列表里选中的那一台**——没有第三个输入框能改它；
 *   3) 缺服务器/缺码/缺 pin 时给一句能照着做的提示，而不是让人去猜该填哪个框。
 */
/**
 * 自动重连（会话断开后的自愈入口）：连着过、且不是用户主动断开的，就按上次的参数重试。
 *
 * 两条触发路共用这一个入口与同一条退避链（1s → 2s → 4s，成功连上时归零）：
 *  1. 回前台（[onStart]）—— 切后台期间 socket 被系统掐断的场景（2026-12-16 用户报）；
 *  2. 网络恢复（[networkReconnectCallback]）—— Wi-Fi 在**前台期间**断/恢复的场景
 *     （STAB-03：旧实现只有第 1 条，网好了画面也不回来，只能手动重连）。
 *
 * [reason] 只进日志/界面留痕，便于验收时分辨这一试是哪条路触发的。
 */
internal fun MainActivity.maybeAutoReconnect(reason: String, fromFailure: Boolean = false) {
    val delayMs = reconnectPolicy.schedule(
        nowMs = SystemClock.elapsedRealtime(),
        state = AutoReconnectPolicy.State(
            hadSession = hadSession,
            userClosed = userClosedSession,
            connected = connected,
            busy = busy,
        ),
        fromFailure = fromFailure,
    ) ?: return
    note("$reason：会话已断，自动重连（第 ${reconnectPolicy.attempts}/$AUTO_RECONNECT_MAX 次）")
    main.postDelayed({
        // 四个条件缺一不可（连接态/忙/有过会话/非用户主动关），拆开反而各成一坨布尔。
        @Suppress("ComplexCondition")
        if (!connected && !busy && hadSession && !userClosedSession) {
            attemptConnect(simulated = false)
        }
    }, delayMs)
}

/**
 * 会话读循环死亡（两条连接路径共用）：收掉会话、报断线，并排一次自动重连。
 *
 * 前台会话死亡以前只报断线不重连，用户必须手点「立即重连」；现在与回前台/网络恢复
 * 共用同一条退避链（NYCD-331）。
 */
internal fun MainActivity.onSessionReadLoopDied(label: String, e: Exception) {
    val detail = e.message ?: e.javaClass.simpleName
    Log.w(TAG, "$label: ${e.javaClass.simpleName}: $detail", e)
    runOnUiThread {
        if (connected) {
            applyEffects(lifecycle.sessionDied(detail))
            maybeAutoReconnect("会话断开")
        }
    }
}

@Suppress("TooGenericExceptionCaught") // 网络回调注册失败只影响自动重连，不能阻断前台会话。
internal fun MainActivity.registerNetworkReconnectWatch() {
    if (networkReconnectWatchRegistered) return
    val cm = getSystemService(ConnectivityManager::class.java) ?: return
    try {
        cm.registerNetworkCallback(
            NetworkRequest.Builder()
                .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                .build(),
            networkReconnectCallback,
        )
        networkReconnectWatchRegistered = true
    } catch (e: Exception) {
        // 注册失败不拦前台：自动重连还有「回前台」那条路，监听只是多一层保险。
        note("网络恢复监听注册失败：${e.message}")
    }
}

internal fun MainActivity.unregisterNetworkReconnectWatch() {
    if (!networkReconnectWatchRegistered) return
    networkReconnectWatchRegistered = false
    try {
        getSystemService(ConnectivityManager::class.java)
            ?.unregisterNetworkCallback(networkReconnectCallback)
    } catch (_: Exception) {
        // 注销失败唯一可能来自"本就没注册成功"，无需处理。
    }
}

internal fun MainActivity.attemptConnect(simulated: Boolean) {
    if (busy || connected) return
    // 用户重新发起连接：上一次「主动断开」的标记到此为止，之后断线仍可自动重连。
    userClosedSession = false
    // 端点来源与本次身份先落进日志：原来在「详情」卡里，卡删了但它回答的问题是真实存在的
    // （「到底连的是哪台、身份从哪来」），只是不该再占一张卡。
    if (endpointSummary.isNotEmpty()) note("端点：$endpointSummary")
    // 两条路在这一行分岔，之后**没有任何共用部分**：直连那条不解析 `码@服务器`、
    // 不查服务器列表、也不建信令连接（NYCD-163）。intent 的 auto_connect 同样走这里，
    // 于是自动化入口也无法绕开这条分岔。
    if (selectedMode == ConnectScreen.Mode.DIRECT) {
        attemptDirectConnect(simulated)
        return
    }
    val parsed = try {
        ConnectCode.parse(connectStringInput.text.toString())
    } catch (e: ConnectCode.FormatException) {
        showError(e.message ?: "连接串格式不对")
        return
    }
    if (parsed.carriesServer) {
        // 「码@主机:端口」在被控端直连页是正确写法，在这一页却是另一件事：
        // 主机:端口会被当成**信令服务器**。2026-12-09 实测撞到过 —— 用户按提示把直连
        // 地址贴进来，报的是「信令连接被服务端关闭」，而两台机器都不在一个语义里。
        // 直连串只属于直连页：这里不猜、不自动改写，说清并停下。
        showError(
            "「码@主机:端口」是直连写法，这一页不认：这里的主机:端口会被当成信令服务器。" +
                "要直连被控端请到「直连」页；要用服务器模式，这一页只填配对码。",
        )
        return
    }
    // 服务器只有一个来源：上面选中的那一台。带服务器的串在上一段已经被挡下来了 ——
    // 两个来源（下拉与串）写同一件事时，界面显示的与实际连的必然会对不上（NYCD-186 的老账）。
    val server = currentServer()
    if (server == null) {
        showError(NO_SERVER_HINT)
        return
    }
    // 没有 pin 不再等于「不让连」：这一批改成**首次连接确认**（连上去取指纹 → 弹一次确认 →
    // 确认后落盘）。没有确认就中止握手，绝不静默信任；见 buildTrust 的 Tofu 分支。
    // `parse` 在输入为空或缺码时直接抛 FormatException，所以这里拿到的码一定是规范化过的。
    val code = parsed.code
    if (code == null) {
        showError("请输入配对码：${ConnectCode.expectedForm()}")
        return
    }
    // 记下本次尝试用的码：只有在会话真正建立（enterRealSession）后才落盘为
    // 「上次成功的配对码」（CON-05）——失败连接的码绝不能记。
    lastAttemptedPairCode = code
    if (!ConnectCode.isValid(code)) {
        showError("配对码格式不对（${ConnectCode.display(code)}）：${ConnectCode.expectedForm()}")
        return
    }

    if (simulated) {
        // 模拟预览也要有地址可显示：没有配置就明确报错，绝不静默用一个内置局域网地址顶替。
        enterSimulatedSession(server.host, server.port)
        return
    }

    val trustPlan = try {
        buildTrust(server)
    } catch (e: IllegalArgumentException) {
        showError("TLS pin 格式不对：${e.message}")
        return
    }
    // 会话通道的身份在**发起连接前**就判一次：否则用户要等信令握手、注册、查配对码全部
    // 走完，才在最后一步看到「缺少会话 pin」——那时配对码已经被消费掉了，重连要重新要码。
    // 但这一次判定必须带上 lookupPending：会话身份本来就只能由宿主注册时上报、在 lookup_reply
    // 里回传，预检时它必然还没有。把它当「缺身份」拒绝，等于把「用户只输配对码」这条正常路径
    // 变成永远走不通。真正的拒绝发生在 connectSessionChannel（那时 lookup 已经回来了）。
    sessionPinsForConnect = configuredSessionPins(server.addr)
    // 预检也要带上配对码：用户只输码、没有 pin 时，这条连接的身份就是那个码
    // （TLS + SRP），不是"缺身份"。不传它，正常路径在这里就被判成 Refused。
    val sessionDecision = SessionTransport.decide(
        configured = sessionPinsForConnect,
        typed = sessionPinInput.text.toString(),
        allowPlaintext = DevTrust.allowPlaintext(),
        lookupPending = true,
        pairingCode = ControllerAuth.srpCode(code, srpCode),
    )
    if (sessionDecision.mode == SessionTransport.Mode.Refused) {
        showError(sessionDecision.error ?: "会话通道没有可信身份")
        return
    }
    persistSessionPin(server.addr)
    startRealConnect(server.host, server.port, code, trustPlan)
}

// ---------- 服务器列表 ----------

/** TOFU 记录读盘。读不出来时**必须留痕**：记录没了等于下次连接重新首次信任。 */
@Suppress("TooGenericExceptionCaught") // TOFU 记录是本地 JSON，坏数据按损坏处理并留日志。
internal fun MainActivity.loadTofu() {
    val prefs = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    val storedValue = prefs.all[KEY_TOFU]
    tofuStoreCorrupted = false
    tofu = try {
        // getString 本身也可能因 SharedPreferences 类型不符而抛 ClassCastException，
        // 因此必须放在 try 内，不能只保护 JSON decode。
        TofuStore.decode(prefs.getString(KEY_TOFU, null))
    } catch (e: Exception) {
        // 原始内容先备份，绝不把损坏的既有信任库降级成 FIRST_USE。
        tofuStoreCorrupted = true
        val backup = when (storedValue) {
            null -> null
            is String -> storedValue
            else -> "type=${storedValue.javaClass.name}; value=$storedValue"
        }
        if (backup != null) {
            val saved = prefs.edit().putString(KEY_TOFU_CORRUPT_BACKUP, backup).commit()
            if (!saved) Log.e(TAG, "tofu corruption backup could not be persisted")
        }
        Log.e(TAG, "tofu unreadable; trust disabled until explicit reset: ${e.message}")
        emptyMap()
    }
}

internal fun MainActivity.persistTofu() {
    getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
        .putString(KEY_TOFU, TofuStore.encode(tofu))
        .apply()
}

/**
 * 记下这台服务器的身份。
 *
 * 一致时什么都不动（TOFU 的锚点是**第一次**见到的时刻）；不一致时覆盖并把时间戳记为现在 ——
 * 那是用户点「继续」之后的一条新记录，沿用旧时间会让「什么时候变的」无从回答。
 */
internal fun MainActivity.recordTofu(addr: String, pin: String) {
    val existing = tofu[addr]
    // 验过的身份同时写回列表那一条：列表里的 pin 从此是**真的验过**的值，下次连它就是严格校验。
    // 不写回去的话，第一次信任建立的身份只活在 TOFU 表里，而列表会一直说「缺 pin，不能使用」。
    runOnUiThread {
        val book = ServerBook.withPin(serverBook, addr, pin)
        if (book != serverBook) {
            selectServer(book, persist = true)
        }
    }
    if (existing != null && TlsPin.samePin(existing.pin, pin)) return
    tofu = tofu + (addr to TofuStore.Record(pin, System.currentTimeMillis()))
    persistTofu()
    // 只记「换过没有」与时刻，不记指纹本身：日志会进控制台与用户可提交的 issue 附件，
    // 而身份指纹是安全材料（`secret` 门禁对 pin 进日志是零容忍）。
    Log.i(TAG, "tofu.record addr=$addr replaced=${existing != null} first_seen=${tofu[addr]?.firstSeenMs}")
}

/**
 * 这一跳信不信、凭什么信（方案 §P0）。判定在 [ServerIdentity]，这里只搬值并记一行日志。
 *
 * 身份值只有两个来源（见 [identityPin]）：列表里那一条的 pin，或签名 manifest 为**这个地址**
 * 签的那条。旧实现还有第三个来源——「高级」里一个不分地址的输入框，于是把一台机器的 pin
 * 用到了另一台上（NYCD-143）；那个框已经删掉，归属判断因此不需要再存在。
 *
 * 日志每次连接都打：事后排查「这次凭什么信了这台」时，只有这一行能回答当时走的是哪条分支。
 */
internal fun MainActivity.buildTrust(server: ConnectCode.Server): SignalingTrust {
    if (tofuStoreCorrupted) {
        throw IllegalStateException("TOFU_STORE_CORRUPTED: 信任记录已损坏。为避免静默重新信任，请先在设置中明确清除并重置服务器身份记录。")
    }
    val addr = server.addr
    // 只把**列表里那一条**的 pin 传进去：manifest 的来源标签由 ServerIdentity 自己按地址挑，
    // 两者的区别要留在日志里（「这条是谁给的」是出事时唯一能查的东西）。
    val pinned = serverBook.entry(addr)?.pin
    val decision = ServerIdentity.decide(
        targetAddr = addr,
        typedPin = pinned,
        trusted = trust?.identities().orEmpty(),
        knownTofuPin = tofu[addr]?.pin,
    )
    Log.i(TAG, "identity " + ServerIdentity.describe(addr, decision) + " pinned=${pinned != null}")
    lastIdentity = decision
    lastIdentityAddr = addr
    return when (decision) {
        is ServerIdentity.Decision.Pinned -> SignalingTrust.Pinned(decision.pins)
        is ServerIdentity.Decision.Tofu -> SignalingTrust.Tofu(addr, decision.knownPin) { learned ->
            if (decision.knownPin == null) {
                // 这个地址从没见过：弹一次确认。落盘与中止都由 firstUse 一处决定
                // （确认才写身份并放行；取消/超时抛 FirstUseDeclinedException，握手到此为止）。
                ServerPinPolicy.firstUse(
                    confirmed = askFirstUseConfirmation(server, learned),
                    remember = { rememberConfirmedIdentity(server, learned) },
                )
            } else {
                // 有 TOFU 记录（老版本留下的）：不再打扰用户，但要把身份补写进列表那一条，
                // 否则列表永远显示「未确认」而连接又走得通 —— 两处说法对不上。
                runOnUiThread { rememberConfirmedIdentity(server, learned) }
            }
        }
    }
}

/**
 * TOFU：服务器身份变了。**提示 + 一键继续**，不阻断（方案 §P0）。
 *
 * 只显示新旧指纹的前 8 位：全 64 位在手机上读不完，而 8 位足够回答「是不是我自己换的证书」。
 * 真正要对账时完整值在日志里（`tls.identity_changed` 那行）。
 */
internal fun MainActivity.promptIdentityChange(e: TlsIdentityChangedException, onContinue: () -> Unit) {
    if (isFinishing || isDestroyed) return
    AlertDialog.Builder(this)
        .setTitle("服务器身份变了")
        .setMessage(
            "${e.addr} 这次出示的身份与上次记下的不一样：\n\n" +
                "上次：${TofuStore.prefix(e.knownPin)}\n" +
                "这次：${TofuStore.prefix(e.presentedPin)}\n\n" +
                "如果是你换了证书（重装 / 续期 / 换机器），点「继续」即可，本机会记住这次的身份。" +
                "如果没有换过，先弄明白这台服务器发生了什么再继续。",
        )
        .setPositiveButton("继续") { _, _ -> onContinue() }
        .setNegativeButton("取消", null)
        .show()
}

/**
 * 把「现在在哪一级」写成界面上的一行，并记住失败时停在的那一级。
 *
 * 后台线程调用：只有控件更新走 UI 线程。`busy` 已经落回 false（成功/失败）时不再写，
 * 否则成功进会话之后还会闪一行「正在…」。
 */
internal fun MainActivity.setConnectStage(stage: ConnectStage, target: String? = null) {
    connectStage = stage
    val line = ConnectProgress.progress(stage, target)
    note("连接阶段：" + line)
    runOnUiThread {
        if (!isConnectStatusInitialized() || !busy) return@runOnUiThread
        connectStatus.text = line
        connectStatus.visibility = View.VISIBLE
    }
}

/**
 * 选路过程中的一行事实（"同时在准备中继"/"直连不通（原因）→ 已切中继"）。
 *
 * 与 [setConnectStage] 同一个守卫：成功或失败之后（`busy` 已落回 false）不再写，
 * 否则会话页会闪一行过期的"正在…"。
 */
internal fun MainActivity.setConnectNote(line: String) {
    runOnUiThread {
        if (!isConnectStatusInitialized() || !busy) return@runOnUiThread
        connectStatus.text = line
        connectStatus.visibility = View.VISIBLE
    }
}

/** 后台线程跑真实握手；任何失败都回到 UI 线程如实报错。 */
@Suppress("LongMethod", "CyclomaticComplexMethod", "TooGenericExceptionCaught") // 信令连接从 lookup 到建链是一条事务，拆开会让超时/退避/身份确认的上下文散掉。
internal fun MainActivity.startRealConnect(host: String, port: Int, code: String, trustPlan: SignalingTrust) {
    val attemptIndex = realConnectAttempts++
    busy = true
    note("开始连接 " + host + ":" + port + "（第 " + (attemptIndex + 1) + " 次）")
    errorText.visibility = View.GONE
    connectStage = ConnectStage.PREPARE
    connectStatus.text = ConnectProgress.progress(ConnectStage.PREPARE, null)
    connectStatus.visibility = View.VISIBLE
    renderState()

    // 保活服务从「开始握手」就起，而不是等会话建立：Android 12+ 从后台启动前台服务会被
    // 直接拒绝（ForegroundServiceStartNotAllowedException），而握手期间用户随时可能切走。
    // 先起服务，握手本身也不会因为进程被冻结而卡死。
    sessionEndpoint = "$host:$port"
    connectWentBackground = false
    applyEffects(lifecycle.beginConnect())
    requestNotificationPermission()

    Thread {
        var sig: SignalingClient? = null
        var sess: SessionClient? = null
        // 失败发生在哪一跳：同样一条 TLS_PIN_MISMATCH，信令那份 pin 来自运维下发的
        // manifest（用户清不清都一样），会话那份是**这台被控端**的证书（换机器就会变，
        // 清掉让它重发才是正确动作）。不分开就只会给出一句谁都用不上的统一提示。
        var phase = "信令"
        // 失败时给用户的那句话要看这一跳原本是直连还是中继：
        // 同一句 timeout 在三处的处置完全不同（见 ConnectProgress.failureHint）。
        var pathIsDirect: Boolean? = null
        // 失败文案里的地址：直连写被控端，中继写中继入口 —— 写信令服务器会让人以为
        // 中继指向了错的机器。
        var pathTarget = "$host:$port"
        try {
            setConnectStage(ConnectStage.SIGNALING, "$host:$port")
            sig = SignalingClient(host, port, trustPlan)
            sig.connect()                       // TCP + TLS 1.3 + CA 链校验 + pin 固定
            val ping = sig.ping()               // 协议握手往返（nonce 回显）
            setConnectStage(ConnectStage.LOOKUP)
            val lookup = sig.lookup(code)       // 配对码查被控端（随机码用后失效；自设码可重复查）
            // 候选的可达性在**拨号之前**判（NYCD-144）：被控端登记的是它自己看到的地址，
            // 主控端换了网络（蜂窝 ↔ 家里 WiFi）时那个地址可能根本不在本机可达的网段里。
            // 拨出去只会换来一次 6 秒超时加一句 `failed to connect to /192.168…`。
            setConnectStage(ConnectStage.ROUTE)
            val localV4 = CandidateRouting.localV4()
            val candidatePlan = CandidateRouting.plan(lookup.candidates, localV4)
            val candidate = candidatePlan.candidate
                ?: throw IOException(candidatePlan.reason)
            Log.i(
                TAG,
                "candidate plan=${candidatePlan.route} addr=${candidate.addr}:${candidate.port} " +
                    "local=${localV4.joinToString(",") { it.addr + "/" + it.prefix }} " +
                    "reason=${candidatePlan.reason}",
            )

            // 设备身份（P2.1）。本地身份照旧加载并显示指纹（它是这台手机的稳定标识），
            // 但**不再**用它去 signaling.register —— 见下面那段（rev 19 的语义变更）。
            // 身份不可用时**绝不**发占位公钥：那把字符串会让服务端以为比对过了（设计稿 §5）。
            identityLabel = ""
            var pubKey: ByteArray? = null
            var identityShort = ""
            when (val identity = KeystoreIdentityProvider().loadOrCreate()) {
                is IdentityState.Ready -> {
                    pubKey = identity.identity.publicKeySpki
                    Log.i(TAG, "device.identity ready fingerprint=" +
                        identity.identity.shortFingerprint +
                        " tee=" + identity.identity.hardwareBacked)
                    identityShort = identity.identity.shortFingerprint
                    identityLabel = " · 身份 " + identityShort + "…"
                }
                is IdentityState.Absent -> {
                    // 降级成"没有身份"，日志与界面都要说清，否则事后无从判断这次没绑定。
                    Log.w(TAG, "device.identity unavailable: " + identity.reason)
                    identityLabel = " · 设备身份未就位"
                }
            }
            val sessionId = "android-" + System.currentTimeMillis()
            // 主控端**不发** signaling.register（2026-11-30 P0）。
            //
            // 那条消息的语义是「被控端把自己登记给服务器」：candidates / session_pin /
            // pair_code 全是被控端的东西。schema_rev 19 把 pair_code 变成所有注册必填
            // 之后，主控端走这条消息只能塞进**别人的**配对码，服务端必然回
            // PAIR_CODE_REQUIRED —— 主控端与该消息不是"参数没填对"，是"根本不该发"。
            //
            // 代价说清楚：不带 pub_key 就意味着这次会话**不参与 TOFU 绑定**。这是
            // 老路径的既有行为（一直能连），而不是新引入的降级；真正的"主控端身份绑定"
            // 需要协议先有面向主控端的登记消息，不在本批范围。
            if (pubKey != null && !ControllerAuth.SHOULD_REGISTER_IDENTITY) {
                Log.i(TAG, ControllerAuth.SKIP_LOG + " fingerprint=" + identityShort)
                identityLabel += "·未绑定（协议无主控端登记消息）"
            }
            val boundPubKey: ByteArray? = if (ControllerAuth.bindOnConnect) pubKey else null
            sig.connectSession(sessionId, lookup.deviceId, boundPubKey)

            // 中继（schema_rev 16）：会话已经建起来，才能申请中继授权（服务器按会话两端
            // 各签一张票）。拿到授权**不等于**就走中继（NYCD-157）：候选探测已经判定可直连时，
            // 直连先用、票据留作后备；只有候选本来就不可达，或直连真的不通，才走中继。
            // 授权过期/被拒仍然是明确失败，不回落成一次静默降级。
            val pathPlan = SessionPath.plan(
                candidatePlan,
                requestRelayGrant(sig, sessionId),
                System.currentTimeMillis(),
            )
            Log.i(TAG, "path plan " + pathPlan.describe())
            pathIsDirect = when (pathPlan) {
                is SessionPath.Plan.DirectFirst -> true
                is SessionPath.Plan.RelayFirst -> false
                is SessionPath.Plan.Unreachable -> null
            }
            pathTarget = when (pathPlan) {
                is SessionPath.Plan.DirectFirst -> "${pathPlan.target.addr}:${pathPlan.target.port}"
                is SessionPath.Plan.RelayFirst -> "${pathPlan.endpoint.addr}:${pathPlan.endpoint.port}"
                is SessionPath.Plan.Unreachable -> pathTarget
            }
            // 候选不可直连、服务器又没给中继（生产 `relay=off`）：到这里立刻失败，
            // **不拨**那条一定不可达的地址。文案直接给两条出路，而不是抛底层异常原文
            // —— 那句话说的是"连不上某个 IP"，用户据此做不了任何事。
            if (pathPlan is SessionPath.Plan.Unreachable) {
                throw IOException(SessionPath.unreachableMessage(pathPlan, localV4))
            }
            setConnectStage(
                ConnectStage.CHANNEL,
                ConnectProgress.plannedTarget(pathPlan).ifBlank { "$host:$port" },
            )
            sessionChannelTarget = ConnectProgress.plannedTarget(pathPlan)

            // P2P 会话通道：身份来自配置里的 session_pins（被控端证书），不是信令那份 pins。
            // 会话身份的三级来源（schema_rev 15）：手填 > 签名 manifest/端点配置 > 信令下发。
            // 最后一项就是「用户只输 6 位码」能成立的原因：被控端在注册时上报了它自己的
            // 会话证书 pin，服务器在 lookup_reply 里回传。
            phase = "会话通道"
            // 码只算一次，交给建链：判定"空 pin 能不能放行"与"走 TLS 还是明文"用的是
            // 同一个值。以前这里只在 SRP 那一段用到它，建链那一侧拿到的是空的。
            sess = connectSessionChannel(
                pathPlan,
                sessionPinsForConnect,
                fromLookup = lookup.sessionPin,
                pairingCode = ControllerAuth.srpCode(code, srpCode),
                // 过程文案：选路竞速的每一步都要落到连接页那一行（"同时在准备中继"、
                // "直连不通（原因）→ 已切中继"）。用户等待时看到的字必须是事实。
                onProgress = { line -> setConnectNote(line) },
                // 中继与信令共享入口：信令往返就是这条腿量到的 RTT（直连不冒充它）。
                signalingRttMs = (ping.serverAtMs - ping.sentAtMs).coerceAtLeast(0L),
                // 打洞参数：STUN 目标就是**信令服务器自己**的 UDP 3478（自建节点默认端口）。
                // 它不通时打洞会干净降级（`reason=stun_unreachable`），不影响下面任何一条路。
                signalingHost = host,
                signalingPort = port,
                attemptIndex = attemptIndex,
                udpOffer = buildUdpOffer(
                    sig = sig,
                    sessionId = sessionId,
                    serverHost = host,
                    // STUN 目标是一条链：显式配置 → 信令主机 → 已知可用（见 StunTargets）。
                    stun = StunTargets.candidates(endpoint?.endpoint?.stun, host),
                    baselineRttMs = (ping.serverAtMs - ping.sentAtMs).coerceAtLeast(0L),
                    // 本端内网地址：同网段那条路与"对端先拿到一个可打目标"都要它（NYCD-166）。
                    selfLocalHost = localV4.firstOrNull()?.addr.orEmpty(),
                ),
            )

            setConnectStage(ConnectStage.FIRST_FRAME)
            val sessionRef = sess
            val echo = sessionRef.startEchoLoop(
                onEcho = { text -> runOnUiThread { onEchoReceived(text) } },
                onError = { e -> onSessionReadLoopDied("session read loop died", e) },
            )

            val sigRef = sig
            runOnUiThread {
                rememberConnection(
                    "$host:$port",
                    ConnectionHistory.Mode.SIGNALING,
                    ConnectionHistory.Result.SUCCESS,
                )
                signaling = sigRef
                session = sessionRef
                echoThread = echo
                attachFileTransfer(sessionRef)
                enterRealSession(host, port, sigRef, ping, lookup, candidate)
            }
        } catch (e: Exception) {
            try { sess?.close() } catch (_: Exception) { }
            try { sig?.close() } catch (_: Exception) { }
            runOnUiThread {
                videoPath.release()
                busy = false
                rememberConnection(
                    "$host:$port",
                    ConnectionHistory.Mode.SIGNALING,
                    ConnectionHistory.Result.FAILED,
                )
                // 握手失败：没有会话可保活，撤掉前台服务与通知。
                applyEffects(lifecycle.connectFailed())
                // 自动重连那一次如果撞上宿主还没起来（连接拒绝/超时），必须按退避链继续
                // 烧下一次预算；否则 1s 后那一次失败就把整条链断掉，用户只能手点重连。
                if (attemptIndex > 0 && isTransientConnectFailure(e)) {
                    maybeAutoReconnect("重连失败", fromFailure = true)
                }
                val detail = e.message ?: e.javaClass.simpleName
                // 界面文案之外补一行日志：UI 在锁屏/无人值守时看不到，事后排查只能靠 logcat。
                Log.w(TAG, "connect failed: $detail")
                // 先把「停在哪一级」写死，再写错误原因：用户看到的两行合起来就是
                // 「卡在哪里 + 下一步做什么」。
                connectStatus.text = ConnectProgress.failureStatus(connectStage, direct = pathIsDirect)
                connectStatus.visibility = View.VISIBLE
                // 硬预算到点有它自己的事实：它发生在「这次连接期间 App 退到过后台」之后吗？
                // 这一位决定文案说「本端可能被挂起」还是「对端没回应」——两者下一步完全不同。
                val deadline = e.findCause<LegDeadline.Expired>()
                    ?: e.suppressed.filterIsInstance<LegDeadline.Expired>().firstOrNull()
                if (deadline != null) {
                    // 界面之外留一行证据：切走/锁屏时用户看不到任何字，事后只能靠 logcat。
                    Log.w(
                        TAG,
                        "channel_deadline budget_ms=${deadline.budgetMs} stage=${deadline.stage} " +
                            "backgrounded=$connectWentBackground direct=$pathIsDirect",
                    )
                }
                // 「这一句算哪一种失败」交给纯函数判断（超时 / 阶段化诊断 / 补充事实），这里不拼字。
                val failureHint = ConnectProgress.failureText(
                    e,
                    ConnectProgress.FailureContext(
                        stage = connectStage,
                        detail = detail,
                        target = pathTarget,
                        direct = pathIsDirect,
                        wasBackgrounded = connectWentBackground,
                    ),
                )
                // 身份变了不是「连不上」，是「要不要继续」（方案 §P0：提示 + 一键继续，不阻断）。
                // 这一支必须排在 TLS_PIN_MISMATCH 之前：两者都是 CertificateException，
                // 混在一起处理就会把「换过证书」报成「你填错了 pin」。
                val declined = e.findCause<FirstUseDeclinedException>()
                if (declined != null) {
                    showError(ServerPinPolicy.DECLINED_MESSAGE)
                    renderState()
                    return@runOnUiThread
                }
                val changed = e.findCause<TlsIdentityChangedException>()
                if (changed != null) {
                    Log.w(
                        TAG,
                        "tls.identity_changed addr=${changed.addr} " +
                            "old=${changed.knownPin} new=${changed.presentedPin}",
                    )
                    showError(
                        "服务器身份变了：上次 ${TofuStore.prefix(changed.knownPin)}，" +
                            "这次 ${TofuStore.prefix(changed.presentedPin)}（已弹窗询问是否继续）",
                    )
                    promptIdentityChange(changed) {
                        recordTofu(changed.addr, changed.presentedPin)
                        attemptConnect(simulated = false)
                    }
                    renderState()
                    return@runOnUiThread
                }
                val mismatch = e.findCause<TlsPinMismatchException>()
                if (mismatch != null) {
                    Log.w(TAG, "tls.pin_mismatch actual=${mismatch.actual} expected=${mismatch.expected}")
                }
                showError(
                    when {
                        detail.contains(SessionClient.SRP_DOWNGRADE) ->
                            "本次连接没有通过身份确认：对端在配对码握手之前先发了画面/统计数据，已断开。" +
                                "确认连的是你自己的机器；如果一直这样，把被控端升级到当前版本后重连。"
                        // 码相关失败单独给口径：随机码一次性、自设码长期有效。
                        // 混进「连接失败：<原始异常>」里，用户只会看到一串码。
                        // RATE_LIMITED 也走这里（2026-12-10，COL-242）：它的文案带「配对码」，
                        // 以前被当成码错，实际只是「等十几秒再试」。
                        detail.contains("PAIR_CODE") || detail.contains("RATE_LIMITED") -> {
                            val notice = SessionDropNotice.forConnectFailure(detail)
                            "${notice.title}：${notice.guidance}"
                        }
                        // 兜底句不贴 pin 诊断（COL-259）：认不出来的失败与 pin 无关。
                        // pin 那句只在真的 pin 校验失败的两支里出现（mismatch != null）。
                        mismatch == null -> failureHint
                        phase == "会话通道" ->
                            "连接失败：这台被控端的会话证书 pin 变了（换机器、换证书、重装都会换）。" +
                                "点下面的「清除会话 pin」后重连 —— 会话身份会由被控端重新下发；" +
                                "手填过 pin 的话也要先清掉。"
                        else ->
                            "连接失败：${mismatch.message}。" +
                                "这一跳的 pin 是这台服务器在列表里的那一条（或签名 manifest 为它签的），" +
                                "必须与服务端出示的身份一致；确实换了证书就在列表里编辑这台、更新 pin。" +
                                mismatchHint(host, port)
                    }
                )
                renderState()
            }
        }
    }.apply { name = "nycdesk-connect"; isDaemon = true }.start()
}

/**
 * 向信令申请中继授权；返回 null = **本服务器没有启用中继**（RELAY_REQUIRED，或旧服务端
 * 不认识 105 → VERSION_UNSUPPORTED），调用方按既有行为走直连候选。
 *
 * 为什么把"服务器没中继"和"中继失败"分开：前者是部署事实（这台服务器不提供这条路），
 * 后者是故障（票过期/被拒/连不上）。前者必须静默走直连，后者必须报出来 ——
 * 把后者也当成"那就直连吧"，用户在 NAT 后面只会看到一次莫名其妙的超时。
 * "没有授权"这一支的判定在 [SignalingClient.requestRelay] 里（它认识那两个错误码），
 * 这里只负责记一行日志并交回 null。
 */
internal fun MainActivity.requestRelayGrant(sig: SignalingClient, sessionId: String): RelayEndpoint? {
    val grant = sig.requestRelay(sessionId) ?: run {
        Log.i(TAG, "relay not offered by server: falling back to direct candidates")
        return null
    }
    // 票据内容不进日志：只记"授权到了、给到哪、什么时候过期"。票据是一次性凭据，
    // 写进 logcat 等于把"再连一次"的能力留在设备上（与 native relay_prelude 同一纪律）。
    Log.i(TAG, "relay grant received addr=${grant.addr}:${grant.port} expires_at_ms=${grant.expiresAtMs}")
    return RelayEndpoint(
        addr = grant.addr,
        port = grant.port,
        token = grant.token,
        // 服务器按会话填 session_id；缺省时用本次申请的，避免"空 session_id"变成
        // 一个到中继才暴露的 role/session 不匹配。
        sessionId = grant.sessionId.ifBlank { sessionId },
        expiresAtMs = grant.expiresAtMs,
    )
}

/**
 * 建立 P2P 会话通道，并把"这条路凭什么算可信"写进界面状态。
 *
 * 判定与拨号本身在 [SessionChannel.openPlanned]：它按 [SessionPath.Plan] 先拨直连、
 * 直连不通才回落中继。这里只负责取值与写回界面字段 —— 回落之后，
 * [sessionChannelTarget] 与 [sessionPathNote] 必须改写成"从哪条路掉下来的"，
 * 否则面板会显示"中继"却没有一个字解释为什么同网段没走直连。
 */
/**
 * 本次会话的打洞参数（NYCD-158）。
 *
 * STUN 目标缺省是**信令服务器自己**的 UDP 3478（自建节点的默认形状），也可以在
 * endpoint 配置里用 `"stun": "host:port"` 单独指定（见 [StunTargets]）——
 * 用户那台手机服务器没放行 UDP 时，这一项是他自己就能做的绕过。
 * 那台机器 3478/UDP 没开（实测无回包）时，打洞会以 `reason=stun_unreachable` 干净降级，
 * 一条包都不多打 —— 这是"中继只兜底"失败时的正确姿势，而不是把会话拖住。
 *
 * 票据由**主控端**生成（schema：被控端回填，0 = 还没看到主控端）；断线重连必须换新票据。
 */
@Suppress("LongParameterList") // 打洞票据的字段与信令请求一一对应，拆参数只会多一层转发。
internal fun MainActivity.buildUdpOffer(
    sig: SignalingClient,
    sessionId: String,
    serverHost: String,
    stun: List<PunchAddress>,
    baselineRttMs: Long,
    selfLocalHost: String,
): P2pChannel.Offer {
    // 票据在 wire 上是 u64：负数会被服务端的 json.Unmarshal 直接拒掉（见 [P2pWire.newPunchTicket]）。
    val ticket = P2pWire.newPunchTicket()
    // 打洞端点只构造一份：STUN 前（observed 为空）与 STUN 后各提交一次。
    val endpointOf = { stun: StunProbeResult?, selfLocal: PunchAddress? ->
        com.nycdesk.app.protocol.PunchEndpoint(
            observedAddr = stun?.mapped?.host ?: "",
            observedPort = stun?.mapped?.port ?: 0,
            // 本端内网候选（schema_rev 25）：端口是刚开的那张 UDP socket 的绑定端口。
            // 以前这里恒为空 —— 同网段那条路与 peer-reflexive 的第一枪都没有目标。
            localAddr = selfLocal?.host ?: "",
            localPort = selfLocal?.port ?: 0,
            supports = true,
            mapping = stun?.mapping?.name ?: NatMapping.Unknown.name,
            ticket = ticket,
        )
    }
    return P2pChannel.Offer(
        stunTargets = stun,
        signalingHost = serverHost,
        // 对端端点要等 STUN 之后交换，这两个占位值不会参与打洞（见 onProbed）。
        peerObserved = PunchAddress("", 0),
        peerLocal = PunchAddress("", 0),
        peerSupports = true,
        peerMapping = NatMapping.Unknown,
        localMapping = NatMapping.Unknown,
        ticket = ticket,
        selfLocalHost = selfLocalHost,
        // 信令 RTT 是"老路径"的实测基线：面板那行据此说明 UDP 到底快了没有。
        baselineRttMs = baselineRttMs.takeIf { it > 0 },
        // 只发不等：对端立刻开始自己的 STUN，两端探测并行（见 Offer.onLocalReady）。
        onLocalReady = { selfLocal -> sig.submitPunchOffer(sessionId, endpointOf(null, selfLocal)) },
        onProbed = { stun, selfLocal ->
            when (val exchanged = sig.punchExchange(sessionId, endpointOf(stun, selfLocal))) {
                is PunchExchange.Result.Peer -> PunchPeer(
                    observed = PunchAddress(exchanged.endpoint.observedAddr, exchanged.endpoint.observedPort),
                    // 本机候选（schema_rev 25）。对端没上报时为空，`PunchLoop` 就只打 observed ——
                    // 老对端的行为与 rev 24 完全一致。
                    local = PunchAddress(exchanged.endpoint.localAddr, exchanged.endpoint.localPort),
                    supports = exchanged.endpoint.supports,
                    mapping = when (exchanged.endpoint.mapping) {
                        "EndpointIndependent" -> NatMapping.EndpointIndependent
                        "AddressDependent" -> NatMapping.AddressDependent
                        "AddressPortDependent" -> NatMapping.AddressPortDependent
                        else -> NatMapping.Unknown
                    },
                )
                is PunchExchange.Result.Failure -> {
                    Log.w(TAG, "punch exchange failed: ${exchanged.reason}")
                    null
                }
            }
        },
    )
}

@Suppress("CyclomaticComplexMethod", "LongParameterList") // 选路竞速要同时处理中继/打洞/直连与进度回调，参数是这次会话的完整输入。
internal fun MainActivity.connectSessionChannel(
    plan: SessionPath.Plan,
    pins: List<String>,
    fromLookup: String,
    pairingCode: String?,
    /** 选路竞速的过程文案（每一步一行），见 [SessionChannel.openPlanned] 的 onProgress。 */
    onProgress: ((String) -> Unit)? = null,
    /** 信令往返毫秒（中继与信令共享入口，用它当中继那条腿的 RTT；0 = 没量到）。 */
    signalingRttMs: Long = 0,
    udpOffer: P2pChannel.Offer?,
    /** 信令主机与端口：中继与信令共享入口，这条是**本次会话已验证通**的那条路。 */
    signalingHost: String,
    signalingPort: Int,
    /** 0 = 首次连接；>0 = 换网/掉线后的重连（面板要说明三态与原因）。 */
    attemptIndex: Int,
): SessionClient {
    // 中继候选链（2026-12-07 现场）：广告地址 → 信令主机:入口端口。
    // 服务端曾把中继广告成它自己的全局 IPv6，用户在 5G 上 NoRouteToHost；而信令正是经
    // 入口端口连上来的 —— 那条路在同一秒里是好的，不能因为广告地址不可达就报"中继不可用"。
    val relayGrant = when (plan) {
        is SessionPath.Plan.RelayFirst -> plan.endpoint
        is SessionPath.Plan.DirectFirst -> plan.relayFallback
        is SessionPath.Plan.Unreachable -> null
    }
    val relayTargets = relayGrant?.let { RelayTargets.chain(it, signalingHost, signalingPort) }.orEmpty()
    val opened = try {
        SessionChannel.openPlanned(
            plan = plan,
            configuredPins = pins,
            // 只交**用户手填**的那个 pin。[autoSessionPin] 是应用自己填进框里的值
            // （预填的配置层 pin、或上次沿用下来的一条），它对这台服务器没有任何人的判断：
            // 当它压过 lookup 刚下发的会话身份时，用户看到的就是一条他无法理解的
            // TLS_PIN_MISMATCH —— 换被控端、换手机、覆盖安装后都长这样。
            typedPin = PinField.typed(sessionPinInput.text.toString(), autoSessionPin).orEmpty(),
            fromLookup = fromLookup,
            pairingCode = pairingCode,
            allowPlaintext = DevTrust.allowPlaintext(),
            udpOffer = udpOffer,
            relayTargets = relayTargets,
            onProgress = onProgress,
        )
    } catch (e: SessionChannel.RefusedException) {
        // 审计口径与宿主/桌面壳对齐（2026-12-01，NYCD-82）：一条会话有没有身份证据，
        // 日志里必须能直接读出来，而不是从"没看到 srp_ok"里反推。
        Log.w(TAG, "auth mode=refused reason=session_identity_missing")
        throw e
    }
    // 同一条审计的另一半：这次会话凭什么是可信的（SRP 认过 / 没有码）。
    when (opened.srp) {
        is SessionClient.SrpResult.Ok -> Log.i(TAG, "auth mode=srp role=client")
        is SessionClient.SrpResult.Failed -> Unit // open() 已经抛出了失败原因
        null -> Log.w(TAG, "auth mode=unauthenticated reason=no_pair_code")
    }
    sessionBadge = opened.badge
    // 打洞那一行：成功是 `path=udp_punched rtt=…gain=…`，失败是
    // `path=udp_fallback stage=… reason=…`。两行都原样进面板 —— 用户反馈"连不上"时，
    // 这是他唯一能给的信息（卡在 STUN、打洞还是流上的 TLS，三种处置完全不同）。
    sessionUdpLine = opened.client.udpPathLine ?: opened.client.udpFallbackLine
    sessionTransportLabel = opened.label
    sessionRouteKind = opened.route
    val fellBack = opened.fallback
    // 重连那一行：三态（打洞/中继/直连）+ 原因。首次连接（attemptIndex=0）返回空串，
    // 原有那行不变。原因优先取打洞失败行里的稳定词，其次取中继候选链的 tried 记录，
    // 最后才是"直连失败"的回落说明。
    val reconnectKind = ReconnectPath.kind(opened.client.viaUdpPunched, opened.client.viaRelay)
    val reconnectReason = ReconnectPath.reasonOf(opened.client.udpFallbackLine)
        ?: opened.client.relayTriedLine
        ?: fellBack
    val reconnectLine = ReconnectPath.line(attemptIndex, reconnectKind, reconnectReason)
    if (reconnectLine.isNotEmpty()) {
        Log.i(TAG, "reconnect " + reconnectLine)
    }
    // 连上之后那一行写**实际**路径与真的量到的 rtt（NYCD-167）：打洞有自己的 RTT，
    // 中继用信令往返（同一个入口），直连在会话层没有测量点就明写"未测量"。
    val candidateLabel = plan.candidate?.let { "${it.addr}:${it.port}" } ?: "$signalingHost:$signalingPort"
    val pathLabel = if (opened.client.viaRelay) {
        relayGrant?.let { "${it.addr}:${it.port}" } ?: candidateLabel
    } else {
        candidateLabel
    }
    val pathRttMs = when {
        opened.client.viaUdpPunched -> opened.client.udpPunchRttMs
        opened.client.viaRelay -> signalingRttMs
        else -> null
    }
    // 音频延迟分段里的"网络"一栏只能来自实测：打洞走 UDP RTT、中继走信令往返。
    // 直连（明文/TCP）在会话层没有测量点，这里留 0 = 未测量，宁可那一栏写"未知"，
    // 也不用一个编出来的数把 e2e≈ 变得不可反驳。
    audioPlayer.rttMs = (pathRttMs ?: 0L).toInt()
    val connectedLine = ConnectProgress.connectedLine(
        viaPunch = opened.client.viaUdpPunched,
        viaRelay = opened.client.viaRelay,
        target = pathLabel,
        rttMs = pathRttMs,
    )
    Log.i(TAG, "path connected " + connectedLine)
    sessionPathNote = listOfNotNull(connectedLine, reconnectLine.ifEmpty { fellBack })
        .joinToString(" · ")
    if (fellBack != null && plan is SessionPath.Plan.DirectFirst) {
        val relay = plan.relayFallback
        sessionChannelTarget = if (relay == null) {
            "${plan.target.addr}:${plan.target.port}（直连不通）"
        } else {
            "${plan.target.addr}:${plan.target.port} 直连失败 → " +
                "${relay.addr}:${relay.port}（中继）"
        }
    }
    return opened.client
}

/**
 * 会话已经建立：两套连接（信令 / 直连）共用这一段界面收尾。
 *
 * 参数可空是刻意的：直连没有信令连接、没有 lookup 回包、没有 ping 往返，
 * 也没有候选地址。为直连另写一份「省略掉这些字段」的收尾函数，会有两份 30 行的
 * 界面代码各自漂移 —— 而它们要摆的界面是同一块。
 *
 * @param directOpened 直连时的那条会话（带 SRP 结果与链路标签）；信令路径为 null。
 */
@Suppress("CyclomaticComplexMethod", "LongParameterList") // 会话建立要按顺序挂流/恢复画面/起解码器，参数是这次会话的完整输入。
internal fun MainActivity.enterRealSession(
    host: String,
    port: Int,
    sig: SignalingClient?,
    ping: Reply.Ping?,
    lookup: Reply.Lookup?,
    candidate: Candidate?,
    directOpened: SessionChannel.Opened? = null,
) {
    busy = false
    connected = true
    val resumePicture = pictureSession.onSessionReady()
    // 连接页那一行只描述"还没连上"的过程；会话页自己有首帧占位。
    connectStatus.visibility = View.GONE
    // 会话已经在线：保活服务保持运行（从握手阶段就在跑），这里只把状态记进状态机。
    applyEffects(lifecycle.sessionReady())
    // 落地在**控制页**而不是画面（COL-267，用户原话「连接后不直接进入远程桌面」）：
    // 视频解码、摄像头、麦克风都由用户在控制页逐条打开，连上这一刻一条都不发。
    enterControlUi()
    // 会话的媒体回调在这里挂上：声音/摄像头/文件都可能在**没进画面**时被打开，
    // 回调晚挂一拍，用户在控制页点开声音就听不见（包到了没人接）。
    attachSessionStreams()
    val rtt = ping?.let { (it.serverAtMs - it.sentAtMs).coerceAtLeast(0) }
    // SRP 的结果优先取这条会话自己报的（直连用这个），其次才是全局那一位（信令路径）。
    val srpOk: Boolean? = when (val srp = directOpened?.srp) {
        is SessionClient.SrpResult.Ok -> true
        is SessionClient.SrpResult.Failed -> false
        null -> if (directOpened == null) sig0SrpState() else null
    }
    // 会话真正建立了才记「上次成功的配对码」（CON-05 信任持久化）：退出重进后预填，
    // 不再要求重新配对。只记信令路径（直连的 pin 有自己的簿：KEY_DIRECT_PIN），
    // 且 SRP 明确失败时不记 —— 失败的码记下来等于下次连上别人的会话。
    if (sig != null && srpOk != false) {
        lastAttemptedPairCode?.takeIf { it.isNotBlank() }?.let { code ->
            getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                .edit()
                .putString(KEY_LAST_PAIR_CODE, code)
                .apply()
        }
    }
    val srpLabel = when (srpOk) {
        true -> " · SRP-6a 已验"
        false -> " · SRP 失败"
        null -> ""
    }
    // 两段传输各自如实报：信令（TLS+链+pin）与会话通道（TLS+pin）。
    // 会话通道的协议版本取自这次握手的实际结果，不是写死的"TLS"字样。
    unencryptedBadge.text = sessionBadge ?: ""
    unencryptedBadge.visibility = if (sessionBadge != null) View.VISIBLE else View.GONE
    val meta = mutableListOf("$host:$port")
    if (sig != null) {
        meta += "信令 TLS ${sig.negotiatedProtocol ?: "?"}"
        sig.verifiedPin?.let { meta += "pin 已校验(${it.take(12)}…)" }
    }
    if (directOpened != null) {
        meta += "直连（不经服务器）"
        directOpened.client.verifiedPin?.let { meta += "被控端 pin 已校验(${it.take(12)}…)" }
    }
    // 设备 ID 与 STUN 候选不再拼进这一行（用户 2026-12-18 三问：必须吗 / 客户需要吗 /
    // 没有它软件能达到要求吗 —— 三条都答不全）。设备 ID 在设置页「设备信息」里有一份可复制的，
    // STUN 候选是排障信息，属于连接日志，不该常驻在会话卡里。
    val channelTarget = sessionChannelTarget.ifBlank {
        candidate?.let { "${it.addr}:${it.port}" } ?: "$host:$port"
    }
    meta += "P2P $sessionTransportLabel $channelTarget"
    rtt?.let { meta += "RTT ${it}ms" }
    sessionUdpLine?.let { meta += it }

    val metaLine = meta.filter { it.isNotBlank() }.joinToString(" · ") + srpLabel + identityLabel
    sessionMeta.text = metaLine
    // 控制页那一行写同一句话（对端 / 链路 / RTT）：两个页面各拼一份迟早不一致。
    if (isControlMetaTextInitialized()) controlMetaText.text = metaLine
    // 屏表：空/单屏时选择器整行隐藏，输入 display_id 保持 0（与既有行为一致）；
    // 多屏时把上次的选择下发给被控端，并让每条输入带上同一个 id。
    // 直连没有 lookup，被控端的屏表由它自己上报（applyDisplays 收到空表就隐藏选择器）。
    applyDisplays(lookup?.displays.orEmpty())
    // 信息面板要显示「被控端是谁」：完整 id 太长，面板里按短指纹显示（见 SessionInfoText）。
    peerDeviceId = lookup?.deviceId ?: ""
    session?.displayId = selectedDisplayId
    if (selectedDisplayId != 0) {
        session?.let { s -> sendControl("切目标屏") { s.requestDisplay(selectedDisplayId) } }
    }
    // PARTIAL 占位在首帧真正上屏前一直显示，期间由 videoDiagTick 每秒补一行读数。
    coordReadout.text = "坐标：—  ·  已连接  ·  已发送 0 / 回显 0"
    // 解码器**不在这里**起（COL-267）：用户还没点「远程桌面」，这时解码就是「自动进入画面」
    // 的另一半 —— 见 [enterPictureUi]。首帧占位与每秒读数也随之挪过去。
    // 解锁服务真值：一进会话就问一次（SCM 实查）。不问的话底栏那一格会停在「不知道」，
    // 用户第一次点它只会得到「正在查询」—— 那是可以避免的一次等待。
    requestUnlockServiceState()
    applyMediaUi()
    renderState()
    if (resumePicture) {
        Log.i(TAG, "picture_resume after_reconnect=1")
        sessionControl.toggleDesktop(controlLink)
        applyControlUi()
    }
    Toast.makeText(
        this,
        if (directOpened != null) "已连接（直连，不经服务器）" else "已连接（真实握手）",
        Toast.LENGTH_SHORT,
    ).show()
}

internal fun MainActivity.enterSimulatedSession(host: String, port: Int) {
    connected = true
    enterSessionUi()
    sessionMeta.text = "$host:$port · 界面预览（模拟，未建立连接）· TLS 未协商 · pin 未校验"
    videoPlaceholder.text = "模拟画面占位（未建立真实连接）"
    coordReadout.text = "坐标：—  ·  模拟预览（未发包）"
    renderState()
}

