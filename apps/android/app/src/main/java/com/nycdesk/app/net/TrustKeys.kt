package com.nycdesk.app.net

/**
 * 本构建内置的 manifest 验签公钥表（`docs/pin-manifest.md` §3）。
 *
 * **这里是 Android 端唯一的信任锚位置。** 生产签名密钥就位前它是空的——空表的意思是
 * "本构建不接受任何签名 manifest"，于是客户端在没有运维下发 manifest 时明确拒绝连接，
 * 而不是拿一个编译进来的 pin 连上去。
 *
 * 发版时把生产的 P-256 公钥 SPKI（91 字节 hex）填进 [PRODUCTION_KEYS]，
 * 并把作废线写进 [PRODUCTION_REVOKED]。两者都只随客户端版本更新：v1 不联网取公钥
 * （契约 §9：客户端还没有可信通道，从网络拉公钥是循环论证）。
 *
 * 开发信任值**不在这个文件里**：见 [DevTrust]（开发构建才有，且启动会打醒目告警）。
 */
object TrustKeys {

    /** 一条内置公钥：`key_id → SPKI DER（hex）`。 */
    class Entry(val keyId: String, val spkiHex: String)

    /** 随版本发布的验签公钥。空 = 本构建不信任任何签名 manifest。 */
    private val PRODUCTION_KEYS: List<Entry> = emptyList()

    /** 随版本发布的作废表：`key_id → 从哪个内容版本起作废`（签名有效也拒）。 */
    private val PRODUCTION_REVOKED: Map<String, Long> = emptyMap()

    /** 构造内置公钥表。表项从 hex 解成 DER 再交给 [ManifestTrust.Key] 校验曲线。 */
    fun keySet(): ManifestTrust.KeySet {
        val keys = PRODUCTION_KEYS.map { entry ->
            val spki = ManifestTrust.hexToBytes(entry.spkiHex)
                ?: throw IllegalStateException("内置公钥 ${entry.keyId} 的 spki_hex 不是 hex")
            ManifestTrust.Key(entry.keyId, spki)
        }
        return ManifestTrust.KeySet(keys, PRODUCTION_REVOKED)
    }
}
