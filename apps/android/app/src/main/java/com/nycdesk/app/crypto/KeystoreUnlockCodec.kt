package com.nycdesk.app.crypto

import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import com.nycdesk.app.session.state.SecretCodec
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/**
 * 用 Android Keystore 里的 AES-256-GCM 密钥给「记住的锁屏密码」加密。
 *
 * 密钥不可导出（Keystore 的硬约束），密文格式是 `iv_len(1) || iv || ciphertext`：
 * GCM 每次加密必须换 IV，把 IV 和密文一起存是唯一能解开它的方式。
 *
 * 密钥被系统作废（换了锁屏方式、恢复出厂设置、Keystore 损坏）时 `Cipher.doFinal` 会抛
 * `AEADBadTagException`/`KeyPermanentlyInvalidatedException`：那说明这段记忆**已经不可用**，
 * 返回 null 让上层清掉，而不是把异常抛进 UI 变成一次莫名其妙的崩溃。
 */
class KeystoreUnlockCodec(
    private val alias: String = DEFAULT_ALIAS,
) : SecretCodec {

    override fun encrypt(plain: ByteArray): ByteArray? = runCatching {
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(Cipher.ENCRYPT_MODE, loadOrCreateKey())
        val ciphertext = cipher.doFinal(plain)
        val iv = cipher.iv
        ByteArray(1 + iv.size + ciphertext.size).also { out ->
            out[0] = iv.size.toByte()
            iv.copyInto(out, 1)
            ciphertext.copyInto(out, 1 + iv.size)
        }
    }.getOrNull()

    override fun decrypt(blob: ByteArray): ByteArray? = runCatching {
        if (blob.size < 2) {
            return@runCatching null
        }
        val ivSize = blob[0].toInt() and 0xFF
        if (ivSize <= 0 || ivSizeExceeds(blob, ivSize)) {
            return@runCatching null
        }
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(
            Cipher.DECRYPT_MODE,
            loadOrCreateKey(),
            GCMParameterSpec(GCM_TAG_BITS, blob, 1, ivSize),
        )
        cipher.doFinal(blob, 1 + ivSize, blob.size - 1 - ivSize)
    }.getOrNull()

    override fun reset() {
        // 删不掉也绝不能把「旧密文还在」说成「已经清除」：密文由 sink 先清。
        runCatching {
            val store = KeyStore.getInstance(ANDROID_KEYSTORE).apply { load(null) }
            if (store.containsAlias(alias)) store.deleteEntry(alias)
        }
    }

    private fun loadOrCreateKey(): SecretKey {
        val store = KeyStore.getInstance(ANDROID_KEYSTORE).apply { load(null) }
        (store.getKey(alias, null) as? SecretKey)?.let { return it }
        val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, ANDROID_KEYSTORE)
        generator.init(
            KeyGenParameterSpec.Builder(
                alias,
                KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT,
            )
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .build(),
        )
        return generator.generateKey()
    }

    private fun ivSizeExceeds(blob: ByteArray, ivSize: Int): Boolean = 1 + ivSize >= blob.size

    companion object {
        const val DEFAULT_ALIAS = "nycdesk_unlock_password_v1"
        private const val ANDROID_KEYSTORE = "AndroidKeyStore"
        private const val TRANSFORMATION = "AES/GCM/NoPadding"
        private const val GCM_TAG_BITS = 128
    }
}
