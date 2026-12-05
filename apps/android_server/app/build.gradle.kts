import java.io.File
import java.util.concurrent.TimeUnit

// NYCDesk 手机端服务器（NYCD-159）—— app 模块。
//
// 服务器的本体是三个 Go 进程（muxd / signaling / relay）+ 一个一次性证书工具，
// 这里只做三件事：把 Go 二进制编成 android/arm64 静态 ELF 放进 jniLibs、打包成 APK、
// 跑纯 Kotlin 单测。业务逻辑一律不写在 Android 层（见 core/ 下的说明）。
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.nycdesk.server"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.nycdesk.server"
        // 26 是前台服务 + 通知渠道的下界；再往下要补一整套兼容分支，而手机端服务器的
        // 现实形态就是一台近几年的机器。
        minSdk = 26
        targetSdk = 35
        versionCode = 1
        versionName = "0.1.0-nycd159"
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    // 关键的一条：Go 二进制必须**解压到 nativeLibraryDir**，运行时才 exec 得到。
    // Android 10 起禁止从应用数据目录 exec ELF，而 nativeLibraryDir 一直是允许的；
    // 关掉 legacy packaging 时 .so 留在 APK 里、nativeLibraryDir 为空，exec 直接 ENOENT。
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

// --- Go 二进制交叉编译 ---
//
// 四个产物（名字必须是 lib*.so：Android 只接受这个形状的 ELF 出现在 nativeLibraryDir）：
//   libnycdesk-muxd.so      server/ingress   → 8443 入口分流
//   libnycdesk-signaling.so server/signaling → 9443 信令 + STUN
//   libnycdesk-relay.so     server/signaling → 9444 中继
//   libnycdesk-cert.so      server/signaling → 首次启动生成自签证书链（cmd/devcert，仓库里既有的工具）
//
// 为什么不用 NDK / gomobile bind：CGO_ENABLED=0 的纯 Go 二进制本来就不需要 NDK，
// 静态链接、只依赖 /system/bin/linker64；进程内绑定反而要把三个进程改成一个进程，
// 那就改动了服务端拓扑（muxd 按端口把流量分给 127.0.0.1 上的两个后端）。
val repoRoot: File = rootProject.projectDir.parentFile.parentFile
val jniDir: File = file("src/main/jniLibs/arm64-v8a")
val goBinaries = mapOf(
    "libnycdesk-muxd.so" to Pair("server/ingress", "./cmd/muxd"),
    "libnycdesk-signaling.so" to Pair("server/signaling", "./cmd/signaling-linux"),
    "libnycdesk-relay.so" to Pair("server/signaling", "./cmd/relay"),
    "libnycdesk-cert.so" to Pair("server/signaling", "./cmd/devcert"),
)

val buildGoBinaries = tasks.register("buildGoBinaries") {
    group = "build"
    description = "交叉编译手机端服务器的 Go 二进制（GOOS=android GOARCH=arm64）到 jniLibs"
    inputs.files(
        fileTree(repoRoot.resolve("server")) {
            include("**/*.go", "**/go.mod", "**/go.sum")
        },
    )
    outputs.dir(jniDir)

    doLast {
        jniDir.mkdirs()
        for ((output, source) in goBinaries) {
            val moduleDir = repoRoot.resolve(source.first)
            val command = listOf(
                "go", "build", "-trimpath", "-buildvcs=false", "-ldflags=-s -w",
                "-o", File(jniDir, output).absolutePath, source.second,
            )
            val builder = ProcessBuilder(command)
                .directory(moduleDir)
                .redirectErrorStream(true)
            builder.environment()["GOOS"] = "android"
            builder.environment()["GOARCH"] = "arm64"
            builder.environment()["CGO_ENABLED"] = "0"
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
                throw GradleException(
                    "编译 ${source.second} 失败（${source.first}）：\n$outputText",
                )
            }
            logger.lifecycle("go build ${source.second} -> $output（${File(jniDir, output).length()} 字节）")
        }
    }
}

tasks.named("preBuild") {
    dependsOn(buildGoBinaries)
}

dependencies {
    testImplementation("junit:junit:4.13.2")
}
