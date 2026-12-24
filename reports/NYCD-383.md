# NYCD-383：NYCD-352 剩余 P2/P3（unlock_service + linux_media）

## Outcome

已完成，PR **colinqd/NYCDesk#183** 已开（base `main`，分支 `fix/NYCD-383-unlock-linux-p2p3`，基于 `08cdc0301`）。按 Captain 口径**未合并**，等 Captain 建整合分支跑一次全量 CI 再合 main。

### NYCD-352 Findings 逐条核对（F-04~F-11）

- **F-04 已修（NYCD-357）**：核对 `helper_win.cpp` 的 LogHop 只在 Unlock 分支、`PasswordGuard` 在 replay/sink 早退之前，无需改动。
- **F-09 大部分已修，本次补残余**：`native/unlock_service/README.md:21-24,103-107,140-143`（lock_helper 文件行、执行路径块、锁屏共享段改为跟随当前输入桌面/不自己 SwitchDesktop/DDA→PrintWindow→GDI 顺序）；`helper_win.cpp:17-25` 顶部 SwitchDesktop 注释；`lock_helper_share_win.cpp:116-118` InputDesktopName 注释。
- **F-05 本次修**：`native/linux_media/tls_openssl.cpp:1114-1169` 抽出 `DialTlsImpl`，`Deadline` 在 `Dial` 之前创建（:1131），`Dial` 与 `Handshake` 共用预算，剩余为 0 直接 `Timeout`（:1144-1148）；`openssl_internal.hpp:42-53` 新增 `DialTlsWithDialer` 测试接缝；测试 `tls_openssl_test.cpp:1303`。
- **F-06 本次修**：`device_identity_linux.cpp:57-77` 新增 `EnforceDirectoryPermissions`（最终身份目录 0700 + 属主校验，跳过 `/`、`.`、`..`，:117-123）；`:154-180` 新增 `EnforceKeyFilePermissions`（普通文件/属主/0600 收窄，:189-193 在 `ReadKeyFile` 调用）；`:242-272` `WriteKeyFile` 改 `mkstemp` 唯一临时名 + `fchmod 0600` + `TempFileGuard`；测试 `tls_openssl_test.cpp:1349,1381`。
- **F-07 本次修**：`lock_share.hpp:75-88` / `lock_share.cpp:144-166` 新增纯函数 `PlanInputDrain(head, tail, capacity)`（capacity=0 或积压 > capacity 丢弃并重同步 tail=head）；`lock_helper_internal.hpp:65-67` 缓存 `input_capacity`，`lock_helper_share_win.cpp:112` 在 OpenShare 设置，`lock_helper_input_win.cpp:270-291` DrainInput 只用缓存值；测试 `unlock_lock_share_test.cpp:403`。
- **F-08 本次修**：`x11_display_opener.hpp:30-44` 新增 `OpenDisplayOnce` + `ScopedDisplayOpener`；`x11_capture.cpp:116-124,289-293,372-376,433-438`（Init/Shutdown 加 XioGuard）；`input_xtest.cpp:343-348,411-424`（Init/析构加 XioGuard）；`display_enum.cpp:180-190`（EnumerateMonitors 加守卫并用 OpenDisplayOnce）；`platform_caps_linux.cpp:68-82,158-170`（两个 Probe 加守卫 + XSync）；`x11_test_env.cpp:34-40` 新增 `OpenDisplayWithDeadFd`；测试 `x11_capture_test.cpp:251`、`xtest_backend_test.cpp:330`、`x11_display_test.cpp:204`、`platform_caps_test.cpp:95`。
- **F-10 本次修**：`win_detail.hpp:79-93` 收敛 `detail::DesktopNameOf`（删 `helper_input_win.cpp` / `lock_helper_input_win.cpp` 两份定义与 `helper_internal.hpp` 声明）；`helper_input_win.cpp:131-134` ClickScreenPoint 复用 `ToSendInputAbsolute`；`frame_stats.hpp:34-38` 新增 `IsBlackFrameFailure` 并在 `lock_helper_win.cpp:501` 使用；`lock_helper_input_win.cpp:231` `AdvanceToPasswordScreen` 复用 `DecideAdvancePasswordScreen`；测试 `unlock_frame_stats_test.cpp:67`。
- **F-11 本次修**：`client.cpp:192-199` EncodeRequest 失败 `transport_->Close()`；`auto_unlock.hpp:58-62` / `auto_unlock.cpp:92-102` 新增 `AutoUnlockShouldSave`，`ctl_main.cpp:93-98` 使用；`keyfile.hpp:28-30` 注释修正；`keyfile.cpp:49-84` 缺 ProgramData/HOME 返回空串不回退 LOCALAPPDATA、`KeyPathForSession` 返回空、`:135-150` `LoadOrCreateSessionKey` 返回 NotFound+detail，`ctl_main.cpp:241-245,275-278` keygen/load 前检查 key_path 空并报错；测试 `unlock_client_test.cpp:675`、`unlock_auto_unlock_test.cpp:335`、`unlock_keyfile_test.cpp:139`。

### 先证伪后绿（变异→红→恢复→绿）

