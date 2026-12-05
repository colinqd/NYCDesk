# NYCD-153 远程解锁：跨会话 + 安全桌面 + 宿主接线 + Android 主控 UI

- 分支：`feat/NYCD-153-remote-unlock`（本地提交，**未 push、未开 PR**）
- 基线：`main` @ `48bc90b0`
- 真机验收：**DEFERRED**（三步验法见 §6，需要用户手动做）
- 开工前先核了树：任务书里的「阶段 2 未做」**已过时**，见 §1

## 1. 结论，以及任务书「现状」的更正

**用户目标（手机在锁屏/登录界面上把被控端解开，然后继续正常控制）在代码层面已经闭环**，
本轮修掉了三个会让它在真机上**直接不成立**的缺陷，并补齐了它们的红/绿证据。

任务书说「阶段 2 未做：①跨会话 ②安全桌面 ③宿主接线 ④Android UI ⑤安装闭环」。
我逐条核过，main 上**已经存在**的部分（不是本轮做的，但任务书的读者会把它们当成待办）：

| 段 | 真实状态 | 证据（file:line） |
|---|---|---|
| A 跨会话 | **已实现**：`CreateProcessAsUser` 把同 exe 以 `helper --session N` 投放进目标会话，口令走匿名管道 | `native/unlock_service/src/helper_win.cpp:264`（`LaunchUnlockHelper`）、`:173`（`RunUnlockHelper`） |
| B 安全桌面 | **已实现**：`WTSSessionInfoEx` 确认锁定 → `OpenInputDesktop` → 桌面名必须是 `Winlogon` → `Enter` 唤框 → UNICODE 逐字符 → `Enter` → 轮询确认解锁 | `helper_win.cpp:189-261`、`:107`（`TypePassword`） |
| C 宿主接线 | **已实现**：协议 `session.unlock`/`unlock_ack`（schema_rev 14）→ `host_runner` 分类映射 → `UnlockClient` → 管道 | `native/common/src/session/host_runner.cpp:3134`、`native/win_media/session_control_win.cpp:465` |
| D Android UI | **已实现**：`RemoteUnlockState`（3 次上限、不自动重试、四种失败文案）+ 口令框关掉输入法学习 | `apps/android/app/src/main/java/com/nycdesk/app/session/RemoteUnlockState.kt`、`MainActivity.kt:5265` |
| E 安装闭环 | 有 install/uninstall/status，但**安装路径本身就是一条 P0 后门**（见 §2.3） | `native/unlock_service/scripts/install-service.cmd:7` |

所以本轮的工作面是「把它真正做到在真机上能成立」，不是从零做五段。

## 2. 修了什么（三处 P0/功能缺陷 + 一处连带）

### 2.1 管道没有服务端认证：冒充者能读到账户口令（安全）

**根因**：v1 的帧只有「定长头 + 载荷 + HMAC-SHA256」。HMAC 保完整性、不保机密性，而口令在
载荷里是**明文**（`protocol.cpp` 的 `EncodePasswordBody`）。管道名 `\\.\pipe\<name>` 对同机任何
进程都不是秘密，管道 ACL 只限制**谁连得出**，不限制**谁先建**——先占住管道名的进程会收到客户端
发来的整帧，直接按字节切出口令。NYCD-108 当时报过同一条（P0 #5），一直没修。

**修法**（IPC `kProtocolVersion` 1 → 2，**旧版本直接拒、没有降级开关**）：

1. 客户端先发 `Hello`（32 字节 CSPRNG nonce）；
2. 服务端回 `HelloAck`（32 字节 nonce + `HMAC(key, "NYCDesk-unlock-hello-v2"‖c‖s)`）；
3. 客户端常量时间验证明，**验不过就不发任何请求**（`AuthenticationFailed`，不重试、不降级）；
4. 之后的帧全部改用派生会话密钥 `HMAC(key, "NYCDesk-unlock-session-v2"‖c‖s)` 封 MAC；
5. 服务端在握手完成之前**一个请求都不执行、也不回包**（未认证的对端不该拿到可观测信号）。

证明与密钥做了 domain 分离标签：拿到证明的人不能拿它当密钥用。

**红**（同一条用例、跑在 v1 实现上）：

