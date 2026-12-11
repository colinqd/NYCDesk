package com.nycdesk.app.net

import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import java.net.ConnectException
import java.net.SocketTimeoutException

/**
 * 「本端超时」这条事实必须活过改拨（COL-259，PR review 第 1 条）。
 *
 * 现场链条：打洞交接用光 5 秒活性预算 → `Expired` 被转成 `punchFailure` 字符串 → 改拨的普通直连
 * 也失败了 → 界面拿到的是一个普通 socket 异常，「这次是本端超时」这件事**只剩字符串**，
 * 于是专用文案永远不触发，用户看到的还是兜底句。
 *
 * 这里钉三件事：
 *   * 最终失败必须带着 `Expired` 的类型 + stage + 实际预算（cause 链上找得到）；
 *   * 界面那一句必须是 `channelDeadlineHint`（含 stage 与地址），不是兜底句，也不含 pin；
 *   * 身份类失败**不许**被改写成超时（NYCD-34 的老病：安全错误被换路洗掉）。
 *
 * 怎么让它红过：把 `deadlineOrFinal` 的包装去掉（直接 `return e`），第一条与第二条同时红。
 */
class ChannelDeadlineFailureTest {

    private val expired = LegDeadline.Expired(5_000, LegDeadline.STAGE_PUNCH_HANDOFF)
    private val addr = "192.168.110.228:7812"

    @Test
    fun `交接超时之后直连也失败：最终错误仍说出打洞交接超时`() {
        val finalFailure = SocketTimeoutException("connect timed out")
        val thrown = SessionChannel.deadlineOrFinal(finalFailure, expired)

        assertTrue("必须是带结构化信息的包装：${thrown.javaClass.simpleName}", thrown is ChannelDeadlineFailure)
        val carried = thrown.findCause<LegDeadline.Expired>()
        assertTrue("Expired 必须仍在 cause 链上（界面靠它拿 stage 与预算）", carried === expired)
        assertSame("原失败不能丢：排查时要看得到它", finalFailure, thrown.suppressed.single())

        val deadlineText = ConnectProgress.channelDeadlineText(thrown, addr, direct = true, wasBackgrounded = true)
        assertNotNull("必须命中专用那一支，不许回落到 failureHint / 兜底句", deadlineText)
        val line = deadlineText.orEmpty()
        assertTrue("必须是专用那一支：$line", line.contains("建立会话通道超时"))
        assertTrue("要说清是打洞交接：$line", line.contains("打洞交接"))
        assertTrue("要说清预算与实际地址：$line", line.contains("5000ms") && line.contains(addr))
        assertTrue("切过后台时要点名可能被挂起：$line", line.contains("挂起"))
        assertFalse("与 pin 无关：$line", line.contains("pin"))
        assertFalse("不许退到兜底句：$line", line == "连接失败：${thrown.message}")
    }

    @Test
    fun `身份类失败不许被改写成超时`() {
        val pin = TlsPinMismatchException(expected = listOf("aa".repeat(32)), actual = "bb".repeat(32))

        val thrown = SessionChannel.deadlineOrFinal(pin, expired)

        assertSame("换条路它还会一样失败：安全错误必须原样交给上层", pin, thrown)
        assertNull("不许给身份失败挂上超时的结构化信息", thrown.findCause<LegDeadline.Expired>())
        assertNull(
            "错 pin 不许被说成超时",
            ConnectProgress.channelDeadlineText(thrown, addr, direct = true, wasBackgrounded = true),
        )
    }

    @Test
    fun `没有超时过就原样抛出，普通失败的口径不变`() {
        val refused = ConnectException("Connection refused")
        assertSame(refused, SessionChannel.deadlineOrFinal(refused, null))

        assertNull(
            "没有超时就交给 failureHint",
            ConnectProgress.channelDeadlineText(refused, addr, direct = true, wasBackgrounded = false),
        )
        val line = ConnectProgress.failureHint(ConnectStage.CHANNEL, "Connection refused", addr, direct = true)
        assertTrue("普通失败仍然按阶段说被拒：$line", line.orEmpty().contains("没有在监听"))
    }
}
