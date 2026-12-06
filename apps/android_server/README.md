# NYCDesk 手机端服务器（NYCD-159）

把信令 / 中继 / 入口分流原样搬到手机上，让一台 Android 手机就能当 NYCDesk 的服务器
（用户 2026-12-05：「我是用手机做服务器，所以给我信令服务器的 Android 版 apk」）。

这个目录**只做打包与包装**：服务端代码一行没改（`server/signaling`、`server/ingress`
的协议语义、日志口径、参数全部保持原样），连证书工具也复用仓库里既有的 `cmd/devcert`（它本来就是「生成自签证书链并输出 pin」）。

## 拓扑（与生产完全相同，只是全在一台手机上）

```
客户端 ──8443──► muxd（首字节/SNI 分流）
                   ├─ 中继前导 ──► relay    127.0.0.1:9444
                   └─ 其余 TLS  ──► signaling 127.0.0.1:9443
STUN 3478/udp（alternate 3479，绑不上就只跑主端口）
```

## 构建

```bash
cd apps/android_server
./scripts/build_native.sh          # 可选：只编 Go 二进制（两套 ABI）
./gradlew :app:assembleDebug       # 编 APK（preBuild 会先交叉编译八个 .so）
```

产物：`app/build/outputs/apk/debug/app-debug.apk`。

前提：出包机上有 `go`（1.22+）与 Android SDK（platforms;android-35、build-tools;34+），
**32 位 arm 还需要 NDK**（任选一个版本，放在 `<sdk>/ndk/<version>/` 或设 `ANDROID_NDK_HOME`）。
Gradle 任务在缺 `go`/缺 NDK 时会直接失败并说明原因，不会产出一个「少了某个 ABI」的 APK。

## 两套 ABI（minSdk 21）

| ABI | 编译方式 | 解释器 |
|---|---|---|
| `arm64-v8a` | `CGO_ENABLED=0 GOOS=android GOARCH=arm64`（纯 Go 交叉编译，不需要 NDK） | `/system/bin/linker64` |
| `armeabi-v7a` | `CGO_ENABLED=1 GOOS=android GOARCH=arm GOARM=7 CC=<NDK>/armv7a-linux-androideabi21-clang` | `/system/bin/linker` |

为什么 32 位必须拉 NDK：`GOOS=android GOARCH=arm` 在 `CGO_ENABLED=0` 下**编不出来**
（`android/arm requires external (cgo) linking`），而改用 `GOOS=linux` 得到的解释器是
`/lib/ld-linux-armhf.so.3`，Android 上 exec 直接 `ENOENT`。arm64 则相反：纯 Go 就能出 PIE。

## 二进制怎么跑（为什么是 `lib*.so`）

四个二进制都是 PIE 可执行文件（arm64 纯 Go 交叉编译，32 位走 NDK 的 clang），不需要 gomobile。
Android 10 起禁止从应用数据目录 exec ELF（W^X），而 `nativeLibraryDir` 一直是允许的，
所以它们以 `lib<name>.so` 的名字打进 `jniLibs/<abi>/`，并用
`packaging.jniLibs.useLegacyPackaging = true` 保证安装时**解压**到磁盘（否则它们留在
APK 里，`nativeLibraryDir` 是空的，exec 直接 ENOENT）。运行时用 `ProcessBuilder` 起，
stdout/stderr 收进 App 内的 200 行环形缓冲。

## 证书与指纹

- 首次启动调 `libnycdesk-cert.so`（= 仓库既有的 `cmd/devcert` → `internal/secure/devcert`）生成
  **自签 CA + 叶子证书链**，写到应用私有目录 `files/tls/`（`ca.pem` / `server.pem` / `server.key` / `server.pin`）。
- 之后**只复用不重建**。界面显示的指纹 = `ca.pem` 的 SPKI SHA-256（64 位小写 hex），
  与客户端 `TlsPin.spkiPin` / Go `secure.FingerprintSPKI` 同一算法：
  钉的是**签发叶子的 CA**（D-053），所以叶子续期不需要重配客户端。
- `server.pin` 丢了按 `ca.pem` 重算，**不换证书**；只有 `ca.pem`/`server.pem`/`server.key`
  缺失才会重新生成（那时指纹会变，界面会明确提示客户端要重填）。

## 界面上有什么

启动/停止、本机地址（IPv4/IPv6，带是否为局域网/公网/运营商 NAT 的标注）、可复制的证书指纹、
四个端口、日志尾巴 200 行、以及蜂窝网络（CGNAT）下「外网连不进来」的明确提示。

## 保活与可观测性（2026-12-06 现场「周期性掉线」之后补齐）

四层保活，缺一层都会在某个厂商 ROM 上表现为「服务器自己没了」：

1. 前台服务（`specialUse`）+ 常驻通知 —— 进程不被冻结；
2. `PARTIAL_WAKE_LOCK` —— 锁屏后 CPU 不睡；
3. `WIFI_MODE_FULL_HIGH_PERF` —— Wi-Fi 射频不休眠。**只持 CPU 锁时射频照样省电，
   路由器那一侧的 NAT 表项会过期，外面看到的是 `ECONNREFUSED`（路由器回 RST），
   而手机上的服务一直活着** —— 这是本卡最可能的现场原因；
4. `START_STICKY` + `onTaskRemoved` 里的延时自重启（AlarmManager + `RestartReceiver`）。

所有锁由 `core/ServerLocks` 统一管理，停止时逐把释放；`ServerLocksTest` 逐条断言
「停止后没有锁还持有」（漏放一把锁 = 用户关了服务器手机还在发热）。

日志（500 行环形缓冲）里固定有这些事件，掉线时截图即可归因：

| 事件 | 含义 |
|---|---|
| `event=service_create` / `service_start_command` / `service_destroy` | 服务生命周期（含 sdk/model） |
| `event=service_recreated_by_system` | START_STICKY 把它从死亡里拉回来了 |
| `event=service_restart_scheduled` / `service_restart_fired` / `service_restart_failed` | 划掉任务后的自重启链路 |
| `event=component_exit name=… exit=…` | 某个 Go 进程退出（带退出码与当时状态） |
| `event=network_available` / `network_lost` / `network_changed` | 网络跳变时刻（判断「服务没了」还是「手机掉网了」） |
| `lock cpu(wake) 已持有` / `锁 … 已释放` | 每把锁的拿与放 |
| `event=service_alive uptime=…min restarts=…` | 每 5 分钟一条心跳 |

界面上还有一行「已连续运行 X 分钟 · 服务重建 N 次」；地址列表每一行都可点复制
（`192.168.1.x:8443`），同网段直连是个位数毫秒，比绕公网强得多。

## 已知边界（如实口径）

- **蜂窝网络下大概率不能被外网连入**：运营商给的是 `100.64.0.0/10` 的 NAT 地址，没有公网 IPv4；
  只有在同一局域网、或运营商分配了公网 IPv6（入口用 `[::]` 绑定时）才能被远程连到。
- **真机未验证（DEFERRED）**：本仓库的 CI 机器与开发机没有授权测试机，装包与真机验收
  由用户完成，判据见 `reports/NYCD-159.md`。
- **Android 5.0-7.1（API 21-25）的差异**（代码里都按版本分叉，单测按 21/23/26/33/35 钉住）：
  没有通知渠道（用优先级代替）、只能 `startService` 而不是 `startForegroundService`、
  没有「忽略电池优化」设置页（只能去系统的自启动/受保护应用名单手动加）、
  没有运行时权限（安装时一次给全）。
