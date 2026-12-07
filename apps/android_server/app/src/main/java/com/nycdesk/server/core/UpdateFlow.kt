package com.nycdesk.server.core

/**
 * 更新流程里"用户能看到什么"。
 *
 * 这一层单独成文件、且不许出现 Android API：用户看到的每一句话都要能在 JVM 单测里
 * 逐条断言，尤其是"安装需要你点一下"—— 普通 App 无法静默安装，把这句话藏起来
 * 就是误导（用户会以为点了按钮就该自己装好）。
 */
object UpdateTexts {
    const val CHANNEL_DISABLED = "更新通道未启用（本构建没有内置发布签名证书）"

    /** 拒绝原因 → 用户文案。key 与 Linux 侧的原因码逐字相同，未知码有兜底文案。 */
    fun forReason(reason: String): String = when (reason) {
        UpdateReasons.MANIFEST_MALFORMED -> "更新清单格式不对，已停止（请找发布方）"
        UpdateReasons.MANIFEST_UNREACHABLE -> "连不上更新服务器，稍后再试"
        UpdateReasons.CHANNEL_MISMATCH -> "这个安装包不属于当前发布渠道"
        UpdateReasons.PLATFORM_MISMATCH -> "没有适配这台手机的安装包"
        UpdateReasons.VERSION_REGRESSION -> "服务器上的版本比本机旧，已拒绝降级"
        UpdateReasons.TOO_OLD_TO_UPGRADE -> "本机版本太旧，需要先重新安装一次新版本"
        UpdateReasons.BAD_SHA256 -> "安装包内容与清单不一致，已中止（不是网络问题）"
        UpdateReasons.BAD_SIGNATURE -> "安装包不是官方发布证书签的，已拒绝"
        UpdateReasons.NO_PINNED_CERT -> CHANNEL_DISABLED
        UpdateReasons.TLS_PIN_MISMATCH -> "更新服务器的证书不是官方 CA 签发的，已拒绝（可能有人在中间）"
        UpdateReasons.TLS_CHAIN_INCOMPLETE -> "更新服务器没有随链发出签发 CA，无法核对身份（部署问题，请找发布方）"
        UpdateReasons.TLS_PIN_MISSING -> "本安装包没有内置更新服务器的 pin，更新通道关闭"
        ApkReasons.SIZE_MISMATCH -> "安装包下载不完整，请重试"
        UpdateReasons.INSTALL_SESSION -> "系统安装会话创建失败"
        UpdateReasons.INSTALL_WRITE -> "写入安装包失败（存储空间不足？）"
        UpdateReasons.INSTALL_COMMIT -> "提交安装失败（系统拒绝了这次安装）"
        UpdateReasons.INSTALL_ABANDONED -> "安装被取消"
        else -> "更新失败（$reason）"
    }

    /**
     * 安装前的提示。**必须**包含"你点一下"这四个字：系统会弹确认框，
     * 而普通 App 在 API 26+ 上即使调 setRequiresUserAction(false) 也不会被采纳。
     */
    fun installPrompt(version: String): String =
        "已下载 $version 并校验通过。系统会弹出安装界面，需要你点一下「安装」才生效。"

    fun upToDate(version: String): String = "已是最新版本（$version）"

    fun downloadProgress(bytes: Long, total: Long): String =
        if (total <= 0) "正在下载（${bytes / 1024} KiB）"
        else "正在下载 ${bytes * 100 / total}%（${bytes / 1024}/${total / 1024} KiB）"
}

/** 更新流程的结果，界面只读这一个值。 */
sealed class UpdateOutcome {
    data class UpToDate(val version: String) : UpdateOutcome()
    data class Available(val version: String) : UpdateOutcome()

    /** 已经交给系统安装器；needsUserAction 永远是 true（普通 App 无法静默安装）。 */
    data class InstallStarted(val version: String, val needsUserAction: Boolean) : UpdateOutcome()
    data class Rejected(val reason: String, val text: String) : UpdateOutcome()
    data class Failed(val reason: String, val text: String) : UpdateOutcome()
}

/** 安装会话：把"写字节 + 提交"抽出来，流程单测就不需要真机。 */
interface InstallSession {
    fun write(bytes: ByteArray)
    fun commit()
    fun abandon()
}

interface InstallSessionFactory {
    fun create(): InstallSession
}

/**
 * 安装器。它**不**尝试静默安装：`setRequiresUserAction(false)` 在普通 App 上会被
 * 系统忽略（需要 INSTALL_PACKAGES，只有 device-owner/系统应用有），所以我们只把
 * "已下载、已校验、请确认"这条如实交给用户。
 */
class UpdateInstaller(private val factory: InstallSessionFactory) {

