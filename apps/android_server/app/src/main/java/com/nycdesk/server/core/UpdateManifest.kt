package com.nycdesk.server.core

import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject

/**
 * 升级清单（与 Go 的 `internal/upgrademanifest` 同一份契约，见 docs/signaling-upgrade.md）。
 *
 * 这一层只做**纯函数**判定：解析、平台选择、版本比较、最低可升级版本。网络、下载、
 * 拉起安装器都在调用方。这样"该不该装"可以在一台没有手机的机器上逐条测，
 * 而不是等到用户点了按钮才发现判定错了。
 */
data class UpdateArtifact(
    val platform: String,
    val url: String,
    val sha256: String,
    val size: Long,
)

data class UpdateManifest(
    val schema: Int,
    val channel: String,
    val version: Semver,
    val minFromVersion: Semver,
    val artifacts: List<UpdateArtifact>,
    val signaturePresent: Boolean,
)

/** 拒绝原因。这些字符串会出现在日志与界面上，也是脚本分流的依据 —— 不许改成中文句子。 */
object UpdateReasons {
    const val MANIFEST_MALFORMED = "manifest_malformed"
    const val MANIFEST_UNREACHABLE = "manifest_unreachable"
    const val CHANNEL_MISMATCH = "channel_mismatch"
    const val PLATFORM_MISMATCH = "platform_mismatch"
    const val VERSION_REGRESSION = "version_regression"
    const val TOO_OLD_TO_UPGRADE = "too_old_to_upgrade"
    const val BAD_SHA256 = "bad_sha256"
    const val BAD_SIGNATURE = "bad_signature"
    const val NO_PINNED_CERT = "no_pinned_release_cert"

    // 更新服务器本身的身份（TLS pin）。与"包好不好"分开：这几条说明连接的对象不对，
    // 一条字节都不该下载，更不该塞进安装器。
    const val TLS_PIN_MISMATCH = "tls_pin_mismatch"
    const val TLS_CHAIN_INCOMPLETE = "tls_chain_incomplete"
    const val TLS_PIN_MISSING = "tls_update_pin_missing"

    // 安装阶段的失败（PackageInstaller 会话）。与校验失败分开：这三条是系统/存储问题，
    // 重试或清理空间有意义；校验失败重试一万次也不会好。
    const val INSTALL_SESSION = "install_session_failed"
    const val INSTALL_WRITE = "install_write_failed"
    const val INSTALL_COMMIT = "install_commit_failed"
    const val INSTALL_ABANDONED = "install_abandoned"
}

data class UpdateRejection(val reason: String, val detail: String)

sealed class UpdateCheck {
    data class UpgradeAvailable(val manifest: UpdateManifest, val artifact: UpdateArtifact) : UpdateCheck()
    data class UpToDate(val version: Semver) : UpdateCheck()
    data class Rejected(val rejection: UpdateRejection) : UpdateCheck()
}

/** semver 2.0.0 的可比较形式。与 Go 侧同一条规则：build metadata 不参与比较。 */
data class Semver(
    val major: Int,
    val minor: Int,
    val patch: Int,
    val pre: List<String> = emptyList(),
) : Comparable<Semver> {
    override fun compareTo(other: Semver): Int {
        if (major != other.major) return major.compareTo(other.major)
        if (minor != other.minor) return minor.compareTo(other.minor)
        if (patch != other.patch) return patch.compareTo(other.patch)
        // 有预发布段的版本小于同号正式版（1.0.0-rc1 < 1.0.0）。
        if (pre.isEmpty() && other.pre.isEmpty()) return 0
        if (pre.isEmpty()) return 1
        if (other.pre.isEmpty()) return -1
        for (index in 0 until minOf(pre.size, other.pre.size)) {
            val left = pre[index]
            val right = other.pre[index]
            if (left == right) continue
            val leftNumeric = left.all { it.isDigit() }
            val rightNumeric = right.all { it.isDigit() }
            return when {
                leftNumeric && rightNumeric -> left.toInt().compareTo(right.toInt())
                // 数字段的优先级低于字母段（semver §11 规则 4）。
                leftNumeric -> -1
                rightNumeric -> 1
                else -> left.compareTo(right)
            }
        }
        return pre.size.compareTo(other.pre.size)
    }

    override fun toString(): String =
        "$major.$minor.$patch" + if (pre.isEmpty()) "" else "-" + pre.joinToString(".")
}

object UpdateManifests {
    private val platformNames = setOf("linux-amd64", "linux-arm64", "android-arm64", "android-armv7")
    private val sha256Pattern = Regex("^[0-9a-f]{64}$")
    private val versionPattern = Regex("^(\\d+)\\.(\\d+)\\.(\\d+)(?:-([0-9A-Za-z.-]+))?(?:\\+[0-9A-Za-z.-]+)?$")

