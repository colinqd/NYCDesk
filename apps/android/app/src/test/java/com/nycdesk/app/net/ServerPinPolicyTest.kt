package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 服务器 pin 的三条来源（NYCD-186 修复批次）：**用户不该手打 64 位十六进制，但 pin 必须存在**。
 *
 * 对应任务书的五条判据：① 地址命中内置配置 → 自动带 pin；② 不命中 → 首次连接确认；
 * ③ 取消确认 → 抛出去、不落盘（`firstUse` 里唯一一处）；④ 编辑地址未变 → pin 保留；⑤ 指纹变了 → 拒绝且文案说「身份变了」。
 */
class ServerPinPolicyTest {

    private val config = "a1".repeat(32)
    private val saved = "b2".repeat(32)
    private val other = "c3".repeat(32)

    @Test
    fun configAddressGetsItsPinWithoutAsking() {
        val decision = ServerPinPolicy.decide(savedPin = null, configPin = config)
        assertEquals(config, decision.pin)
        assertEquals(ServerPinPolicy.Source.CONFIG, decision.source)
        assertFalse("内置配置给的身份不需要确认", decision.needsConfirmation)
        assertTrue(decision.identityKnown)
    }

    @Test
    fun savedPinWinsOverConfig() {
        val decision = ServerPinPolicy.decide(savedPin = saved, configPin = config)
        assertEquals(saved, decision.pin)
        assertEquals(ServerPinPolicy.Source.SAVED, decision.source)
        assertFalse(decision.needsConfirmation)
    }

    @Test
    fun unknownAddressNeedsFirstUseConfirmationAndHasNoIdentityYet() {
        val decision = ServerPinPolicy.decide(savedPin = null, configPin = null)
        assertNull(decision.pin)
        assertEquals(ServerPinPolicy.Source.FIRST_USE, decision.source)
        assertTrue(decision.needsConfirmation)
        assertFalse("没确认就没身份：绝不静默信任", decision.identityKnown)
        assertTrue(ServerPinPolicy.UNCONFIRMED_TEXT.contains("未确认身份"))
    }

    @Test
    fun editingWithoutChangingTheAddressKeepsThePin() {
        assertEquals(
            "改名称不该丢身份",
            saved,
            ServerPinPolicy.pinOnSave(
                existingAddr = "10.0.0.1:8443",
                existingPin = saved,
                typedAddr = "10.0.0.1:8443",
                advancedOpen = false,
                advancedPin = null,
                configPin = config,
            ),
        )
    }

    @Test
    fun changingTheAddressTakesTheNewAddressesConfigPinNotTheOldOne() {
        assertEquals(
            "换地址必须重新取身份（NYCD-143 的坑）",
            config,
            ServerPinPolicy.pinOnSave(
                existingAddr = "10.0.0.1:8443",
                existingPin = saved,
                typedAddr = "10.9.9.9:8443",
                advancedOpen = false,
                advancedPin = null,
                configPin = config,
            ),
        )
        assertNull(
            "新地址没有内置配置 → 未确认，等首次确认",
            ServerPinPolicy.pinOnSave("10.0.0.1:8443", saved, "10.9.9.9:8443", false, null, null),
        )
    }

    @Test
    fun advancedFieldIsTheOnlyWayToTypeAPin() {
        assertEquals(
            "高级展开时用用户手填的值",
            other,
            ServerPinPolicy.pinOnSave("10.0.0.1:8443", saved, "10.0.0.1:8443", true, other, null),
        )
        assertNull(
            "高级展开但留空 = 清掉身份（不是「没说」）",
            ServerPinPolicy.pinOnSave("10.0.0.1:8443", saved, "10.0.0.1:8443", true, "", null),
        )
    }

    @Test
    fun firstUseMessageSaysWhatWillHappenAndShowsTheFingerprint() {
        val message = ServerPinPolicy.firstUseMessage("10.0.0.1:8443", config)
        assertTrue("要写明是第一次连接这台：$message", message.contains("第一次连接 10.0.0.1:8443"))
        assertTrue("要写明之后会固定这个身份：$message", message.contains("固定这个身份"))
        assertTrue("换证书要重新确认：$message", message.contains("重新确认"))
        assertTrue("指纹要分组显示（同直连那套）：$message", message.contains(DirectPin.fingerprint(config)))
        assertTrue("要问一句能不能加：$message", message.contains("确认"))
    }

    @Test
    fun decliningFirstUseAbortsTheHandshakeWithoutPersistingAnything() {
        var persisted = false
        val thrown = assertThrows(FirstUseDeclinedException::class.java) {
            ServerPinPolicy.firstUse(confirmed = false, remember = { persisted = true })
        }
        assertEquals("TLS_FIRST_USE_DECLINED", thrown.message)
        assertFalse("取消 = 不落盘：身份一个字节都不写", persisted)
    }

    @Test
    fun confirmingFirstUsePersistsTheIdentityBeforeTheHandshakeContinues() {
        val order = mutableListOf<String>()
        ServerPinPolicy.firstUse(confirmed = true, remember = { order += "remember" })
        order += "handshake"
        assertEquals("先落盘再放行，否则下次又弹一遍", listOf("remember", "handshake"), order)
    }

    @Test
    fun declinedTextIsNotAConnectionFailure() {
        assertTrue(ServerPinPolicy.DECLINED_MESSAGE.contains("没有确认"))
        assertTrue("不能写成「连接失败」", !ServerPinPolicy.DECLINED_MESSAGE.contains("连接失败"))
        assertTrue(ServerPinPolicy.DECLINED_MESSAGE.contains("未确认身份"))
    }

    @Test
    fun confirmedPinIsRememberedEvenWhenTheAddressWasNotSavedYet() {
        var book = ServerBook.Book(emptyList(), null)
        val server = ConnectCode.Server("10.0.0.7", 8443)
        book = ServerBook.withConfirmedPin(book, server, config, now = 1000L)
        assertEquals("表里没有就先加一条", 1, book.servers.size)
        assertEquals(config, book.selectedServer()!!.pin)
        assertEquals(server.addr, book.selected)

        // 已有条目：只写 pin，不动名称/位置。
        val named = ServerBook.upsert(book, ServerBook.Entry(server.host, server.port, name = "生产"), now = 2000L)
        val after = ServerBook.withConfirmedPin(named, server, other)
        assertEquals(other, after.selectedServer()!!.pin)
        assertEquals("生产", after.selectedServer()!!.name)

        // 确认之后下拉里那一条变成「已固定」，可选。
        val option = ServerListModel.dropdown(after, null, { addr -> after.entry(addr)?.pin }).options.single()
        assertTrue("确认之后就是可信身份", option.confirmed)
        assertFalse(option.label.contains(ServerListModel.PIN_MISSING_TEXT))
    }

    @Test
    fun changedFingerprintIsRejectedWithTheIdentityChangedWording() {
        // ⑤：服务端出示的指纹与记录不同 → TofuStore 判 CHANGED，TLS 层抛的异常文案说「身份变了」。
        val decision = TofuStore.decide(saved, other)
        assertEquals(TofuStore.Verdict.CHANGED, decision.verdict)
        val error = TlsIdentityChangedException("10.0.0.1:8443", saved, other)
        assertTrue("异常文案要说「身份变了」：${error.message}", error.message!!.contains("身份变了"))
        assertTrue(error.message!!.contains(TofuStore.prefix(saved)))
        assertTrue(error.message!!.contains(TofuStore.prefix(other)))
    }
}
