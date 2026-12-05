// NYCDesk 手机端服务器（NYCD-159）—— 根构建脚本。
//
// AGP 8.7.3 + Kotlin 1.9.22：与 apps/android 同一组版本，原因只有一个——本机 Gradle 缓存里
// 已有这两套产物，换版本要联网拉插件，而这条链路的重点不在构建工具链。
plugins {
    id("com.android.application") version "8.7.3" apply false
    id("org.jetbrains.kotlin.android") version "1.9.22" apply false
}
