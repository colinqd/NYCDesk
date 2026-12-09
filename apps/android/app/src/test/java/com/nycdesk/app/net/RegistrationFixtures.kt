package com.nycdesk.app.net

import com.nycdesk.app.crypto.DeviceIdentity
import com.nycdesk.app.crypto.IdentityProvider
import com.nycdesk.app.crypto.IdentityState
import java.io.IOException

/**
 * 注册用例的共享夹具。
 *
 * 为什么抽成一份：`HostRegistrationTest`（假连接）与 `HostRegistrationTlsTest`（真 TLS）
 * 用的是同一套「身份 / 地址 / 状态收集」；各写一份的下场是两边迟早各说各话
 * （2026-11-26 的硬教训），而且每份都推高 dup 门禁。
 *
 * 时钟是可推进的假表：[HostRegistration] 的驱动线程只通过注入的 `Sleeper` 等待，
 * 夹具把「睡」翻译成「把表往前拨」，于是重连流程能零真实等待地跑完。
 */
internal class RegistrationClock(var now: Long = 0L) {
    fun read(): Long = now
    fun advance(ms: Long) {
        now += ms
    }
}

/** 固定身份：不碰 Keystore（JVM 单测里它不可用）。 */
internal class FakeIdentity(private val state: IdentityState) : IdentityProvider {
    override fun loadOrCreate(): IdentityState = state

    companion object {
        val FINGERPRINT = "ab".repeat(32)

        fun ready(): FakeIdentity = FakeIdentity(
            IdentityState.Ready(
                DeviceIdentity(
                    publicKeySpki = ByteArray(91) { (it and 0x7F).toByte() },
                    fingerprintHex = FINGERPRINT,
                    hardwareBacked = false,
                ),
            ),
        )

        fun absent(reason: String = "KeyStore 在测试里不可用"): FakeIdentity =
            FakeIdentity(IdentityState.Absent(reason))
    }
}

internal class FixedAddresses(private val values: List<String>) : LocalAddresses {
    override fun lanIpv4(): List<String> = values

    companion object {
        fun lan(vararg values: String): FixedAddresses = FixedAddresses(values.toList())
        fun none(): FixedAddresses = FixedAddresses(emptyList())
    }
}

/** 可编排失败顺序的假连接：每类动作一个失败队列，脚本空了就成功。 */
internal class FakeLink : HostRegistration.RegistrationLink {
    val connectFailures = ArrayDeque<Exception>()
    val registerFailures = ArrayDeque<Exception>()
    val heartbeatFailures = ArrayDeque<Exception>()

    var connects = 0
        private set
    var registers = 0
        private set
    var heartbeats = 0
        private set
    var drops = 0
        private set
    var lastPlan: HostRegistration.RegistrationPlan? = null
        private set

    var deviceId = "nycdesk-host-0123456789abcdef"

    override val tlsVersion: String? = "TLSv1.3"
    override val verifiedPin: String? = "d".repeat(64)

    override fun connect() {
        connects++
        connectFailures.removeFirstOrNull()?.let { throw it }
    }

    override fun register(plan: HostRegistration.RegistrationPlan): String {
        registers++
        lastPlan = plan
        registerFailures.removeFirstOrNull()?.let { throw it }
        return deviceId
    }

    override fun heartbeat() {
        heartbeats++
        heartbeatFailures.removeFirstOrNull()?.let { throw it }
    }

    override fun drop() {
        drops++
    }

    override fun close() = drop()
}

/** 记录创建的连接；`createCount` 用来证明「校验失败时一个连接都没建」。 */
internal class CountingLinkFactory(private val link: HostRegistration.RegistrationLink) :
    HostRegistration.LinkFactory {
    var createCount = 0
        private set

    override fun create(plan: HostRegistration.RegistrationPlan): HostRegistration.RegistrationLink {
        createCount++
        return link
    }
}

internal fun serverEntry(
    host: String = "192.0.2.10",
    port: Int = 8443,
    pin: String? = "d".repeat(64),
): ServerBook.Entry = ServerBook.Entry(host = host, port = port, name = "测试服务器", pin = pin)

internal fun hostRequest(
    server: ServerBook.Entry = serverEntry(),
    pairCode: String = "abcd1234",
    listenPort: Int = 7812,
    sessionPin: String? = "e".repeat(64),
    advertise: String? = null,
    manifestPin: String? = null,
): HostRegistration.Request = HostRegistration.Request(
    server = server,
    pairCode = pairCode,
    listenPort = listenPort,
    sessionPin = sessionPin,
    advertise = advertise,
    manifestPin = manifestPin,
)

/** 轮询到一个满足条件的终态/中间态；超时直接失败（不靠固定 sleep 等竞态）。 */
internal fun awaitState(
    states: List<HostRegistration.State>,
    timeoutMs: Long = 3_000L,
    predicate: (HostRegistration.State) -> Boolean,
): HostRegistration.State {
    val deadline = System.nanoTime() + timeoutMs * 1_000_000L
    while (System.nanoTime() < deadline) {
        synchronized(states) { states.toList() }.firstOrNull(predicate)?.let { return it }
        Thread.sleep(5)
    }
    throw AssertionError("等待状态超时；已见到：${synchronized(states) { states.toList() }}")
}

internal fun connectFailure(): IOException = IOException("连接被重置")
