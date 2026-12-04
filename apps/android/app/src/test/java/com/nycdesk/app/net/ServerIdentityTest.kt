package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「空 pin 与显式 pin 两条分支」（方案 §P0：留空 = TOFU，填了 = 严格校验）。
 *
 * 最贵的一条断言是 [manifestPinsDoNotApplyToOtherServers]：旧实现拿运维为**生产端点**签的
 * pin 去校验任何地址，于是自建服务器 100% 报 `TLS_PIN_MISMATCH`——用户看到的却是
 * 「你配置的 pin 不对」，而他根本没有配过。这条用例钉住的就是那个根因。
 *
 * NYCD-143 之后同一件事还有第二个入口：pin 框里的值也**带着归属地址**（[ServerIdentity.typedValue]），
 * 预填进来的值不是用户填的。
 */
class ServerIdentityTest {

    private val pin = "c".repeat(64)
    private val manifestPin = "d".repeat(64)
    private val addr = "127.0.0.1:9443"
    private val production = "100.27.204.28:8443"

    private fun manifestIdentity(addr: String = production, pins: List<String> = listOf(manifestPin)) =
        ServerIdentity.Identity(addr, pins, "签名 manifest")

    @Test
    fun emptyPinWithoutManifest_isTofu() {
        val decision = ServerIdentity.decide(
            targetAddr = addr,
            typedPin = null,
            trusted = emptyList(),
            knownTofuPin = null,
        )
        assertTrue("留空且没有可信身份 → 首次信任，不是拒绝：$decision", decision is ServerIdentity.Decision.Tofu)
        assertNull((decision as ServerIdentity.Decision.Tofu).knownPin)
        assertEquals(ServerIdentity.Source.FIRST_USE, decision.source)
    }

    @Test
    fun emptyPinWithRecordedIdentity_carriesTheRecord() {
        val decision = ServerIdentity.decide(
            targetAddr = addr,
            typedPin = "  ",
            trusted = emptyList(),
            knownTofuPin = pin,
        ) as ServerIdentity.Decision.Tofu
        assertEquals("记住的身份要带进握手里，对不上才能弹提示", pin, decision.knownPin)
        assertEquals(ServerIdentity.Source.TOFU, decision.source)
    }

    @Test
    fun explicitPinIsStrict() {
        val decision = ServerIdentity.decide(
            targetAddr = addr,
            typedPin = pin.uppercase(),
            trusted = emptyList(),
            knownTofuPin = "e".repeat(64),
        ) as ServerIdentity.Decision.Pinned
        assertEquals(ServerIdentity.Source.TYPED, decision.source)
        assertEquals("手填优先于 TOFU 记录", listOf(pin), decision.pins)
    }

    @Test
    fun explicitPinOverridesManifest() {
        val decision = ServerIdentity.decide(
            targetAddr = production,
            typedPin = pin,
            trusted = listOf(manifestIdentity()),
            knownTofuPin = null,
        ) as ServerIdentity.Decision.Pinned
        assertEquals(ServerIdentity.Source.TYPED, decision.source)
        assertEquals(listOf(pin), decision.pins)
    }

    @Test
    fun manifestPinsApplyToTheServerTheyDescribe() {
        val decision = ServerIdentity.decide(
            targetAddr = production,
            typedPin = null,
            trusted = listOf(manifestIdentity()),
            knownTofuPin = null,
        ) as ServerIdentity.Decision.Pinned
        assertEquals(ServerIdentity.Source.MANIFEST, decision.source)
        assertEquals(listOf(manifestPin), decision.pins)
    }

    @Test
    fun manifestPinsDoNotApplyToOtherServers() {
        // 自建/客户的服务器：manifest 描述的是别的一台，它的 pin 与这台无关。
        // 拿它去比只会得到一句「你配置的 pin 不对」——而用户什么都没配。
        val decision = ServerIdentity.decide(
            targetAddr = addr,
            typedPin = null,
            trusted = listOf(manifestIdentity()),
            knownTofuPin = null,
        )
        assertTrue("别的服务器的 manifest pin 不许套用：$decision", decision is ServerIdentity.Decision.Tofu)
    }

