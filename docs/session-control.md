# 会话控制：锁屏 / 隐私屏 / 锁状态（schema_rev 12–13；远程解锁族 20–24 见 §2）

这份文档回答三个问题：这族消息**能做什么**、**做不到什么**、以及做不到时界面**怎么如实说**。
协议字段的权威定义在 `protocol/schema/protocol.toml`（`session.lock_screen` 15 /
`session.lock_screen_ack` 16 / `session.privacy_screen` 17 / `session.privacy_screen_ack` 18 /
`session.lock_state` 19）；这里只写取舍与边界。

## 1. 能力与归属

| 消息 | 方向 | 被控端实际动作 | 失败时告知方式 |
|---|---|---|---|
| `lock_screen` / `_ack` | 主控端 → 被控端 → 回 | `LockWorkStation()` | `ok=false` + `lock_error`（GetLastError）+ `error_code` |
| `privacy_screen` / `_ack` | 同上 | 全屏置顶黑窗 + `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)` | `ok` + `capture_excluded`（false = 降级）+ `error_code` |
| `lock_state` | 被控端 → 主控端（单向推送） | 读 WTS 会话锁状态：`WTS_SESSION_LOCK/UNLOCK` 通知，拿不到通知时 500ms 轮询 | 无应答；拿不到就**不发**（见 §4） |

判别键：每条带 `action`（线上无 id，只能按键识别）；请求另带 `seq`。`lock_screen` 没有业务
参数，不带判别键时线上就是 `{}`，与任何未来的空参数消息无法区分。

## 2. 架构事实：解锁不能由本会话完成，必须交给执行端

锁屏之后登录界面在 **Winlogon 安全桌面**上。普通用户会话既截不到它，也注不进输入，
所以「在会话里调一个解锁函数」这条路不存在。协议因此分成两件事：

- `lock_screen`（15）/ `privacy_screen`（17）是**本机动作**，被控端在自己的会话里就能做；
- `unlock`（20）/ `unlock_ack`（21）与 `unlock_service_get/set/state`（22–24）是**交给执行端**的请求：
  执行端是 SYSTEM 助手服务（[`native/unlock_service`](../native/unlock_service/README.md)），
  由它 `OpenInputDesktop` + `SetThreadDesktop` 后再注入。
- 功能 2（COL-73/85，2026-12-12）把 Winlogon 安全桌面**搬进远程画面**：服务在目标会话里投放
  `lock-screen-helper`，SYSTEM 侧采集安全桌面到共享内存（`Global\NYCDeskLock-<token>-*`），
  宿主把它包装成 `CaptureBackend`；输入反向写同一条共享段的输入环，由助手在安全桌面上
  `SendInput`。锁屏期间宿主用 `LockedInputRouter` 把输入钉在锁屏通道上，**锁定且没有通道时拒绝**，
  绝不回落到本机后端（否则口令字符会打进解锁后恢复的前台窗口）。
- 因此界面文案不再说「只能去被控端本机键盘解锁」：可以直接在远程画面里输密码；功能 1
  （Android Keystore 记住密码）则让「点解锁」直接发送记住的口令。真实锁屏的端到端验收
  仍是 `DEFERRED`（见 §5），因为自动化测试不许向真实安全桌面注入输入。
- 各子系统的当前状态看 [`DOC/STATUS.md`](../DOC/STATUS.md) §1「远程解锁」——这份文档只写契约与边界。

### 2.1 自动解锁（功能 2，2026-12-19）：学习流程与开关

用户口径：**开关默认关**；打开之后**不出现密码框**——用户必须在主控端手动远程解锁**成功一次**，
宿主才会把这次的口令加密存下来。存储、触发与风险都写在
[`native/unlock_service/README.md`](../native/unlock_service/README.md) 的「自动解锁」一节：
DPAPI 机器域、`%LOCALAPPDATA%\NYCDesk\auto-unlock.dat`、一次锁屏只试一次、主控端锁屏的那一轮
不自动撤销、**连续失败 3 次才停手（成功一次即清零，计数是进程级的，闸门忙不计入）**、
自动与手动解锁共用一把进程内互斥（手动进行中时自动跳过，反之手动立刻返回「已有一次解锁正在进行」）。

为什么捕获点是 `session.unlock` 的注入点而不是锁屏画面里的按键：画面里的按键是一串扫描码，
拼回「用户以为的那个口令」需要键盘布局与死键/IME 的语义，**猜错的代价是把一个错口令存下来，
以后每次锁屏都去撞一次账户锁定策略**。而 `session.unlock` 携带的就是用户输入的那个字符串本身，
并且只有 WTS 确认解锁成功之后才落盘。设置页因此也不放密码框：密码只从这条已验证的路径进来。

### 2.2 部署前提：旧服务 exe 会说不出话

锁屏画面共享与能力查询只存在于 2026-12-13 之后的服务构建。2026-12-19 之前装在本机的服务
（`%ProgramFiles%\NYCDesk\unlock`，2026-12-05 那份）不认识 `StartLockScreen`/`GetCaps`，
表现是宿主日志里一句 `lock_screen share=unavailable`、远端黑屏。因此服务与宿主必须同批部署；
宿主在起共享前先发 `GetCaps`，能力查询失败就把结论写成「解锁服务组件过旧，重新安装解锁服务」，
而不是让用户去猜是服务没跑、密码不对还是画面本来就是黑的。

## 3. 隐私屏的验收陷阱

`WDA_EXCLUDEFROMCAPTURE` 会把这个窗口从**所有**捕获里排除，包括截图 API。所以：

