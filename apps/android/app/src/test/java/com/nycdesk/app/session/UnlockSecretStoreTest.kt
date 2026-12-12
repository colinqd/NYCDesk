package com.nycdesk.app.session

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「记住锁屏密码」的存储语义：密文落盘、开关关闭即清除、损坏自动丢弃、解密可用才返回。
 *
 * 这些断言刻意不碰 Android Keystore（JVM 测试跑不了平台密钥）：Keystore 的职责被
 * [SecretCodec] 收成一个可替换的实现，这里用假 codec 钉住「什么时候写、什么时候清」。
 * 真正的加密算法由 `KeystoreUnlockCodec` 负责，它的错误路径统一返回 null。
 */
class UnlockSecretStoreTest {

    private class FakeCodec(private val available: Boolean = true) : SecretCodec {
        var resets = 0
            private set

        override fun encrypt(plain: ByteArray): ByteArray? =
            if (available) plain.reversedArray().map { (it + 1).toByte() }.toByteArray() else null

        override fun decrypt(blob: ByteArray): ByteArray? =
            if (available) blob.map { (it - 1).toByte() }.reversed().toByteArray() else null

        override fun reset() {
            resets += 1
        }
    }

    private class MemorySink : SecretSink {
        var blob: ByteArray? = null

        override fun read(): ByteArray? = blob
        override fun write(blob: ByteArray?) {
            this.blob = blob
        }
    }

    @Test
    fun rememberThenRecallRoundTripsAndNeverStoresPlaintext() {
        val sink = MemorySink()
        val store = UnlockSecretStore(FakeCodec(), sink) { true }

        assertTrue(store.remember("hunter2!"))

        val stored = sink.blob
        assertNotNull(stored)
        assertFalse(
            "落盘字节里不能出现口令明文",
            String(stored!!, Charsets.UTF_8).contains("hunter2!"),
        )
        assertEquals("hunter2!", store.recall())
    }

    @Test
    fun settingsOffRefusesToRememberAndClearsWhatWasAlreadyStored() {
        val sink = MemorySink()
        var enabled = true
        val store = UnlockSecretStore(FakeCodec(), sink) { enabled }
        assertTrue(store.remember("old-secret"))
        assertNotNull(sink.blob)

        enabled = false
        assertNull("开关关着时不许把旧密文再交给调用方", store.recall())
        assertNull("读取路径顺手清除旧密文", sink.blob)
        assertFalse("开关关着时 remember 必须如实返回 false", store.remember("new-secret"))
        assertNull(sink.blob)
    }

    @Test
    fun clearDropsCiphertextAndKeyMaterial() {
        val sink = MemorySink()
        val codec = FakeCodec()
        val store = UnlockSecretStore(codec, sink) { true }
        assertTrue(store.remember("secret"))
        store.clear()

        assertNull(sink.blob)
        assertNull(store.recall())
        assertEquals("关掉开关/口令被拒都要删 Keystore 里的密钥", 1, codec.resets)
    }

    @Test
    fun corruptCiphertextIsDroppedInsteadOfRetriedForever() {
        val sink = MemorySink()
        var decryptCalls = 0
        val broken = object : SecretCodec {
            override fun encrypt(plain: ByteArray): ByteArray? = plain
            override fun decrypt(blob: ByteArray): ByteArray? {
                decryptCalls += 1
                return null
            }
        }
        val store = UnlockSecretStore(broken, sink) { true }
        sink.blob = byteArrayOf(1, 2, 3)

        assertNull(store.recall())
        assertEquals(1, decryptCalls)
        assertNull("解不开的密文必须清掉，否则每次点击都要先失败一次", sink.blob)
    }

    @Test
    fun unavailableKeystoreDoesNotDegradeToPlaintextAndKeepsPreviousCiphertext() {
        val sink = MemorySink()
        val good = UnlockSecretStore(FakeCodec(), sink) { true }
        assertTrue(good.remember("known-good"))
        val previous = sink.blob

        val unavailable = UnlockSecretStore(FakeCodec(available = false), sink) { true }
        assertFalse(unavailable.remember("cannot-encrypt"))
        assertArrayEquals(previous, sink.blob)
        assertNull(unavailable.recall())
    }

    @Test
    fun defaultIsOnBecauseUserAskedForOneTimeEntry() {
        assertTrue(UnlockSecretSettings.default())
        assertTrue(UnlockSecretSettings.stateText(true).contains("直接发送"))
        assertTrue(UnlockSecretSettings.stateText(false).contains("重新输入"))
    }
}
