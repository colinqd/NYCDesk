// NYCDesk 手机端服务器（NYCD-159）—— Gradle 设置。
//
// 为什么是独立工程而不是 apps/android 里的第二个 module：主控端 App 与被控端服务器是两种
// 完全不同生命周期的东西（一个要连别人、一个要被别人连），装在同一台手机上时它们的
// applicationId、前台服务类型、权限集合都不该互相拖累；合在一个 APK 里会让「只想当服务器」
// 的机器被强制授予主控端的权限。
//
// 仓库顺序与 apps/android 保持一致：本机 maven.google.com 超时，阿里云镜像在前，
// google()/mavenCentral() 保留为回落。
pluginManagement {
    repositories {
        maven { url = uri("https://maven.aliyun.com/repository/google") }
        maven { url = uri("https://maven.aliyun.com/repository/gradle-plugin") }
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        maven { url = uri("https://maven.aliyun.com/repository/google") }
        maven { url = uri("https://maven.aliyun.com/repository/public") }
        google()
        mavenCentral()
    }
}

rootProject.name = "nycdesk-android-server"
include(":app")
