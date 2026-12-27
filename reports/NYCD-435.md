# NYCD-435 · render_health 白屏假阳性：主腿单方面推翻 PrintWindow 腿的 Blank

## Outcome

**已修**：`render_health` 的判据从「屏幕腿说了算、PrintWindow 腿只记日志」改成「腿间否决」——
任一腿强判 Blank 就按 Blank 触发降级重启；屏幕腿的 Content 不再能单方面推翻 PrintWindow 腿的
Blank。判据放在 `native/common`（纯逻辑、有单测），runner 只接线；`gpu_watchdog` 的重启机制
本身未动，`win_media` 未动（余量仍 76 行）。

### 复现（DHL 本机，NYCD-433 GUI 复现床）

复现床：隔离实例（`LOCALAPPDATA/APPDATA=D:\tmp\NYCD-435\guirepro\lc*`）+ echo 宿主
（`nycdesk_host.exe --listen 127.0.0.1:47310 --print-port --echo-only --echo-input --serve --video
--stimulus-bmp D:\tmp\NYCD-435\guirepro\stim.bmp --require-code 435435 --profile test
--instance-dir ... --identity-dir ...`）+ 合成帧（1280×720 渐变 BMP）。

1. **D3D 档首帧白屏确实存在**：产品 runner 在 default 档启动时，首帧回调前窗口客户区是纯白
   （0.446–0.553s 实测屏幕腿 `mean=255.0 stddev=0.35`，PrintWindow 腿 `mean=255.0 stddev=0.00`
   → 两腿都判 Blank）。本机默认 D3D11 设备创建是间歇性的：软件降级进程里实测到
   `ERR: DisplayD3D.cpp:158 (CreateRendererD3D): Failed to create D3D renderer: Could not create
   D3D11 device.` / `ANGLE Display::initialize error 12289: No available renderers.` /
   `EGL Error: Not Initialized (12289) Failed to initialize EGL via ANGLE`。
2. **误判可稳定复现**：用 NYCD-262 的白帧实验台（纯白 Flutter 包 `data/` 换进产品 runner）+
   客户区顶部 1px 灰边（RGB 161，模拟现场白屏上的 1px 边线/标题栏残影）：
   - 屏幕腿：`render_health stage=default verdict=Content measured=1 mean=254.7 stddev=5.10 non_black=1.0000`
   - PrintWindow 腿：`render_health_leg leg=printwindow stage=default verdict=Blank measured=1 mean=255.0 stddev=0.00 non_black=1.0000`
   - **没有 `renderer_fallback` 行** → 不降级，窗口停在白屏。
   这组数字与 NYCD-396 记录的 `mean=254.8 stddev=5.07` 同量级，是同一个假阳性家族。
3. **修复后同一复现床**：
   - 屏幕腿仍 `verdict=Content mean=254.7 stddev=5.09`，PrintWindow 腿仍 `verdict=Blank`；
   - 新增 `render_health_consensus stage=default verdict=Blank screen=Content printwindow=Blank`；
   - 立刻出现 `renderer_fallback reason=first_frame_not_presented from=default to=reinit_surface
     verdict=Blank measured=1 mean=254.7 stddev=5.09 non_black=1.0000` → 降级阶梯启动。
4. **反向验证（不许误伤正常机器）**：产品 App 正常启动（D3D11 成功）时两腿都是
   `verdict=Content mean=213.8 stddev=71.68`，`render_health_consensus ... verdict=Content`，
   无 `renderer_fallback`；纯白无边的白帧包两腿都 Blank，仍按原口径降级。

### 根因（为什么会发生 + 怎么不再发生）

**为什么会发生**：

- `apps/desktop_ui/windows/runner/flutter_window.cpp:341-353`（修复前）同时算了
  `screen_verdict` 与 `printwindow_verdict`，但**只用 `screen_verdict` 做决定**：
  `if (screen_verdict == Content || ...) { health_check_done_ = true; return; }`，
  `NextRendererStage(renderer_stage_, screen_verdict)` 也只吃屏幕腿。PrintWindow 腿只打日志。
- `native/common/include/nycdesk/common/render_fallback.hpp:102-113` 的 `JudgeWindowFrame` 判
  Blank 的条件是 `stddev < 1.5` 或 `non_black <= 0.002`。白屏上只要有一条 1px 的边线/标题栏
  残影，stddev 就会被顶过 1.5 → 判 Content。这个阈值是「有纹理就算内容」的启发式，细边线
  恰好是它分不出来的纹理。
