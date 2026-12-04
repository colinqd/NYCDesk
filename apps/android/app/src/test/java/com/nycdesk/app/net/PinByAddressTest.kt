package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.File

/**
 * NYCD-143 现场复现：**pin 必须按地址选取**。
 *
 * 现场（2026-12-04，Android 真机）：`filesDir/endpoint.json` 只描述一台局域网机器
 * `192.168.110.228:39000` 与它的 pin `c4086715…`；用户把地址改成 `signal.aisvr.asia:8443`；
 * 本机 TOFU 记录里**本来就有**该地址的身份 `b4dda2d5…`（服务端实际出示的签发 CA）。
 * 结果握手拿 `c4086715…` 去比 `b4dda2d5…`，报 `TLS_PIN_MISMATCH` + 一句「地址与身份来自不同来源」，
 * 而用户从来没填过任何 pin。服务端日志佐证：TLS 会话建起来了，之后没有 `lookup` 请求。
 *
 * 本文件钉住取值链的三段，任何一段把地址维度丢掉都会红：
 *   1. 解析层（[EndpointConfig.resolve]）：改了地址，配置层的身份**不跟过来**，并说清它属于谁；
 *   2. 信任层（[ManifestTrust.Resolved.pinsFor]）：只按地址取，别的端点问不到任何 pin；
 *   3. 判定层（[ServerIdentity.decide]）：该地址有 TOFU 记录就用它，绝不出现另一台的 pin。
 *
 * 同时钉住反向的纪律：**同一个地址换了证书仍然必须报**（改动不许把真实失败吞掉）。
 */
class PinByAddressTest {

    /** 现场配置里那台局域网机器的身份（也是 debug 源集里 devcert 的 CA pin）。 */
    private val lanAddr = "192.168.110.228:39000"
    private val lanPin = "c4086715c4d1ebb1570bc104892f94b8ba0fddd517b9b2655186a94ab303b559"

    /** 用户改到的信令服务器，以及它实际出示的签发 CA（TOFU 记录里本来就有这一条）。 */
    private val targetAddr = "signal.aisvr.asia:8443"
    private val targetPin = "b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f"

    /** 夹具 manifest 的时间窗是 2026-11-01 → 2027-03-01，取窗内固定时刻，不取"跑测当天"。 */
    private val nowMs = 1_796_083_200_000L

    private val signingKey = SigningKey()

    private fun fieldConfig(): SignedManifest = signManifest(
        signingKey,
        listOf(ManifestEndpoint("192.168.110.228", 39000, listOf(lanPin))),
    )

    private fun bundledAsset(): ByteArray =
        File("src/main/assets/" + TrustKeys.BUNDLED_MANIFEST_ASSET).readBytes()

    /**
     * 现场原文：配置层只有那台局域网机器的 pin，用户把地址改到信令服务器。
     *
     * 红法（已实测，见报告）：把 [ServerIdentity.decide] 里 `it.addr == targetAddr` 这一条删掉
     * —— 判定立刻变成 `Pinned([c4086715…])`，本条红在「必须落 Tofu」上。
     */
    @Test
    fun changedAddress_usesTheIdentityOfThatAddress_notTheConfiguredOnesPin() {
        val dir = tempDir()
        val config = fieldConfig()
        File(dir, EndpointConfig.CONFIG_FILE_NAME).writeText(config.text)
        val trust = TrustResolver.resolve(dir, nowMs, config.keys, devTrust = false)
        assertEquals("配置这份 manifest 自己是通过验签的候选", ManifestTrust.Source.CANDIDATE, trust.source)

        val endpoint = EndpointConfig.resolve(
            nowMs,
            config.text,
            "endpoint.json",
            EndpointConfig.Endpoint("signal.aisvr.asia", 8443),
        )
        assertTrue(
            "改了地址之后配置层的身份不许跟过来（否则它就成了「预填给这台的身份」）",
            endpoint.endpoint.pins.isEmpty(),
        )
        assertEquals(EndpointConfig.Source.NONE, endpoint.pinSource)
        assertEquals("要能点名那条身份属于谁", lanAddr, endpoint.identityElsewhere)
        assertTrue(
            "文案要点名另一台地址：${endpoint.identityElsewhereNote}",
            endpoint.identityElsewhereNote!!.contains(lanAddr),
        )

        assertTrue("信任层不许把别的端点的 pin 给这个地址", trust.pinsFor(targetAddr).isEmpty())

        val decision = ServerIdentity.decide(
            targetAddr = targetAddr,
            typedPin = null,
            trusted = trust.identities(),
            knownTofuPin = targetPin,
        )
        assertTrue("必须落 TOFU：$decision", decision is ServerIdentity.Decision.Tofu)
        assertEquals(
            "用的必须是这个地址自己记下的身份",
            targetPin,
            (decision as ServerIdentity.Decision.Tofu).knownPin,
        )
        assertTrue(
            "另一台的 pin 不许出现在这次连接的任何一环：${ServerIdentity.describe(targetAddr, decision)}",
            !ServerIdentity.describe(targetAddr, decision).contains(TofuStore.prefix(lanPin)),
        )
    }

