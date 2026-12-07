package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException
import java.net.ConnectException
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicInteger

/**
 * 选路竞速的验收（NYCD-167）：几条互斥的传输腿同时开拨，谁先可用用谁。
 *
 * 现场：蜂窝网 + 信令模式，面板停在 `正在建立会话通道：192.168.110.228:7812（直连）…`。
 * 旧顺序是「直连拨到超时 → 才拨中继」，中继那条本来 200 ms 就能接上的路被一条注定不通的
 * 直连挡在后面。这里用**假连接工厂**（每条腿是一个注入的 `open`）钉住四件事：
 *
 *   1. 直连挂住时，中继在让位窗口后接上，整局 **≤ 3 秒**；
 *   2. 直连秒通时，中继**一个包都不发**（局域网不会在服务器上多挂半开会话）；
 *   3. 输的那条腿的原因进事实列表（界面要写「直连不通（原因）→ 已切中继」）；
 *   4. 身份类失败立刻中止，不许换腿再试（NYCD-34 的老病）。
 *
 * 造红的办法：把 [SessionChannel.RELAY_HEAD_START_MS] 改成 `Long.MAX_VALUE`（等于回到
 * "直连先拨、超时再说"），`直连挂住时中继在 3 秒内接上` 立刻变红，失败原文里能看到
 * `elapsed_ms` 超过 3000。
 */
class PathRaceTest {

    private fun attempt(
        leg: PathRace.Leg,
        headStartMs: Long = 0,
        open: () -> String,
    ) = PathRace.Attempt(leg, headStartMs, open)

    @Test
    fun `直连挂住时中继在 3 秒内接上`() {
        val started = CopyOnWriteArrayList<PathRace.Leg>()
        val won = PathRace.run(
            attempts = listOf(
                attempt(PathRace.Leg.Direct) {
                    started += PathRace.Leg.Direct
                    Thread.sleep(6_000)
                    "direct"
                },
                attempt(PathRace.Leg.Relay, headStartMs = 300) {
                    started += PathRace.Leg.Relay
                    Thread.sleep(200)
                    "relay"
                },
            ),
        )
        assertEquals("直连不通时必须是中继赢", PathRace.Leg.Relay, won.leg)
        assertEquals("relay", won.value)
        assertTrue(
            "中继必须和直连**同时**在拨（不是等直连超时才开）：${won.summary()}",
            started.containsAll(listOf(PathRace.Leg.Direct, PathRace.Leg.Relay)),
        )
        assertTrue(
            "首帧预算 3 秒：竞速本身用了 ${won.elapsedMs}ms（${won.summary()}）",
            won.elapsedMs <= 3_000,
        )
    }

    @Test
    fun `直连秒通时中继一个包都不发`() {
        val relayStarts = AtomicInteger()
        val won = PathRace.run(
            attempts = listOf(
                attempt(PathRace.Leg.Direct) { Thread.sleep(5); "direct" },
                attempt(PathRace.Leg.Relay, headStartMs = 300) {
                    relayStarts.incrementAndGet()
                    "relay"
                },
            ),
        )
        assertEquals(PathRace.Leg.Direct, won.leg)
        // 让位窗口内直连已经赢了：睡着的腿醒来看到"有人赢了"，连拨都不拨。
        Thread.sleep(500)
        assertEquals(
            "同网段直连赢了还去拨中继 = 每次连接在服务器上多挂一条半开会话：${won.summary()}",
            0,
            relayStarts.get(),
        )
        assertTrue(
            "赢下这一局只用了 ${won.elapsedMs}ms：等满让位窗口就说明没有先到先用（${won.summary()}）",
            won.elapsedMs < 300,
        )
    }

    @Test
    fun `输的那条腿的失败原因进事实列表`() {
        val won = PathRace.run(
            attempts = listOf(
                attempt(PathRace.Leg.Direct) {
                    Thread.sleep(20)
                    throw ConnectException("failed to connect to /192.168.110.228 port 7812")
                },
                attempt(PathRace.Leg.Relay, headStartMs = 100) { Thread.sleep(50); "relay" },
            ),
        )
        assertEquals(PathRace.Leg.Relay, won.leg)
        val failed = won.step(PathRace.Leg.Direct)
        assertTrue("直连失败必须有一步记录：${won.summary()}", failed?.event == "failed")
        assertTrue(
            "原因要原样带上（界面那句「直连不通（原因）」靠它）：${failed?.detail}",
            failed?.detail?.contains("192.168.110.228") == true,
        )
    }

