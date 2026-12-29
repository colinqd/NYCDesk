package com.nycdesk.app.crypto

import android.content.SharedPreferences
import android.util.Base64
import com.nycdesk.app.session.state.SecretSink

/**
 * 密文落盘：SharedPreferences 里只出现 Base64 的密文，不出现口令明文。
 *
 * 单独一层而不是在 Activity 里拼 `putString`：这样「落盘内容是什么」只有一个地方可读，
 * 也让 JVM 单测完全不需要 Android 的 SharedPreferences。
 */
class SharedPrefsSecretSink(
    private val prefs: SharedPreferences,
    private val key: String = KEY,
) : SecretSink {

    override fun read(): ByteArray? {
        val encoded = prefs.getString(key, null) ?: return null
        return runCatching { Base64.decode(encoded, Base64.NO_WRAP) }.getOrNull()
    }

    override fun write(blob: ByteArray?) {
        val editor = prefs.edit()
        if (blob == null) {
            editor.remove(key)
        } else {
            editor.putString(key, Base64.encodeToString(blob, Base64.NO_WRAP))
        }
        editor.apply()
    }

    companion object {
        const val KEY = "unlock_password_ciphertext"
    }
}
