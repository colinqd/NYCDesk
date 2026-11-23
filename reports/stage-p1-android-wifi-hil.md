# Stage P1 · Android 真机 WiFi ADB 全面操控与测试

> 目标：在已有 USB 基线（`stage-p1-android-baseline.md`）之上，改用 **WiFi ADB** 连接 Android 真机，验证脱离 USB 后能否完成全面操控与应用链路测试。
> 结论：**WiFi ADB 连接成立，27 项操控测试全 PASS，应用内 TLS 1.3 经 WiFi 连主机信令端到端通过**。证据全部落盘。
> 设备：Redmi K40 Gaming（M2012K10C / ares），Android 13（SDK 33），WiFi `192.168.110.7/24`，SSID「绿格源」。
> 时间：2026-11-23 13:55–14:02 GMT+8。

---

## 1. 一句话结论

通过 `adb tcpip 5555` + `adb connect 192.168.110.7:5555` 建立 WiFi ADB 链路后，全程用 `-s 192.168.110.7:5555` 完成身份读取、屏幕电源、7 类输入注入、截图、应用管理、logcat、文件双向传输、TCP 往返等 **27 项测试全部 PASS**；并通过 WiFi 启动探针 APK，经 WiFi 完成 TLS 1.3 握手连到主机信令（服务端日志确认 `remote=192.168.110.7 ver=1.3`）。**WiFi 连接真机可支撑全面操控。**

---

## 2. 连接过程（关键决策与踩坑）

| 步骤 | 现象 / 决策 |
|---|---|
| ADB 工具链 | `adb` 不在 PATH；在 `%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe` 找到（v1.0.41 / 37.0.0） |
| 初始设备 | USB 在线 `fujnai5ltwequsba`，但**反复枚举**：多次 `adb devices` 一度为空，transport_id 从 1 跳到 11 —— USB 物理链路不稳，更印证该走 WiFi |
| 网络前提 | 主机 WLAN `192.168.110.228`，设备 wlan0 `192.168.110.7/24`，同网段。SSID「绿格源」 |
| MIUI 休眠坑 | 屏幕休眠会切走 ADB 接口（USB PID 从 FF48 变 FF08）。连接前先 `KEYCODE_WAKEUP` + `wm dismiss-keyguard` + `screen_off_timeout=1800000` |
| 切 TCP 模式 | `adb tcpip 5555` → `restarting in TCP mode port: 5555`。⚠ 此步必须在**单次调用内**完成「等待设备上线→唤醒→tcpip」，因设备随时可能掉线 |
| 连 WiFi | `adb connect 192.168.110.7:5555` → `connected`。设备列表出现两条：`fujnai5ltwequsba`（USB）+ `192.168.110.7:5555`（WiFi） |
| 身份确认 | WiFi 链路 `getprop` 返回 model=M2012K10C、serial=fujnai5ltwequsba、wlan0=192.168.110.7，与 USB 侧一致 |

**沙箱特有问题**：adb daemon 不跨 Bash 调用存活，WiFi 连接存在 daemon 内存里，每次新调用都要重新 `adb connect`。因此测试脚本在**单次进程**内跑完，每条命令前用 `ensure()` 保障 WiFi 传输在线。

---

## 3. 全面操控测试矩阵（27/27 PASS）

自动化脚本：`tools/hil/android_wifi_control_test.sh`；原始输出：`reports/evidence/p1-hil/android-wifi-control.txt`。全程只用 WiFi 传输 `-s 192.168.110.7:5555`。

| 组 | 测试项 | 结果 |
|---|---|---|
| 1 连接与身份 | WiFi 传输在线、型号、序列号、系统版本、ABI、WiFi IP | 6/6 PASS |
| 2 屏幕电源 | 唤醒、关键盘锁、屏幕尺寸(1080×2400)、密度(440)、电池、30min 常亮 | 6/6 PASS |
| 3 输入注入 | HOME、音量±、触摸点击(540,1200)、滑动、文本输入、BACK | 7/7 PASS |
| 4 截图 | `exec-out screencap -p` 落盘 1,059,353 字节，人工确认是高德地图实时画面（非锁屏/黑屏） | 1/1 PASS |
| 5 应用管理 | 列包、force-stop 探针、启动探针 Activity（TotalTime 301ms） | 3/3 PASS |
| 6 logcat | 读取并过滤 NYCDESK_PROBE / AndroidRuntime | 1/1 PASS |
| 7 文件传输 | push 到 /data/local/tmp + 远端读回 + pull 回主机，内容一致 | 3/3 PASS |
| 8 网络连通 | 手机→主机 TCP `192.168.110.228:39123`，标记串完整往返并收到 ACK | 1/1 PASS |
| — | **合计** | **27/27 PASS** |

