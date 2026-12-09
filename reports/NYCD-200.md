# NYCD-200 Android 主控端 → Windows 被控端：鼠标指针不随单指移动

分支 **`nycd200`**（base `main @ 756c5a24`），head **`10dea3a3`**，本地提交、未 push、未开 PR。

## Outcome

### 1. 一句话结论

**断的不是「移动这一路」。** 输入链四跳全部实测通（发送 → 坐标口径 → 宿主解码/应用 → 注入后端），
用户看不到指针跟随，是因为**指针只以视频像素的形式存在**（`cursor_baked=1`），而那场会话的视频被饿到
0.2–30 fps、单次断流最长 7.07 s、分辨率每秒来回翻，且默认用的是软编（同期硬件 MFT `usable=1`）。
点击之所以落地：按钮帧走的是**被优先的输入通道**，与视频无关。

A–E 五个假设逐条证伪，见 §2。真要说"断在哪"，断在**指针没有自己的通道**——这与 `docs/session-channels.md`
里用户 2026-11-30 的决议「一个 Session 四个逻辑通道；光标不进视频编码，客户端本地合成」正好相反，
那条决议从未落地。

### 2. 逐跳证据（观测手段 + 实际值）

| 跳 | 观测手段 | 实际值 | 判定 |
|---|---|---|---|
| ① 客户端发不发 move | 模拟机 `nycdesk-test` 装 0.5.0（`D:/CapyData/build/nycdesk-050/nycdesk-android-0.5.0.apk`，sha256 前 16 `b033da744a455efc`）→ `nycdesk_host --serve --listen 127.0.0.1:18820 --echo-only --echo-input --require-code ABCD23 --profile test` → `am start … --es direct_host 10.0.2.2 --ei direct_port 18820 --es direct_code/srp_code ABCD23 --es session_pin <spki> --ez auto_connect true` → 点「信任并连接」→ `adb shell input swipe` 三次 | `input_rx` **172 条 `MouseMove` / 137 个不同 `x_norm`**；`y_norm` 8786→8717→8371→…→0 单调；swipe 期间 **0 条 `MouseButton`** | A、B 证伪 |
| ② 坐标口径 | 帧内容 + `Msg.inputFrame`（`protocol/Msg.kt:150-190`） | 帧里是**绝对归一化** `x_norm/y_norm`（0..10000），`dx=dy=0`；`DeliverPendingMove`（`native/common/src/input/input_pipeline.cpp:389-420`）在 `dx==dy==0` 时只用 x_norm/y_norm → `WinInput::MouseAbsolute`（`native/win_media/input_win.cpp:360-392`，`MOVE|ABSOLUTE|VIRTUALDESK`）。两端口径一致 | C 证伪 |
| ③ 宿主解不解得出 | 回环回放：`nycdesk_client --input-script moves.ndjson`（60 条绝对 move）→ `--echo-input` 宿主 | `input_rx` **60/60**；`input_stats applied=61 dropped_stale=0 merged_moves=0 rejected=0` | 通 |
| ③' 真实会话 | 用户今天 07:35 那场的宿主日志 `%LOCALAPPDATA%/NYCDesk/host-20261209-073506.log` | 07:39:33 `input_stats applied=767 dropped_stale=0 merged_moves=0 rejected=0 release_all=3`；`input_authorization=granted`；`srp_ok role=host peer=nycdesk-android` | 通（767 条全部注入成功、0 条被丢/被合并） |
| ④ 后端有没有阈值去重 | 读实现 + 上面的计数 | `MouseAbsolute` 无任何位置去重/阈值；pipeline 只在**同一时钟读数**内合并（`input_pipeline.cpp:356-374`），而宿主每条输入处理完都 `Flush`（`host_runner.cpp:3830-3835`）→ 实测 `merged_moves=0` | D 证伪 |
| ⑤ 指针在不在画面里 | 本机实抓一帧：宿主 `--video --frames 6 --capture wgc`（**没给 `--allow-input`**，不会注入），客户 `--save-frame`；`GetCursorPos=1607,569`；把该点周围 40×40 转成 ASCII 亮度图 | `capture_diag backend=wgc_display stage=ready cursor_baked=1`；ASCII 图上箭头（白填充+黑描边）**正好落在 1607,569** | 指针靠视频像素存在 |

