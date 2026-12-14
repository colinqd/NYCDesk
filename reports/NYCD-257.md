# NYCD-257：桌面壳从不传文件通道参数（文件互传在产品里是死的）

> 基线：`origin/main` = `8845f492e`（2026-12-14 fetch）。
> 分支：`fix/file-channel-wiring`。报告日期：2026-12-14。

## 1. 结论

桌面端「允许被控」启动宿主时，`controlledHostArguments()` 从来没有传过
`--allow-file-transfer` / `--browse-root` / `--file-recv-dir`。宿主侧文件通道是
**默认拒绝**的，所以只要被控端是从 GUI 启动的，主控端的目录浏览与双向文件传输就必然
拿到 `FILE_DENIED`（界面文案「被控端没有开启文件通道」）。与主控端、协议、用户网络
都无关。

本次把三条参数接进桌面壳，并按产品口径固定两个目录：

| 参数 | 值 | 说明 |
|---|---|---|
| `--allow-file-transfer` | 恒传 | 宿主默认拒绝的唯一放行入口 |
| `--browse-root` | `%USERPROFILE%`（Linux `$HOME`） | 远端浏览根 |
| `--file-recv-dir` | `%USERPROFILE%\Downloads\NYCDesk-recv`（Linux `$HOME/Downloads/NYCDesk-recv`） | 远端写入目录；不存在时启动前创建 |

实现位置：`apps/desktop_ui/lib/src/controlled/controlled_host.dart:360-417`（目录解析与创建）、
`:473-490`（参数接线）、`:592`（启动前建接收目录）。
文档：`docs/controlled-mode.md` §9、`docs/desktop-settings.md` §2、`docs/session-channels.md` §5。

## 2. 根因：能力装了，但产品路径没人接

1. **宿主默认拒绝是设计**：`native/host/main.cpp:443-448` 把 `allow_file_transfer`
   初始化为 `false`，`:857-870` 只有显式传参才放行；`:1098-1123` 在拿到
   `--allow-file-transfer` 后才启用浏览/接收，并且 `--send-file` 也要求它。
   没有这一位时，`native/common/src/session/file_browse.cpp:437/466` 直接回
   `FILE_DENIED`（reason: file channel disabled）。
2. **桌面壳的常量参数表只覆盖画面与媒体/输入**：`controlledHostArguments()` 在
   修复前只有 `--allow-camera` / `--allow-audio` / `--allow-input` 三个放行参数
   （`apps/desktop_ui/lib/src/controlled/controlled_host.dart`，修复前 `:407`）。
   `apps/desktop_ui/lib` 里 grep 不到 `allow-file-transfer` / `browse-root` /
   `file_recv_dir`，所以这不是"某条分支漏了"，而是这条能力从未进入产品启动路径。
3. **以前的验证为什么没碰到**：文件互传的落地与验收走的是 CLI / e2e 脚本，
   `tools/test/file-transfer-e2e.ps1:206-208` 与 `tools/test/e2e/linux_*` 都**显式**
   带 `--allow-file-transfer`。于是"文件互传可用"在命令行路径上一直成立，掩盖了
   桌面壳这条路径。`docs/controlled-mode.md` 甚至写着"参数只有四条"，把漏接写进了文档。
4. **单测的盲区**：`controlled_host_arguments_test.dart` 只逐项断言"已有设置 → 参数"
   和已知的三个 `--allow-*`，没有一张从宿主参数表反向检查"产品必须有"的清单。
   所以漏掉一整条能力时，测试全绿。

## 3. 改动

- `apps/desktop_ui/lib/src/controlled/controlled_host.dart`
  - 新增 `ControlledFileDirectories` / `controlledFileDirectories()`：
    平台由参数决定（`USERPROFILE` / `HOME` + 目标分隔符），不硬编码用户名；
    拿不到主目录时返回 `null`，不编路径。
  - 新增 `ensureControlledFileReceiveDirectory()`：启动宿主前建接收目录，失败不阻断
    （宿主落盘时会再试并如实回 `file_reject`）。
  - `controlledHostArguments()` 增加可选 `environment` / `isWindows`（测试注入用），
    并恒定输出三条文件通道参数。
  - `ProcessControlledHostLauncher` 的 `describe()`/`start()` 共用同一段参数；
    目录按"父进程环境 + 覆盖项"计算，避免测试注入的覆盖表不含主目录时把目录静默丢掉。
- `apps/desktop_ui/test/controlled_host_arguments_test.dart`
  - 新增 5 条用例：Windows 路径、Linux 路径、拿不到主目录时不编路径、接收目录创建、
    `describe()` 与实际启动参数同源。
  - 新增 1 条**结构护栏**：直接读 `native/host/main.cpp` 的 `is("--allow-*")` 解析分支，
    与 `controlledHostArguments()` 输出的 `--allow-*` 集合双向比对；宿主新增/删除授权位
    或壳漏传/多传都会红（不只是文件通道那一条）。
- `docs/controlled-mode.md` 新增 §9（口径 + 风险声明）与 §9.1（宿主授权参数对照表）；
  `docs/desktop-settings.md` 增加"不存在这个设置项"一行；
  `docs/session-channels.md` §5 指向同一口径。