- 两条腿对同一块客户区给出相反结论时（屏幕 Content / PrintWindow Blank），旧实现让屏幕腿
  单方面说了算 → 不降级 → 窗口永远白屏不可操作。

**为什么以前的修法没碰到它**：

- NYCD-262 的阶梯只按屏幕腿判空，PrintWindow 腿当时定位为「归因」；白屏+边线这种
  「屏幕腿假阳性」不在它的判据里。
- NYCD-396 修的是**软件降级本身**（`ANGLE_DEFAULT_PLATFORM=swiftshader` + `bInheritHandles=TRUE`），
  并把这条 `render_health` 假阳性如实记为「未修」。
- #216（NYCD-426，`gpu_watchdog`）修的是**启动后**的 D3D11 设备丢失（`GetDeviceRemovedReason`
  轮询 + 重启恢复），不覆盖**启动首帧**的呈现判据；两者是互补的两条路，不是同一条。

**怎么不再发生**：

- `native/common/include/nycdesk/common/render_fallback.hpp:128` 新增
  `CombineRenderHealthVerdicts(screen, printwindow)`：任一腿 `Blank` → `Blank`（否决）；
  否则沿用屏幕腿（Content 仍以屏幕腿为准，PrintWindow 只做否决、不做确认；屏幕腿 NoData
  仍按原口径降级，不会被 PrintWindow 的 Content 洗成正常）。
- `apps/desktop_ui/windows/runner/flutter_window.cpp:344-351` 用合成后的 `verdict` 做
  `health_check_done_`、`NextRendererStage`、`FormatRendererFallbackLog`、`ShowGdiFallback`
  的唯一输入，并新增 `render_health_consensus` 一行把两腿与最终结论放在一起。
- 不调阈值：`kWindowUniformStddev` 保持 1.5；修的是「谁说了算」，不是「多像纹理才算纹理」。
- 三例夹具钉住：白屏帧（两腿 Blank → 降级）、黑边帧（屏幕 Content / PrintWindow Blank →
  否决降级）、正常帧（两腿 Content → 不降级）；另加 NoData 组合与日志格式用例。

### 改动文件

- `native/common/include/nycdesk/common/render_fallback.hpp:128`：`CombineRenderHealthVerdicts`；
  `:252`：`FormatRenderHealthConsensusLog`；`:97-103` 补假阳性说明。
- `apps/desktop_ui/windows/runner/flutter_window.cpp:344-377,397-401`：改用合成 verdict。
- `apps/desktop_ui/windows/runner/render_health_probe.h:19-20`：补 PrintWindow 腿的否决职责。
- `tests/native/render_fallback_test.cpp:60-90`：三例夹具；`:200-290`：5 条新用例。
- `tools/ci/dup_baseline.json` / `tools/ci/rules.lock.json` / `reports/stage-b-metrics.md`：
  按门禁要求刷新 dup 基线（公式/阈值未动）。

### 先红后绿

**RED**（把 `CombineRenderHealthVerdicts` 临时改回旧口径 `return screen;`，重编 `nycdesk_tests`）：

```text
FAIL tests/native/render_fallback_test.cpp:239 CHECK 失败: combined == Blank
FAIL tests/native/render_fallback_test.cpp:240 CHECK 失败: NextRendererStage(kDefault, combined) == kReinitSurface
[  FAILED  ] render_fallback_black_border_frame_printwindow_vetoes_screen_content（2 处断言失败）
FAIL tests/native/render_fallback_test.cpp:277 CHECK 失败: CombineRenderHealthVerdicts(Content, Blank) == Blank
[  FAILED  ] render_fallback_consensus_keeps_screen_nodata_and_content（1 处断言失败）
用例 26 个，失败 2 个，断言失败 3 处
```

**GREEN**（恢复否决规则）：

```text
用例 26 个，失败 0 个，断言失败 0 处
ctest -R '^render_fallback$' → 1/1 Passed
```

### 验证命令与数字（本 worktree 实测）

- MinGW 构建：`cd native && cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug`
  → 成功（`NYCDESK_WERROR=ON`，0 告警）。
- 本机 ctest（相关项）：`ctest --test-dir build/ci/common-mingw-debug -R '^render_fallback$' --output-on-failure`
  → **1/1 Passed**；`./build/ci/common-mingw-debug/nycdesk_tests.exe --filter=render_fallback`
  → **26/26**。