```
[ RUN ] RED_unlock_client_password_never_reaches_an_unauthenticated_peer
  FAIL unlock_client_test.cpp:437 CHECK 失败: !transport.ContainsAscii("hunter2")
[ RUN ] RED_unlock_service_handler_executes_nothing_before_handshake
  FAIL unlock_client_test.cpp:451 CHECK 失败: response.empty()
  FAIL unlock_client_test.cpp:462 CHECK_EQ 失败: sink.unlock_calls == 0，实际 1，期望 0
```

**绿**：`unlock_client_password_never_reaches_an_unauthenticated_peer`、
`unlock_service_handler_executes_nothing_before_handshake`、`unlock_protocol_hello_proof_and_session_key`、
`unlock_protocol_hello_frame_roundtrip`、`unlock_client_handshakes_once_per_connection`。

### 2.2 助手进程没有指定桌面：跨会话解锁永远回「不可用」（功能）

**根因**：`CreateProcessAsUserW(..., &startup, ...)` 里 `startup.lpDesktop` 为 `NULL`。
按 Win32 契约，此时子进程**继承父进程的窗口站和桌面**——而服务的父窗口站是会话 0 的
`Service-0x0-3e7$`，那个窗口站在目标会话里根本不存在。于是助手进程的 `OpenInputDesktop`
拿不到 `winsta0`，锁屏的 `winlogon` 桌面永远打不开，表现就是「助手进程不可用」，
而代码看起来每一步都对。这条在只有会话 0/会话 1 的真机上，等于整个功能不可用。

**修法**：投放参数抽成纯逻辑 `BuildHelperLaunch(exe, session)`（`control.cpp`），
`desktop = "winsta0\default"`，平台侧 `startup.lpDesktop` 用它（`helper_win.cpp:305`）。

**红**（先按现状实现纯函数，只断言桌面名）：

```
  FAIL unlock_control_test.cpp:213 CHECK_EQ 失败: launch.desktop == std::string("winsta0\\default")，实际 <value>
```

**绿**：`unlock_control_helper_launch_targets_interactive_window_station`（同时钉住「会话号进命令行、
口令不进命令行」）。

### 2.3 安装把可写目录里的 exe 登记成 SYSTEM 自启（安全 + 部署闭环）

**根因**：`install` 用 `CurrentProcessImagePath()` 当 `binPath`（`service_main.cpp`），
`scripts/install-service.cmd` 又把安装器位置定在构建目录。SCM 以 `LocalSystem` 启动那个文件：
任何能写构建目录的人（开发机用户自己、共享目录同事、被攻破的下载目录）换掉它，下次开机就是
SYSTEM 执行——一条**默认开启**的注入后门，外表只是「装了个服务」。NYCD-108 P0 #4，一直没修。

**修法**：
1. `BuildFullInstallPlan(installer, %ProgramFiles%, installed)` 产出「先复制、再登记」的整份计划：
   两个 exe 复制进 `<ProgramFiles>\NYCDesk\unlock`，`binPath` 永远指向那里；
2. `install_win.cpp`：建目录时用 `D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)`
   （SYSTEM/Administrators 完全控制、其他用户只读+执行，屏蔽父目录继承），`CopyFileW` 落地；
3. `uninstall`：先注销服务再删目录（反过来会让 SCM 指向不存在的 exe）；
4. 重跑 `install` 走 upgrade 计划，落点仍然是安装目录（不会退回构建目录）。

**红**：

```
  FAIL unlock_control_test.cpp:237 CHECK_EQ 失败: plan.copies.size() == 2，实际 0
  FAIL unlock_control_test.cpp:252 CHECK 失败: registered_staged
  FAIL unlock_control_test.cpp:253 CHECK 失败: !registered_installer
  FAIL unlock_control_test.cpp:261 CHECK_EQ 失败: plan.copies.size() == 2，实际 0
  FAIL unlock_control_test.cpp:273 CHECK 失败: registered_staged
```

**绿**：`unlock_control_install_stages_under_program_files`、`unlock_control_reinstall_keeps_staged_path`、
`unlock_control_layout_rejects_relative_installer`。

### 2.4 连带：ctl 装进 Program Files 之后，桌面端设置页找不到它（Dart）

装上 §2.3 之后 `nycdesk_unlock_ctl.exe` 在 `<ProgramFiles>\NYCDesk\unlock`，而
`unlockCtlCandidates` 只找「应用自己旁边 / 它的父目录 / `unlock_service` 子目录」，
设置页「接受远程解锁请求」会报「找不到 ctl」。补上这条候选（排在最后，portable/构建树优先）。

**红**：

