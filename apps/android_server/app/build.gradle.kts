import java.io.File
import java.util.Properties
import java.util.concurrent.TimeUnit

// NYCDesk 手机端服务器（NYCD-159）—— app 模块。
//
// 服务器的本体是三个 Go 进程（muxd / signaling / relay）+ 一个一次性证书工具，
// 这里只做三件事：把 Go 二进制编成 arm64 + armeabi-v7a 两套 ELF 放进 jniLibs、
// 打包成 APK、跑纯 Kotlin 单测。业务逻辑一律不写在 Android 层（见 core/ 下的说明）。

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// 版本号的唯一真源是仓库根 VERSION：APK 的 versionName 与四个 Go 二进制的
// main.version 都从它来。分开写两份的后果是「App 说是 0.4.1、内嵌的服务器说 0.4.0」，
// 而升级判定正是拿这两个数比。
val appVersion: String = NycdVersion.text(File(rootProject.projectDir.parentFile.parentFile, "VERSION"))

/**
 * 发布签名：从环境变量指向的 properties 文件读（键与 Android 工具链一致：
 * storeFile / storePassword / keyAlias / keyPassword）。
 *
 * 三条硬规则：
 *  - 变量没设 → release **未签名**并打一条醒目警告，**绝不退回 debug 签名**
 *    （debug 包能被装，但钉表里没有调试证书的指纹，装上去也永远升不了级 —— 那是最坏的一种"看起来有包"）；
 *  - 密钥与密码不进仓库、不进构建产物目录，只在这一层被读；
 *  - properties 里的 storeFile 若是相对路径，相对该 properties 文件所在的目录解析。
 */
val keystorePropertiesPath: String? = System.getenv("NYCDESK_KEYSTORE_PROPERTIES")?.takeIf { it.isNotBlank() }
val keystoreProperties: Properties? = keystorePropertiesPath?.let { path ->
    val file = File(path)
    if (!file.isFile) {
        throw GradleException("NYCDESK_KEYSTORE_PROPERTIES 指向的文件不存在：$path")
    }
    Properties().apply { file.inputStream().use { load(it) } }
}
val keystoreFile: File? = keystoreProperties?.getProperty("storeFile")?.let { raw ->
    val candidate = File(raw)
    if (candidate.isAbsolute) candidate else File(File(keystorePropertiesPath!!).absoluteFile.parentFile, raw)
}
if (keystoreProperties == null) {
    logger.warn(
        "!! release APK 将【未签名】：没有设置 NYCDESK_KEYSTORE_PROPERTIES。" +
            "更新通道只认正式发布证书的指纹，未签名/debug 签名的包装上去也升不了级。",
    )
}

