# NYCD-248（COL-73/85）远程解锁：锁屏画面 + 画面内输入 + Android 记住密码

- PR：https://github.com/colinqd/NYCDesk/pull/33（base `main`）
- 功能提交：`9f70841aa`（2026-12-12 `feat(unlock): 锁屏安全桌面画面/输入通道 + Android Keystore 记住密码（COL-73/85）`）；之后合入最新 `main` 并按人审修了两处，最终 head 见 PR 页面

## 1. 结论

功能 2（优先）与功能 1 的代码已落地并通过本地可自动化的验证：

- 被控端锁屏后，SYSTEM 助手把 **Winlogon 安全桌面**采集进共享内存，宿主把这段共享内存
  包装成普通 `CaptureBackend`，远程画面因此显示 Windows 登录界面而不是黑屏；
- 远程键鼠/滚轮/Unicode 输入写回同一条共享段的输入环，由 SYSTEM 助手在安全桌面上
  `SendInput`，所以用户可以直接在远程画面里输入密码；
- 锁屏期间输入被 `LockedInputRouter` 钉在锁屏通道上；锁定且通道未起来时**拒绝输入**，
  绝不回落到本机后端（否则口令字符会打进解锁后恢复的前台窗口）；
- Android 端用 AndroidKeyStore AES-256-GCM 记住锁屏密码（默认开启）：第一次手动解锁成功后
  保存密文，之后点「解锁」直接发送；口令被拒或用户关掉开关时立刻清除密文与密钥；
- 桌面端设置页安装远程解锁服务走一次 UAC；用户点「否」有独立状态（不是笼统的“安装失败”），
  按钮原地变成「重新安装」，就是重试入口。

**真实锁屏/安全桌面的端到端验收仍是 `DEFERRED`**：按 CREW 铁律，自动化测试不得向真实
安全桌面注入输入。DEFERRED 清单见 §7。

## 2. 根因（为什么以前做不到）

1. **看不到安全桌面**：Winlogon 桌面属于目标会话的 `WinSta0`，普通用户会话里的
   WGC/DXGI/GDI 只能看到本会话的默认桌面。以前只有 SYSTEM 助手能 `OpenInputDesktop` +
   `SetThreadDesktop` 之后**注入**，但没有任何“把安全桌面送出来”的通道，所以客户端只能
   盲发口令、画面是黑的。
2. **输入没有归属**：宿主原来的输入后端固定指向本会话默认桌面。锁屏时继续用它，按键要么
   丢失，要么在解锁后落进恢复的前台窗口；以前没有“锁定时拒绝本地输入”的路由层。
3. **Android 没有持久凭据**：口令只在对话框里临时存在，每次解锁都要重新输入；
   SharedPreferences 又绝不能放明文，所以缺的是 Keystore 加密的存储层。
4. **安装失败不可区分**：`Start-Process -Verb RunAs` 被用户取消时只回一个非零退出码，
   界面把“你点了否”和“脚本真的失败”合成一句，用户不知道能不能重试。

## 3. 改动

### 3.1 原生：安全桌面共享与输入路由

| 文件 | 作用 |
|---|---|
| `native/unlock_service/include/nycdesk/unlock/lock_share.hpp`、`src/lock_share.cpp` | 128B 共享段头 + 4 帧缓冲 + 输入环的布局、令牌/对象名、采集尺寸与坐标映射、`SendInput` 绝对坐标 |
| `native/unlock_service/src/lock_share_win.cpp` | SYSTEM 侧建共享段/事件（ACL = SYSTEM + 会话用户 SID）、投放 `lock-screen-helper`、等 ready、Stop 回收 |
| `native/unlock_service/src/lock_helper_win.cpp` | 会话内助手：切 `Winlogon`、15fps GDI 采集（含光标）、四缓冲发布、输入环消费并注入；锁态 + 桌面名双闸门，宿主心跳 5s 超时退出 |
| `native/unlock_service/src/lock_screen_host_win.cpp` | 宿主侧 `LockScreenChannel`：管道请求 Start、打开共享对象、包装成 `CaptureBackend` / `InputBackend` |
| `native/unlock_service/src/{protocol,client,control,service_win,service_main,helper_win}.cpp` | IPC `StartLockScreen(6)` / `StopLockScreen(7)` / `LockScreenAck(0x86)`；`lock-screen-helper` 子命令；`--token/--rect/--fps` 投放参数 |
| `native/unlock_service/src/keyfile.cpp`、`include/.../keyfile.hpp` | `LoadOrCreateSessionKey`（宿主与服务共用同一份会话密钥读取逻辑） |
| `native/common/include/nycdesk/input/locked_input_router.hpp`、`src/input/locked_input_router.cpp` | 锁定后只走锁屏通道；锁定且无通道一律 `NotSupported`，绝不回落本机 |
| `native/common/src/session/host_runner.cpp` | 锁状态变化时切换采集/输入指针；锁定先钉住路由再尝试起共享；解锁无条件解除；共享失效时停共享但保持“锁定 + 拒绝”；用会话开始时的屏表兜底安全桌面枚举为空的情况 |
| `native/win_media/session_control_win.cpp` | `lock_screen()` 返回 `unlock::LockScreenChannelInstance()`；删掉本地重复的会话/SID/密钥解析（约 40 行） |
| `native/common/include/nycdesk/common/capture_ladder.hpp`、`src/capture_ladder.cpp`、`native/win_media/media_engine.cpp` | 新 `CaptureLevel::LockScreen`（锁屏共享不归 `MediaEngine` 管） |

