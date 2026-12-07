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
import com.nycdesk.server.core.UpdateTlsPin
import com.nycdesk.server.core.UpdateTlsPinException
import java.io.File
import java.io.FileNotFoundException
import java.net.HttpURLConnection
import java.net.URL
import java.security.cert.X509Certificate
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.HostnameVerifier
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLException
import javax.net.ssl.SSLSocketFactory
import javax.net.ssl.TrustManager
import javax.net.ssl.X509TrustManager

/**
 * 真机侧的更新依赖：HTTP、缓存文件、签名证书指纹、系统安装会话。
 *
 * 这里**只做搬运**：判定/校验/文案全在 core 里（那些能在 JVM 单测里逐条断言）。
 * 任何把"要不要装"写进这一层的改动都会让那套测试失效。
 */
class AndroidUpdateDeps(
    private val context: Context,
    baseUrl: String,
    pins: List<String> = UpdatePinAssets.load(context),
    private val installerFactory: InstallSessionFactory = PackageInstallerSessionFactory(context),
) : UpdateFlow.Deps {

    private val base = baseUrl.trim().trimEnd('/')

    /**
     * 只认钉表的 TLS 工厂（pin **取代**链校验，与客户端 TlsPin 同一口径）。
     *
     * 不用系统根校验：私有 CA 不在系统根里，叠一层只会让"证书过期/主机名对不上"这类
     * 与身份无关的原因混进失败里。空钉表在这里第一次握手时抛 PIN_MISSING。
     */
    private val socketFactory: SSLSocketFactory = pinnedSocketFactory(pins)

    override fun manifestUrl(channel: String): String = "$base/manifest.json"
    override fun channel(): String = "prod"

    override fun fetchText(url: String): String = String(fetch(url), Charsets.UTF_8)

    override fun fetchBytes(url: String): ByteArray = fetch(url)

    private fun fetch(url: String): ByteArray {
        val connection = URL(url).openConnection() as HttpsURLConnection
        connection.connectTimeout = 15_000
        connection.readTimeout = 120_000
        connection.instanceFollowRedirects = true
        connection.sslSocketFactory = socketFactory
        // pin 把身份绑定到具体公钥上，主机名不再承担身份判定（按 IP 直连的部署里
        // SAN 常常只有 127.0.0.1，要求主机名等于让 pin 通不过）。
        connection.hostnameVerifier = HostnameVerifier { _, _ -> true }
        try {
            val code = connection.responseCode
            if (code != HttpURLConnection.HTTP_OK) {
                throw java.io.IOException("HTTP $code（$url）")
            }
            return connection.inputStream.use { it.readBytes() }
        } catch (error: SSLException) {
            // JSSE 会把 TrustManager 抛的异常包进 SSLHandshakeException：身份类错误必须
            // 原样浮出来，否则界面只会说"连不上更新服务器"，而真正的原因被洗掉了。
            throw unwrapPinFailure(error) ?: error
        } finally {
            connection.disconnect()
        }
    }

    private fun pinnedSocketFactory(pins: List<String>): SSLSocketFactory {
        val manager = object : X509TrustManager {
            override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) = Unit
            override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
            override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                UpdateTlsPin.require(chain?.toList(), pins)
            }
        }
        val sslContext = SSLContext.getInstance("TLS")
        sslContext.init(null, arrayOf<TrustManager>(manager), null)
        return sslContext.socketFactory
    }

    private fun unwrapPinFailure(error: Throwable): UpdateTlsPinException? {
        var current: Throwable? = error
        while (current != null) {
            if (current is UpdateTlsPinException) {
                return current
            }
            current = current.cause
        }
        return null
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
 * 钉表来源：随包 assets 的 `update-pins.txt`。
 *
 * 为什么不是写死在 Kotlin 里：pin 是**部署事实**，轮换 CA 时要换的是这个文件；
 * 写进源码会让"改一个字符串就发版"变成常规操作，也会被 trustpin 门禁盯上
 * （生产源码里不许出现硬编码 pin）。文件缺失 = 空钉表 = 通道关闭，不是"跳过校验"。
 */
object UpdatePinAssets {
    const val ASSET = "update-pins.txt"

    fun load(context: Context): List<String> = try {
        context.assets.open(ASSET).use { UpdateTlsPin.parse(it.readBytes().toString(Charsets.UTF_8)) }
    } catch (missing: FileNotFoundException) {
        emptyList()
    }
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
