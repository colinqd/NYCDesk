package com.nycdesk.app.net

import java.io.File

/**
 * 把「签名 manifest → 本次要用的 pins」这一段接起来（Android 端唯一取值入口）。
 *
 * 为什么单独一层而不是散在 Activity 里：地址解析（[EndpointConfig]）与信任取值
 * （[ManifestTrust]）回答的是两个不同问题——"连哪台"与"凭什么相信它是那台"。
 * 混在一起写，就会出现"地址改了、pin 忘了换"的中间态，而它的表现只是 `TLS_PIN_MISMATCH`。
 */
object TrustResolver {

    /** 上次已验证副本的文件名（与 manifest 同目录，`docs/pin-manifest.md` §8.4）。 */
    const val LAST_GOOD_FILE_NAME = "endpoint.last-good.json"

    /**
     * 取一次信任值。
     *
     * @param filesDir 应用私有目录（manifest 与副本都在这里；`adb push` 可写、无存储权限要求）
     * @param nowMs 判定时间窗用**调用方给的时钟**：单测与"跨时区"问题都靠它能复现
     */
    fun resolve(
        filesDir: File,
        nowMs: Long,
        keys: ManifestTrust.KeySet,
        devTrust: Boolean,
        bundled: ByteArray? = null,
    ): ManifestTrust.Resolved {
        val manifest = File(filesDir, EndpointConfig.CONFIG_FILE_NAME)
        return ManifestTrust.resolve(
            nowMs,
            ManifestTrust.Options(
                manifestPath = manifest,
                storePath = File(filesDir, LAST_GOOD_FILE_NAME),
                bundled = bundled,
                keys = keys,
                devTrust = devTrust,
                devDocument = if (devTrust) DevTrust.DEV_DOCUMENT else null,
            ),
        )
    }

    /**
     * 给界面/日志的一句话：来源 + 命中的 key_id + **这份身份描述的地址**。
     *
     * 为什么打地址而不是条数：出问题的永远是"这条身份属于哪台"（NYCD-143）。只报「pin=1 条」
     * 的话，配置里躺着一台局域网机器这件事在日志里完全看不见。pin 值本身仍不上日志。
     */
    fun describe(resolved: ManifestTrust.Resolved): String = buildString {
        append("身份来源：").append(resolved.source.label)
        if (resolved.verified.keyId.isNotEmpty()) {
            append(" · key_id=").append(resolved.verified.keyId)
        }
        append(" · 版本=").append(resolved.verified.version)
        append(" · 描述端点：").append(
            resolved.verified.addresses.joinToString("、").ifEmpty { "无" },
        )
        resolved.rejected?.let { append("（候选被拒：").append(it.message).append("）") }
    }
}