- 「截一张本机黑屏的图」在原理上不可能；本机截图永远看到的是下面的桌面；
- 能同时成立的证据只有三条：遮罩窗口自身像素是黑的（`PrintWindow`，与捕获无关）+
  窗口属性确实是置顶/全屏/点击穿透/不抢焦点 + **同一时刻**远端捕获亮度与基线一致；
- 验收标准如果写成「两张截图对照」，它永远红不了也永远绿不了 —— 那是设计使然，
  不是失败（见 CREW.md「不做假验收」）。

降级语义：`capture_excluded=false` 表示遮罩上屏了但排除失败（老系统）。此时**本机黑、
远端也黑**，功能等于没用。界面必须显示「降级：远端也会黑」，不许显示成功。

## 4. 已知边界：宿主没有通知能力时，按钮不自动复原

宿主判锁态用的是**非提权**能读到的现场事实（`native/unlock_service/src/session_lock_win.cpp`）：
前台窗口属于 `LockApp`/`LogonUI`（按 PID 比，不打开进程）。`OpenDesktop(Winlogon)` 与
`ProcessIdToSessionId(SYSTEM 进程)` 实测对普通用户都被拒，所以宿主**没有**「目标会话里 LogonUI 存活」
这一条 —— 它与 SYSTEM 侧的服务/助手可观测性不同，判据同源但证据不同。

由此带来一条刻意的不对称：**「锁着」一次读数就上报，「没锁」要连续两次（≥1 个 500ms 周期）
读数一致才上报**（`ReportCurrentLocked`）。刚点下锁屏、或刚输完密码的那一瞬间前台可能还是上一条窗口，
一次读数不足以推翻通知推来的 `Locked`；而「锁着」是保守方向，早报无害。

`lock_state` 是客户端判断「可以恢复控制了吗」的**唯一**可信信号。它会因为下列原因缺席：

| 情况 | 宿主行为 | 客户端表现 |
|---|---|---|
| 没有会话控制后端（FFI 路径、非 Windows 宿主） | `session_lock_watch watching=0 source=none` | 锁屏/隐私屏回 `CAPABILITY_UNSUPPORTED`；即使远端真的被本机键盘锁了，按钮也不复原 |
| Windows 但 `WTSRegisterSessionNotification` 失败 | 退化成 500ms 轮询，日志 `source=poll`；状态仍然如实 | 正常（最多迟 500ms） |
| Windows 但 `WTSQuerySessionInformation` 也失败 | 不启动观察，日志 `watching=0` | 同第一行：**保持「已锁屏」，不自动复原** |

**保持现状比猜错强。** 绝不允许用「画面又开始出帧」推断解锁：远端前台跑一个全屏黑的
应用时帧照样出，猜错的后果是界面说「可以控制了」，而用户点哪儿都没反应 —— 比一直显示
「已锁屏」（用户知道锁屏还在、可直接在画面里输入）更糟。这条不是实现偷懒，是 2026-11-28 由 Captain 拍板
的取舍。

同一方向上还有一条：`lock_state` 的未知取值（不是 `Locked`/`Unlocked`）在客户端一律
**当成无关帧丢弃**，不许当成解锁。

### 4.1 `seq` 的生命周期：一个宿主实例，不是一条连接

`lock_state.seq` 由宿主每推一条自增，**重启宿主就归零**（从 1 重新数）。客户端跨会话/跨连接
保留着上一次的 `seq` 时，按「更大才接受」判会把新实例的第一条状态丢掉 —— 现场表现是
「远端画面明明是锁屏，底栏却写可控制、远程解锁按钮 `gate=NOT_LOCKED`」，重启 App 才恢复
（NYCD-322 实测）。

所以两端各有一条硬规则：

- **客户端**：去重判据是「`seq` 与上一条相同才丢弃」，并在会话结束时（主动断开、链路死掉、
  换一个被控端）无条件清空 `lastLockSeq`/`peerLocked`（`RemoteControlState.onSessionEnded`、
  `RemoteUnlockState.onSessionEnded`，由 `MainActivity.closeSessionResources` 无条件调用）。
  同一连接内 TCP 保序，所以「迟到的旧帧」只可能来自上一个实例，按重复丢弃即可。
- **宿主**：不持久化 `seq`（持久化会让「刚起机的宿主报 seq=98765」变成常态，而它对端毫无意义）。
  代价是客户端必须自己认「新实例」，收益是宿主没有新增落盘状态。

## 5. 验证入口

- 假后端状态机：`tests/native/session_control_test.cpp`（隐私遮罩）、
  `tests/native/session_lock_monitor_test.cpp`（锁状态去重/未知/注销幂等）；
- 协议闭环：`tests/native/protocol_codec_test.cpp`（三条消息往返 + 判别 + 反例）、
  `tests/native/peer_session_test.cpp`（分派、ack、推送、未知消息回 `VERSION_UNSUPPORTED`）；
- 真窗口/真通知（MSVC）：`native/win_media/tests/session_control_test.cpp`；
- 自动解锁：`tests/native/session_auto_unlock_test.cpp`（触发策略：一次锁屏一次、远端锁屏抑制、
  连续失败 3 次停手 + 成功清零 + 跳过不计）、`tests/native/unlock_auto_unlock_test.cpp`（凭据文件格式 + DPAPI
  往返 + 原子落盘，假口令、临时目录自动清理）、Dart `test/unlock_service_control_test.dart` 与
  `test/settings_startup_test.dart`（设置页只有开关与状态行）；
- 客户端：`apps/android/app/src/test/java/com/nycdesk/app/protocol/RemoteControlAckTest.kt`、
  `.../session/RemoteControlStateTest.kt`；
- 真机手工验收步骤与证据口径见报告 `NYCD-60`（Captain drive 里的报告）。
