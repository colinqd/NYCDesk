package com.nycdesk.server

import com.nycdesk.server.core.ApkVerification
import com.nycdesk.server.core.UpdateCheck
import com.nycdesk.server.core.UpdateManifests
import com.nycdesk.server.core.UpdateReasons
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class UpdateManifestTest {

    private fun manifestJson(
        version: String = "0.5.0",
        minFrom: String = "0.4.0",
        channel: String = "prod",
        platform: String = "android-arm64",
        sha: String = "ab".repeat(32),
        size: Long = 4096,
    ) = """
        {"schema":1,"channel":"$channel","version":"$version","released_at":"2026-12-06T12:00:00Z",
         "min_from_version":"$minFrom","signing_key_id":"nycd-upgrade-test","signature":"cafe",
         "artifacts":[{"platform":"$platform","url":"https://signal.example.com/upgrade/app.apk",
                       "sha256":"$sha","size":$size,"notes":"手机端"}]}
    """.trimIndent()

    private fun evaluate(
        json: String = manifestJson(),
        current: String = "0.4.0",
        platform: String? = "android-arm64",
        channel: String = "prod",
    ): UpdateCheck {
        val (manifest, rejection) = UpdateManifests.parse(json)
        requireNotNull(manifest) { "清单应当解析成功：$rejection" }
        return UpdateManifests.evaluate(manifest, current, platform, channel)
    }

    @Test
    fun `清单解析后给出目标版本与产物`() {
        val (manifest, rejection) = UpdateManifests.parse(manifestJson())
        assertTrue("不该有拒绝：$rejection", rejection == null)
        assertEquals("0.5.0", manifest!!.version.toString())
        assertEquals("android-arm64", manifest.artifacts.single().platform)
        assertEquals(4096L, manifest.artifacts.single().size)
        assertTrue(manifest.signaturePresent)
    }

    @Test
    fun `缺字段与非法字段一律拒绝`() {
        val cases = mapOf(
            "缺 version" to manifestJson().replace("\"version\":\"0.5.0\",", ""),
            "schema 不是 1" to manifestJson().replace("\"schema\":1", "\"schema\":2"),
            "版本不是 semver" to manifestJson(version = "0.5"),
            "渠道非法" to manifestJson(channel = "nightly"),
            "平台未知" to manifestJson(platform = "windows-amd64"),
            "url 不是 https" to manifestJson().replace("https://signal", "http://signal"),
            "sha256 含大写" to manifestJson(sha = "AB".repeat(32)),
            "size 为 0" to manifestJson(size = 0),
            "min_from 高于 version" to manifestJson(minFrom = "0.6.0"),
            "不是 JSON" to "{",
        )
        for ((name, json) in cases) {
            val (manifest, rejection) = UpdateManifests.parse(json)
            assertTrue("$name：不该解析成功", manifest == null)
            assertEquals("$name：拒绝原因", UpdateReasons.MANIFEST_MALFORMED, rejection?.reason)
        }
    }

    @Test
    fun `平台不一致时拒绝而不是装错包`() {
        val result = evaluate(json = manifestJson(platform = "android-armv7"), platform = "android-arm64")
        val rejected = result as UpdateCheck.Rejected
        assertEquals(UpdateReasons.PLATFORM_MISMATCH, rejected.rejection.reason)
    }

    @Test
    fun `清单版本回退必须拒绝`() {
        val result = evaluate(current = "0.6.0")
        assertEquals(UpdateReasons.VERSION_REGRESSION, (result as UpdateCheck.Rejected).rejection.reason)
    }

    @Test
    fun `同版本是已最新而不是错误`() {
        val result = evaluate(current = "0.5.0")
        assertTrue(result is UpdateCheck.UpToDate)
    }

    @Test
    fun `min_from_version 的边界`() {
        // 恰好等于 min_from：允许升级。
        assertTrue(evaluate(current = "0.4.0") is UpdateCheck.UpgradeAvailable)
        // 低于 min_from：拒绝，并要求先重装 —— 与"回退"是两个不同的原因码。
        val tooOld = evaluate(current = "0.3.9", json = manifestJson(minFrom = "0.4.0"))
        assertEquals(UpdateReasons.TOO_OLD_TO_UPGRADE, (tooOld as UpdateCheck.Rejected).rejection.reason)
    }

    @Test
    fun `预发布版本按优先级比较`() {
        val result = evaluate(current = "0.5.0-rc.1")
        assertTrue("0.5.0-rc.1 应能升到 0.5.0", result is UpdateCheck.UpgradeAvailable)
    }

    @Test
    fun `渠道不一致时拒绝`() {
        val result = evaluate(channel = "beta")
        assertEquals(UpdateReasons.CHANNEL_MISMATCH, (result as UpdateCheck.Rejected).rejection.reason)
    }

    @Test
    fun `semver 优先级覆盖官方序列`() {
        val ordered = listOf(
            "0.4.0-nycd159-relayentry", "0.4.0", "0.4.1", "0.5.0-rc.1", "0.5.0-rc.2",
            "0.5.0", "0.10.0", "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta",
            "1.0.0-beta", "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0",
        )
        val parsed = ordered.map { requireNotNull(UpdateManifests.parseVersion(it)) { "解析失败：$it" } }
        for (index in 0 until parsed.size - 1) {
            assertTrue("${ordered[index]} 应小于 ${ordered[index + 1]}", parsed[index] < parsed[index + 1])
        }
        for (bad in listOf("0.5", "v0.5.0", "0.5.0 ", "0.05.0", "0.5.0-", "")) {
            assertEquals("$bad 不该被接受", null, UpdateManifests.parseVersion(bad))
        }
        assertEquals(
            "build metadata 不参与比较",
            0,
            requireNotNull(UpdateManifests.parseVersion("0.5.0+ci.7"))
                .compareTo(requireNotNull(UpdateManifests.parseVersion("0.5.0"))),
        )
    }

    @Test
    fun `ABI 优先级`() {
        assertEquals("android-arm64", UpdateManifests.platformForAbis(listOf("armeabi-v7a", "arm64-v8a")))
        assertEquals("android-armv7", UpdateManifests.platformForAbis(listOf("armeabi-v7a", "armeabi")))
        assertEquals(null, UpdateManifests.platformForAbis(listOf("x86_64")))
    }

    @Test
    fun `升级结果里带的就是清单声明的摘要`() {
        val result = evaluate() as UpdateCheck.UpgradeAvailable
        assertEquals("ab".repeat(32), result.artifact.sha256)
    }
}