## 4. 先红后绿（原文）

### 4.1 接线前（红）

只加目录解析函数与测试、不加参数，跑：

`cd apps/desktop_ui && flutter test -j 1 test/controlled_host_arguments_test.dart`

```
00:00 +11 -1: 文件通道：用户 2026-12-14 定，默认开启且没有界面开关 三条参数一条不少，两个目录按 Windows 口径拼 [E]
  Expected: contains '--allow-file-transfer'
    Actual: [
              '--serve',
              '--listen',
              '0.0.0.0:7812',
              '--print-port',
              '--video',
              '--fps',
              '30',
              '--require-code',
              '310002',
              '--pair-code',
              '310002',
              '--allow-camera',
              '--allow-audio',
              '--allow-input'
            ]
     Which: does not contain '--allow-file-transfer'
```

同轮另两条红：

```
Expected: '/home/probe'
  Actual: <null>

Expected: contains '--allow-file-transfer'
  Actual: [... '--allow-input']
```

结果：`18 过 / 3 红`，红的正是三条文件通道断言。

### 4.3 结构护栏的反向验证（红）

再把 **`--allow-input`**（一个与本单无关的旧授权位）从参数表里删掉，跑同一文件：

```
00:00 +11 -5: 宿主参数反查：任何一侧新增/删除 --allow-* 都必须红 宿主 --allow-* 集合与桌面壳的处置一一对应 [E]
  Expected: Set:[
              '--allow-input',
              '--allow-camera',
              '--allow-audio',
              '--allow-file-transfer'
            ]
    Actual: Set:['--allow-camera', '--allow-audio', '--allow-file-transfer']
     Which: does not contain '--allow-input'
```

这条红与文件通道无关，证明护栏检查的是"整张宿主授权表与壳的处置表一一对应"，
不是把文件通道单点断言抄一遍。恢复后 23/23 全绿。

### 4.2 接线后（绿）

```
00:00 +21: 生命周期参数：宿主跟着桌面端死 摘要只覆盖配置参数：换一个父 PID 不能改变摘要（否则永远无法接管）
00:00 +22: All tests passed!
```

（上面这轮是文件通道 5 条用例接入后的 22/22；随后又加了 4.3 的结构护栏，最终该文件 23/23。）

## 5. 宿主能力参数对照表

`native/host/main.cpp` 里与授权/目录相关的参数逐项对照桌面壳：

| 宿主参数 | 桌面壳是否传 | 结论 |
|---|---|---|
| `--allow-input` | 传 | 产品默认开（用户 2026-12-10 定，界面无开关） |
| `--allow-camera` | 传 | 同上 |
| `--allow-audio` | 传 | 同上 |
| `--allow-file-transfer` | **修复前不传 → 现在恒传** | 本单根因；默认拒绝，不传就是死的 |
| `--browse-root` | **修复前不传 → 现在恒传** | 产品口径固定为用户主目录，不跟随宿主隐式缺省 |
| `--file-recv-dir` | **修复前不传 → 现在恒传** | 产品口径固定为 `Downloads\NYCDesk-recv` |
| `--send-file` | 不传 | 这是"宿主主动发一份文件"的 CLI 用法（`main.cpp:869-870` 且必须同时给 `--allow-file-transfer`）。产品里发送由主控端在会话中发起，壳不该让宿主每次启动都推一个文件；没有产品入口，也不该有 |
| `--allow-unauthenticated` | 不传 | 这是显式声明"不认证"的回环/协议测试开关（`main.cpp:541`）。产品路径必须带码；传它等于把配对码闸门关掉 |
| `--no-input` / `--deny-media` | 不传 | 反方向调试开关，桌面壳永远不传（已有测试钉住） |
| `--camera-synthetic` / `--audio-synthetic` / `--cursor-synthetic` | 不传 | 合成设备/指针，CI 与取证用；产品路径不传 |

另发现（未在本单修改）：宿主 `--help` 文本没有列 `--allow-file-transfer` /
`--browse-root` / `--file-recv-dir`，命令行用户无法从帮助发现文件通道。改它要碰原生
`main.cpp` 并重跑原生构建，超出本单"Dart 接线"范围，已记在这里给下一单。

这张表同时落到了 `docs/controlled-mode.md` §9.1，下一个改这块的人先看到的是文档，
而不是这份报告。

## 6. Android：有没有读"能力位"？

结论：**没有 `file_channel` 能力位可读，错误完全来自错误码，不存在缓存导致必须重连。**

- 宿主注册只上报 `input` / `video`（有摄像头时加 `camera`）：
  `native/host/main.cpp:1866`。
- 协议的能力位前缀表只有 `role:` / `codec:` / `render:` / `input:` / `tls:`：
  `protocol/schema/protocol.toml:323`。没有文件通道命名空间。
- Android 的文件管理器把 `FILE_DENIED` 映射成人话：
  `apps/android/app/src/main/java/com/nycdesk/app/net/FileBrowseText.kt:17-18`；
  文件传输被拒走另一张表 `FileTransferText.kt`（`Denied` 原因），同样是错误码驱动。
