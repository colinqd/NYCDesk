package com.nycdesk.app.net

/**
 * 本构建内置的 manifest 验签公钥表（`docs/pin-manifest.md` §3）。
 *
 * **这里是 Android 端唯一的信任锚位置。** 空表的意思是"本构建不接受任何签名 manifest"，
 * 于是客户端在没有运维下发 manifest 时明确拒绝连接，而不是拿一个编译进来的 pin 连上去。
 *
 * 公钥来源是仓库里的 `pki/manifest-pub.pem`（公开物；签名私钥永不进仓库），
 * 对应 `pki/manifest.json`（随包内置成 `assets/endpoint.manifest.json`，见 [BUNDLED_MANIFEST_ASSET]）。
 * 两者必须同时更新：换签名私钥=换 `key_id`=必须发版。
 *
 * 两者都只随客户端版本更新：v1 不联网取公钥（契约 §9：客户端还没有可信通道，从网络拉公钥是循环论证）。
 *
 * 开发信任值**不在这个文件里**：见 [DevTrust]（开发构建才有，且启动会打醒目告警）。
 */
object TrustKeys {

    /** 随包内置的签名 manifest（`pki/manifest.json` 的副本；`MainActivity.loadTrust()` 读它）。 */
    const val BUNDLED_MANIFEST_ASSET = "endpoint.manifest.json"

    /** 一条内置公钥：`key_id → SPKI DER（hex）`。 */
    class Entry(val keyId: String, val spkiHex: String)

    /**
     * 随版本发布的验签公钥。空 = 本构建不信任任何签名 manifest。
     *
     * 只放 [pki/manifest-pub.pem] 那一把。旧 key `nycd-prod-2026a` 的私钥已丢失，
     * 无法再签发新文档，因此**不再留在表里**——它在这里只会多一条没人能轮换的信任路径。
     */
    private val PRODUCTION_KEYS: List<Entry> = listOf(
        // `pki/manifest-pub.pem`：P-256 SPKI（91 字节），fingerprint 4f897f560fb8bba4。
        Entry(
            keyId = "nycd-prod-2026b",
            spkiHex = "3059301306072A8648CE3D020106082A8648CE3D0301070342000420B7859CDEFC3A81" +
                "B5570080F29BCFF5F1643ABDB42E2FCF865893F446400B0E1CA895C05F64DEC348832CC5D4" +
                "26DFC2F32322D62A5A7D650AC44B7B2AFE9B23",
        ),
    )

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
