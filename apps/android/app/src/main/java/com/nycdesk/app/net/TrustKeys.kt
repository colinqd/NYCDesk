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

    /** 随版本发布的验签公钥。空 = 本构建不信任任何签名 manifest。 */
    private val PRODUCTION_KEYS: List<Entry> = listOf(
        // `pki/manifest-pub.pem`：P-256 SPKI（91 字节），fingerprint f844795f936e7716。
        Entry(
            keyId = "nycd-prod-2026a",
            spkiHex = "3059301306072A8648CE3D020106082A8648CE3D0301070342000408218F7921F80658" +
                "CF0DD45E21774EA5ED9FBC984369C3A50D329FA6A1E21C6A3D1CCA1200ABAFE39C0D5C2E1D" +
                "D4A275DA227B2F482F7CDBA34C37D3A0C88D7C",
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
