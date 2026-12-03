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
 */
class ServerIdentityTest {

    private val pin = "c".repeat(64)
    private val manifestPin = "d".repeat(64)

    @Test
    fun emptyPinWithoutManifest_isTofu() {
        val decision = ServerIdentity.decide(
            targetAddr = "127.0.0.1:9443",
            typedPin = null,
            trustedAddr = null,
            trustedPins = emptyList(),
            knownTofuPin = null,
        )
        assertTrue("留空且没有可信身份 → 首次信任，不是拒绝：$decision", decision is ServerIdentity.Decision.Tofu)
        assertNull((decision as ServerIdentity.Decision.Tofu).knownPin)
    }

    @Test
    fun emptyPinWithRecordedIdentity_carriesTheRecord() {
        val decision = ServerIdentity.decide(
            targetAddr = "127.0.0.1:9443",
            typedPin = "  ",
            trustedAddr = null,
            trustedPins = emptyList(),
            knownTofuPin = pin,
        ) as ServerIdentity.Decision.Tofu
        assertEquals("记住的身份要带进握手里，对不上才能弹提示", pin, decision.knownPin)
    }

    @Test
    fun explicitPinIsStrict() {
        val decision = ServerIdentity.decide(
            targetAddr = "127.0.0.1:9443",
            typedPin = pin.uppercase(),
            trustedAddr = null,
            trustedPins = emptyList(),
            knownTofuPin = "e".repeat(64),
        ) as ServerIdentity.Decision.Pinned
        assertEquals(ServerIdentity.Source.TYPED, decision.source)
        assertEquals("手填优先于 TOFU 记录", listOf(pin), decision.pins)
    }

    @Test
    fun explicitPinOverridesManifest() {
        val decision = ServerIdentity.decide(
            targetAddr = "100.27.204.28:8443",
            typedPin = pin,
            trustedAddr = "100.27.204.28:8443",
            trustedPins = listOf(manifestPin),
            knownTofuPin = null,
        ) as ServerIdentity.Decision.Pinned
        assertEquals(ServerIdentity.Source.TYPED, decision.source)
        assertEquals(listOf(pin), decision.pins)
    }

    @Test
    fun manifestPinsApplyToTheServerTheyDescribe() {
        val decision = ServerIdentity.decide(
            targetAddr = "100.27.204.28:8443",
            typedPin = null,
            trustedAddr = "100.27.204.28:8443",
            trustedPins = listOf(manifestPin),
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
            targetAddr = "127.0.0.1:9443",
            typedPin = null,
            trustedAddr = "100.27.204.28:8443",
            trustedPins = listOf(manifestPin),
            knownTofuPin = null,
        )
        assertTrue("别的服务器的 manifest pin 不许套用：$decision", decision is ServerIdentity.Decision.Tofu)
    }

    @Test
    fun malformedTypedPinFailsFast() {
        try {
            ServerIdentity.decide(
                targetAddr = "127.0.0.1:9443",
                typedPin = "not-a-pin",
                trustedAddr = null,
                trustedPins = emptyList(),
                knownTofuPin = null,
            )
            throw AssertionError("手填的 pin 不是 64 位 hex 时必须报错，而不是悄悄回落到 TOFU")
        } catch (e: IllegalArgumentException) {
            assertTrue("错误文案要点名格式：${e.message}", e.message!!.contains("64 位 hex"))
        }
    }
}
