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
    fun `钉表里就是正式发布证书的指纹`() {
        // 2026-12-07 用户批准的 nycdesk-release.jks（别名 nycdesk）。
        // 这条断言的作用不是"记得改"，而是让"钉表被清空/被换成别的证书"在 CI 里直接红：
        // 空表会让更新通道永远关闭，错表会让用户装不上合法更新。
        assertEquals(
            setOf("eaec04c88865e10272ad6a66dc06d18654d69f67a3a8dcabbd4f1f2da7d29ca6"),
            ApkUpdatePolicy.pinnedSignerSha256,
        )
        assertEquals(
            "用钉表本身去验正式证书签的包必须放行（证明钉表不是摆设）",
            ApkVerification.Ok,
            ApkUpdateVerifier.verify(artifact(), apkBytes, "eaec04c88865e10272ad6a66dc06d18654d69f67a3a8dcabbd4f1f2da7d29ca6"),
        )
    }

    @Test
    fun `内容哈希与清单一致但换了一把密钥签名仍然拒绝`() {
        // 这条最容易漏：sha256 对得上会让人以为"包没被动过"，但签名证书才是信任锚。
        // 攻击者完全可以把清单与产物一起换掉（清单不签在手机端验证），只有证书指纹挡得住。
        val signedByOther = "33".repeat(32)
        val result = ApkUpdateVerifier.verify(
            artifact(),
            apkBytes,
            signedByOther,
            setOf("44".repeat(32)),
        )
        val rejected = result as ApkVerification.Rejected
        assertEquals(UpdateReasons.BAD_SIGNATURE, rejected.rejection.reason)
        // 反过来：摘要确实是清单里那个（说明拒绝不是因为内容）。
        assertEquals(artifact().sha256, ApkUpdateVerifier.sha256Hex(apkBytes))
    }

    @Test
    fun `指纹比较忽略大小写`() {
        assertEquals(ApkVerification.Ok, verify(signer = "11".repeat(32).uppercase()))
    }
}
