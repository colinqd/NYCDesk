package com.nycdesk.server

import android.content.Context
import android.content.pm.PackageInstaller
import android.content.pm.PackageManager
import android.os.Build
import com.nycdesk.server.core.ApkUpdateVerifier
import com.nycdesk.server.core.InstallSession
import com.nycdesk.server.core.InstallSessionException
import com.nycdesk.server.core.InstallSessionFactory
import com.nycdesk.server.core.UpdateFlow
import com.nycdesk.server.core.UpdateManifests
import com.nycdesk.server.core.UpdateReasons
import java.io.File
import java.net.HttpURLConnection
import java.net.URL

/**
 * 真机侧的更新依赖：HTTP、缓存文件、签名证书指纹、系统安装会话。
 *
 * 这里**只做搬运**：判定/校验/文案全在 core 里（那些能在 JVM 单测里逐条断言）。
 * 任何把"要不要装"写进这一层的改动都会让那套测试失效。
 */
class AndroidUpdateDeps(
    private val context: Context,
    baseUrl: String,
    private val installerFactory: InstallSessionFactory = PackageInstallerSessionFactory(context),
) : UpdateFlow.Deps {

    private val base = baseUrl.trim().trimEnd('/')

    override fun manifestUrl(channel: String): String = "$base/manifest.json"
    override fun channel(): String = "prod"

    override fun fetchText(url: String): String = String(fetch(url), Charsets.UTF_8)

    override fun fetchBytes(url: String): ByteArray = fetch(url)

    private fun fetch(url: String): ByteArray {
        val connection = URL(url).openConnection() as HttpURLConnection
        connection.connectTimeout = 15_000
        connection.readTimeout = 120_000
        connection.instanceFollowRedirects = true
        try {
            val code = connection.responseCode
            if (code != HttpURLConnection.HTTP_OK) {
                throw java.io.IOException("HTTP $code（$url）")
            }
            return connection.inputStream.use { it.readBytes() }
        } finally {
            connection.disconnect()
        }
    }

    override fun writeCache(bytes: ByteArray, name: String): String {
        val file = File(context.cacheDir, name)
        file.writeBytes(bytes)
        return file.absolutePath
    }

    override fun currentVersionName(): String =
        context.packageManager.getPackageInfo(context.packageName, 0).versionName ?: "0.0.0"

    override fun platform(): String? = UpdateManifests.platformForAbis(Build.SUPPORTED_ABIS.toList())

    /**
     * 从 APK 文件读签名证书的 SHA-256。用 PackageManager 解析归档，而不是自己解
     * APK Signing Block：v2/v3 签名块的解析是最容易写出"看起来验过"的那类代码。
     */
    override fun signerCertSha256(path: String): String? {
        val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            PackageManager.GET_SIGNING_CERTIFICATES
        } else {
            @Suppress("DEPRECATION")
            PackageManager.GET_SIGNATURES
        }
        val info = context.packageManager.getPackageArchiveInfo(path, flags) ?: return null
        val certificates = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            info.signingInfo?.apkContentsSigners
        } else {
            @Suppress("DEPRECATION")
            info.signatures
        } ?: return null
        val first = certificates.firstOrNull() ?: return null
        return ApkUpdateVerifier.sha256Hex(first.toByteArray())
    }

    override fun installerFactory(): InstallSessionFactory = installerFactory
}

/**
 * 系统安装会话（PackageInstaller）。
 *
 * **不调用 setRequiresUserAction(false)**：它要求 INSTALL_PACKAGES，普通 App 传了也会被
 * 系统忽略；写了反而让后来的人以为这里在静默安装。安装界面由系统弹，用户点一次「安装」。
 */
class PackageInstallerSessionFactory(private val context: Context) : InstallSessionFactory {
    override fun create(): InstallSession {
        val installer = context.packageManager.packageInstaller
        val params = PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL)
        params.setAppPackageName(context.packageName)
        val sessionId = try {
            installer.createSession(params)
        } catch (error: Exception) {
            throw InstallSessionException(UpdateReasons.INSTALL_SESSION, error)
        }
        val session = try {
            installer.openSession(sessionId)
        } catch (error: Exception) {
            runCatching { installer.abandonSession(sessionId) }
            throw InstallSessionException(UpdateReasons.INSTALL_SESSION, error)
        }
        return object : InstallSession {
            override fun write(bytes: ByteArray) {
                try {
                    session.openWrite("nycdesk-update.apk", 0, bytes.size.toLong()).use { out ->
                        out.write(bytes)
                        session.fsync(out)
                    }
                } catch (error: Exception) {
                    throw InstallSessionException(UpdateReasons.INSTALL_WRITE, error)
                }
            }

            override fun commit() {
                try {
                    session.commit(UpdateInstallReceiver.statusIntentSender(context, sessionId))
                } catch (error: Exception) {
                    throw InstallSessionException(UpdateReasons.INSTALL_COMMIT, error)
                }
            }

            override fun abandon() {
                runCatching { session.close() }
                runCatching { installer.abandonSession(sessionId) }
            }
        }
    }
}