### 3.2 原生：口令明文清零

- `native/common/include/nycdesk/common/zeroize.hpp` + `src/zeroize.cpp`：`SecureZero` / `SecureZeroString`；
- `json::Value::WipeString()`：解析后的口令字段用完即抹；
- `PeerSession::HandlePacket` 的 unlock 分支清零 wire 缓冲、JSON 字段与 body 三份明文；
- 新增用例 `peer_session_unlock_wipes_password_from_wire_bytes` 直接断言 wire 缓冲里的口令被抹掉。

### 3.3 Android

| 文件 | 作用 |
|---|---|
| `session/UnlockSecretStore.kt` | 纯 Kotlin 存储语义：开关关闭/口令被拒/密文损坏即清除；加密不可用时绝不退化成明文 |
| `crypto/KeystoreUnlockCodec.kt` | AndroidKeyStore AES-256-GCM；密文 `iv_len + iv + ciphertext`；密钥失效统一返回 null |
| `crypto/SharedPrefsSecretSink.kt` | SharedPreferences 只存 Base64 密文 |
| `MainActivity.kt` | 点解锁优先用记住的密码、首次成功后才保存、口令被拒清除；设置页新增「记住锁屏密码（加密）」开关（默认开） |
| `session/RemoteControlState.kt`、`session/RemoteUnlockState.kt` | 文案改成“锁屏画面可看可输入 / 也可点远程解锁”，不再要求必须去本机键盘 |
| `view/SettingsCatalog.kt` | 新增设置项，唯一可编辑处仍在设置页 |

### 3.4 桌面端 Flutter

- `settings/unlock_service_control.dart`：新增 `install()`，返回四种确定结果
  `installed / cancelled / failed / scriptMissing`；PowerShell 捕获 Win32 错误码，
  1223（`ERROR_CANCELLED`）单独识别为「用户在 UAC 点了否」；
- `settings/settings_page.dart`：未安装时按钮是「安装远程解锁服务」，UAC 被拒后变成
  「重新安装」并显示确定原因；安装成功后再实查 SCM，不把“脚本退出 0”当成“服务已装好”。

### 3.5 文档

- `docs/session-control.md` §2：更新为“安全桌面可看可输入”，并说明 `LockedInputRouter`；
- `native/unlock_service/README.md`：六个 IPC 请求、共享段架构、三道闸门、已知边界；
- `DOC/STATUS.md`：远程解锁行改为功能 1/2 代码已落、真实锁屏验收 `DEFERRED`；
- `reports/stage-b-metrics.md`：metrics 门禁重新生成。

## 4. 验证（本机实测）

### 4.1 原生

| 项 | 结果 |
|---|---|
| MinGW 全量构建 | 通过 |
| MinGW ctest | **98/98 通过**（含 `locked_input_router` 4 条、`peer_session_unlock_wipes_password_from_wire_bytes`、`unlock_*` 7 套、`unlock_lock_share`） |
| MSVC `/W4 /WX` | 零告警（`tools/build/build_win_media.sh` PASS） |
| MSVC ctest | **35/35 通过**（`local_input` 按设计 skip） |
| 新用例点名 | `locked_input_router_*` 4 条、`peer_session_unlock_wipes_password_from_wire_bytes` 1 条均 `[ OK ]` |

### 4.2 Android / Flutter

| 项 | 结果 |
|---|---|
| Android `:app:testDebugUnitTest --rerun-tasks` | **1547 通过，0 失败，3 跳过**；新增 `UnlockSecretStoreTest` **6/6** |
| Kotlin lint（detekt + ktlint） | 0 新告警 |
| `flutter analyze` | No issues found |
| `flutter test -j 1` | **886 通过，2 跳过** |

### 4.3 门禁 / 协议 / 文档

