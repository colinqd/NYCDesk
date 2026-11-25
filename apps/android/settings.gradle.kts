// NYCDesk Android 主控 —— Gradle 设置（骨架，W4）
//
// 仓库顺序：本机 maven.google.com 超时（见 apps/android/README.md），
// 因此把阿里云 Google 镜像放在前面；google()/mavenCentral() 保留为回落。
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

rootProject.name = "nycdesk-android"
include(":app")
