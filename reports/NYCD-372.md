# NYCD-372 复审批次 5（可维护性收尾）：拆 native 巨型文件

## Outcome

把三个原生巨型文件按内聚拆成多个 translation unit，**纯搬移、不改行为**，分 9 个提交、每步单独可编译。PR #170 已合并到 main（merge commit `965bb0176151d065b40d482a3554c06529c8652f`），并按 delivery 技能部署到本机 + 真机冒烟通过。

### host_runner.cpp：6,525 → 2,822 行（拆出 6 个 TU）

| 新文件 | 行数 | 内容 |
|---|---|---|
| `native/common/src/session/host_session_acquire.cpp` | 686 | 会话接入（直连/中继/打洞三条腿）、启动闸门、监听横幅、编码器配置 |
| `native/common/src/session/host_serve.cpp` | 121 | 长驻会话循环（`RunHostServe`） |
| `native/common/src/session/host_watchdog.cpp` | 114 | 宿主看门狗（卡死/帧/队列/采集/编码心跳） |
| `native/common/src/session/host_video_pipeline.cpp` | 1,688 | 视频泵：采集 → 判黑/静止/文字保护 → 裁剪缩放 → 编码 → 发送 → 恢复 |
| `native/common/src/session/host_media_streams.cpp` | 807 | 摄像头/麦克风：状态机接线、编码器生命周期、取帧/编码/发送、每秒读数 |
| `native/common/src/session/host_file_session.cpp` | 470 | 文件互传（会话内文件族 + 独立文件通道 + 文件管理器）与剪贴板 |

- 内部契约头（都在 `src/session/` 下，不属于公开接口）：`host_runner_internal.hpp`、`host_watchdog.hpp`、`host_video_pipeline.hpp`、`host_media_streams.hpp`、`host_file_session.hpp`。
- 视频泵采用「引用成员与 RunHost 局部变量同名」方案：143 个引用成员，函数体逐字搬移，只改跨 lambda 调用名；初始化顺序与行为零差异。构造函数内联回头文件（避免头/源两份 143 参数签名被 dup 门禁计成 922 token 重复块）。
- 新源文件同时加入 `native/common/CMakeLists.txt` 与 `native/win_media/CMakeLists.txt` 手写清单（common_sync 门禁）。

### helper_win.cpp：1,595 → 804 行

- `helper_input_win.cpp`（731 行）：SendInput 有界重试、安全桌面取帧、凭据面推进与口令注入。
- `helper_internal.hpp`（160 行）：两个 TU 之间的内部契约（常量、SendResult、BoxProbe、函数声明）。

### lock_helper_win.cpp：1,119 → 576 行

- `lock_helper_share_win.cpp`（191 行）：共享段/命名事件打开、填头、发布帧与日志。
- `lock_helper_input_win.cpp`（351 行）：输入环消费、SendInput 计数、掀幕布/推进凭据面/空闲抑制。
- `lock_helper_internal.hpp`：内部契约（常量、Share、函数声明）。

### 门禁基线（有理由的显式刷新，未抬 cap、未删断言）

- `tools/ci/rules.toml` authgate：`host_runner.cpp` 白名单 count 2→1，新增 `host_session_acquire.cpp` count=1；审计证据 `auth mode=refused` 随启动闸门迁到 `host_session_acquire.cpp`（`auth mode=srp/unauthenticated` 留在 `host_runner.cpp`）。
- `tools/ci/dup_baseline.json`：代码变更后按流程 `--update-baseline` 刷新为 **29025 / 2001145**（cap 30017，headroom **+992**，input_digest `21a547b8bb68`）；`rules_guard --update-lock` 重签。
- `reports/stage-b-metrics.md` 由 `metrics.py` 重生成。

### 自审发现并修复

- `[medium]` `host_file_session.cpp`：`Wire()` 里的 `log_browse` 原本是局部 lambda，文件消息 handler 以 `[this, &log_browse]` 捕获它；`Wire()` 返回后 handler 在会话循环里被调用时引用悬垂（原实现里它是 `RunHost` 的局部，活到会话结束）。已改为文件内自由函数 `LogBrowse(...)`，handler 只捕获 `[this]`（commit `8a4f4d134`）。

## PR

- colinqd/NYCDesk#170，head `50857919e88ffa380b531c3f0a5ccafd1c804948`，merge commit `965bb0176151d065b40d482a3554c06529c8652f`。
- 9 个提交：`5759f5cbf`（acquire）、`eee0d5ad7`（serve+watchdog）、`c65233b8a`（video pipeline）、`8f4a37d94`（media streams）、`de3a92db8`（file session）、`a9a76d052`（helper + lock_helper 子模块）、`e44584322`（视频泵构造内联 + 首轮基线刷新）、`8a4f4d134`（log_browse 悬垂引用修复）、`50857919e`（dup 基线刷新）。
- CI：19/19 checks 绿（含 8 个必需 check）。Capy 自动评审因组织额度用尽未运行（`This organization is out of credits`）；按 review-pr 技能做了人审并回帖（comment 8011982085），无 open finding。

## Needs