    /**
     * 首装形态（另一台手机上复现的那条）：没有 `endpoint.json`，只有随包内置 manifest，
     * 它描述的是生产端点 `100.27.204.28:8443`。用户填 `signal.aisvr.asia:8443`：
     * 判定必须落首次信任，**预填的两个来源都拿不到任何 pin**。
     */
    @Test
    fun firstInstall_withOnlyTheBundledManifest_pinsNothingForAnotherAddress() {
        val dir = tempDir()
        val trust = TrustResolver.resolve(dir, nowMs, TrustKeys.keySet(), devTrust = false, bundled = bundledAsset())
        assertEquals(ManifestTrust.Source.BUNDLED, trust.source)

        val endpoint = EndpointConfig.resolve(
            nowMs,
            null,
            "endpoint.json",
            EndpointConfig.Endpoint("signal.aisvr.asia", 8443),
        )
        assertTrue("内置层描述的是 100.27.204.28:8443，它的身份不许落在这个地址上", endpoint.endpoint.pins.isEmpty())
        assertEquals(EndpointConfig.Source.NONE, endpoint.pinSource)

        assertTrue("预填来源一（配置层）没有 pin", endpoint.endpoint.pins.isEmpty())
        assertTrue("预填来源二（manifest 按地址取）没有 pin", trust.pinsFor("signal.aisvr.asia:8443").isEmpty())

        val decision = ServerIdentity.decide(
            targetAddr = "signal.aisvr.asia:8443",
            typedPin = null,
            trusted = trust.identities(),
            knownTofuPin = null,
        )
        assertTrue("必须落首次信任：$decision", decision is ServerIdentity.Decision.Tofu)
        assertNull((decision as ServerIdentity.Decision.Tofu).knownPin)
        assertEquals(ServerIdentity.Source.FIRST_USE, decision.source)
    }

    /**
     * 覆盖安装的启动态（用户 2026-12-04 20:22：这台手机以前装过 NYCDesk，旧数据还在）。
     *
     * APK 升级不清应用数据，所以启动时同时存在：旧的 `filesDir/endpoint.json`（局域网那台 + 它的
     * pin）、SharedPreferences 里的用户层地址（用户上次改到的信令服务器）、TOFU 记录。
     *
     * 要求：**不需要用户清任何东西**，陈旧配置里的 pin 就不参与当前地址的校验；同时它对自己
     * 那个地址仍然严格（不是"把校验关掉"）。
     */
    @Test
    fun staleConfigAfterAnUpgrade_isHarmlessForTheAddressTheUserKept() {
        val dir = tempDir()
        val stale = fieldConfig()
        File(dir, EndpointConfig.CONFIG_FILE_NAME).writeText(stale.text)
        // 用户层的磁盘形态：只存 host/port（旧 APK 与这次升级后都是这个形态）。
        val userLayer = EndpointConfig.encodeUserLayer(EndpointConfig.Endpoint("signal.aisvr.asia", 8443))

        // onCreate 的顺序：loadTrust() → 配置层（建议地址）→ 用户层 → 预填。
        val trust = TrustResolver.resolve(dir, nowMs, stale.keys, devTrust = false)
        val configOnly = EndpointConfig.resolve(nowMs, stale.text, "endpoint.json", null)
        assertEquals("配置层建议的地址还是那台局域网机器", lanAddr, configOnly.endpoint.addr)
        val startup = EndpointConfig.resolve(
            nowMs,
            stale.text,
            "endpoint.json",
            EndpointConfig.decodeUserLayer(userLayer),
        )
        assertEquals("用户上次改的地址还在（不需要他重填）", targetAddr, startup.endpoint.addr)
        assertTrue("陈旧配置的 pin 不许落在用户保留的地址上", startup.endpoint.pins.isEmpty())
        assertEquals(EndpointConfig.Source.NONE, startup.pinSource)
        assertEquals(lanAddr, startup.identityElsewhere)
        assertTrue("预填不许出现任何 pin：${startup.endpoint.pins}", startup.endpoint.pins.isEmpty())
        assertTrue("manifest 也不给这个地址任何 pin", trust.pinsFor(targetAddr).isEmpty())

        val decision = ServerIdentity.decide(
            targetAddr = targetAddr,
            typedPin = null,
            trusted = trust.identities(),
            knownTofuPin = targetPin,
        )
        assertEquals("必须按该地址自己的记录走 TOFU", targetPin, (decision as? ServerIdentity.Decision.Tofu)?.knownPin)

        // 另一半：陈旧配置对它**自己**的地址仍然是一份严格的身份——修法不许把校验关掉。
        assertEquals(listOf(lanPin), trust.pinsFor(lanAddr))
    }

