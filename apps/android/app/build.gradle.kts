// NYCDesk Android —— app 模块（主控端 + 被控端）
//
// 纯 Kotlin + Android 平台 API（MediaCodec / SurfaceView / AccessibilityService / Keystore），
// 不加载 native 库；协议走 `protocol/schema` 的手写 Kotlin 镜像，JVM 单测见 `src/test`。
import java.io.File
import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

/**
 * 版本号的唯一来源是仓库根的 `VERSION`（现在是 `0.6.2`）。
 *
 * 规则与 `apps/android_server/buildSrc/src/main/kotlin/NycdVersion.kt` **逐条相同**
 * （那边是 NYCD-162 为服务端 App 写的，注释里就写着「NYCD-163 要给主控 App 用同一套规则」）：
 * `versionCode = major*10000 + minor*100 + patch`，三段各 0..99，不许前导零，预发布后缀不参与。
 * 两份实现暂时各在一处（两个模块是各自独立的 Gradle 工程，没有共享 buildSrc 的位置），
 * **改一处必须改另一处**；合并成一份要动工程结构，归 NYCD-162 那个批次的收口。
 *
 * 为什么不在本文件里另写一种「宽松」版本：`0.4.0-rc.1` 在宽松规则下会算出 400（与正式版撞车），
 * 而 Android 的升级判定只看 versionCode —— 撞车就是「预发布版永远升不到正式版」。
 */
fun nycdeskVersionName(): String {
    val file = rootProject.projectDir.parentFile.parentFile.resolve("VERSION")
    require(file.isFile) { "找不到版本文件：$file（仓库根 VERSION 是唯一真源）" }
    return file.readText().trim().also {
        require(it.isNotEmpty()) { "$file 是空的" }
    }
}

fun nycdeskVersionCode(name: String): Int {
    val core = name.substringBefore('-').substringBefore('+')
    val parts = core.split('.')
    require(parts.size == 3) { "版本「$name」不是 MAJOR.MINOR.PATCH" }
    require(parts.all { part -> part.all(Char::isDigit) && (part.length == 1 || part[0] != '0') }) {
        "版本「$name」含前导零或非数字段"
    }
    val numbers = parts.map { part ->
        part.toIntOrNull()?.takeIf { it in 0..99 }
            ?: error("版本「$name」的段「$part」必须是 0..99 的整数（versionCode 规则）")
    }
    return numbers[0] * 10_000 + numbers[1] * 100 + numbers[2]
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
        // Robolectric 需要真实资源与 View 测量（键盘面板的布局/渲染测试）。
        unitTests.isIncludeAndroidResources = true
    }
}

// Robolectric 的 android-all 产物**不在 Gradle 依赖图里**：测试运行期由它自己的
// MavenArtifactFetcher 现下（落到 ~/.m2），而 CI 的 actions/cache 只缓存 ~/.gradle。
// 于是每次运行都要重下 150MB，打嗝时的表现不是「下载失败」，而是十几条用例报
// IOException/FileNotFoundException —— 看起来像代码回归，只能靠重跑（NYCD-252 B5 附项）。
//
// 修法：把运行期下载变成**构建期解析**（走 ~/.gradle 缓存，CI 里已经缓存好），再拷成
// Robolectric 的离线目录布局（<artifactId>-<version>.jar）；测试 JVM 只读这个目录，
// 运行期联网因此不可能发生（缺产物就红在这一步，而不是红在用例里）。
//
// 版本号来自 Robolectric 4.13 对 `@Config(sdk = [34])` 的选择：升 Robolectric 或改那个
// sdk 时要跟着改；改错了在 prewarm 的解析阶段就会报出坐标，不会伪装成用例失败。
val robolectricRuntimeDeps: Configuration = configurations.create("robolectricRuntimeDeps") {
    isCanBeConsumed = false
    isCanBeResolved = true
}
dependencies {
    robolectricRuntimeDeps("org.robolectric:android-all-instrumented:14-robolectric-10818077-i6")
}

val robolectricDepsDir = layout.buildDirectory.dir("ci/robolectric-deps")
val prewarmRobolectricDeps = tasks.register<Copy>("prewarmRobolectricDeps") {
    description = "把 Robolectric 的运行期 android-all 产物解析进离线目录（CI 的预热步骤）"
    from(robolectricRuntimeDeps)
    into(robolectricDepsDir)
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
    // 测试期不许联网：Robolectric 只从离线目录取产物。依赖 prewarm 是为了让
    // `./gradlew :app:testDebugUnitTest` 在干净树上也能一条命令跑通（开发机不必记得先预热）。
    dependsOn(prewarmRobolectricDeps)
    systemProperty("robolectric.offline", "true")
    systemProperty("robolectric.dependency.dir", robolectricDepsDir.get().asFile.absolutePath)
    // Robolectric 沙箱启动会把 Conscrypt 插到 JVM 全局 JCA provider 第 1 位且从不恢复
    // （AndroidTestEnvironment：removeProvider("BC") + insertProviderAt(OpenSSLProvider, 1)）。
    // 同一个 worker JVM 里执行序排在任何 Robolectric 类之后的 TLS 用例从此拿到 Conscrypt 的
    // SSLContext —— ALPN 读回空、SRP 被对端关闭，就是 CI 上 30 条 net 用例的确定性红（NYCD-458）。
    // 类执行序本地与 CI 不同、worker 还会跨次构建复用，所以修在状态本身：OFF 档不做这次插入；
    // 现有 Robolectric 用例只建视图/prefs、不做 TLS，沙箱内 TLS 行为变化对它们无影响。
    systemProperty("robolectric.conscryptMode", "OFF")
}

dependencies {
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.robolectric:robolectric:4.13")
    testImplementation("androidx.test:core:1.6.1")
}