    /**
     * 严格解析：缺字段、非法平台、非 https、坏 sha256 一律拒绝，不做"尽量理解"。
     *
     * 未知字段**不**拒绝（与 Go 侧相反，理由写在这里）：Android 端的信任根是 APK 的
     * 签名证书指纹，清单里多一个字段既改不了安装哪个包，也改不了"谁签的"。Go 侧拒绝未知
     * 字段是为了让"新字段必须升 schema"可执行；这边没有那份签名，严格只会把未来版本挡死。
     */
    fun parse(json: String): Pair<UpdateManifest?, UpdateRejection?> {
        val root = try {
            JSONObject(json)
        } catch (error: JSONException) {
            return null to UpdateRejection(UpdateReasons.MANIFEST_MALFORMED, "不是合法 JSON：${error.message}")
        }
        fun text(field: String): String? {
            if (!root.has(field) || root.isNull(field)) return null
            return root.optString(field, "").takeIf { it.isNotEmpty() }
        }
        val schema = root.optInt("schema", -1)
        if (schema != 1) return null to reject("schema 只认 1（收到 $schema）")
        val channel = text("channel") ?: return null to reject("缺少 channel")
        if (channel != "prod" && channel != "beta") return null to reject("channel 只认 prod|beta（收到 $channel）")
        val version = text("version")?.let { parseVersion(it) }
            ?: return null to reject("version 缺省或不是 semver")
        val minFrom = text("min_from_version")?.let { parseVersion(it) }
            ?: return null to reject("min_from_version 缺省或不是 semver")
        if (minFrom > version) return null to reject("min_from_version 高于 version")
        text("released_at") ?: return null to reject("缺少 released_at")
        val rawArtifacts = root.optJSONArray("artifacts") ?: return null to reject("缺少 artifacts")
        if (rawArtifacts.length() == 0) return null to reject("artifacts 为空")
        val artifacts = ArrayList<UpdateArtifact>(rawArtifacts.length())
        val seen = HashSet<String>()
        for (index in 0 until rawArtifacts.length()) {
            val raw = rawArtifacts.optJSONObject(index) ?: return null to reject("artifacts[$index] 不是对象")
            val platform = raw.optString("platform", "")
            if (platform !in platformNames) return null to reject("artifacts[$index].platform=$platform 不在已知平台表里")
            if (!seen.add(platform)) return null to reject("artifacts 重复声明平台 $platform")
            val url = raw.optString("url", "")
            if (!url.startsWith("https://")) return null to reject("artifacts[$index].url 必须是 https")
            val digest = raw.optString("sha256", "")
            if (!sha256Pattern.matches(digest)) return null to reject("artifacts[$index].sha256 必须是 64 位小写 hex")
            val size = raw.optLong("size", 0)
            if (size <= 0) return null to reject("artifacts[$index].size 必须为正")
            artifacts += UpdateArtifact(platform, url, digest, size)
        }
        val signature = text("signature")
        return UpdateManifest(
            schema = schema,
            channel = channel,
            version = version,
            minFromVersion = minFrom,
            artifacts = artifacts,
            signaturePresent = !signature.isNullOrEmpty(),
        ) to null
    }

    fun parseVersion(text: String): Semver? {
        val match = versionPattern.matchEntire(text) ?: return null
        val major = number(match.groupValues[1]) ?: return null
        val minor = number(match.groupValues[2]) ?: return null
        val patch = number(match.groupValues[3]) ?: return null
        val pre = match.groupValues[4].takeIf { it.isNotEmpty() }?.split('.') ?: emptyList()
        // 数字段不许有前导零：否则 "01" 与 "1" 谁大没有共识（semver 2.0.0 §9）。
        if (pre.any { it.all(Char::isDigit) && number(it) == null }) return null
        return Semver(major, minor, patch, pre)
    }

    private fun number(text: String): Int? {
        if (text.isEmpty() || (text.length > 1 && text[0] == '0')) return null
        return text.toIntOrNull()
    }

    private fun reject(detail: String) = UpdateRejection(UpdateReasons.MANIFEST_MALFORMED, detail)

    /** 按 ABI 优先级取平台名：arm64 设备优先拿 arm64 包，否则退回 32 位。 */
    fun platformForAbis(abis: List<String>): String? = when {
        abis.any { it == "arm64-v8a" } -> "android-arm64"
        abis.any { it == "armeabi-v7a" || it == "armeabi" } -> "android-armv7"
        else -> null
    }

    /**
     * 判定该不该升级。当前版本来自 `BuildConfig.VERSION_NAME`（与仓库根 VERSION 同源）。
     *
     * 低于当前版本是**拒绝**而不是"不升级"：清单回退要么是发布机拿错了文件，要么是
     * 有人在试探降级。两者都需要人看一眼，静默忽略会让"为什么版本回退了"永远查不到。
     */
    fun evaluate(
        manifest: UpdateManifest,
        currentVersion: String,
        platform: String?,
        channel: String,
    ): UpdateCheck {
        val current = parseVersion(currentVersion)
            ?: return rejected(UpdateReasons.MANIFEST_MALFORMED, "当前版本 \"$currentVersion\" 不是 semver")
        if (channel.isNotEmpty() && manifest.channel != channel) {
            return rejected(UpdateReasons.CHANNEL_MISMATCH, "清单 channel=${manifest.channel}，请求 $channel")
        }
        if (platform == null) {
            return rejected(UpdateReasons.PLATFORM_MISMATCH, "本机 ABI 不支持（既无 arm64-v8a 也无 armeabi-v7a）")
        }
        val artifact = manifest.artifacts.firstOrNull { it.platform == platform }
            ?: return rejected(
                UpdateReasons.PLATFORM_MISMATCH,
                "清单里没有 $platform（只有 ${manifest.artifacts.joinToString(",") { it.platform }}）",
            )
        return when {
            current < manifest.version -> UpdateCheck.UpgradeAvailable(manifest, artifact)
            current == manifest.version -> UpdateCheck.UpToDate(current)
            else -> rejected(
                UpdateReasons.VERSION_REGRESSION,
                "清单 ${manifest.version} < 当前 $current",
            )
        }.let { result ->
            if (result is UpdateCheck.UpgradeAvailable && current < manifest.minFromVersion) {
                rejected(
                    UpdateReasons.TOO_OLD_TO_UPGRADE,
                    "当前 $current < min_from_version ${manifest.minFromVersion}（需要先重装）",
                )
            } else {
                result
            }
        }
    }

    fun rejected(reason: String, detail: String): UpdateCheck =
        UpdateCheck.Rejected(UpdateRejection(reason, detail))
}
