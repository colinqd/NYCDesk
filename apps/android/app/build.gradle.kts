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
        versionCode = 1
        versionName = "0.1.0-w4"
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

dependencies {
    testImplementation("junit:junit:4.13.2")
}