    @Test
    fun addressIncludesThePort() {
        // 同一台机器的另一个端口是**另一个**服务（同一份 manifest 里两台机器各自一条 pin）。
        val decision = ServerIdentity.decide(
            targetAddr = "100.27.204.28:9443",
            typedPin = null,
            trusted = listOf(manifestIdentity(addr = production)),
            knownTofuPin = null,
        )
        assertTrue("端口不同就是不同地址：$decision", decision is ServerIdentity.Decision.Tofu)
    }

    @Test
    fun theMatchingEntryWinsEvenIfItIsNotTheFirstOne() {
        // 多端点 manifest：选中的必须是**这个地址**那条，而不是文档里的第一条。
        val decision = ServerIdentity.decide(
            targetAddr = addr,
            typedPin = null,
            trusted = listOf(manifestIdentity(), manifestIdentity(addr = addr, pins = listOf(pin))),
            knownTofuPin = null,
        ) as ServerIdentity.Decision.Pinned
        assertEquals(listOf(pin), decision.pins)
    }

    @Test
    fun entryWithoutPinsIsNotAnIdentity() {
        // 内置默认层的形态：只有地址、没有身份 → 这条不构成 pin 固定，走 TOFU。
        val decision = ServerIdentity.decide(
            targetAddr = production,
            typedPin = null,
            trusted = listOf(manifestIdentity(pins = emptyList())),
            knownTofuPin = "e".repeat(64),
        )
        assertTrue("空 pins 的条目不能把连接变成严格校验：$decision", decision is ServerIdentity.Decision.Tofu)
    }

    // ---------------------------------------------------------------- pin 框里的值的归属

    @Test
    fun typedValueWithoutOwnerIsForThisAddress() {
        assertEquals("用户手敲的值没有归属：他就是为眼前这个地址敲的", pin, ServerIdentity.typedValue(pin, null, addr))
    }

    @Test
    fun typedValueBoundToThisAddressIsUsed() {
        assertEquals(pin, ServerIdentity.typedValue(" $pin ", addr, addr))
    }

    @Test
    fun typedValueBoundToAnotherAddressIsIgnored() {
        assertNull(
            "预填进来的值属于另一台：不许当成用户为这台填的 pin",
            ServerIdentity.typedValue(pin, production, addr),
        )
    }

    @Test
    fun emptyTypedValueIsNothing() {
        assertNull(ServerIdentity.typedValue("   ", addr, addr))
        assertNull(ServerIdentity.typedValue(null, null, addr))
    }

    // ---------------------------------------------------------------- 日志

    @Test
    fun describeNamesTheAddressItsSourceAndAnEightDigitPrefix() {
        val pinned = ServerIdentity.decide(addr, null, listOf(manifestIdentity(addr = addr)), null)
        val line = ServerIdentity.describe(addr, pinned)
        assertTrue("地址要在：$line", line.contains("addr=$addr"))
        assertTrue("来源要在：$line", line.contains("签名 manifest"))
        assertTrue("指纹前缀要在（8 位）：$line", line.contains(TofuStore.prefix(manifestPin)))
        assertTrue("完整指纹不进这一行：$line", !line.contains(manifestPin))

        val firstUse = ServerIdentity.describe(addr, ServerIdentity.decide(addr, null, emptyList(), null))
        assertTrue("首次信任也要能看出来：$firstUse", firstUse.contains("首次信任（TOFU）"))
    }

    @Test
    fun malformedTypedPinFailsFast() {
        try {
            ServerIdentity.decide(
                targetAddr = addr,
                typedPin = "not-a-pin",
                trusted = emptyList(),
                knownTofuPin = null,
            )
            throw AssertionError("手填的 pin 不是 64 位 hex 时必须报错，而不是悄悄回落到 TOFU")
        } catch (e: IllegalArgumentException) {
            assertTrue("错误文案要点名格式：${e.message}", e.message!!.contains("64 位 hex"))
        }
    }
}