- 无阻塞项。可选后续：`host_runner.cpp` 剩余 2,822 行里锁屏共享/自动解锁（约 500 行）是下一个可继续拆的候选。

## Cost

- 约 2 小时（拆分 6 步 + 全量验证 2 轮 + 部署 + 真机冒烟）。

## Lesson

- **引用成员同名方案**让 1,650 行视频泵的搬移几乎零语义改动（编译器检查遗漏），但头/源两份 143 参数构造函数签名会被 dup 门禁计成 922 token 重复块（两侧共 ~1,844）——构造函数内联回头文件即可消除。
- **跨 TU 搬移 lambda 时要查捕获对象的生存期**：原实现里 `RunHost` 的局部 lambda 活到会话结束，搬进 `Wire()` 后变成悬垂引用；无捕获 lambda 应直接提成自由函数。
- authgate 的「声明点白名单 + 审计证据锚点」按文件路径登记，拆分文件时必须同步迁移（`auth mode=refused` 随 `ValidateHostStart` 迁到 `host_session_acquire.cpp`）。

## 验证（head `50857919e` / 合并后 `965bb017`）

- MinGW：`cmake --build --preset common-mingw-debug` 通过；`ctest --test-dir build/ci/common-mingw-debug` **111/111**（在 `8a4f4d134` 上实测；`e44584322` 上同样 111/111）。
- MSVC：`bash tools/build/build_win_media.sh` **0 告警**（/W4 /WX）；`ctest --test-dir build/win_media` **38/38**（在 `8a4f4d134` 上实测）。
- 门禁：`python tools/ci/runall.py` **11/11**（dup 29025/2001145，cap 30017，headroom +992，digest `21a547b8bb68`；boundary `native/win_media` 16588/16600；common_sync missing=0；authgate 52/52 + evidence 16/16）。
- `python tools/ci/runall.py --selftest` **71/71**；`python protocol/codegen/gen.py --check` 94 files up to date；`ruff check tools/ci` 全过。
- 函数集合比对：原文件与拆分后文件的函数名集合无遗漏（`NowMs`/`SinceMs` 为内部头 inline）。

## 部署与真机冒烟（合并后 `965bb017`）

- 交付包：`bash /d/CapyData/build/final-build.sh 965bb0176151d065b40d482a3554c06529c8652f` 通过（HEAD 断言一致）。
  - `nycdesk_host.exe` sha256 `1925d289bda6c4a4…`（1,585,664 B），已装到两份 Programs 目录并核对 sha 一致。
  - 解锁服务 `nycdesk_unlock_service.exe` sha256 `e397b2ba3acc6870…`（341,504 B），经 `C:\ProgramData\NYCDesk\upgrade\` 由 `NYCDeskUpgrade` 任务于 07:22:07 应用（`apply.log`：`installed_sha=E397B2BA… match=True`、`ctl: {"service":"running","running":true,"available":true}`）。
  - APK sha256 `cf7626401267ef41…`（未安装，按技能默认只交付路径）。
- 宿主重启：旧 pid 32660 停止，新 pid 20300 由 `start-host.ps1 -ParentPid 29464` 拉起；7812 监听；`openssl s_client -connect 127.0.0.1:7812 -tls1_3 -brief` → `CONNECTION ESTABLISHED` / `Protocol version: TLSv1.3`。
- 真机冒烟（`.7`，直连 + 锁屏自动解锁一次）：
  - 前置：idle 14810s（>300s）；`auto-unlock status` enabled=1 learned=1 available=1；LogonUI 不在；手机 App 前台，uiautomator dump 确认「连接」按钮 bounds `[88,578][2228,699]` 后点击。
  - 直连：`session_link=direct`，`host_heartbeat state=session … frame_id=1→6→23`，`fb_rx … recv_frames` 在涨。
  - 锁屏：`LockWorkStation` → `lock_state pushed state=Locked seq=2 sent=ok`、`lock_screen share=on source=1920x1080 at 0,0 display=0`、`lock_share_state pushed state=Sharing reason=Ok seq=1 sent=ok`。
  - 自动解锁：`auto_unlock attempt=1 result=unlocked detail=- failures=0`、`lock_state pushed state=Unlocked seq=3 sent=ok`、`lock_screen share=off why=unlocked capture_reinit=Ok`、`lock_share_state pushed state=Stopped reason=Ok seq=2 sent=ok`。
  - 解锁后：会话存活（`capture=gdi`、`frame_id=28`、`video_live fps=0.9 kbps=1588.5`），LogonUI 不在，宿主 20300 / 解锁服务 10580 在跑。

## 未做 / 未验证

- 未修 NYCD-352 F-07 等行为缺陷（本任务纯搬移）。
- 未在 Linux 上跑 ctest（本机无 WSL 车道；CI 的 `native-common-linux` / `linux-media-*` 已绿）。
- 桌面壳 exe / `data/app.so` 的替换：两份 Programs 目录已整包覆盖（`cp -rf` 无报错），但运行中的壳 29464 未重启（按约束不动壳），其内存里仍是旧映像；本次改动只在宿主与解锁服务，壳无需重启。
- 手机 APK 未安装（按 delivery 技能默认只交付路径）。