    /**
     * 反向半边：**同一个地址**的配置身份仍然生效。
     *
     * 没有这一条，上面两条可以被一个"永远不给任何 pin"的实现满足——那会把严格校验整个删掉。
     */
    @Test
    fun sameAddress_stillUsesTheConfiguredIdentity() {
        val config = fieldConfig()
        val endpoint = EndpointConfig.resolve(
            nowMs,
            config.text,
            "endpoint.json",
            EndpointConfig.Endpoint("192.168.110.228", 39000),
        )
        assertEquals("地址没变，身份就还是配置层那条", listOf(lanPin), endpoint.endpoint.pins)
        assertEquals(EndpointConfig.Source.FILE, endpoint.pinSource)
        assertNull(endpoint.identityElsewhere)

        val decision = ServerIdentity.decide(
            targetAddr = lanAddr,
            typedPin = null,
            trusted = listOf(ServerIdentity.Identity(lanAddr, endpoint.endpoint.pins, "运维下发")),
            knownTofuPin = null,
        )
        assertTrue("这个地址有 pin 就必须严格校验：$decision", decision is ServerIdentity.Decision.Pinned)
        assertEquals(listOf(lanPin), (decision as ServerIdentity.Decision.Pinned).pins)
    }

    /**
     * 换了证书还是必须报：同一个地址、manifest 给的是旧 pin、服务端出示的是新证书。
     *
     * 真握手（真 TLS、真证书）。这条是「不许为了让界面不报错而吞掉 pin 失败」的那半边证据。
     */
    @Test
    fun changedCertificateOnTheSameAddress_isStillReported() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            val addr = "127.0.0.1:${server.port}"
            val stalePin = "e".repeat(64)
            val decision = ServerIdentity.decide(
                targetAddr = addr,
                typedPin = null,
                trusted = listOf(ServerIdentity.Identity(addr, listOf(stalePin), "签名 manifest")),
                knownTofuPin = null,
            ) as ServerIdentity.Decision.Pinned
            val client = SignalingClient("127.0.0.1", server.port, SignalingTrust.Pinned(decision.pins))
            try {
                client.connect()
                fail("manifest 为这个地址签的 pin 与它出示的身份不符时必须拒绝，不许因为本次改动被吞掉")
            } catch (e: TlsPinMismatchException) {
                assertTrue("两侧的值都要在文案里：${e.message}", e.message!!.contains(TofuStore.prefix(stalePin)))
                val presented = TlsPin.spkiPin(TlsTestServer.certificate("selfsigned.pem").publicKey.encoded)
                assertTrue(e.message!!.contains(TofuStore.prefix(presented)))
            } finally {
                client.close()
            }
        }
    }

    private fun tempDir(): File = File.createTempFile("nycd-pin-by-addr", "").let {
        it.delete()
        it.mkdirs()
        it
    }
}