第五跳还顺手排除了一个候选：我按真实光标像素做了「光标在静止画面上移动」的探针
（`frame_change` 直接编译，48×48 真实光标补丁，1–6 px/帧），**10 帧一段全部判为 changed**，
所以静止判定不是主要凶手。

**真正不一致的数字**（同一份 07:35 日志，session 2 共 171 s）：

| 事实 | 原文 |
|---|---|
| 视频总产出 | `video_tx frames=530 bytes=8497731 keyframes=46 … skipped=85` → **≈3.1 fps** |
| 最长断流 | `video_static leave skipped=79 silent_ms=7074`；另有 `silent_ms=1205` |
| 分辨率来回翻 | 07:37:50.5 `step=resolution 1920→1280 reason=loss`；07:37:53.0 `1280→960`；07:37:53.0 `960→1920 reason=viewport`；07:37:53.5 `1920→1280`；07:37:54.0 `1280→1920 reason=viewport` ——**每秒两次** |
| 编码器 | `host_state capture_level=wgc capture_degraded=0 encoder=mf_software`，而同期 `encoder_cap name="NVIDIA H.264 Encoder MFT" enum=hardware usable=1`、`H264 Encoder MFT usable=1`；桌面壳不传 `--encoder`，宿主默认就是 `mf_software` |

### 3. 修法（需要你拍板，因为三条各踩不同的边界）

- **A（真修，对齐 `docs/session-channels.md`）**：光标走独立轻量通道、客户端本地合成，视频帧不再携带指针。
  改协议（新增/启用光标消息）+ Android 渲染 + 宿主停烘焙（`allow_cursor=false`）。这是唯一能让指针延迟
  与视频帧率脱钩的做法，但要动 schema（schema_rev 递增）与三端生成物，**属架构/协议变更**。
- **B（本线可做，只动 common）**：`InputPipeline` 暴露「最近一次 pointer move 落地时刻」，`host_runner`
  的静止闸门加一条：后端 `cursor_baked()` 且此后**还没发过帧** → 强行发送。约 30 行 + 一个假捕获宿主用例，
  堵死「光标单独引起的帧被当静止吞掉」；不解决"视频整体很慢"。
- **C（立刻见效，运维/默认值）**：默认编码器从 `mf_software` 改成「有可用硬件 MFT 就用」（`--encoder auto`）。
  本机实测硬编 `usable=1`，这是那场会话只有 3 fps 的最可能主因。要不要改默认值是产品决定（质量/回归风险）。

我的建议：**先 B + C，A 单独立项**。B 保证"指针动就有帧"，C 把帧率拉回可用区间；A 才是把指针从视频里
摘出去的正解。

### 4. 为什么以前没发现

这条功能**所有**既有证据量的都是"宿主应用了几条输入"：echo 的 `input_rx`、`input_stats applied`、
假后端计数、单测里的 `calls.size()`。这些都只证明「消息到了后端」，不证明「用户看见指针动了」。
而 `docs/contracts.md` §4 的约定是：`cursor_baked=1` 时**桌面壳藏掉本地光标**，Android 端又从来不画本地光标
——于是 Android 主控端上指针**只有一个来源：视频像素**。没有一条验收标准写过「一次 pointer move 必须产生一张
被发出去的帧」，所以视频被饿成 3 fps 时，全套单测与门禁照旧全绿。

### 5. 单测与门禁

本轮**不改产品代码**（移动链没有缺陷），只把实测到的契约钉成用例，防下一次静默回归：

