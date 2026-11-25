# Android P2P 心跳保活修复 · 真机验收（g4a/heartbeat-fix）

- 执行者：android-agent；日期：2026-11-25；设备：Redmi K40（192.168.110.7:5555，adb WiFi）。
- 用户授权修复："主控端不主动关闭的时候，被控端不能自动关闭"。
- 这是**产品代码改动**轮（区别于前几轮纯实测）。

## 结论：修复成功——空閑 96 秒会话不断，仅在主动断开后 host 才 session.done

| 验收项 | 结果 | 硬证据 |
|---|---|---|
| 空闲 13s（>9s 阈值）会话存活 | ✅ | idle2-13s.png：仍在会话页、底部"已连接"、无"回环读取中断"、收帧 180 |
| 空闲持续收帧增长 | ✅ | idle2-13s.png 收帧 180 → idle2-16s.png 收帧 490（约 21s 内 +310） |
| host 侧无自动结束 | ✅ | host2.log：空闲期间 `session.done` 计数=0，host 进程 PID 21840 存活、47777 仍 LISTENING |
| 主动断开才结束 | ✅ | force-stop App 后 host2.log 才打印 `session.done`（09:35:30.802Z）+ `video_tx frames=1421` —— 会话从 17:33:54 存活到 17:35:30 ≈ **96 秒**，全程无输入操作 |
| 修复前对照 | ✅ | 上轮 g4a/real-desktop/android：同样空闲约 9s 即 `session.done`、画面定格、底部"回环读取中断：输入通道被对端关闭" |

## 根因与修复

- 根因：host 链路存活按**收到的字节**判定，静默 `kHeartbeatMs(3000) × kHeartbeatMiss(3) = 9000ms` 即判死；Android 侧原本只在输入/SRP 时写帧，无定时心跳。
- 修复：SessionClient 增加后台心跳线程 `nycdesk-p2p-heartbeat`，每 2s 写一条空帧 `Framing.appendFrame(ByteArray(0))` = 4 字节 `[0,0,0,0]`。host 对空帧只 `++heartbeats_received`、不下交，并刷新存活判定。
- 线程安全：心跳与输入/SRP 统一走 `writeFrame()` 共用 `sendLock`，避免心跳字节与 JSON 帧交错成半帧。
- 生命周期：`connect()` 内启动心跳（含 SRP 握手等待期）；`close()` 先置停止标志 + interrupt，再 close socket。

## 改动文件（产品代码）

- `apps/android/app/src/main/java/com/nycdesk/app/net/SessionClient.kt`
  - 新增 import `AtomicBoolean`；新增字段 `heartbeatStop`/`heartbeatThread`（@Volatile），暴露只读 `heartbeatThreadRef` 供测试。
  - `connect()` 末尾调用 `startHeartbeat()`。
  - 新增 `startHeartbeat(intervalMs=2000)`：daemon 线程、循环 sleep、写空帧；写失败静默停止。
  - 新增 `companion object.EMPTY_FRAME_PAYLOAD = ByteArray(0)`。
  - 抽出 `writeFrame(payload)` 持 `sendLock` 写+flush；`send()`/`sendRaw()` 改用它。
  - `close()`：先停心跳再关 socket，清空线程引用。
- `apps/android/app/src/test/java/com/nycdesk/app/net/SessionClientHeartbeatTest.kt`（新增）：5 个用例——空帧 4 字节、空帧解析、线程命名/daemon、start 幂等、close 停线程。
- `MainActivity.kt`：无需改动（`connect()` 内部启动心跳；`leaveSession()`/`onDestroy()` 已有 `session?.close()` 会连带停心跳）。

## 单测与构建

- `./gradlew :app:testDebugUnitTest --offline --no-daemon`：**39/39 全绿**（原 34 + 新增 5），0 failures / 0 errors。
- `./gradlew :app:assembleDebug --offline --no-daemon`：**BUILD SUCCESSFUL**，APK `app-debug.apk` 904015 字节。
- 代理问题用 `env -u HTTPS_PROXY -u HTTP_PROXY ...` 绕过。

## 真机验收时间线（host2 干净轮）

- 17:33:34 host2 就绪：`capture_level=gdi`，pair_code=768197，candidate=192.168.110.228:47777。
- 17:33:54 App 连上信令（TLS1.3+pin）→ lookup → P2P 47777；**此后全程无任何输入操作**。
- 17:34:07（空闲 13s）：idle2-13s.png，收帧 180，会话正常、无断连。
- 17:34:28（空闲 34s）：idle2-16s.png，收帧 490，会话正常、无断连。
- 17:35:30 主动 force-stop App → host2.log 才打印 `video_tx frames=1421 bytes=829626 keyframes=95` + `session.done`（会话存活约 96 秒，由主动断开触发，非自动断）。
- 每步均核对 host2.log `session.done` 计数为 0（直到主动断开）。

## 证据路径（均在本目录）

- `idle2-13s.png`（主证据-空闲13s存活）、`idle2-16s.png`（收帧增长对照）
- `host2.log`（主证据-host 存活96s、无自动 session.done、主动断开后 video_tx frames=1421）
- `signaling.log`（TLS1.3 握手、register、lookup）
- `idle-05s.png`/`idle-16s.png`/`host.log`（首轮：空闲11s正常，后因测试后台任务被外部清理出现 Connection reset——环境问题非心跳失效，见下）
- `logcat-android.txt`（App 端日志）

## 环境说明

- 首轮 host.log 在空闲约 11s 时一切正常（无断连、收帧 150），但 31s 时出现 `Connection reset`——根因是该轮 host 后台任务（误将 signaling 确认命令串联进同一任务）在 53s 被外部判定 failed 而杀掉 host 进程，host.log 无 `session.done`/`video_tx`，属测试进程管理问题。改用独立后台任务重跑（host2）后干净通过。
- host 绑 47777（已放行端口）；不加 `--require-code`、不加 `--stimulus-bmp`；`--frames 0` 持续推流。
- 画面区为黑屏：当前 PC 桌面无可见窗口内容，GDI 抓到黑帧并编码，与心跳无关（收帧持续增长证明链路正常）。
- 收尾：host 随主动断开正常退出；signaling（PID 10272）已按 PID 精确 taskkill；无测试进程残留，39000/47777 均无 LISTENING。未碰 win-agent 进程/端口/证据。未执行 git 写。