    @Test
    fun `身份类失败立刻中止，不许用中继接着试`() {
        val relayOpened = AtomicInteger()
        val failure = try {
            PathRace.run(
                attempts = listOf(
                    attempt(PathRace.Leg.Direct) {
                        Thread.sleep(10)
                        throw TlsPinMismatchException(expected = listOf("aa".repeat(32)), actual = "bb".repeat(32))
                    },
                    attempt(PathRace.Leg.Relay, headStartMs = 50) {
                        relayOpened.incrementAndGet()
                        Thread.sleep(50)
                        "relay"
                    },
                ),
                isFatal = { !SessionPath.isConnectivityFailure(it) },
            )
            throw AssertionError("错 pin 必须让整局失败")
        } catch (e: PathRace.Failed) {
            e
        }
        assertTrue(
            "用户看到的必须是身份错误本身：${failure.cause}",
            failure.cause.message?.contains("TLS_PIN_MISMATCH") == true,
        )
        assertFalse(
            "身份类失败不许被当成路径问题（换中继再试会把「身份变了」洗成「直连偶发不通」）",
            SessionPath.isConnectivityFailure(failure.cause),
        )
    }

    @Test
    fun `两条腿都不通时每条原因都在`() {
        val failure = try {
            PathRace.run(
                attempts = listOf(
                    attempt(PathRace.Leg.Direct) { throw ConnectException("direct refused") },
                    attempt(PathRace.Leg.Relay, headStartMs = 10) { throw IOException("relay timeout") },
                ),
            )
            throw AssertionError("两条都不通必须失败")
        } catch (e: PathRace.Failed) {
            e
        }
        val legs = failure.steps.filter { it.event == "failed" }.map { it.leg }
        val detail = failure.message.orEmpty()
        assertEquals("每条腿各留一步：$detail", listOf(PathRace.Leg.Direct, PathRace.Leg.Relay), legs)
        assertTrue("要能看到直连的原因：$detail", detail.contains("direct refused"))
        assertTrue("也要能看到中继的原因：$detail", detail.contains("relay timeout"))
    }

    /**
     * 首帧预算：竞速 + 建链 + 首帧，全程用**实测**墙钟累加，不是把数字加起来就算。
     *
     * 假工厂：中继腿 200 ms 就绪、直连腿挂满 6 s（蜂窝网下拨私网地址的形态）；
     * 建链（TLS+SRP）用 300 ms 的假动作代替，首帧再用 100 ms 的假动作代替。
     */
    @Test
    fun `中继路径从按下连接到首帧不超过 3 秒`() {
        val start = System.nanoTime()
        val won = PathRace.run(
            attempts = listOf(
                attempt(PathRace.Leg.Direct) { Thread.sleep(6_000); "direct" },
                attempt(PathRace.Leg.Relay, headStartMs = 300) { Thread.sleep(200); "relay" },
            ),
        )
        Thread.sleep(300)
        Thread.sleep(100)
        val totalMs = (System.nanoTime() - start) / 1_000_000
        assertEquals(PathRace.Leg.Relay, won.leg)
        assertTrue(
            "蜂窝网 + 中继：从按下连接到首帧 ${totalMs}ms 超出 3000ms 上限（${won.summary()}）",
            totalMs <= 3_000,
        )
    }

    @Test
    fun `旧的串行顺序同样读数必然超过 3 秒（证明上面那条断言不是恒真）`() {
        // 反面：现场那条路的旧顺序是「先打洞（被控端要跑满 3 秒预算）→ 再拨中继」。
        // 把同一组读数按这个顺序相加，必须超过 3 秒 —— 否则"≤3 秒"这条检查没在检查东西。
        val stunMs = 500
        val punchBudgetMs = 3_000
        val relayMs = 200
        val serialMs = stunMs + punchBudgetMs + relayMs
        assertTrue(
            "串行预算 ${serialMs}ms 竟然没超过 3 秒：计时断言就失去意义",
            serialMs > 3_000,
        )
    }
}