```
Expected: contains 'C:\\Program Files\\NYCDesk\\unlock\\nycdesk_unlock_ctl.exe'
  Actual: ['C:\\pkg\\desktop\\nycdesk_unlock_ctl.exe', 'C:\\pkg\\desktop\\unlock_service\\...', ...]
```

**绿**：`unlock_service_control_test.dart` 13 条全过（含新增用例）；全量 `flutter test -j 1` 630 通过 / 2 跳过。

## 3. 每条新断言「我怎么让它红的」

| 断言 | 红的方式 | 观察到的红 |
|---|---|---|
| 冒充者拿不到口令 | 把源码退回 v1（`git stash` 全部改动，只留同批断言） | `!transport.ContainsAscii("hunter2")` 失败（口令就在管道字节里） |
| 未握手不执行请求 | 同上 | `response.empty()` 失败、`sink.unlock_calls == 0` 失败（实际 1） |
| 证明绑定 key | 变异：`DeriveHello` 忽略 `server_nonce` | 2 处断言失败（错 key 也验过、nonce 换了密钥不变） |
| 证明与密钥 domain 分离 | 变异：会话密钥改用 proof 标签 | 2 处失败（`ack.proof == session`） |
| 证明必须常量时间比对 | 变异：`VerifyHelloAck` 不比对 | 3 处失败（错 key / 篡改 / 改 nonce 都「验过」） |
| 助手桌面 = `winsta0\default` | 先按现状实现（桌面留空）再断言 | `实际 <value>`（空串）vs 期望 |
| 安装复制 2 个 exe、binPath 指向安装目录 | 先按现状实现（copies 空、binPath=安装器路径） | 5 处断言失败 |

变异实验里有一轮 `-Werror=unused-parameter` 把变异版本编译不过、跑的是旧二进制（**假绿**）：
补了 `(void)server_nonce;` 重跑才如实变红。记在这里是因为「绿但没跑」正是本队栽过的坑。

## 4. 验证矩阵（本轮实测）

| 项 | 命令 | 结果 |
|---|---|---|
| MinGW 构建 | `cmake --build --preset common-mingw-debug` | rc=0，零告警（`-Werror`） |
| MinGW ctest | `ctest -E local_input` | **77/77** 通过（套件数不变，新增断言落在既有 unlock 套件内：`unlock_service_tests` 用例 60 → 64） |
| MSVC 构建 | `CMAKE_BUILD_PARALLEL_LEVEL=2 bash tools/build/build_win_media.sh` | rc=0，**零告警**（`/W4 /WX`）——顺带证明宿主侧 `session_control_win.cpp` 与 v2 客户端接口编得过 |
| MSVC ctest | `ctest --test-dir <msvc build> -E local_input` | **31/31** |
| Flutter | `flutter analyze`、`flutter test -j 1` | analyze 干净；**630 通过 / 2 跳过** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 个文件一致（schema_rev=23，本轮**未改 schema**） |
| 门禁 | `python tools/ci/runall.py` | **10/10** PASS；dup ratio 0.014498 / threshold 0.03、headroom **587**、input_digest `d81d81afe054`；contract 29 项；secret leaks=0 |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44** |
| Android | 未改 Kotlin（0 行），未复跑 `:app:testDebugUnitTest` | **未验证**（口径：本轮没有 Android 改动） |

**跨进程证据**（本队硬要求：跨进程结论必须有两段独立进程）：

```
$ nycdesk_unlock_service.exe serve --console   （前台服务，会话 1）
$ nycdesk_unlock_ctl.exe ping                  （另一段进程）
session=1 outcome=ok ack=0 detail=
$ nycdesk_unlock_ctl.exe status
service=NYCDeskInput state=stopped auto_start=0 available=0 reason=远程解锁服务已停止
```

这条证明的是：**v2 握手 + 请求走的是真实命名管道，不是单测里的内存假传输**。它证明不到
「安全桌面注入」（那需要 SYSTEM + 真锁屏，见 §5）。诱饵进程那一半（冒充者读不到口令）只有
单测覆盖，如实标注：**未在真实管道上复现**（写一个冒充服务需要另做工具，本轮没做）。

## 5. 没做到的（如实）

- **`inject_key`/`inject_mouse` 跨会话**：仍回 `UnsupportedDesktop`。解锁不需要它们
  （助手在安全桌面上自己输入），解锁之后的正常控制走会话内宿主直连，所以**没有为它们做跨会话**。
  注释与错误文案已改成「键鼠注入不支持跨会话（解锁走会话内助手，不受此限）」，不再写「阶段 1/2」。
