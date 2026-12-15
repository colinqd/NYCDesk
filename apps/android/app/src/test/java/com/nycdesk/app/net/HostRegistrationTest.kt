package com.nycdesk.app.net

import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException

/**
 * 注册状态机：校验失败、成功、网络失败重连、心跳失败重注册、安全失败终态、停止。
 *
 * 全部用假连接 + 可推进的假时钟：不碰网络、不等真实秒数，断言的是「第几次失败、
 * 退避多长、下一状态是什么」这些界面真的会显示的东西。
 */
class HostRegistrationTest {

    /**
     * 每个用例结束前必须把它建的注册器停掉。
     *
     * 为什么：测试里的 sleeper 是「推虚拟时钟」（零成本），于是一个停在 Online 的引擎会把
     * `drive()` 循环跑成满 CPU 的紧循环（每一轮都「心跳已到点」）；而它是 daemon 线程，测试类跑完
     * 也不会停。实测：全量单测在 `HostRegistrationTest` 卡住，四个 `nycdesk-host-registration`
     * 线程 busy-spin 到 `elapsed=426s`、CPU 250s+。每条用例自己收工，这个泄漏就不存在。
     */
    private val harnesses = mutableListOf<Harness>()

    @After
    fun stopRegistrations() {
        harnesses.forEach { runCatching { it.registration.stop() } }
        harnesses.clear()
    }

    private inner class Harness(
        val link: FakeLink = FakeLink(),
        val clock: RegistrationClock = RegistrationClock(),
        addresses: LocalAddresses = FixedAddresses.lan("192.168.1.5"),
        identity: FakeIdentity = FakeIdentity.ready(),
    ) {
        val factory = CountingLinkFactory(link)
        val registration = HostRegistration(
            links = factory,
            identity = identity,
            addresses = addresses,
            retry = HostRegistration.RetryConfig(
                heartbeatMs = 3_000L,
                backoffFirstMs = 1_000L,
                backoffMaxMs = 30_000L,
                jitterPercent = 0,
                minStepMs = 50L,
            ),
            sleeper = { ms -> clock.advance(ms) },
            clock = clock::read,
        )
        val states = StateLog()

        init {
            registration.attach { state -> states.record(state) }
            harnesses += this
        }

        fun start(request: HostRegistration.Request = hostRequest()) {
            registration.start(request)
        }

        fun await(predicate: (HostRegistration.State) -> Boolean): HostRegistration.State =
            states.await(predicate)
    }

    @Test
    fun `缺 pin 的服务器同步拒绝，一个连接都不建`() {
        val harness = Harness()
        harness.start(hostRequest(server = serverEntry(pin = null)))

        val refused = harness.states.all.last() as HostRegistration.State.Refused
        assertEquals("SERVER_PIN_MISSING", refused.code)
        assertTrue(refused.reason.contains("pin"))
        assertEquals("没有 pin 就不许连：明文之外，连身份都不验更不允许", 0, harness.factory.createCount)
    }

    @Test
    fun `配对码格式不对同步拒绝`() {
        val harness = Harness()
        // 2026-12-09 起受理只判「≥ 6 位、字符不限」，所以反例换成不够长的码。
        harness.start(hostRequest(pairCode = "abc12"))

        val refused = harness.states.all.last() as HostRegistration.State.Refused
        assertEquals("PAIR_CODE_INVALID", refused.code)
        assertEquals(0, harness.factory.createCount)
    }

    @Test
    fun `设备身份不可用时同步拒绝`() {
        val harness = Harness(identity = FakeIdentity.absent("Keystore 坏了"))
        harness.start()

        val refused = harness.states.all.last() as HostRegistration.State.Refused
        assertEquals("IDENTITY_UNAVAILABLE", refused.code)
        assertTrue(refused.reason.contains("Keystore 坏了"))
        assertEquals(0, harness.factory.createCount)
    }

    @Test
    fun `注册成功后状态带 deviceId、展示用配对码与候选地址`() {
        val harness = Harness()
        harness.start()

        val online = harness.await { it is HostRegistration.State.Online } as HostRegistration.State.Online
        assertEquals(harness.link.deviceId, online.deviceId)
        assertEquals("192.0.2.10:8443", online.server)
        assertEquals("ABCD-1234", online.pairCode)
        assertEquals(listOf("192.168.1.5:7812"), online.addresses)
        assertEquals("TLSv1.3", online.tlsVersion)
        assertNull("有地址时不该带提示", online.note)
        assertEquals("只注册一次", 1, harness.link.registers)

        val plan = harness.link.lastPlan
        assertNotNull(plan)
        assertEquals("配对码进 wire 前必须规范化", "ABCD1234", plan!!.pairCode)
        assertEquals(listOf("192.168.1.5:7812"), plan.addressText)
        assertEquals("设备 id 与桌面宿主同前缀", "nycdesk-host-abababababababab", plan.deviceId)
    }