- Windows 5 个变异：`PlanInputDrain` 改回 `count=head-tail` 不钳制、`IsBlackFrameFailure` 忽略 secure、`client.cpp` 不 Close、`AutoUnlockShouldSave` 恒等于 apply、`keyfile.cpp` 回退 LOCALAPPDATA —— 对应测试全部红，恢复后全绿。
- WSL TLS 3 个变异：`Deadline` 后置（elapsed=999ms 红）、`Enforce*` 直接 `return true`（红）、固定 `.tmp`（红）—— 恢复后绿（elapsed=599ms）。
- WSL X11 变异：去掉 4 处新增 XioGuard —— 4 条测试全部 exit=1 红，恢复后绿。

### 验证数字（最终树，报告提交前）

- **门禁**：`python tools/ci/runall.py` → **12/12 PASS**；dup `29877/2005260` ratio `0.014899` cap `30079` **headroom 202** blocks=10 `input_digest=d55db60c6ce7b8f58f43604b34cb03a6ff0db0a97044fe4ba41b73c0afd6139f`；boundary violations=0（platform_loc：win_media 16588 / linux_media 8306 / android 18263）；common_sync missing=0 stale=0；contract checks=31 files=93 schema_rev=35；semantic pairs=44 drifts=0；scancode 102；secret files=1549 leaks=0；trustpin files=864 violations=0；authgate files=1696 declarations=52 allowlisted=52 unlisted=0 stale=0 evidence=16/16；metrics reuse=0.7385 platform_loc=43157；rules_guard files=6 keys=116 changed=0；docs_drift files=39 drifts=0。
- **selftest**：`python tools/ci/runall.py --selftest` → **82/82 DETECTED -> OK**（首次 81/82，`gate ci_step` 临时目录 WinError 32 并发占用，重跑 82/82）。
- **协议**：`python protocol/codegen/gen.py --check` → 94 file(s) up to date（schema_rev=35, messages=82, errors=53）。
- **MinGW**：`cmake --build --preset common-mingw-debug` 成功；`ctest --test-dir build/ci/common-mingw-debug --parallel 4` 111 个中 3 个失败（host_serve、file_manager、host_parent_gone），原因是同机另一线程（NYCD-377）同时在跑 ctest 抢 CPU；串行重跑这 3 个全部通过（file_manager 550s）。
- **MSVC**：`bash tools/build/build_win_media.sh` 零告警（316 步）；`ctest --test-dir build/win_media --parallel 4` 38 个中 37 通过，`file_transfer_interference` 因同机另一线程（PID 35616）并发 ctest 失败；串行重跑通过（21.63s）。
- **WSL Linux TLS**：`ctest --test-dir ~/nycd383-tls` → **7/7 通过**（tls_openssl 6.07s、tls_all 6.17s、总 21.96s）。
- **WSL Linux capture**：`native/linux_media/container/run-ci.sh` → **17/17 通过**（BUILD-OK capture=ON，Xvfb :97，openh264 `/home/colin/oh264/usr`）。
- **基线**：`dup_baseline.json` 与 `rules.lock.json` 随代码变更刷新（cap 30022→30079 为比例公式随 token 变化，未抬 cap、未改阈值）；`reports/stage-b-metrics.md` 由 `metrics.py` 按 `rules.toml [metrics].report_path` 生成。

### 未验证

- F-05/F-06/F-08 在 WSL（Xvfb）验证，不是真实 Linux 桌面；F-06 属主校验未测（无法 chown）。
- F-07/F-10 的 Win32 路径只做纯函数单测，未真机锁屏复验。
- F-11 的 ctl 行为未真机跑。
- MinGW 111 个与 MSVC 38 个未在机器空闲时整轮重跑（失败项已串行重跑通过）。

## PR

- **colinqd/NYCDesk#183** `https://github.com/colinqd/NYCDesk/pull/183`
  - base `main`，head `fix/NYCD-383-unlock-linux-p2p3` @ `a0dcf334d`（代码提交；报告提交见 PR 最新 head）
  - **未合并**（按 Captain 口径：推分支 + 本地门禁 + 开 PR 后报告就绪，由 Captain 建整合分支跑全量 CI 再合 main）。
  - Capy 自动评审额度用尽；按 `skills/review-pr` 自审并回帖 `[review] 无 finding（人审）`（comment 8027307261）。

## Needs

无阻塞。提示：F-06 属主校验与 F-07/F-10/F-11 的真机路径需真机/真实 Linux 桌面复验；`dup` headroom 202 已接近黄色线（<200），下一批开工前建议先抽公共段。

## Cost

单线程；约 2 小时；工具往返约 90 次；构建/测试：MinGW 全量、MSVC 全量（`build_win_media.sh`）、WSL TLS、WSL capture（Xvfb）；临时目录 `D:\tmp\NYCD-383\` 与 WSL `~/nycd383-tls`、`~/nycd383-capture` 已清理。

## Lesson

- 共享内存里的容量字段不能每次重读：同会话普通用户可写，`input_capacity=0` 就是除零崩 SYSTEM 助手、`input_head` 改大就是几十亿次注入；校验一次后缓存，消费循环只用缓存值。
- Xlib 的 IO 错误处理器是 `exit(1)`：只给采集/注入主路径加守卫不够，枚举、探测、Init、Shutdown、析构这些「顺手开一次连接」的路径同样要包进 `XioGuard`，否则 X server 在窗口期消失仍会带走整个进程。
- 同机并发跑 ctest 会把时序敏感用例打成红（本轮 MinGW 3 个、MSVC 1 个），看到成片/单点时序失败先查并发进程，串行重跑确认后再归因。