- **助手崩溃重建**：助手是**每次解锁一次性进程**（服务 `WaitForSingleObject` + 退出码映射），
  不存在常驻崩溃状态；超时按 `Unavailable` 上报、下一次请求重新投放。没有做「单实例互斥」——
  一次性进程天然没有第二个实例。两路并发解锁由 `InjectorSlot` 串行化，但那是**按连接**的
  （两条连接可以各投一个助手）；目前唯一生产者是宿主，未按多生产者加固。
- **真实锁屏的口令被拒/输入未到达**：安全桌面上这两者无法区分，代码如实报「被拒或未到达」
  （`helper_win.cpp:257`）。这是事实，不是缺陷。

## 6. DEFERRED：三步验法（需要用户手动做，任何人都不要用测试去注入真实桌面）

**准备（一次性，管理员）**：见 §7 的第 1 步。

1. **装**：管理员命令提示符执行
   `cd /d <仓库>\build\ci\common-mingw-debug\unlock_service` 然后 `nycdesk_unlock_service.exe install`。
   期望输出：`staged=C:\Program Files\NYCDesk\unlock` + `service=NYCDeskInput state=running auto_start=1`。
   核对：`nycdesk_unlock_ctl.exe status --json` 里 `"running":true`。
2. **锁**：在被控端按 `Win+L`。
3. **解**：手机主控端连上后 → 底栏「更多」→「远程解锁」→ 输入该账户的 Windows 口令 →
   期望：数秒内被控端回到桌面，手机画面继续可操作；主控端提示「已在被控端完成解锁」。

对照（**故意做错，用来确认这条不是常绿**）：
- 用错口令：必须显示「口令被拒或没有到达登录框」，且**不自动重试**（3 次上限）；
- 未锁屏时点解锁：必须显示「被控端当前未锁屏，不需要解锁」，且被控端桌面上**不应出现任何字符**；
- 停服后点解锁：必须显示「解锁服务已停止：先点「解锁服务」开启」。

若第 3 步失败，按这个顺序看（每一条都是独立证据，不要跳）：
`sc query NYCDeskInput`（服务在不在跑）→ 服务端 `OutputDebugString` 里助手的退出码 →
事件查看器里 `NYCDeskInput` 的 7031/7034（服务崩没崩）。

## 7. 我做部署/验收时需要什么

1. **一条管理员命令**（由你或你的授权终端执行）：
   `nycdesk_unlock_service.exe install`（在 `<仓库>\build\ci\common-mingw-debug\unlock_service` 下）。
   需要管理员的原因：`sc create` 登记 SYSTEM 自启 + 往 `%ProgramFiles%` 写文件并收窄 DACL。
2. **锁屏 + 手机点一次解锁**（§6 的第 2、3 步）——这是 `OpenInputDesktop` 上安全桌面唯一可信的验收。
3. **不碰手机**：本轮没有安装、没有 `adb`。APK 需要你按老规矩自己装（本轮没有 Android 改动，
   所以不需要换包）。

## 8. 发现但没改的（下批建议）

| 发现 | 证据 | 建议 |
|---|---|---|
| `session.start.unlock_available` 是**死字段**：schema 里有、生成物里有，**没有任何生产者**（`grep` 只命中生成代码） | `protocol/schema/protocol.toml:485` | 要么宿主在 `session.start` 里按 SCM 实查填它，要么删掉这个字段（假字段比没有更糟） |
| `docs/service-ipc-preprint.md` 说「服务不代为注入」，与本交付相反 | `native/unlock_service/README.md`「已知边界」 | 随评审更新，本轮只写进 README |
| dup 棘轮 baseline 对不上（`ratchet[stale]`，digest 变了） | runall 输出 | 合并后由合并者 `--update-baseline` 刷新并重签 lock（本队规矩：阈值不动） |

## 9. 收尾

- 用户主工作区 `D:\MyProg\NYCDesk` 只做了 `git status/log/worktree add` 读操作；其中
  `native/unlock_service/nycdesk_unlock_service.exe`（未跟踪的构建产物）**不是我造的、也没动**。
- 本轮在用户的 `C:\ProgramData\NYCDesk\NYCDeskInput\` 下留下过一个 `session-1.key`（我用
  `ctl keygen` 做跨进程联调时生成），**已删除**；目录本身保留（服务默认会往这里写）。
- worktree 在交付后移除（分支保留）。