### 3.1 本轮修正的三个测试脚本 bug（非产品缺陷）

首轮跑出 24 PASS / 3 FAIL，逐条定位后确认**全是测试脚本自身问题**，修正后 27/27：

1. **push/pull 路径被 MSYS 转换**：Git Bash 把 `/data/local/tmp/...` 转成 `C:\...\PortableGit/data/local/tmp`，push 到错误位置。修法：`MSYS_NO_PATHCONV=1` 保护远端路径 + `cygpath -w` 把本地路径转成 `D:/...`（原生 adb.exe 不认 `/d/`）。
2. **ping 判据错误**：手机 ping 主机 100% 丢包是 Windows 防火墙丢 ICMP（基线报告 §3 已证），不能判定 TCP 不通。改用 TCP nc 往返做判据，ICMP 降级为参考记录。
3. **TCP 监听超时**：`run()` 里的二次 `adb connect` 吃掉了监听窗口。改为先 ensure 再起监听、直接调 adb shell。

> 修正过程如实保留在证据文件里（首轮失败已写入，重跑覆盖为最终结果）；未把失败伪装成成功。

---

## 4. 应用链路端到端（经 WiFi 的 TLS 1.3）

证据：`reports/evidence/p1-hil/android-wifi-tls.txt`。单次调用内完成「起 TLS 信令 → WiFi 启动探针 → 抓 logcat → 停服务」。

- 主机信令：`signaling-windows.exe -listen 0.0.0.0:39000 -tls-cert ... -require-tls`
  → 日志 `listen=[::]:39000 ... tls=on min=1.3 pin=ef6e32d4`
- 通过 WiFi 启动探针：`adb -s 192.168.110.7:5555 shell am start ... --es host 192.168.110.228 --ei port 39000`
- 探针结果（logcat）：`RESULT=OK host=192.168.110.228:39000 proto=TLSv1.3 cipher=TLS_AES_128_GCM_SHA256`
- 服务端确认：`signaling ... tls_session remote=192.168.110.7:53112 ver=1.3`

这证明手机侧应用进程经 **WiFi** 完成 TLS 1.3 握手并被主机信令接受，复用基线同款证书（SAN 含 192.168.110.228，APK 内嵌 CA 指纹 `a04e1ddf…` 匹配）。

---

## 5. 证据清单

| 文件 | 内容 |
|---|---|
| `tools/hil/android_wifi_control_test.sh` | 27 项操控自动化测试脚本（单次进程 + ensure 重连） |
| `reports/evidence/p1-hil/android-wifi-control.txt` | 27/27 PASS 原始输出 |
| `reports/evidence/p1-hil/SCREEN/wifi-screencap.png` | WiFi 截图（高德地图实时画面，1.06MB） |
| `reports/evidence/p1-hil/SCREEN/wifi-push-test.txt` / `wifi-pull-test.txt` / `wifi-tcp-result.txt` | 文件往返与 TCP 往返产物 |
| `reports/evidence/p1-hil/android-wifi-tls.txt` | 应用内 TLS 1.3 经 WiFi 连主机信令的完整日志 |

---

## 6. 结论与边界

**已证明**
- WiFi ADB 连接稳定可建、可独立承载全部操控（身份/屏幕/输入/截图/应用/logcat/文件/网络）；
- WiFi 链路上应用内 TLS 1.3 端到端通过；
- 沙箱 daemon 隔离下用「单次进程 + ensure 重连」可稳定运行 WiFi HIL。

**未证明 / 不在本轮范围**
- 产品客户端（Flutter 工程仍未创建，`apps/android` 只有 README）；本轮操控的是**环境探针 APK + 系统 shell**；
- 产品级信令注册/配对/connect/candidate/ping/bye 全链路（属 P2）；
- MediaCodec H.264 解码、Surface 渲染、触摸/键盘注入到**产品应用**（本轮注入作用于系统/其他应用，证明输入通道可用，非产品集成）；
- 弱网、切后台、锁屏、Wi-Fi/蜂窝切换长稳；
- **USB 物理链路稳定性**：本轮 USB 反复枚举，但 WiFi 建立后不再依赖 USB；若需长期 USB 调试仍需换线/排查。

**建议（P2 起点）**：把本脚本的 WiFi 连接段固化为 `tools/hil/android_wifi_connect.sh`（含 tcpip 切换 + 唤醒 + connect），产品 APK 落地后在同一拓扑跑注册/连接/心跳，再进入 MediaCodec 与产品内输入注入。