- Runner 构建：`cd apps/desktop_ui && flutter build windows --release` → 成功（MSVC `/W4 /WX`）。
- Flutter：`flutter analyze` → **No issues found!**；`flutter test -j 1 test/app_shell_test.dart
  test/control_panel_test.dart` → **35 passed**（未改 Dart，按任务书不跑全量）。
- 门禁：`python tools/ci/runall.py` → **12/12 PASS**；`--selftest` → **82/82 DETECTED -> OK**；
  `python protocol/codegen/gen.py --check` → **94 files up to date**（schema_rev=35, messages=82, errors=53）。
  - dup：`ratio=0.01471`，`tokens=29986/2038471`，`cap=30577`，**headroom=591**，`blocks=10`，
    `input_digest=96d94912270a`（已按流程 `--update-baseline` 并重签 `rules.lock.json`）。
  - boundary：`native/win_media` **16524/16600（余量 76，未动）**、`native/linux_media` 8315、
    `apps/android/app/src/main` 18141；violations=0。
  - common_sync：common=100 / win=101 / excluded=4 / missing=0 / stale=0。
  - contract：31 checks / 93 files / schema_rev=35；semantic：44 pairs / 0 drifts；
    secret：1570 files / 0 leaks；trustpin：863 files / 0 violations；authgate：1682 files /
    49 declarations / 49 allowlisted；metrics：reuse=0.7402；rules_guard：6 files / 116 keys /
    0 changed；docs_drift：17 files / 0 drifts。
- **未跑全量**（按任务书「结果优先全量后置」）：全量 ctest / 全量 flutter test / 全量 verify 车道
  留给 CI。

### 边界

- 未碰 #219 的 `desktop_ui` Dart 焦点改动（在审）。
- 未动 `gpu_watchdog` 重启机制本身，只改判据。
- 未动 `native/win_media`（余量仍 76 行）；判据在 `native/common`，runner 只接线。
- 临时文件 `D:\tmp\NYCD-435\` 收口已清；测试宿主/UI 进程已停（用户生产壳 17164 / 宿主 29852 未动）。

## PR

- **PR #220**：https://github.com/colinqd/NYCDesk/pull/220（base `main`，分支
  `fix/NYCD-435-render-health-veto`，head `5a71126cb381e1288f50c5813ac401ba15f8376a`）。
- 改动：8 个文件（+364/−39），含 `reports/NYCD-435.md`、三例夹具与 5 条新用例；
  `tools/ci/dup_baseline.json` / `rules.lock.json` / `reports/stage-b-metrics.md` 按门禁要求刷新。
- GitHub CI：**19/19 checks 绿**（`analyze (c-cpp/go/python)`、`android-unit`、`Android debug APK`、
  `flutter-desktop`、`flutter-build`、`go`、`native-mingw`、`native-msvc`、`native-common-linux`、
  `linux-media-transport`、`linux-media-tls`、`Windows native runtime + local signaling`、
  `Windows GUI portable package`、`CodeQL`、`checks`、`Kotlin detekt + ktlint`、`Python ruff`）。
- 自动评审：组织额度耗尽未跑成（`insufficient_credits`，无 findings）。

## Needs

- 无阻塞项。可选后续：把 `render_health_consensus` 行纳入现场排障口径（支持/日志页 grep 这一行
  就能区分「屏幕腿假阳性被否决」与「两腿都 Blank」）。

## Cost

- 本线程：约 1.5 小时（含复现床搭建、白帧实验台、先红后绿、门禁与 runner 重建）；token 以平台账单为准。

## Lesson

- **「主腿说了算」在两条腿给出相反结论时就是单点故障**：屏幕腿的阈值是启发式，白屏上一条 1px
  边线就能把它骗成 Content；PrintWindow 腿的 Blank 是同一块矩形的强反证。判据应该让强反证
  能否决，而不是让主腿单方面覆盖。
- **复现不了现场故障时，复现「像素状态」而不是等故障**：D3D11 设备创建失败是间歇性的，但
  「白屏 + 1px 边线」的像素状态可以用白帧包 + 1px 覆盖层稳定造出来，并且走的是产品 runner 的
  真实 `SampleWindowHealth` / `JudgeWindowFrame` 路径。
- **先红后绿要红在「旧口径」上**：把 `CombineRenderHealthVerdicts` 临时改回 `return screen;`
  再跑，黑边帧用例正好红在 `combined == Blank` 与 `NextRendererStage == kReinitSurface` 两处，
  证明新用例钉的是行为而不是实现细节。
