// NYCDesk Android 主控 —— app 模块（W4 骨架）
//
// 本卡只交付「可编译的骨架 + 纯 Kotlin 输入映射 + JVM 单测」：
// 不接视频 / FFI / 信令（W4.3 因缺注入方式决策记 BLOCKED-EXTERNAL）。
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.nycdesk.app"
    // README 未确认 minSdk/targetSdk；取 SDK 34（本机已装 platforms;android-34 + build-tools;34.0.0）。
    compileSdk = 34

    defaultConfig {
        applicationId = "com.nycdesk.app"
        minSdk = 24
        targetSdk = 34
        versionCode = 11
        versionName = "0.1.0-w15-auth-path"
    }

    buildTypes {
        release {
            isMinifyEnabled = false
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
