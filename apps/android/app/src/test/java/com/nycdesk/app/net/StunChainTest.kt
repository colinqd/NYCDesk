package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * STUN 候选链（Captain 裁决：不许只靠配置文件、不许静默换）。
 *
 * 现场：用户拿不到 `endpoint.json`（手机私有目录、没 root），所以"配置文件里能改"对他等于不存在。
 * 链让他第一次装上去就有机会看到 `path=udp_punched`：显式配置 → 信令主机 → 已知可用，
 * 每项 500ms，**失败换下一个但必须留痕**。
 */
class StunChainTest {

    private companion object {
        const val SIGNALING = "119.166.153.113"
        val KNOWN_GOOD = PunchAddress("100.27.204.28", 3478)
        val SIGNALING_STUN = PunchAddress(SIGNALING, 3478)
    }

    /**
     * 顺序：显式配置 → 信令主机:3478 → 已知可用；同一目标只出现一次。
     *
     * 怎么让它红过：把 `candidates` 里的去重 `putIfAbsent` 删掉，第二条断言（size）红；
     * 把配置项挪到信令主机之后，第一条断言红。
     */
    @Test
    fun configuredWinsAndListIsDeduped() {
        val configured = PunchAddress("203.0.113.9", 3478)
        assertEquals(
            listOf(configured, SIGNALING_STUN, KNOWN_GOOD),
            StunTargets.candidates(configured, SIGNALING),
        )
        // 配置的就是信令主机时不许出现两次。
        assertEquals(
            listOf(SIGNALING_STUN, KNOWN_GOOD),
            StunTargets.candidates(SIGNALING_STUN, SIGNALING),
        )
        // 没有配置时：信令主机 → 已知可用。
        assertEquals(listOf(SIGNALING_STUN, KNOWN_GOOD), StunTargets.candidates(null, SIGNALING))
    }

