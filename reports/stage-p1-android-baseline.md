# Stage P1 · Android 真机基线（Redmi K40 Gaming ↔ Windows 主机）

> 目标：在 **Android 手机 + 现有 Win 主机** 上补真机基线，不等到 P2 客户端落地才发现环境问题。
> 结论：**USB/adb 已打通，手机 → Win 主机的 TCP 与 TLS 1.3 证书链均实测通过**；并额外用无 Gradle 构建链产出探针 APK，在真机上完成安装、启动与 TLS 1.3 自检（§5）。产品级信令/画面链路仍属 P2，本次不伪造。
> 证据：`reports/evidence/p1-hil/android-baseline.txt`、`android_tls_probe.go`、`android-apk-install.txt`。

## 1. 设备基线

| 项 | 值 |
|---|---|
| 型号 | Redmi K40 Gaming（`M2012K10C`，代号 `ares`） |
| 厂商 / 品牌 | Xiaomi / Redmi |
| 系统 | Android 13（SDK 33），`V816.0.4.0.TKJCNXM`，`user` 构建，`ro.debuggable=0` |
| 安全补丁 | 2024-03-01 |
| ABI | `arm64-v8a, armeabi-v7a, armeabi` |
| 内核 | Linux 4.14.186 aarch64 |
| 屏幕 | 1080×2400，density 440 |
| 电池 | 89%，充电中，30.3℃ |
| 存储 | /data 226G，可用 131G |
| Wi-Fi | `192.168.110.7/24` |
| 序列号 | `fujnai5ltwequsba` |
| adb 状态 | `device`（已授权） |

## 2. USB / adb 连接过程（真机实况）

| 阶段 | 现象 | 处理 |
|---|---|---|
| 初连 | `USB\VID_0000&PID_0002` Code 43「设备描述符请求失败」，约 6s 反复枚举；`adb devices` 为空 | 排除软件重枚举（管理员 disable/enable 仍失败）；换线/直插机身口 |
| 开启调试 + MTP | 枚举为 `USB\VID_2717&PID_FF48` 复合设备；`MI_01=ADB Interface`（WINUSB，OK）、`MI_00=WPD` | 手机弹窗允许调试 |
| 授权后 | `fujnai5ltwequsba device product:ares model:M2012K10C` | 基线采集通过 |

经验：**Code 43 循环是数据链路问题，不是“USB 调试开关”**；开关打开后仍失败时优先换数据线、绕开 Hub。

## 3. 手机 → Win 主机 网络可达性

| 测试 | 结果 | 说明 |
|---|---|---|
| `ping 192.168.110.228` | 3 发 0 收，100% 丢包 | Windows 防火墙默认丢弃 ICMP，**不能据此判定 TCP 不通** |
| TCP `192.168.110.228:39000`（toybox nc 明文） | ✅ 到达服务端 | 服务端日志 `remote=192.168.110.7:50620`，首字节 `0x68` 被 `TLS_PLAINTEXT_REJECTED` |
| `adb reverse tcp:39000 tcp:39000` | ✅ 建立（`UsbFfs`） | USB 旁路可用 |
| TCP `127.0.0.1:39000`（reverse 明文） | ✅ 到达服务端 | `remote=127.0.0.1:50248`，EOF |

结论：同网段 Wi-Fi 方向入站 TCP 可用，Windows 防火墙未拦截签名服务端口；USB reverse 也可作为演示/调试旁路。

## 4. TLS 1.3 证书链与握手（Android 侧发起）

Android 自带无 `openssl`/`curl`，使用一个只做握手的 arm64 Go 探针（源码见 `reports/evidence/p1-hil/android_tls_probe.go`，不属于产品代码）。

服务端：`signaling-windows.exe -listen 0.0.0.0:39000 -tls-min 1.3 -require-tls`，开发证书 SAN=`localhost,127.0.0.1,192.168.110.228`，pin 前缀 `ef6e32d4`。

| 路径 | 结果 |
|---|---|
| Wi-Fi `192.168.110.228:39000`，SNI=`192.168.110.228` | ✅ `ver=304`（TLS 1.3），`TLS_AES_128_GCM_SHA256`，CA 校验通过 |
| USB reverse `127.0.0.1:39001 → 39000`，SNI=`127.0.0.1` | ✅ `ver=304`，同上 |

服务端对应日志：

```
tls_session remote=192.168.110.7:50676 ver=1.3
tls_session remote=127.0.0.1:55865 ver=1.3
```

踩坑记录：首次用 `GOOS=linux GOARCH=arm64 -buildmode=pie` 构建的静态 PIE 在 Android 上 `exec` 报 `No such file or directory`（Linux 动态解释器路径不存在）。改用 **NDK 27 + `aarch64-linux-android33-clang` + `CGO_ENABLED=1`、`GOOS=android`** 构建后通过。

## 5. 探针 APK 构建 + 真机安装自检

本机没有 Gradle/Flutter，因此用 Android SDK 自带的工具链手工打包一个**仅用于环境自检**的探针 APK（不属于产品代码）：

```
aapt2 link -> javac -> d8 -> jar uf classes.dex -> zipalign -f 4 -> apksigner sign
```

