package com.nycdesk.server.core

import java.security.MessageDigest

/**
 * APK 更新的信任根：**发布证书的指纹**，钉在代码里。
 *
 * 为什么不是清单签名：手机端能自证的只有"这个包是谁签的"。清单可以放在 https 上、
 * 也可以带签名，但用户手机上没有一条独立于 App 的信任锚来验它；而 APK 的签名证书
 * 由系统在安装时强制校验，且换证书就换 applicationId 级别的身份 —— 这是唯一
 * 攻击者拿不到、也不需要联网去确认的东西。
 *
 * **空集合 = 更新通道关闭**（fail-closed）：任何"检查更新"都必须拒绝，而不是退化成
 * "只要 sha256 对上就装"。这条规则与"现在有没有填值"无关，测试用注入的空集合钉住它。
 *
 * 下面这个值是 2026-12-07 由用户批准的正式发布证书（`nycdesk-release.jks`，别名
 * `nycdesk`）的 SHA-256。它与 `keytool -list -v` / `apksigner verify --print-certs`
 * 打出来的证书指纹同口径，只是去掉了冒号并转小写。换证书那天这里必须同步改：
 * 旧值留着等于让旧密钥签的包继续可装。
 */
object ApkUpdatePolicy {
    val pinnedSignerSha256: Set<String> = setOf(
        "eaec04c88865e10272ad6a66dc06d18654d69f67a3a8dcabbd4f1f2da7d29ca6",
    )
}

object ApkReasons {
    const val SIZE_MISMATCH = "size_mismatch"
}

sealed class ApkVerification {
    object Ok : ApkVerification()
    data class Rejected(val rejection: UpdateRejection) : ApkVerification()
}

/**
 * 下载到的 APK 在交给系统安装器之前必须过这几关。全是纯函数：单测不需要装 APK、
 * 不需要连网，也不需要真机。
 */
object ApkUpdateVerifier {

    /**
     * 校验顺序：先"是不是我们钉的证书签的"，再"字节是否与清单一致"。
     *
     * 先看签名是因为它是**唯一**能挡住"清单与产物一起被换掉"的那一关：sha256 只能
     * 证明"拿到的字节与某个清单说的一致"，而清单本身可以来自被劫持的 CDN。先报
     * bad_signature 也让运维一眼看出这是"有人拿别的证书签了个包"，不是下载坏了。
     */
    fun verify(
        artifact: UpdateArtifact,
        actualBytes: ByteArray,
        actualSignerSha256: String?,
        pinnedSignerSha256: Set<String> = ApkUpdatePolicy.pinnedSignerSha256,
    ): ApkVerification {
        if (pinnedSignerSha256.isEmpty()) {
            // 没有钉任何证书时不许"放行"。这条分支就是整个更新通道的总闸。
            return rejected(
                UpdateReasons.NO_PINNED_CERT,
                "本构建没有钉发布签名证书，更新通道关闭（不是下载失败）",
            )
        }
        val signer = actualSignerSha256?.lowercase()
        if (signer == null || signer !in pinnedSignerSha256) {
            return rejected(
                UpdateReasons.BAD_SIGNATURE,
                "APK 签名证书指纹 ${signer ?: "<无签名信息>"} 不在钉住的发布证书里",
            )
        }
        if (actualBytes.size.toLong() != artifact.size) {
            return rejected(
                ApkReasons.SIZE_MISMATCH,
                "APK 大小 ${actualBytes.size} 与清单 ${artifact.size} 不一致（下载被截断？）",
            )
        }
        val digest = sha256Hex(actualBytes)
        if (digest != artifact.sha256) {
            return rejected(
                UpdateReasons.BAD_SHA256,
                "APK sha256=$digest，清单要求 ${artifact.sha256}",
            )
        }
        return ApkVerification.Ok
    }

    fun sha256Hex(bytes: ByteArray): String {
        val digest = MessageDigest.getInstance("SHA-256").digest(bytes)
        val out = StringBuilder(digest.size * 2)
        for (byte in digest) {
            val value = byte.toInt() and 0xff
            out.append("0123456789abcdef"[value ushr 4])
            out.append("0123456789abcdef"[value and 0x0f])
        }
        return out.toString()
    }

    private fun rejected(reason: String, detail: String) =
        ApkVerification.Rejected(UpdateRejection(reason, detail))
}