    /**
     * 第一个目标超时 → 换第二个成功，**行里必须有 from 与 reason**（不许静默换）。
     *
     * 怎么让它红过：把 [StunProbe.Chain.describe] 的 `skipped.isEmpty()` 分支去掉（永远走 fallback 形状），
     * 或者把 `skipped +=` 那一行删掉 → 行里没有 `fallback#2 from=… reason=…`，本用例红。
     */
    @Test
    fun signalingHostUnreachableFallsBackAndSaysWhy() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        io.onSend = { sent ->
            val bytes = sent.bytes
            // 只有"已知可用"那台回包：信令主机与配置项一律沉默。
            if (bytes.size == Stun.HEADER_BYTES && bytes[1] == 0x01.toByte() &&
                sent.host == KNOWN_GOOD.host && sent.port == KNOWN_GOOD.port
            ) {
                val txid = bytes.copyOfRange(8, 20)
                io.replyAfter(10, stunSuccess(txid, "198.51.100.5", 62000, other = "203.0.113.200:3479"))
            } else if (bytes.size == Stun.HEADER_BYTES && bytes[1] == 0x01.toByte() &&
                sent.host == "203.0.113.200" && sent.port == 3479
            ) {
                // 第二目标（同一个 STUN 的换端口腿）也要回，否则映射行为是 Unknown（不影响本用例）。
                io.replyAfter(10, stunSuccess(bytes.copyOfRange(8, 20), "198.51.100.5", 62000))
            }
        }
        val chain = StunProbe.probeChain(
            io = io,
            targets = StunTargets.candidates(null, SIGNALING),
            timeoutMs = 100,
            nowMs = { clock.now },
            txid = { txidBytes() },
        )
        assertTrue(chain.result.detail, chain.ok)
        assertEquals(KNOWN_GOOD, chain.target)
        val line = chain.describe(SIGNALING)
        // 链是「信令主机 → 已知可用」两项，所以已知可用是 #2。
        assertEquals("stun=100.27.204.28:3478(fallback#2 from=$SIGNALING:3478 reason=unreachable)", line)
        assertTrue("只探这三项：${chain.tried}", chain.tried.size == 2)
    }

    /**
     * 三个都不通：`reason` 必须是**最后一个的 detail**，而不是笼统的 `stun_unreachable`。
     *
     * 怎么让它红过：把 `probeChain` 末尾的 `detail` 换成固定串"STUN 不通"，本用例的
     * `detail` 断言红（用户看到的那句话就丢了"最后一个是哪个地址、为什么"）。
     */
    @Test
    fun allUnreachableReportsTheLastDetail() {
        val clock = FakeClock()
        val io = ScriptedIo(clock) // 谁都不回
        val targets = StunTargets.candidates(null, SIGNALING)
        val chain = StunProbe.probeChain(
            io = io, targets = targets, timeoutMs = 100, nowMs = { clock.now }, txid = { txidBytes() },
        )
        assertTrue(!chain.ok)
        assertEquals(targets, chain.tried)
        assertEquals(targets.size, chain.skipped.size)
        // 每个尝试过的目标都留了原因。
        assertTrue(chain.skipped.all { it.reason == "unreachable" })
        val line = chain.describe(SIGNALING)
        // 行里必须带**最后一项的原始 detail**（第几次、每次多久），不是笼统的"都不通"。
        assertTrue(line, line.contains("stun=none tried=${targets.joinToString(",") { it.text() }}"))
        assertTrue(line, line.contains("detail=\"STUN 无回包（${targets.last().text()}，第 2/2 次"))
        assertEquals(targets.last().text(), chain.tried.last().text())
    }

    /**
     * 同一个目标不重复探测：链里出现重复项（配置等于信令主机）时，`io.sent` 里对它只有一轮请求。
     *
     * 怎么让它红过：把 `probeChain` 里的 `if (tried.any { ... }) continue` 删掉 —— 但
     * `candidates` 已经去重，所以这条真正防的是"调用方给了一条含重复的链"：
     * 直接把重复链喂给 [StunProbe.probeChain]（本用例就这么做），删掉那行后请求数翻倍。
     */
    @Test
    fun duplicateTargetInChainIsProbedOnce() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val duplicated = listOf(SIGNALING_STUN, SIGNALING_STUN)
        val chain = StunProbe.probeChain(
            io = io, targets = duplicated, timeoutMs = 50, nowMs = { clock.now }, txid = { txidBytes() },
        )
        assertTrue(!chain.ok)
        // 每项 2 次重传，一轮共 2 条请求；重复项被跳过 → 总共还是 2 条。
        assertEquals(2, io.sent.size)
        assertEquals(1, chain.tried.size)
    }

    /**
     * 第一条就成：行里是 `(config)` 或 `(default)`，不带 fallback 形状。
     *
     * 怎么让它红过：把 `describe` 的 `skipped.isEmpty()` 分支删掉，本用例断言红。
     */
    @Test
    fun firstCandidateSucceedsWithoutFallbackNote() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        answerStun(io)
        val chain = StunProbe.probeChain(
            io = io, targets = listOf(SIGNALING_STUN), timeoutMs = 100,
            nowMs = { clock.now }, txid = { txidBytes() },
        )
        assertTrue(chain.result.detail, chain.ok)
        assertEquals("stun=$SIGNALING:3478(default)", chain.describe(SIGNALING))

        val other = ScriptedIo(clock)
        answerStun(other)
        val configured = StunProbe.probeChain(
            io = other, targets = listOf(PunchAddress("203.0.113.9", 3478)), timeoutMs = 100,
            nowMs = { clock.now }, txid = { txidBytes() },
        )
        assertTrue(configured.result.detail, configured.ok)
        assertEquals("stun=203.0.113.9:3478(config)", configured.describe(SIGNALING))
    }

    /** 让某个假传输扮演 STUN 服务器（两个目标都回，映射行为无所谓）。 */
    private fun answerStun(io: ScriptedIo) {
        io.onSend = { sent ->
            val bytes = sent.bytes
            if (bytes.size == Stun.HEADER_BYTES && bytes[1] == 0x01.toByte()) {
                val txid = bytes.copyOfRange(8, 20)
                if (sent.port == 3478) {
                    io.replyAfter(10, stunSuccess(txid, "198.51.100.5", 62000, other = "203.0.113.200:3479"))
                } else {
                    io.replyAfter(10, stunSuccess(txid, "198.51.100.5", 62000))
                }
            }
        }
    }
}
