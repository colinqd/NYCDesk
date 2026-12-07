// NYCDesk Android 主控 —— app 模块（W4 骨架）
//
// 本卡只交付「可编译的骨架 + 纯 Kotlin 输入映射 + JVM 单测」：
// 不接视频 / FFI / 信令（W4.3 因缺注入方式决策记 BLOCKED-EXTERNAL）。
import java.io.File
import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

/**
 * 版本号的唯一来源是仓库根的 `VERSION`（现在是 `0.4.0`）。
 *
 * 为什么推导放在这里而不是手改两个数字：versionName 与 versionCode 曾经各自写死，
 * 结果同一个包在设置页、安装器、服务端日志里叫三个不同的版本。规则只有一条：
 * `major*10000 + minor*100 + patch`（0.4.0 → 400），够用到 999.99.99，
 * 也与 Android 的 versionCode 上限（2100000000）留足余量。
 *
 * `apps/android_server` 由另一条线接同一份推导 —— 不要在那里另写一种算法。
 */
fun nycdeskVersionName(): String =
    rootProject.projectDir.parentFile.parentFile.resolve("VERSION").readText().trim()

fun nycdeskVersionCode(name: String): Int {
    val nums = name.split(".").map { it.trim().toIntOrNull() ?: 0 }
    require(nums.size >= 3) { "VERSION 必须是 major.minor.patch 形式，实际是「$name」" }
    val (major, minor, patch) = nums
    require(major < 1000 && minor < 100 && patch < 100) { "VERSION 超出推导上限（999.99.99）：$name" }
    return major * 10000 + minor * 100 + patch
}

val nycdeskVersion = nycdeskVersionName()

/**
 * 发布签名：**只从环境变量指向的 properties 文件读**，密钥与口令永远不进仓库。
 *
 * 变量未设 / 文件不存在 / 四个字段不全 → release 产物**保持未签名**，并打一条警告。
 * 为什么不退回 debug 签名：那会让「发出去的包能被谁替换」这件事变得看不出来 ——
 * 调试签名的 APK 任何持有 debug keystore 的人都能签一个覆盖它。
 */
val keystorePropsFile: File? =
    System.getenv("NYCDESK_KEYSTORE_PROPERTIES")?.takeIf { it.isNotBlank() }?.let { File(it) }

val keystoreProps = Properties().apply {
    if (keystorePropsFile?.isFile == true) {
        keystorePropsFile.inputStream().use { load(it) }
    }
}

val releaseSigningReady: Boolean = listOf("storeFile", "storePassword", "keyAlias", "keyPassword")
    .all { !keystoreProps.getProperty(it).isNullOrBlank() }

/** 只有真的在出 release 包时才唠叨；跑单测时不要每条命令都刷一条警告。 */
val releaseBuilding: Boolean = gradle.startParameter.taskNames.any {
    it.contains("ssemble", ignoreCase = true) || it.contains("undle", ignoreCase = true)
}

if (!releaseSigningReady && releaseBuilding) {
    logger.warn(
        "!!! release 产物将【未签名】：环境变量 NYCDESK_KEYSTORE_PROPERTIES 未指向可用的 " +
            "keystore.properties（storeFile/storePassword/keyAlias/keyPassword）。" +
            "不会退回 debug 签名 —— 调试签名的包任何人都能替换。",
    )
}

android {
    namespace = "com.nycdesk.app"
    // README 未确认 minSdk/targetSdk；取 SDK 34（本机已装 platforms;android-34 + build-tools;34.0.0）。
    compileSdk = 34

    defaultConfig {
        applicationId = "com.nycdesk.app"
        minSdk = 24
        targetSdk = 34
        // 唯一来源：仓库根 VERSION（推导规则见文件头）。
        versionCode = nycdeskVersionCode(nycdeskVersion)
        versionName = nycdeskVersion
    }

    signingConfigs {
        if (releaseSigningReady) {
            create("release") {
                val declared = File(keystoreProps.getProperty("storeFile").trim())
                // properties 里的相对路径按 properties 文件所在目录解析（与 keytool 的习惯一致）。
                storeFile = if (declared.isAbsolute) declared
                    else File(keystorePropsFile?.parentFile, declared.path)
                storePassword = keystoreProps.getProperty("storePassword")
                keyAlias = keystoreProps.getProperty("keyAlias")
                keyPassword = keystoreProps.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            if (releaseSigningReady) {
                signingConfig = signingConfigs.getByName("release")
                logger.info("release 签名：来自 NYCDESK_KEYSTORE_PROPERTIES（${keystoreProps.getProperty("keyAlias")}）")
            }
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
        // 单测只跑纯 Kotlin 逻辑，不 mock Android 框架返回值。
        unitTests.isReturnDefaultValues = true
    }
}

// 单测 worker JVM 的启动参数。注意 worker JVM 由「新 fork 的 Gradle 守护进程」拉起，
// gradle.properties 里的 jvmargs 管不到它，它自己带一套默认参数。本开发机提交上限只剩
// 1GB 出头（见 gradle.properties 头注释），默认参数里 G1 一个 region 一次就要 467MB，
// 于是 mmap 失败、连带把 Gradle 守护进程一起带走，外部只看到「daemon disappeared」。
// 这里把回收器换成 Serial 并固定小堆 —— 纯 Kotlin 单测用不了几十兆。
tasks.withType<Test>().configureEach {
    maxHeapSize = "512m"
    minHeapSize = "64m"
    jvmArgs(
        "-XX:+UseSerialGC",
        "-XX:MaxMetaspaceSize=256m",
        "-XX:ReservedCodeCacheSize=64m",
    )
}

dependencies {
    testImplementation("junit:junit:4.13.2")
}