    fun install(payload: ByteArray): UpdateOutcome {
        var session: InstallSession? = null
        return try {
            session = factory.create()
            session.write(payload)
            session.commit()
            UpdateOutcome.InstallStarted(version = "", needsUserAction = true)
        } catch (error: InstallSessionException) {
            runCatching { session?.abandon() }
            val reason = error.reason
            UpdateOutcome.Failed(reason, UpdateTexts.forReason(reason))
        } catch (error: Exception) {
            runCatching { session?.abandon() }
            UpdateOutcome.Failed(UpdateReasons.INSTALL_COMMIT, UpdateTexts.forReason(UpdateReasons.INSTALL_COMMIT))
        }
    }
}

/** 安装会话的分类错误：会话创建/写入/提交三种失败在界面上处置不同。 */
class InstallSessionException(val reason: String, cause: Throwable? = null) : Exception(cause)

/**
 * 检查更新 → 下载 → 校验 → 交给系统安装器。所有外部依赖注入，单测用假实现跑完整链路。
 *
 * 顺序上先把"该不该更新"判完再下载：版本回退/平台不匹配的清单不该浪费用户流量。
 */
class UpdateFlow(
    private val deps: Deps,
    private val pinnedSigners: Set<String> = ApkUpdatePolicy.pinnedSignerSha256,
) {
    interface Deps {
        fun manifestUrl(channel: String): String
        fun channel(): String
        fun fetchText(url: String): String
        fun fetchBytes(url: String): ByteArray
        fun writeCache(bytes: ByteArray, name: String): String
        fun currentVersionName(): String
        fun platform(): String?

        /** 从 APK 文件里读签名证书 SHA-256（小写 hex）；读不到返回 null。 */
        fun signerCertSha256(path: String): String?

        /** 系统安装会话（真机上是 PackageInstaller；单测里是假实现）。 */
        fun installerFactory(): InstallSessionFactory
    }

    fun run(): UpdateOutcome {
        if (pinnedSigners.isEmpty()) {
            // 与 ApkUpdatePolicy 的语义一致：空钉表 = 通道关闭，不是"跳过校验"。
            return UpdateOutcome.Rejected(UpdateReasons.NO_PINNED_CERT, UpdateTexts.CHANNEL_DISABLED)
        }
        val channel = deps.channel()
        val json = try {
            deps.fetchText(deps.manifestUrl(channel))
        } catch (error: UpdateTlsPinException) {
            // 身份错误必须与网络错误分开报：说"连不上"会让用户一直重试一个
            // 永远不会成功的连接，也让现场失去"有人在中间"这个信号。
            return UpdateOutcome.Rejected(error.reason, UpdateTexts.forReason(error.reason))
        } catch (error: Exception) {
            return UpdateOutcome.Failed(UpdateReasons.MANIFEST_UNREACHABLE, UpdateTexts.forReason(UpdateReasons.MANIFEST_UNREACHABLE))
        }
        val (manifest, parseRejection) = UpdateManifests.parse(json)
        if (manifest == null) {
            val rejection = parseRejection ?: UpdateRejection(UpdateReasons.MANIFEST_MALFORMED, "unknown")
            return UpdateOutcome.Rejected(rejection.reason, UpdateTexts.forReason(rejection.reason))
        }
        when (val check = UpdateManifests.evaluate(manifest, deps.currentVersionName(), deps.platform(), channel)) {
            is UpdateCheck.UpToDate -> return UpdateOutcome.UpToDate(check.version.toString())
            is UpdateCheck.Rejected ->
                return UpdateOutcome.Rejected(check.rejection.reason, UpdateTexts.forReason(check.rejection.reason))
            is UpdateCheck.UpgradeAvailable -> {
                val bytes = try {
                    deps.fetchBytes(check.artifact.url)
                } catch (error: UpdateTlsPinException) {
                    return UpdateOutcome.Rejected(error.reason, UpdateTexts.forReason(error.reason))
                } catch (error: Exception) {
                    return UpdateOutcome.Failed(
                        UpdateReasons.MANIFEST_UNREACHABLE,
                        UpdateTexts.forReason(UpdateReasons.MANIFEST_UNREACHABLE),
                    )
                }
                val path = deps.writeCache(bytes, "update-${check.manifest.version}.apk")
                val signer = deps.signerCertSha256(path)
                when (val verification = ApkUpdateVerifier.verify(check.artifact, bytes, signer, pinnedSigners)) {
                    is ApkVerification.Rejected ->
                        return UpdateOutcome.Rejected(
                            verification.rejection.reason,
                            UpdateTexts.forReason(verification.rejection.reason),
                        )
                    ApkVerification.Ok -> Unit
                }
                val installed = UpdateInstaller(deps.installerFactory()).install(bytes)
                return when (installed) {
                    is UpdateOutcome.InstallStarted -> installed.copy(version = check.manifest.version.toString())
                    else -> installed
                }
            }
        }
    }
}