| 项 | 结果 |
|---|---|
| `python tools/ci/runall.py` | **11/11 PASS** |
| dup | ratio 0.014973 / threshold 0.03，tokens 25022 / 1671174 / cap 25068，**headroom 46（黄）**；`input_digest=e2133d8ae7f6`；已按 gate 要求 `--update-baseline` 并重签 `rules.lock.json`（阈值/公式/窗口未动） |
| boundary | `native/win_media` **15880 / 16000**（余 120 行）、`native/linux_media` 7400、Android main 16387，违规 0 |
| common_sync | 90 common / 91 win / 4 excluded，missing 0，stale 0 |
| contract | 30 项 / 11 文件 / schema_rev 30 |
| metrics | reuse 0.7153（min 0.6）、dup 0.014973、platform_loc 39667 |
| `runall.py --selftest` | **57/57** |
| `protocol/codegen/gen.py --check` | 12 files up to date（schema_rev 30，未改 schema） |
| `docs_drift.py` | 0 drift / 36 files |
| `ruff check tools/ci` | All checks passed |

## 5. 人审（Capy 自动评审额度用尽时的替代）

按 `review-pr` 技能对本 PR 做了一轮结构化人审，发现并修掉两个真问题：

1. **锁屏助手过早置 ready**：原实现映射完共享段就 `SetEvent(ready)`，宿主会把一条还没绑定
   `Winlogon`、还没确认锁定的通道当成可用；如果桌面切换失败，画面会一直黑而宿主不知道。
   现在 ready 只在「已 `SetThreadDesktop(Winlogon)` 且 WTS 确认锁定」之后置位，助手 6s 内
   没做到就退出，服务如实报「助手没有就绪」，宿主保持「锁定 + 拒绝输入」。
2. **Unicode 文本记录静默截断**：单条输入记录只有 128 个 UTF-16 码元，原实现 `min()` 截断，
   超过 128 的长文本会少字。现在按 128 拆成多条记录，任一条失败就返回错误。

未覆盖：真实 Keystore、真实 UAC、真实安全桌面，三者都只在 DEFERRED 清单里，没有用假测试冒充。

## 6. 设计取舍与未验证

1. **不改 wire schema**：锁屏画面通道是本机 IPC 与宿主内部能力，客户端可用性继续用现有
   `unlock_service_state.available` + `lock_state` 判定，避免 schema_rev 30→31 与规则锁重签。
2. **共享段同步不用 `std::atomic`**：用四缓冲 + `MemoryBarrier` 的 seqlock；MinGW/MSVC 编译
   与单测通过，真实锁屏下的长时间稳定性未验证。
3. **只允许锁屏态注入**：UAC 安全桌面同样是 `Winlogon`，但会话未锁定；宿主只在 WTS 报告
   锁定后起共享，助手每帧再校验锁态 + 桌面名，因此 UAC 画面不会被远程输入。
4. **Android Keystore 只在真机上才算验证**：JVM 单测用假 codec 钉住存储语义；真实
   Keystore 的密钥生成/失效路径需要装机后验。
5. **UAC 安装只用假 PowerShell 验过**：真实 UAC 弹窗与取消路径需要人点一次。

## 7. DEFERRED（需要真人/真机）

1. **安装**：桌面端设置页点「安装远程解锁服务」→ UAC 点「是」→ 状态变为运行中；
   再点一次卸载/重装不残留。反向：UAC 点「否」必须显示「你在 UAC 对话框里点了否」，
   按钮仍在且可重试。
2. **锁屏画面**：被控端 `Win+L` 后，手机主控端画面必须显示 Windows 登录界面
   （不是黑屏、不是旧桌面冻结帧）；在画面里点密码框位置，用手机键盘输入字符，屏幕应出现
   掩码；按回车应解锁。
3. **功能 2 的输入归属**：解锁后立刻在远程画面输入字符，字符必须落到解锁后的前台窗口，
   不能出现在登录界面（证明锁屏输入没有回落到本机会话）。
4. **功能 1**：首次手动输入密码成功解锁 → 再锁屏 → 点「解锁」不再弹输入框、直接发送并成功；
   故意改错 Windows 密码后再点，必须清除记忆并在下一次点击时重新弹输入框。
5. **开关默认值**：全新安装 Android App，设置页开关默认开启；关掉后 SharedPreferences 中
   `unlock_password_ciphertext` 必须消失。
6. **多屏**：锁屏画面在双屏下采集主屏，坐标映射与单屏一致（本轮只做了单屏逻辑与单测）。

## 8. 三问

- **必须=？** 必须有一条从 SYSTEM 安全桌面到用户会话画面的采集通道，以及一条反向输入通道；
  Android 必须把口令以 Keystore 密文记住；设置开关默认开启且可关闭即清除；UAC 被拒必须是
  可区分的确定状态并保留重试入口。
- **客户需要=？** 远程能看到 Windows 登录界面并直接输入；输入一次后一键解锁；不想记住时可关；
  安装授权被拒后知道发生了什么、能再试。
- **缺了达不到要求=？** 缺采集通道 → 锁屏只能看黑屏、功能 2 不存在；缺输入路由 → 口令会落到
  解锁后的前台窗口；缺口令记忆 → 每次都要手输，功能 1 不存在；缺 UAC 状态区分 → 用户以为
  安装失败而不知道是自己点了否。
