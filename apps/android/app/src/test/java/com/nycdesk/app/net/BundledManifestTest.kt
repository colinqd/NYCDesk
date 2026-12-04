package com.nycdesk.app.net

import java.io.File
import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 随包内置的生产 manifest（`pki/manifest.json` → `assets/endpoint.manifest.json`）能不能真的立起来。
 *
 * 这条链有三个各自会安静失败的点，所以分开断言：
 *   1. `TrustKeys` 里那把公钥必须是**真的**（hex 拼错一位，验签永远失败，而界面只会说"没有可信身份"）；
 *   2. manifest 必须在窗口内验过、并且给出生产地址与 CA pin；
 *   3. asset 与仓库里的 `pki/manifest.json` 必须逐字节相同（有人重签了 manifest 却忘了换 asset）。
 */
class BundledManifestTest {

    private fun assetFile() = File("src/main/assets/" + TrustKeys.BUNDLED_MANIFEST_ASSET)

    private fun assetBytes(): ByteArray {
        val file = assetFile()
        assertTrue("内置 manifest 缺失：${file.absolutePath}", file.isFile)
        return file.readBytes()
    }

    /** 2027-01-01T00:00:00Z：manifest 的窗口是 2026-11-28 → 2029-03-02。 */
    private val insideWindowMs = 1_798_761_600_000L

    @Test
    fun bundleCarriesTheProductionSigningKey() {
        val keys = TrustKeys.keySet()
        assertEquals("内置公钥必须恰好一把（多一把就多一条信任路径）", 1, keys.size)
        val key = keys.lookup("nycd-prod-2026a")
        assertNotNull("key_id 必须是 pki/README.md 里那个", key)
        // 能解析成 P-256 公钥、且重新编码回来正好 91 字节 = 这条 hex 是完整的 SPKI DER。
        val encoded = key!!.toPublicKey().encoded
        assertEquals("P-256 SPKI 是 91 字节 DER", 91, encoded.size)
        assertEquals("DER SEQUENCE 头", 0x30, encoded[0].toInt() and 0xFF)
    }

    @Test
    fun bundledManifestVerifiesAndYieldsTheProductionEndpoint() {
        val verified = ManifestTrust.verify(assetBytes(), TrustKeys.keySet(), insideWindowMs)
        assertEquals("nycd-prod-2026a", verified.keyId)
        assertEquals(20261128L, verified.version)
        val production = verified.endpointFor("100.27.204.28:8443")
        assertNotNull("内置 manifest 必须描述生产地址（100.27.204.28:8443）", production)
        assertEquals("100.27.204.28", production!!.host)
        assertEquals(
            listOf("b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f"),
            verified.endpointFor("100.27.204.28:8443")!!.pins,
        )
        // 会话 pin 故意不进 manifest：宿主会话证书是进程内自签、每次启动都换，
        // 它只能由宿主注册时上报、经 lookup_reply 下发（docs/session-identity.md）。
        assertTrue("manifest 里不该有 session_pins", production.sessionPins.isEmpty())
        // 身份只对**它列出的地址**生效：别的地址问它要身份必须什么也拿不到。
        assertNull("内置 manifest 没有描述过 signal.aisvr.asia:8443", verified.endpointFor("signal.aisvr.asia:8443"))
    }

    @Test
    fun resolveReportsBundledAsTheSourceWhenNothingIsDeployed() {
        val dir = Files.createTempDirectory("nycdesk-trust").toFile()
        try {
            val resolved = TrustResolver.resolve(
                filesDir = dir,
                nowMs = insideWindowMs,
                keys = TrustKeys.keySet(),
                devTrust = false,
                bundled = assetBytes(),
            )
            assertEquals(ManifestTrust.Source.BUNDLED, resolved.source)
            assertEquals("100.27.204.28", resolved.verified.endpointFor("100.27.204.28:8443")!!.host)
            assertEquals(1, resolved.pinsFor("100.27.204.28:8443").size)
            assertTrue("别的地址没有身份", resolved.pinsFor("signal.aisvr.asia:8443").isEmpty())
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun assetMatchesTheRepoSignedManifest() {
        // app 模块的工作目录是 apps/android/app，仓库根在上三级。
        val repo = File("../../../pki/manifest.json")
        assertTrue("找不到仓库里的 pki/manifest.json：${repo.absolutePath}", repo.isFile)
        assertEquals(
            "asset 与 pki/manifest.json 必须逐字节相同（重签后别忘了换 asset）",
            repo.readBytes().decodeToString(),
            assetBytes().decodeToString(),
        )
    }
}
