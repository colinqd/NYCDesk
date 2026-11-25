// NYCDesk Android 主控 —— 根构建脚本（W4 骨架）
//
// AGP 8.7.3 + Kotlin 1.9.22 是本机 Gradle 缓存里已存在的组合；
// JDK 21（Android Studio JBR）满足 AGP 8.x 的 JDK 17+ 要求。
plugins {
    id("com.android.application") version "8.7.3" apply false
    id("org.jetbrains.kotlin.android") version "1.9.22" apply false
}
