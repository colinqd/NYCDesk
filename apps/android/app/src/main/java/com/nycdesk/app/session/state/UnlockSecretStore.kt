package com.nycdesk.app.session.state

/**
 * 「记住锁屏密码」（功能 1）：用户输入一次，之后点解锁按钮直接发送。
 *
 * 三条硬约束（用户 2026-12-12 的原话与 Captain 的补充口径）：
 *  1. 口令只允许以 **Android Keystore 加密后的密文** 落盘；SharedPreferences 里出现明文
 *     就算实现错误。
 *  2. 开关默认开启，用户关掉时**立刻清除**已记住的密文与 Keystore 密钥，不是只停用。
 *  3. 解锁失败（口令被拒）必须清除记忆。否则用户改过 Windows 密码之后，每一次点击都会
 *     拿着旧口令去撞账户锁定策略，而用户看不见「为什么每次都错」。
 *
 * 纯 Kotlin（零 `android.*`）：Keystore 是平台实现，由 [SecretCodec] 注入；JVM 单测用
 * 假 codec 钉住保存/读取/清除/损坏四种路径。真正的 Keystore 只在
 * `KeystoreUnlockCodec` 里碰。
 */

/** 加解密一段口令字节。返回 null = 这台设备现在做不了（Keystore 不可用/密钥失效）。 */
interface SecretCodec {
    fun encrypt(plain: ByteArray): ByteArray?
    fun decrypt(blob: ByteArray): ByteArray?

    /** 删除 Keystore 密钥。用户关掉开关时调用，避免旧密钥继续存在。 */
    fun reset() {}
}

/** 密文的落盘位置。Android 用 SharedPreferences 存 Base64；JVM 测试用内存。 */
interface SecretSink {
    fun read(): ByteArray?
    fun write(blob: ByteArray?)
}

class UnlockSecretStore(
    private val codec: SecretCodec,
    private val sink: SecretSink,
    private val enabled: () -> Boolean,
) {
    /**
     * 成功解锁之后调用。开关关着就什么都不做（也顺手清一次，防止「关掉开关那一刻没清到」）。
     *
     * 返回 true = 这次真的写进去了；false = 开关关着/加解密不可用（调用方不该报「已保存」）。
     */
    fun remember(password: String): Boolean {
        if (!enabled()) {
            clear()
            return false
        }
        if (password.isEmpty()) return false
        val plain = password.toByteArray(Charsets.UTF_8)
        // Keystore 的失败类型随 OEM/系统版本不同（KeyPermanentlyInvalidatedException、
        // ProviderException、IllegalStateException …），这里刻意把所有失败都收敛成
        // 「这次记不住」，绝不退化成明文落盘，也不把异常抛进 UI。
        val blob = runCatching { codec.encrypt(plain) }.getOrNull()
        plain.fill(0)
        if (blob == null) {
            // 加密不可用时不退化成明文落盘；也不覆盖上一次的好密文
            // （上一次的密文可能仍然可解，覆盖成空只会丢掉用户已经记住的密码）。
            return false
        }
        sink.write(blob)
        return true
    }

    /**
     * 点解锁时调用。null = 没有可用的记忆（开关关着/从未保存/密文损坏/密钥失效）。
     *
     * 密文损坏或密钥失效时顺手清掉：留着它只会让以后每一次点击都先失败一次。
     */
    fun recall(): String? {
        if (!enabled()) {
            if (sink.read() != null) clear()
            return null
        }
        val blob = sink.read() ?: return null
        val plain = runCatching { codec.decrypt(blob) }.getOrNull()
        if (plain == null) {
            clear()
            return null
        }
        return try {
            String(plain, Charsets.UTF_8)
        } finally {
            plain.fill(0)
        }
    }

    /** 清除密文与密钥。开关关闭、口令被拒、用户主动忘记都走这一条。 */
    fun clear() {
        sink.write(null)
        // 删密钥失败不影响「不再使用旧密文」：密文已经先被清掉。
        runCatching { codec.reset() }
    }
}

/**
 * 设置页那一行开关的常量。默认开启是用户点名的口径；关掉清密文见 [UnlockSecretStore.clear]。
 *
 * 标题/说明写成常量而不是散在 Activity 里：JVM 测试与设置页读同一份字，防止两处文案分叉。
 */
object UnlockSecretSettings {
    const val KEY = "unlock_remember_password"

    const val TITLE = "记住锁屏密码（加密）"
    const val NOTE = "默认开启：首次成功解锁后把密码加密存进 Android Keystore，之后点解锁直接发送；" +
        "关闭会立刻清除已记住的密码"

    fun default(): Boolean = true

    fun stateText(enabled: Boolean): String =
        if (enabled) "已开启：首次解锁成功后记住，点解锁直接发送" else "已关闭：每次解锁都要重新输入"
}