| 项 | 值 |
|---|---|
| 构建脚本 | [`tools/hil/build_android_probe.ps1`](../tools/hil/build_android_probe.ps1) |
| 源码 | [`tools/hil/android_probe/AndroidManifest.xml`](../tools/hil/android_probe/AndroidManifest.xml)、[`MainActivity.java`](../tools/hil/android_probe/src/com/nycdesk/probe/MainActivity.java) |
| 包名 / 版本 | `com.nycdesk.probe` / `0.1.0`（versionCode 1） |
| 签名 | debug keystore，apksigner v3 校验通过 |
| 产物 | `build/android-probe/nycdesk-probe.apk`（12757 bytes，sha256 `81666FCA…2C31D1D`） |
| 探针行为 | 读取 intent `host`/`port`，用 assets 里的 CA 建 TrustManager，TLS 1.3 + HTTPS 主机名校验，结果写 logcat `NYCDESK_PROBE` |

真机结果（2026-11-23 13:24，设备 `fujnai5ltwequsba`）：

```
[install] adb install -r -t
Performing Incremental Install
Performing Streamed Install
Success

[run] adb shell am start -W -n com.nycdesk.probe/.MainActivity --es host 192.168.110.228 --ei port 39000
11-23 13:24:25.958 I NYCDESK_PROBE: START NYCDesk Android Probe;model=M2012K10C;android=13 (sdk 33);abi=arm64-v8a;target=192.168.110.228:39000;;
11-23 13:24:25.988 I NYCDESK_PROBE: RESULT=OK host=192.168.110.228:39000 proto=TLSv1.3 cipher=TLS_AES_128_GCM_SHA256

[server] signaling 2026/11/23 13:24:24 tls_session remote=192.168.110.7:51506 ver=1.3
```

同一次运行还记录了冷启动耗时 `LaunchState: COLD / TotalTime: 162ms`（13:10 那轮 `aapt2/d8/apksigner` 链路一致的重复验证）。

**MIUI / adb 注意事项**

- 屏幕休眠会切走 ADB 接口：USB 枚举从 `PID_FF48` 变为 `PID_FF08`，`adb devices` 变空，安装报 `no devices/emulators found`。脚本在安装前会 `KEYCODE_WAKEUP` + `wm dismiss-keyguard` + `svc power stayon usb`，并把 `screen_off_timeout` 拉长到 30 分钟。
- `adb start-server`/`kill-server` 会把提示写到 stderr，PowerShell `$ErrorActionPreference=Stop` 下会被当成异常；脚本已局部切到 `Continue`。
- Windows 上 adb 守护进程会继承 stdout 句柄，脚本末尾 `adb kill-server` 保证自动化调用方能正常拿到退出码。

**验证边界**：探针只证明「APK 可构建/可安装/可启动 + 应用进程内能完成 TLS 1.3 握手」，不代表产品信令协议栈已接入。

## 6. 复现命令

```powershell
# 设备与系统
adb devices -l
adb shell getprop ro.product.model
adb shell getprop ro.build.version.release
adb shell getprop ro.product.cpu.abilist

# 网络
adb shell ping -c 3 192.168.110.228
adb shell "echo hello | toybox nc -w 3 192.168.110.228 39000"
adb reverse tcp:39000 tcp:39000

# TLS 探针（构建见 android_tls_probe.go 头部注释）
adb push tlsprobe_android_arm64 /data/local/tmp/nycdesk_tlsprobe
adb shell chmod 755 /data/local/tmp/nycdesk_tlsprobe
adb push ca.pem /data/local/tmp/nycdesk_ca.pem
adb shell /data/local/tmp/nycdesk_tlsprobe 192.168.110.228:39000 192.168.110.228 /data/local/tmp/nycdesk_ca.pem
```

## 7. 本次能下结论 / 不能下结论

**已证明**

- 手机 USB 调试、adb 授权、MTP 复合设备正常；
- 手机与 Win 主机同网段 TCP 可达（Wi-Fi 与 USB reverse 双路径）；
- 手机侧能完成 TLS 1.3 握手并通过 CA 校验，Win 主机信令服务端确认 `ver=1.3`；
- 无 Gradle/Flutter 条件下可构建、签名、安装、启动探针 APK，且 APK 进程内 TLS 1.3 握手成功。

**仍不能证明（缺产品客户端，属 P2）**

- 信令注册/配对码查询/connect/candidate/ping/bye 的 **Android 客户端** 全链路；
- MediaCodec H.264 解码、Surface 渲染、触摸/键盘注入；
- 弱网、切后台、锁屏、Wi-Fi/蜂窝切换下的长稳；
- `apps/android` 仍只有 README，未创建 Flutter 工程；本次安装的只是 `com.nycdesk.probe` 环境探针。

## 8. 后续建议（P2 起点）

1. 先落 Flutter 工程骨架 + Android 清单（INTERNET / 前台服务 / 相机或录屏权限按 v1 口径）。
2. 把 §6 的四步纳入 `tools/hil` 的 Android 冒烟脚本，CI 无设备时自动 skip。
3. P2 首个 APK 产出后，用本轮同样的拓扑（Wi-Fi 192.168.110.0/24 + USB reverse）跑注册/查询/连接/心跳，再进入 MediaCodec 与输入注入。
