package com.nycdesk.server

import com.nycdesk.server.core.ApkReasons
import com.nycdesk.server.core.ApkUpdatePolicy
import com.nycdesk.server.core.ApkUpdateVerifier
import com.nycdesk.server.core.ApkVerification
import com.nycdesk.server.core.UpdateArtifact
import com.nycdesk.server.core.UpdateReasons
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ApkUpdateVerifierTest {

    private val pinned = setOf("11".repeat(32))
    private val apkBytes = "fake apk bytes for the verifier".toByteArray()

    private fun artifact(bytes: ByteArray = apkBytes, sha: String = ApkUpdateVerifier.sha256Hex(apkBytes)) =
        UpdateArtifact(
            platform = "android-arm64",
            url = "https://signal.example.com/upgrade/app.apk",
            sha256 = sha,
            size = bytes.size.toLong(),
        )

    private fun verify(
        artifact: UpdateArtifact = artifact(),
        bytes: ByteArray = apkBytes,
        signer: String? = "11".repeat(32),
    ) = ApkUpdateVerifier.verify(artifact, bytes, signer, pinned)

    @Test
    fun `签名与摘要都对时放行`() {
        assertEquals(ApkVerification.Ok, verify())
    }

    @Test
    fun `夹具确实能算出摘要`() {
        // 没有这条，"摘要相等"可能是两个 null/空串互相比。
        assertEquals(64, ApkUpdateVerifier.sha256Hex(apkBytes).length)
        assertTrue(ApkUpdateVerifier.sha256Hex(apkBytes).all { it in "0123456789abcdef" })
    }

    @Test
    fun `签名证书不在钉住集合里时拒绝`() {
        val result = verify(signer = "22".repeat(32))
        val rejected = result as ApkVerification.Rejected
        assertEquals(UpdateReasons.BAD_SIGNATURE, rejected.rejection.reason)
    }

    @Test
    fun `没有签名信息时拒绝`() {
        val result = verify(signer = null)
        assertEquals(UpdateReasons.BAD_SIGNATURE, (result as ApkVerification.Rejected).rejection.reason)
    }

    @Test
    fun `篡改一个字节会撞上 bad_sha256`() {
        // 清单说旧的摘要，字节被换掉 —— 这正是"下载到被别人改过的包"的样子。
        val original = artifact()
        val tampered = apkBytes.copyOf().also { it[0] = (it[0] + 1).toByte() }
        val result = ApkUpdateVerifier.verify(original, tampered, "11".repeat(32), pinned)
        assertEquals(UpdateReasons.BAD_SHA256, (result as ApkVerification.Rejected).rejection.reason)
    }

    @Test
    fun `大小与清单不一致时单独报 size_mismatch`() {
        val original = artifact()
        val truncated = apkBytes.copyOf(apkBytes.size - 1)
        val result = ApkUpdateVerifier.verify(original, truncated, "11".repeat(32), pinned)
        assertEquals(ApkReasons.SIZE_MISMATCH, (result as ApkVerification.Rejected).rejection.reason)
    }

    @Test
    fun `没钉任何证书时整个更新通道关闭`() {
        // 空集合是发布证书未配置的状态：这时必须拒绝，而不是退化成"只比 sha256"。
        val result = ApkUpdateVerifier.verify(artifact(), apkBytes, "11".repeat(32), emptySet())
        assertEquals(UpdateReasons.NO_PINNED_CERT, (result as ApkVerification.Rejected).rejection.reason)
    }

    @Test
    fun `本仓库当前没有配置发布证书这一事实必须体现为通道关闭`() {
        // 这条断言会随着"填了发布证书"而失效，届时必须同时改：填值是对的，删测试是错的。
        assertTrue(ApkUpdatePolicy.pinnedSignerSha256.isEmpty())
    }

    @Test
    fun `指纹比较忽略大小写`() {
        assertEquals(ApkVerification.Ok, verify(signer = "11".repeat(32).uppercase()))
    }
}