- 不缓存"不可用"：每次请求 `RemoteFileBrowser.requestLocked()` 都清空
  `errorCode/errorText`（`RemoteFileBrowser.kt:100-120`）；打开文件面板时重新列一次
  （`MainActivity.kt:10030-10034`）。宿主已经带文件通道时，下一次 `file_list`
  直接成功，不需要重连。
- 边界：让一个已经跑着的宿主**从不带开关变成带开关**只能重启宿主进程，重启会断当前
  会话，这是"启动参数"的固有语义，不是能力位缓存。桌面壳现在每次启动都带，所以
  用户不会再遇到这个切换。

## 7. 验证（本机）

| 项 | 命令 | 结果 |
|---|---|---|
| 静态分析 | `cd apps/desktop_ui && flutter analyze` | `No issues found!`（31.5s） |
| 单测（本文件） | `flutter test -j 1 test/controlled_host_arguments_test.dart` | 23 通过（接线前 18 过 / 3 红；结构护栏反向验证另见 §4.3） |
| 全量单测 | `flutter test -j 1` | **892 通过 / 2 跳过**，`All tests passed!`（197.9s，`-j 1`） |
| 构建 | `flutter build windows --debug` | `√ Built ...nycdesk_desktop_ui.exe`（用另一 worktree 的 `nycdesk_host.exe` 作为 `NYCDESK_HOST_EXE` 仅补 `POST_BUILD` 拷贝依赖；本 worktree 无 `build/win_media`） |
| 门禁 | `python tools/ci/runall.py --gate-lines` | **GATES 11/11 PASS** |
| dup | 同上 | ratio=0.014748 / threshold=0.03 / headroom=**424** / input_digest=4ab9409dd6a9 |
| 文档漂移 | `python tools/ci/docs_drift.py` | `0 drift(s) in 0 file(s), 37 file(s) checked` |
| 协议生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=30, messages=64, errors=42)` |
| Android 单测（调查 CI 红时跑） | `cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks` | BUILD SUCCESSFUL；**1548 测试 / 0 失败 / 3 跳过** |

门禁明细：boundary `files=217 violations=0`，platform_loc 15880 / 7776 / 16295；
common_sync `missing=0 stale=0`；contract `checks=30 files=11 schema_rev=30`；
semantic `pairs=44 drifts=0`；secret `leaks=0`；trustpin `violations=0`；
authgate `unlisted=0 evidence=16/16`；metrics `reuse=0.7143`；rules_guard `changed=0`。

## 8. 开启文件通道后的风险声明

**可直接转给用户的原话**：拿到配对码的人连上即可浏览该用户主目录、往 `Downloads\NYCDesk-recv` 写文件。

文件通道开启后，持有配对码并完成会话的主控端可以：

- **浏览**该用户的整个主目录（`%USERPROFILE%`）及其下所有可读文件/目录结构，并下载
  其中的文件；
- **写入** `%USERPROFILE%\Downloads\NYCDesk-recv`（上传文件落在该目录）；
- **读取**用户自己从远端选中的文件（下载方向）。

这与"能看屏幕、能注入键鼠"是同一条信任边界，不是新增的第二条：配对码持有者本来就能
看到屏幕内容并操作桌面。风险控制点仍然是配对码本身——不要把码给不可信的人。产品
界面刻意不提供"只开画面不开文件"的开关：一个默认关闭的坏路径仍然存在，而用户无法
从界面上判断它在哪一半生效。

## 9. 未验证 / 边界

- **首轮 CI 的 `android-unit` 红不是代码问题**：失败 job 的 annotations 为
  `1548 tests completed, 14 failed, 3 skipped`，异常链是
  `java.io.IOException at HttpURLConnection` → `MavenArtifactFetcher.java:129`，
  即 CI 拉取 Robolectric/Maven 依赖失败；本机同一条
  `:app:testDebugUnitTest --rerun-tasks` 为 1548 / 0 失败 / 3 跳过。复跑以 CI 结果为准。
- 为把「刻意不传 `--allow-unauthenticated`」的对照写进文档与结构护栏，按 `authgate`
  要求登记了两处白名单理由并重签 `rules.lock.json`；没有改任何门禁阈值（`rules_guard`
  的 108 个 key 仍全部一致）。
- **真机端到端**（手机 ↔ 桌面实际传一个文件）未在本机重跑；本次证据到参数接线、
  单测、全量 Flutter 测试与门禁。需要真机验收的部分见 PR 说明。
- `flutter build windows` 的宿主产物来自另一个 worktree（本 worktree 未构建
  `native/win_media`）；本改动不碰原生代码，PR CI 的 `native-msvc` + `flutter-build`
  会从本分支重新构建。
- Android 未改代码，未在本单的正常验证链里跑；第 6 节结论来自源码阅读与既有错误码
  映射，不是真机日志。上面的 Android 单测是调查 CI 红时补跑的。
- 没有停 `nycdesk_unlock_service`，没有杀当前正在跑的宿主，没有向真实桌面注入输入。
