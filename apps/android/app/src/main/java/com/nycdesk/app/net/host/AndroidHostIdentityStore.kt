package com.nycdesk.app.net.host

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import java.io.File
import java.security.KeyFactory
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.PrivateKey
import java.security.PublicKey
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import java.security.spec.X509EncodedKeySpec

/**
 * 会话证书的身份仓库：私钥在 **Android Keystore**（不可导出），证书 DER 与本机公钥留在
 * 应用私有目录（证书是公开材料，落盘没有秘密可丢）。
 *
 * 为什么私钥一定要在 Keystore：这张证书就是"这台手机"的会话身份，主控端 pin 的是它的
 * SPKI。私钥落进普通文件，等于任何拿到应用数据的人都能冒充这台手机。Keystore 的私钥
 * 连本进程都导不出来，只能用来签名。
 *
 * 为什么公钥也要落盘：Keystore 里没有"重新导出公钥"的路径（`getCertificate` 只在通过
 * `setKeyEntry` 装过证书时才有值，而 AndroidKeyStore 不支持那样装）。丢了公钥就无法
 * 重建一张与既有私钥匹配的证书，只能换身份——主控端会看到"设备身份变了"。
 * 所以公钥与证书一起持久化；两者任一损坏时用**同一把私钥**重签一张，指纹（SPKI）不变。
 *
 * 线程：`loadOrCreate()` 会做 Keystore 生成与签名，**不许在主线程调用**。
 */
class AndroidHostIdentityStore(
    context: Context,
    private val alias: String = DEFAULT_ALIAS,
) : HostIdentityStore {

    private val certFile = File(context.applicationContext.filesDir, CERT_FILE)
    private val pubFile = File(context.applicationContext.filesDir, PUBLIC_KEY_FILE)

    override fun loadOrCreate(): HostIdentity = synchronized(LOCK) {
        val keyStore = KeyStore.getInstance(ANDROID_KEYSTORE).apply { load(null) }
        val existingKey = keyStore.getKey(alias, null) as? PrivateKey
        val existingPublic = readPublicKey()

        val key: PrivateKey
        val pub: PublicKey
        // 用**TLS 实际会用的**两种签名各探一次：只探 SHA256 会让上一版只允许 SHA256 的旧 key
        // 被判定为“可用”，然后每次握手都在 Keystore 里失败。裸签名探不过就换 key（指纹随之改变，
        // 但旧 key 本来也签不出一次成功的握手）。
        if (existingKey == null || existingPublic == null ||
            !signProbe(existingKey, existingPublic) ||
            !signProbe(existingKey, existingPublic, RAW_SIGNATURE)
        ) {
            keyStore.deleteEntry(alias)
            val pair = generate(alias)
            key = pair.private
            pub = pair.public
            pubFile.writeBytes(pub.encoded)
            certFile.delete()
        } else {
            key = existingKey
            pub = existingPublic
        }

        val cert = readCertificate(key, pub)
        if (cert == null || !matches(cert.certificate.publicKey, pub)) {
            val der = HostCertificate.selfSign(KeyPair(pub, key))
            certFile.writeBytes(der)
            return@synchronized HostIdentity.of(key, der)
        }
        return@synchronized HostIdentity.of(key, cert.certificateDer)
    }

    private fun generate(alias: String): KeyPair {
        val generator = KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_EC, ANDROID_KEYSTORE)
        val spec = KeyGenParameterSpec.Builder(
            alias,
            KeyProperties.PURPOSE_SIGN or KeyProperties.PURPOSE_VERIFY,
        )
            .setAlgorithmParameterSpec(ECGenParameterSpec(CURVE))
            // TLS 1.3 的 CertificateVerify 由 Conscrypt 走**裸 ECDSA**（NONEwithECDSA，
            // 摘要由它自己算 transcript hash）。只允许 SHA256 时 Keystore 会在握手那一刻抛
            // INCOMPATIBLE_DIGEST（模拟机实测，见 NYCD-191 报告），连接直接断。
            // 两个都留着：SHA256 给 signProbe/普通签名，NONE 给 TLS。
            .setDigests(KeyProperties.DIGEST_NONE, KeyProperties.DIGEST_SHA256)
            .build()
        generator.initialize(spec)
        return generator.generateKeyPair()
    }

    /** 证明这把私钥与这份公钥是同一对、且指定签名算法确实可用；不成立就换身份。 */
    private fun signProbe(
        privateKey: PrivateKey,
        publicKey: PublicKey,
        algorithm: String = SIGNATURE,
    ): Boolean = runCatching {
        val payload = "nycdesk-host-identity".toByteArray(Charsets.US_ASCII)
        val signature = Signature.getInstance(algorithm).apply {
            initSign(privateKey)
            update(payload)
        }.sign()
        Signature.getInstance(algorithm).run {
            initVerify(publicKey)
            update(payload)
            verify(signature)
        }
    }.getOrDefault(false)

    private fun readPublicKey(): PublicKey? {
        if (!pubFile.isFile) return null
        return runCatching {
            val der = pubFile.readBytes()
            KeyFactory.getInstance("EC").generatePublic(X509EncodedKeySpec(der))
        }.getOrNull()
    }

    private fun readCertificate(privateKey: PrivateKey, publicKey: PublicKey): HostIdentity? {
        if (!certFile.isFile) return null
        return runCatching {
            val der = certFile.readBytes()
            val identity = HostIdentity.of(privateKey, der)
            if (matches(identity.certificate.publicKey, publicKey)) identity else null
        }.getOrNull()
    }

    private fun matches(a: PublicKey, b: PublicKey): Boolean = a.encoded.contentEquals(b.encoded)

    private companion object {
        const val ANDROID_KEYSTORE = "AndroidKeyStore"
        const val DEFAULT_ALIAS = "nycdesk.host.session.v1"
        const val CURVE = "secp256r1"
        const val SIGNATURE = "SHA256withECDSA"

        /** Conscrypt 在 TLS 1.3 里实际用的裸 ECDSA；摘要由它自己算。 */
        const val RAW_SIGNATURE = "NONEwithECDSA"
        const val CERT_FILE = "host_session_cert.der"
        const val PUBLIC_KEY_FILE = "host_session_pub.der"
        val LOCK = Any()
    }
}
