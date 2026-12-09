package com.nycdesk.app.crypto

import android.os.Build
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyInfo
import android.security.keystore.KeyProperties
import android.util.Log
import java.security.KeyFactory
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.MessageDigest
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec

/**
 * 设备身份密钥对（Android 侧），对齐 `DOC/plan/NYCDesk-设备身份密钥设计-2026-11-26.md`。
 *
 * 与 Windows 侧（`native/win_media/device_identity.cpp`）是**同一套口径**：
 *   - 算法 ECDSA **P-256**（理由同设计稿 §2：三端要一把能用十年的钥匙，选可用性不选时髦）；
 *   - 私钥只存在于 `AndroidKeyStore`，**永不出 Keystore/TEE**，代码里没有任何导出路径；
 *   - 公钥线上格式是 DER X.509 SubjectPublicKeyInfo（91 字节），`pub_key` 直接装它；
 *   - 指纹 = SHA-256(SPKI) 的小写 hex，日志只打**前 8 字节**（16 个 hex 字符）。
 *
 * 为什么硬件后备（TEE）不写成开关：`AndroidKeyStore` 在设备有 TEE/StrongBox 时自动把 EC P-256
 * 放进安全硬件，这不是应用能选的（StrongBox 要 `setIsStrongBoxBacked`，而它在部分机型上直接
 * 抛异常）。所以这里只**读回**实际落点（[DeviceIdentity.hardwareBacked]）作为证据，不去改它。
 */

/** 一次成功的身份读取结果。[fingerprintHex] 是全长的 64 hex，日志只准用 [shortFingerprint]。 */
data class DeviceIdentity(
    val publicKeySpki: ByteArray,
    val fingerprintHex: String,
    val hardwareBacked: Boolean,
) {
    /** `nycdesk-viewer-<指纹前 16 hex>`；与 Windows 侧 `DeviceIdFromFingerprint` 同一规则。 */
    val deviceId: String get() = deviceIdFor(FINGERPRINT_PREFIX, fingerprintHex)

    /** 报告/日志只打这个（前 8 字节）。 */
    val shortFingerprint: String get() = fingerprintHex.take(16)

    companion object {
        const val FINGERPRINT_PREFIX = "nycdesk-viewer"

        fun deviceIdFor(prefix: String, fingerprintHex: String): String =
            "$prefix-" + fingerprintHex.take(16)

        fun fingerprintOf(spki: ByteArray): String {
            val digest = MessageDigest.getInstance("SHA-256").digest(spki)
            val out = StringBuilder(64)
            for (byte in digest) {
                val value = byte.toInt() and 0xFF
                out.append(HEX[value ushr 4]).append(HEX[value and 0x0F])
            }
            return out.toString()
        }

        private const val HEX = "0123456789abcdef"
    }
}

/** 身份是否可用。不可用时调用方**降级成"没有身份"**，不是降级成"假装有身份"（设计稿 §5）。 */
sealed class IdentityState {
    data class Ready(val identity: DeviceIdentity) : IdentityState()
    data class Absent(val reason: String) : IdentityState()
}

interface IdentityProvider {
    fun loadOrCreate(): IdentityState
}

/**
 * 身份 → 该不该在 wire 上带 `pub_key`。
 *
 * 单独抽成扩展而不是在调用点写 `when`：这条判定就是设计稿 §5 的全部内容
 * （"降级成没有身份，绝不降级成假装有身份"），把它变成可单测的一行，
 * 比在 Activity 里散落三处 `if` 可靠。
 */
val IdentityState.publicKeyOrNull: ByteArray?
    get() = (this as? IdentityState.Ready)?.identity?.publicKeySpki

/**
 * 真实的 Keystore 实现。别名固定，首次调用生成、之后复用。
 *
 * 为什么读公钥走 `certificate.publicKey.encoded` 而不是自己拼 SPKI：
 * 这就是 JDK 给 X.509 公钥的**标准编码**，与 Windows 侧 CNG 导出的 SPKI 逐字节同格式；
 * 自己拼 ASN.1 只会多一种出错方式。
 */