| 用例 | 文件 | 断言 |
|---|---|---|
| `dragOf100px_emitsMonotonicAbsoluteMoves_onePerTouchFrame` | `apps/android/app/src/test/java/com/nycdesk/app/input/DragMoveStreamTest.kt` | 拖动 100 px（20 帧）→ 21 条绝对帧、`x_norm` 单调 1000→2000、无重复落点 |
| `tapBeforeDragStillDeclaresLandingPoint` | 同上 | 拖过阈值后落点未变不发第二条；新手势从新落点起算 |
| `input_pipeline_delivers_every_move_across_ticks` | `tests/native/input_pipeline_test.cpp` | 20 拍（16 ms/拍）→ 20 次后端调用、坐标换算逐条对齐、`merged_moves=0` |

红过吗：这一条**没有"先红"证据**（它钉的是已成立的契约），我能给的等价红证据是实测反例——
把 `pointerCount` 误读成 2 时 `onTrack` 一条都不响（`TouchGestureTracker.move` 的双指分支），
以及 `InputCoalescer` 只 submit 不 drain 时帧数为 0。**如实标注：这是契约用例，不是缺陷的回归用例。**

```
Android: :app:testDebugUnitTest --rerun-tasks → 1353 通过 / 0 失败 / 3 跳过（基线 1351/0/3，+2）
MinGW  : ctest --test-dir build/ci/common-mingw-debug → 87/87 通过（158.7 s）
门禁   : python tools/ci/runall.py → 10/10 PASS
         dup ratio=0.014759 tokens=22054/1494272 cap=22414 headroom=360 input_digest=8a195b06fb3e
         boundary platform_loc: native/win_media 15047（未动）、linux_media 7341、android 14759
selftest: python tools/ci/runall.py --selftest → 44/44 DETECTED -> OK
协议   : python protocol/codegen/gen.py --check → 12 file(s) up to date
```

dup 余量 360（基线 348，未抬 cap）。`reports/stage-b-metrics.md` 随门禁重算（平台 LOC 37091→37147，
重复率仍 1.48%）。

### 6. DEFERRED（真机项，用户明示明天自己验；今天只用模拟机）

三步手工验法（真机 `Google Pixel`/`192.168.110.7` 由用户操作，我不碰）：

1. 被控端（这台 Windows）桌面壳里打开「允许远程输入」，手机主控端连上同一会话；
2. 手机单指在画面上**慢慢画一个圈**（约 2 秒一圈），看被控端画面里的箭头：应连续跟手；
   若断顿，记下当时秒数；
3. 取同一时刻的 `%LOCALAPPDATA%/NYCDesk/host-*.log`：看 `video_live fps=` 与 `video_static … silent_ms=`
   —— 若 fps < 10 而 `input_stats applied` 一直在涨，就复现了本报告的结论（输入通、画面饿）。

**未验证**：真机上指针跟随（DEFERRED）；选项 A/B/C 都还没实现。

## PR

无（本队规矩：本地分支 + head sha，不 push、不开 PR）。分支 `nycd200`，head `10dea3a3`。

## Needs

- **需要你拍板**：走 A / B / C 哪条（见 §3）。B 我可以直接做；C 是默认值决定；A 动协议，必须先过你。
- 三问（本轮新增的两条契约用例）：**必须=是**（移动链曾两次无声退化，NYCD-51 与本次都只能靠真机发现）；
  **客户需要=否**（用例不是客户可见功能）；**缺了达不到要求=否**（输入链已通，缺的是指针通道）。

## Cost

一个 turn：模拟机冷启 + APK 安装 + 3 次 swipe + 1 次真实桌面抓帧（只读，无注入）+ 全量三端测试。
**未碰任何真机**（`.7` 与无线调试那台全程没连），测试宿主全部 `--echo-only`（NullInputBackend）。

## Lesson

**「输入被应用」不等于「用户看见指针动了」。** 这条功能的所有既有证据量的都是前者；
以后凡是「指针/画面跟随」类缺陷，判据必须是**一帧被发出去**（`video_tx` 增一），而不是 `applied` 增一。
第二次出现同类症状时先问一句：用户看到的那个对象，是谁在画它。