android {
    namespace = "com.nycdesk.server"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.nycdesk.server"
        // 21（Android 5.0）：用户要把服务器装在老手机上（2026-12-06 要求）。
        // 21 是 AGP 8.x 支持的下界，也是绝大多数「还能开机」的老安卓机的下界。
        minSdk = 21
        targetSdk = 35
        // versionCode 由 semver 推导（buildSrc/NycdVersion.kt）：major*10000+minor*100+patch。
        // 系统只认这个数做"能不能装"，所以它不能靠人记着改。
        versionCode = NycdVersion.code(appVersion)
        versionName = appVersion
    }

    signingConfigs {
        if (keystoreProperties != null && keystoreFile != null) {
            create("release") {
                storeFile = keystoreFile
                storePassword = keystoreProperties.getProperty("storePassword")
                keyAlias = keystoreProperties.getProperty("keyAlias")
                keyPassword = keystoreProperties.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release")
        }
    }

    // 关键的一条：Go 二进制必须**解压到 nativeLibraryDir**，运行时才 exec 得到。
    // Android 10 起禁止从应用数据目录 exec ELF，而 nativeLibraryDir 一直是允许的；
    // 关掉 legacy packaging 时 .so 留在 APK 里、nativeLibraryDir 为空，exec 直接 ENOENT。
    // （21-25 上 extractNativeLibs 本来就默认 true，这里显式钉住是为了新系统一致。）
    packaging {
        jniLibs {
            useLegacyPackaging = true
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    testOptions {
        unitTests.isReturnDefaultValues = true
    }

    lint {
        // NewApi 是本卡的主要验收手段（minSdk 21 上任何 23+/24+/26+ 的调用都要被点名），
        // 所以 lint 必须参与构建而不能只当报告看。
        abortOnError = true
        checkReleaseBuilds = false
    }
}

// 单测 worker JVM 的参数与 apps/android 同理：本机提交上限只剩 1GB 出头，
// 默认的 G1 一次就要预留 467MB，失败后外部只看到「daemon disappeared」。
tasks.withType<Test>().configureEach {
    maxHeapSize = "512m"
    minHeapSize = "64m"
    jvmArgs(
        "-XX:+UseSerialGC",
        "-XX:MaxMetaspaceSize=256m",
        "-XX:ReservedCodeCacheSize=64m",
    )
}

// --- Go 二进制交叉编译（两套 ABI）---
//
// 四个产物 × 两个 ABI。名字必须是 lib*.so：Android 只接受这个形状的 ELF 出现在
// nativeLibraryDir（APK 里其它位置的 ELF 从 Android 10 起一律拒绝 exec）。
//
//   libnycdesk-muxd.so      server/ingress   → 8443 入口分流
//   libnycdesk-signaling.so server/signaling → 9443 信令 + STUN
//   libnycdesk-relay.so     server/signaling → 9444 中继
//   libnycdesk-cert.so      server/signaling → 首次启动生成自签证书链（既有 cmd/devcert）
//
// 两套 ABI 的差别不是「多编一遍」这么简单（2026-12-06 实测）：
//   * arm64：`CGO_ENABLED=0 GOOS=android GOARCH=arm64` 直接出 PIE，解释器 /system/bin/linker64；
//   * arm  ：**`GOOS=android GOARCH=arm` 在 CGO_ENABLED=0 下根本编不出来**
//            （"android/arm requires external (cgo) linking"），而 `GOOS=linux` 的解释器是
//            /lib/ld-linux-armhf.so.3，Android 上 exec 会 ENOENT。所以 32 位必须用 NDK 的
//            armv7a-linux-androideabi<minSdk>-clang 走 cgo 外部链接。
val repoRoot: File = rootProject.projectDir.parentFile.parentFile
val androidMinSdk = 21

data class GoAbi(
    val abi: String,
    val goarch: String,
    val goarm: String?,
    /** 32 位 arm 必须 cgo + NDK；arm64 用纯 Go 交叉编译（不需要 NDK）。 */
    val needsNdk: Boolean,
)

val goAbis = listOf(
    GoAbi("arm64-v8a", "arm64", null, needsNdk = false),
    GoAbi("armeabi-v7a", "arm", "7", needsNdk = true),
)

val goBinaries = mapOf(
    "libnycdesk-muxd.so" to Pair("server/ingress", "./cmd/muxd"),
    "libnycdesk-signaling.so" to Pair("server/signaling", "./cmd/signaling-linux"),
    "libnycdesk-relay.so" to Pair("server/signaling", "./cmd/relay"),
    "libnycdesk-cert.so" to Pair("server/signaling", "./cmd/devcert"),
)

/** 找 NDK：ANDROID_NDK_HOME → <sdk>/ndk 下最大版本 → local.properties 的 sdk.dir。 */
fun resolveNdk(): File? {
    System.getenv("ANDROID_NDK_HOME")?.let { if (File(it).isDirectory) return File(it) }
    val sdkCandidates = listOfNotNull(
        System.getenv("ANDROID_SDK_ROOT"),
        System.getenv("ANDROID_HOME"),
        File(rootProject.projectDir, "local.properties").takeIf { it.isFile }?.let { file ->
            file.readLines()
                .firstOrNull { it.trim().startsWith("sdk.dir=") }
                ?.substringAfter("sdk.dir=")
                ?.trim()
        },
    )
    for (sdk in sdkCandidates) {
        val ndkRoot = File(sdk, "ndk")
        if (!ndkRoot.isDirectory) continue
        val versions = ndkRoot.listFiles()?.filter { it.isDirectory }?.sortedBy { it.name }
        versions?.lastOrNull()?.let { return it }
    }
    return null
}

fun hostTag(): String {
    val os = System.getProperty("os.name").lowercase()
    return when {
        os.contains("win") -> "windows-x86_64"
        os.contains("mac") -> "darwin-x86_64"
        else -> "linux-x86_64"
    }
}

val buildGoBinaries = tasks.register("buildGoBinaries") {
    group = "build"
    description = "交叉编译手机端服务器的 Go 二进制（arm64 + armeabi-v7a）到 jniLibs"
    inputs.files(
        fileTree(repoRoot.resolve("server")) {
            include("**/*.go", "**/go.mod", "**/go.sum")
        },
    )
    goAbis.forEach { outputs.dir(file("src/main/jniLibs/${it.abi}")) }

    doLast {
        val ndk = if (goAbis.any { it.needsNdk }) {
            resolveNdk() ?: throw GradleException(
                "32 位 arm 需要 NDK（android/arm 只能用 cgo 外部链接）。装好 NDK 后设 " +
                    "ANDROID_NDK_HOME，或放在 <sdk>/ndk/<version>/ 下再重试。",
            )
        } else {
            null
        }
        for (abi in goAbis) {
            val dir = file("src/main/jniLibs/${abi.abi}")
            // 先清空：上一次构建残留的旧二进制混进 APK 比没有更糟（版本对不上、ABI 也不对）。
            dir.deleteRecursively()
            dir.mkdirs()
            for ((output, source) in goBinaries) {
                val moduleDir = repoRoot.resolve(source.first)
                val command = listOf(
                    "go", "build", "-trimpath", "-buildvcs=false",
                    "-ldflags=-s -w -X main.version=$appVersion",
                    "-o", File(dir, output).absolutePath, source.second,
                )
                val builder = ProcessBuilder(command)
                    .directory(moduleDir)
                    .redirectErrorStream(true)
                val env = builder.environment()
                env["GOOS"] = "android"
                env["GOARCH"] = abi.goarch
                abi.goarm?.let { env["GOARM"] = it }
                if (abi.needsNdk) {
                    val suffix = if (hostTag().startsWith("windows")) ".cmd" else ""
                    val ccName = "armv7a-linux-androideabi$androidMinSdk-clang$suffix"
                    val cc = File(ndk!!, "toolchains/llvm/prebuilt/${hostTag()}/bin/$ccName")
                    if (!cc.isFile) {
                        throw GradleException(
                            "NDK 里没有 $ccName（${cc.absolutePath}）：NDK 版本太旧或 host 后缀不对",
                        )
                    }
                    env["CGO_ENABLED"] = "1"
                    env["CC"] = cc.absolutePath
                } else {
                    env["CGO_ENABLED"] = "0"
                }
                val process = try {
                    builder.start()
                } catch (error: java.io.IOException) {
                    throw GradleException(
                        "找不到 go 命令（PATH 里没有）。手机端服务器的二进制必须在出包机上编，" +
                            "装好 Go 1.22+ 后重试；APK 里不提交二进制。",
                    )
                }
                val outputText = process.inputStream.bufferedReader().readText()
                process.waitFor(10, TimeUnit.MINUTES)
                if (process.exitValue() != 0) {
                    throw GradleException("编译 ${source.second}（${abi.abi}）失败：\n$outputText")
                }
                logger.lifecycle(
                    "go build ${source.second} [${abi.abi}] -> $output（${File(dir, output).length()} 字节）",
                )
            }
        }
    }
}

tasks.named("preBuild") {
    dependsOn(buildGoBinaries)
}

dependencies {
    testImplementation("junit:junit:4.13.2")
    // org.json 在 android.jar 里只是桩：JVM 单测调用会抛 "not mocked"。清单解析是
    // 纯 Kotlin 逻辑，测试要用真的实现，而不是给整套测试打开 returnDefaultValues
    // （那会把其它所有 Android API 的静默空值也一起放进来）。
    testImplementation("org.json:json:20180813")
}
