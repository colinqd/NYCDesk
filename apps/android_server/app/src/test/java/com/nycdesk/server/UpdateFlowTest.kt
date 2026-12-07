package com.nycdesk.server

import com.nycdesk.server.core.ApkReasons
import com.nycdesk.server.core.ApkUpdateVerifier
import com.nycdesk.server.core.InstallSession
import com.nycdesk.server.core.InstallSessionException
import com.nycdesk.server.core.InstallSessionFactory
import com.nycdesk.server.core.UpdateFlow
import com.nycdesk.server.core.UpdateOutcome
import com.nycdesk.server.core.UpdateReasons
import com.nycdesk.server.core.UpdateTexts
import com.nycdesk.server.support.manifestJson
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class UpdateFlowTest {

    private val signer = "11".repeat(32)
    private val apkBytes = "the apk payload".toByteArray()
    private val pinned = setOf(signer)

    private class FakeSession(
        private val failWrite: Boolean = false,
        private val failCommit: Boolean = false,
    ) : InstallSession {
        val written = ArrayList<ByteArray>()
        var abandoned = false

        override fun write(bytes: ByteArray) {
            if (failWrite) throw InstallSessionException(UpdateReasons.INSTALL_WRITE)
            written.add(bytes)
        }

        override fun commit() {
            if (failCommit) throw InstallSessionException(UpdateReasons.INSTALL_COMMIT)
        }

        override fun abandon() {
            abandoned = true
        }
    }

    private inner class Deps(
        var json: String = manifestJson(
            sha = ApkUpdateVerifier.sha256Hex(apkBytes),
            size = apkBytes.size.toLong(),
        ),
        val signerValue: String? = signer,
        val currentVersion: String = "0.4.0",
        val fetchError: Exception? = null,
        val sessionFactory: InstallSessionFactory = object : InstallSessionFactory {
            override fun create(): InstallSession = FakeSession()
        },
    ) : UpdateFlow.Deps {
        var bytesFetched = 0
        var installs = 0

        override fun manifestUrl(channel: String) = "https://signal.example.com/upgrade/$channel.json"
        override fun channel() = "prod"

        override fun fetchText(url: String): String {
            fetchError?.let { throw it }
            return json
        }

        override fun fetchBytes(url: String): ByteArray {
            bytesFetched++
            fetchError?.let { throw it }
            return apkBytes
        }

        override fun writeCache(bytes: ByteArray, name: String): String = "/cache/$name"
        override fun currentVersionName() = currentVersion
        override fun platform() = "android-arm64"
        override fun signerCertSha256(path: String) = signerValue
        override fun installerFactory(): InstallSessionFactory {
            installs++
            return sessionFactory
        }
    }

    private fun flow(deps: Deps, pinnedSigners: Set<String> = pinned) = UpdateFlow(deps, pinnedSigners)

    @Test
    fun `校验通过后交给系统安装器并且如实要求用户确认`() {
        val deps = Deps()
        val outcome = flow(deps).run()
        val started = outcome as UpdateOutcome.InstallStarted
        assertTrue("普通 App 无法静默安装，必须标记为需要用户确认", started.needsUserAction)
        assertEquals("0.5.0", started.version)
        assertEquals(1, deps.bytesFetched)
        assertTrue(UpdateTexts.installPrompt(started.version).contains("点一下"))
    }

    @Test
    fun `钉表为空时通道关闭且不下载任何东西`() {
        val deps = Deps()
        val outcome = flow(deps, emptySet()).run()
        val rejected = outcome as UpdateOutcome.Rejected
        assertEquals(UpdateReasons.NO_PINNED_CERT, rejected.reason)
        assertEquals(UpdateTexts.CHANNEL_DISABLED, rejected.text)
        assertEquals("通道关闭时不该浪费用户流量", 0, deps.bytesFetched)
        assertEquals(0, deps.installs)
    }

    @Test
    fun `生产钉表能完成一次完整更新`() {
        // 用 ApkUpdatePolicy 里真正的发布证书指纹跑一遍：证明"钉表填对了"不只是常量相等。
        val production = com.nycdesk.server.core.ApkUpdatePolicy.pinnedSignerSha256
        val deps = Deps(signerValue = production.first())
        val started = UpdateFlow(deps, production).run() as UpdateOutcome.InstallStarted
        assertEquals(1, deps.installs)
        assertTrue(started.needsUserAction)
    }

    @Test
    fun `版本回退时不下载`() {
        val deps = Deps(currentVersion = "0.9.0")
        val rejected = flow(deps).run() as UpdateOutcome.Rejected
        assertEquals(UpdateReasons.VERSION_REGRESSION, rejected.reason)
        assertEquals(0, deps.bytesFetched)
    }

    @Test
    fun `签名证书不匹配时拒绝且不安装`() {
        val deps = Deps(signerValue = "22".repeat(32))
        val rejected = flow(deps).run() as UpdateOutcome.Rejected
        assertEquals(UpdateReasons.BAD_SIGNATURE, rejected.reason)
        assertEquals(0, deps.installs)
    }

    @Test
    fun `篡改过的安装包撞上 bad_sha256`() {
        val deps = Deps(json = manifestJson(sha = "cd".repeat(32), size = apkBytes.size.toLong()))
        val rejected = flow(deps).run() as UpdateOutcome.Rejected
        assertEquals(UpdateReasons.BAD_SHA256, rejected.reason)
        assertEquals(0, deps.installs)
    }

    @Test
    fun `大小不符单独报 size_mismatch`() {
        val deps = Deps(
            json = manifestJson(
                sha = ApkUpdateVerifier.sha256Hex(apkBytes),
                size = apkBytes.size.toLong() + 10,
            ),
        )
        val rejected = flow(deps).run() as UpdateOutcome.Rejected
        assertEquals(ApkReasons.SIZE_MISMATCH, rejected.reason)
    }

    @Test
    fun `清单拉不到时是网络失败而不是校验失败`() {
        val deps = Deps(fetchError = java.io.IOException("connection refused"))
        val failed = flow(deps).run() as UpdateOutcome.Failed
        assertEquals(UpdateReasons.MANIFEST_UNREACHABLE, failed.reason)
        assertTrue(failed.text.contains("稍后再试"))
    }

    @Test
    fun `更新服务器身份不对时如实拒绝而不是报网络故障`() {
        // 安全错误不许被"连不上，稍后再试"洗掉：用户会一直点，现场也看不到有人在中间。
        val deps = Deps(
            fetchError = com.nycdesk.server.core.UpdateTlsPinException(
                UpdateReasons.TLS_PIN_MISMATCH,
                "签发 CA 的指纹不在钉表里",
            ),
        )
        val rejected = flow(deps).run() as UpdateOutcome.Rejected
        assertEquals(UpdateReasons.TLS_PIN_MISMATCH, rejected.reason)
        assertTrue(rejected.text.contains("已拒绝"))
        assertFalse(rejected.text.contains("稍后再试"))
        assertEquals("身份不对时一个字节都不该下载", 0, deps.bytesFetched)
    }

    @Test
    fun `安装会话创建失败有独立原因码`() {
        val factory = object : InstallSessionFactory {
            override fun create(): InstallSession = throw InstallSessionException(UpdateReasons.INSTALL_SESSION)
        }
        val failed = flow(Deps(sessionFactory = factory)).run() as UpdateOutcome.Failed
        assertEquals(UpdateReasons.INSTALL_SESSION, failed.reason)
    }

    @Test
    fun `写入失败时放弃会话并报原因`() {
        val session = FakeSession(failWrite = true)
        val factory = object : InstallSessionFactory {
            override fun create(): InstallSession = session
        }
        val failed = flow(Deps(sessionFactory = factory)).run() as UpdateOutcome.Failed
        assertEquals(UpdateReasons.INSTALL_WRITE, failed.reason)
        assertTrue("失败后必须放弃会话，否则系统里会留下一个挂着的安装事务", session.abandoned)
    }

    @Test
    fun `提交失败时放弃会话并报原因`() {
        val session = FakeSession(failCommit = true)
        val factory = object : InstallSessionFactory {
            override fun create(): InstallSession = session
        }
        val failed = flow(Deps(sessionFactory = factory)).run() as UpdateOutcome.Failed
        assertEquals(UpdateReasons.INSTALL_COMMIT, failed.reason)
        assertTrue(session.abandoned)
    }

    @Test
    fun `已是最新时不下载也不安装`() {
        val deps = Deps(currentVersion = "0.5.0")
        val outcome = flow(deps).run()
        assertTrue(outcome is UpdateOutcome.UpToDate)
        assertEquals(0, deps.bytesFetched)
        assertEquals(0, deps.installs)
    }

    @Test
    fun `每个原因码都有用户文案且互不相同`() {
        val reasons = listOf(
            UpdateReasons.MANIFEST_MALFORMED, UpdateReasons.MANIFEST_UNREACHABLE,
            UpdateReasons.CHANNEL_MISMATCH, UpdateReasons.PLATFORM_MISMATCH,
            UpdateReasons.VERSION_REGRESSION, UpdateReasons.TOO_OLD_TO_UPGRADE,
            UpdateReasons.BAD_SHA256, UpdateReasons.BAD_SIGNATURE,
            UpdateReasons.NO_PINNED_CERT, ApkReasons.SIZE_MISMATCH,
            UpdateReasons.INSTALL_SESSION, UpdateReasons.INSTALL_WRITE,
            UpdateReasons.INSTALL_COMMIT,
        )
        val texts = reasons.map { UpdateTexts.forReason(it) }
        texts.forEach { assertTrue(it.isNotBlank()) }
        assertEquals("原因码不能共用同一句文案（用户分不清该找谁）", reasons.size, texts.toSet().size)
        // 未知码也要有兜底，而不是空串。
        assertTrue(UpdateTexts.forReason("something_new").isNotBlank())
        assertFalse(UpdateTexts.CHANNEL_DISABLED.isBlank())
    }
}