    @Test
    fun `没有局域网地址时仍在线，但带一条提示`() {
        val harness = Harness(addresses = FixedAddresses.none())
        harness.start()

        val online = harness.await { it is HostRegistration.State.Online } as HostRegistration.State.Online
        assertTrue(online.addresses.isEmpty())
        assertNotNull("服务器已注册但没人连得进来，必须说出来", online.note)
    }

    @Test
    fun `网络失败按 1s、2s 退避，第三次连上后回到在线`() {
        val harness = Harness()
        harness.link.connectFailures.add(connectFailure())
        harness.link.connectFailures.add(IOException("拒绝连接"))
        harness.start()

        val online = harness.await { it is HostRegistration.State.Online }
        assertEquals(HostRegistration.State.Online::class.java, online.javaClass)
        val retries = harness.states.all.filterIsInstance<HostRegistration.State.Reconnecting>()
        assertEquals(2, retries.size)
        assertEquals(1, retries[0].attempt)
        assertEquals(1_000L, retries[0].retryInMs)
        assertEquals(2, retries[1].attempt)
        assertEquals(2_000L, retries[1].retryInMs)
        assertEquals("退避后建了三次连接", 3, harness.link.connects)
        assertEquals("只有最后一次注册成功", 1, harness.link.registers)
    }

    @Test
    fun `心跳失败会拆掉旧连接、退避重连并重新注册`() {
        val harness = Harness()
        harness.start()
        harness.await { it is HostRegistration.State.Online }

        harness.link.heartbeatFailures.add(IOException("心跳断了"))
        val onlineStates = 2
        harness.await { state ->
            state is HostRegistration.State.Online &&
                harness.states.count { it is HostRegistration.State.Online } >= onlineStates
        }

        val reconnecting = harness.states.all.filterIsInstance<HostRegistration.State.Reconnecting>().first()
        assertTrue("原因要如实带出：${reconnecting.reason}", reconnecting.reason.contains("心跳断了"))
        assertEquals("第一次重连退避 1s", 1_000L, reconnecting.retryInMs)
        assertTrue("断线必须重新注册，否则服务端 30s 后把设备清掉", harness.link.registers >= 2)
        assertTrue(harness.link.drops >= 1)
    }

    @Test
    fun `pin 不匹配是终态，不进退避循环`() {
        val harness = Harness()
        harness.link.connectFailures.add(
            TlsPinMismatchException(listOf("d".repeat(64)), "e".repeat(64)),
        )
        harness.start()

        val refused = harness.await { it is HostRegistration.State.Refused } as HostRegistration.State.Refused
        assertEquals("TLS_PIN_MISMATCH", refused.code)
        assertTrue("要把两侧指纹给用户看", refused.reason.contains("服务器给的是"))
        Thread.sleep(150)
        assertEquals("安全失败不许被重试逻辑洗掉", 1, harness.link.connects)
        assertTrue(harness.states.all.none { it is HostRegistration.State.Reconnecting })
    }

    @Test
    fun `服务端明确拒绝的码是终态，限流的码会重试`() {
        val taken = Harness()
        taken.link.registerFailures.add(SignalingException("PAIR_CODE_TAKEN", "这个码被另一台在线设备占用"))
        taken.start()
        val refused = taken.await { it is HostRegistration.State.Refused } as HostRegistration.State.Refused
        assertEquals("PAIR_CODE_TAKEN", refused.code)
        Thread.sleep(100)
        assertEquals("被拒后不许继续注册", 1, taken.link.registers)

        val limited = Harness()
        limited.link.registerFailures.add(SignalingException("RATE_LIMITED", "太快了"))
        limited.start()
        limited.await { it is HostRegistration.State.Online }
        val retry = limited.states.all.filterIsInstance<HostRegistration.State.Reconnecting>().first()
        assertTrue("限流是可重试码：${retry.reason}", retry.reason.contains("RATE_LIMITED"))
        assertEquals(2, limited.link.registers)
    }

    @Test
    fun `服务端把设备 Sweep 掉之后的心跳 DEVICE_OFFLINE 会重新注册`() {
        val harness = Harness()
        harness.start()
        harness.await { it is HostRegistration.State.Online }

        harness.link.heartbeatFailures.add(SignalingException("DEVICE_OFFLINE", "设备已被心跳清理"))
        harness.await { it is HostRegistration.State.Reconnecting }
        harness.await { state ->
            state is HostRegistration.State.Online &&
                synchronized(harness.states) {
                    harness.states.count { it is HostRegistration.State.Online }
                } >= 2
        }
        assertTrue("重新注册才能回到主控端视野：${harness.link.registers}", harness.link.registers >= 2)
    }

    @Test
    fun `stop 之后不再有状态推进`() {
        val harness = Harness()
        harness.start()
        harness.await { it is HostRegistration.State.Online }

        harness.registration.stop()

        assertEquals(HostRegistration.State.Stopped, harness.states.all.last())
        val count = harness.states.all.size
        Thread.sleep(120)
        assertEquals("停止后不许再发状态", count, harness.states.all.size)
        assertFalse(harness.states.all.last() is HostRegistration.State.Online)
    }
}