class KeystoreIdentityProvider(
    private val alias: String = DEFAULT_ALIAS,
    private val keyStore: KeyStore? = null,
) : IdentityProvider {

    override fun loadOrCreate(): IdentityState {
        return try {
            val store = keyStore ?: KeyStore.getInstance(ANDROID_KEY_STORE).apply { load(null) }
            if (!store.containsAlias(alias)) {
                generateKeyPair()
            }
            val certificate = store.getCertificate(alias)
            if (certificate == null) {
                return IdentityState.Absent("KeyStore 别名 $alias 存在但没有证书")
            }
            val spki = certificate.publicKey.encoded
                ?: return IdentityState.Absent("公钥无法取到 X.509 编码")
            IdentityState.Ready(
                DeviceIdentity(
                    publicKeySpki = spki,
                    fingerprintHex = DeviceIdentity.fingerprintOf(spki),
                    hardwareBacked = isHardwareBacked(store),
                ),
            )
        } catch (e: Exception) {
            // 任何一步失败（Keystore 不可用、别名被删到一半、P-256 不受支持）都只能降级，
            // 不能让主控端整个连不上——但原因必须带出去，否则日志里看不出"这次没有身份"。
            IdentityState.Absent("${e.javaClass.simpleName}: ${e.message ?: "无详情"}")
        }
    }

    private fun generateKeyPair() {
        val spec = KeyGenParameterSpec.Builder(
            alias,
            KeyProperties.PURPOSE_SIGN or KeyProperties.PURPOSE_VERIFY,
        )
            .setAlgorithmParameterSpec(ECGenParameterSpec(CURVE))
            // 与 net/host/AndroidHostIdentityStore 同一原因：TLS 1.3 的 CertificateVerify 走
            // 裸 ECDSA，只允许 SHA256 会在握手时抛 INCOMPATIBLE_DIGEST。这张身份目前只做展示/
            // deviceId，但将来若拿去做客户端证书，不能让同一个坑再出现一次。
            .setDigests(KeyProperties.DIGEST_NONE, KeyProperties.DIGEST_SHA256)
            // 身份密钥不是"每次用都要用户在场"的东西：被控端无人值守，要求认证会让主控端
            // 每次连接都要指纹，而它保护的是「这台设备是谁」，不是「谁在操作它」。
            .setUserAuthenticationRequired(false)
            .build()
        KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_EC, ANDROID_KEY_STORE)
            .apply { initialize(spec) }
            .generateKeyPair()
    }

    private fun isHardwareBacked(store: KeyStore): Boolean = try {
        val privateKey = store.getKey(alias, null)
        val factory = KeyFactory.getInstance(privateKey.algorithm, ANDROID_KEY_STORE)
        val info = factory.getKeySpec(privateKey, KeyInfo::class.java)
        // API 31 起 `isInsideSecureHardware` 被 `securityLevel` 取代（后者能区分 StrongBox）。
        // minSdk 24，两条路都要留；旧的只在低版本上走，编译期用 Suppress 压掉弃用告警。
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            info.securityLevel != KeyProperties.SECURITY_LEVEL_SOFTWARE
        } else {
            @Suppress("DEPRECATION")
            info.isInsideSecureHardware
        }
    } catch (e: Exception) {
        // 读不回硬件落点不影响身份可用性（比如个别厂商 KeyFactory 行为不一致）：
        // 这里返回 false 只表示"我们没能证明它在 TEE 里"，不是"它不在 TEE 里"。
        Log.w(TAG, "无法判定身份密钥是否在安全硬件内：${e.javaClass.simpleName}")
        false
    }

    companion object {
        const val DEFAULT_ALIAS = "nycdesk.device.identity.ec.p256.v1"
        private const val ANDROID_KEY_STORE = "AndroidKeyStore"
        private const val CURVE = "secp256r1"
        private const val TAG = "NycDeskIdentity"
    }
}
