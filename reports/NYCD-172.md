---
status: active
as_of: 2026-12-07
scope: NYCD-172 被控端分段布局（直连 / 信令服务器）+ 摄像头 / 麦克风授权搬到被控页 + 麦克风通路补齐
---

# NYCD-172 被控端分段布局与摄像头 / 麦克风授权

分支 `feat/NYCD-172-controlled-segments-media`（从 main `6d92830d` 起；未 push、未开 PR）。
head sha 见交付汇报（放进提交里的文件写不了自己的 sha）。截图在 `renders/NYCD-172/`。

## 结论

被控页现在与主控页同样是**分段切换**：

- 顶部**事实摘要**常驻（直连是否在听 / 信令是否已注册），并写明「两条路同时成立，分段只切换你看哪一组」。
- 下面是 `SegmentedButton`「直连 / 信令服务器」：切到哪一组只渲染那一组的字段与状态。
- 「直连」组里新增**媒体授权两行**：「允许主控端查看本机摄像头」「允许主控端听本机麦克风」，
  默认关，开关旁一句话说明风险与后果。开关与设置页「高级」那两处是**同一个字段、同一份文案**。
- 麦克风通路补齐：`ControlledSettings.allowRemoteAudio`（默认 false）→ `--allow-audio`；
  旧设置文件缺字段按 false 读（fail-closed）。
- 改动立刻写盘，但要**重启被控**才交给宿主：沿用 NYCD-169 的提示与「立即重启被控」，没有新机制。
- Android 主控端 `camera_state(denied)` / `audio_state(denied)` 的文案改成指向
  「电脑端『被控端 → 直连 → 允许主控端查看本机摄像头』」，不再教用户加命令行参数。

## 1. 根因

1. **开关藏得太深等于没有**：宿主侧 `--allow-camera` 一直存在，桌面端也一直按
   `ControlledSettings.allowRemoteCamera` 传（`controlled_host.dart:369`），但唯一的开关在
   「设置 → 高级」里且默认 false。用户在手机上点摄像头，拿到的是「被控端没有打开选项」，
   而他在电脑前看到的当前页（被控页）没有任何入口。
2. **麦克风根本没有通路**：`controlledHostArguments()` 从不传 `--allow-audio`，
   `ControlledSettings` 里也没有对应字段。宿主日志会打 `audio_authorization=denied
   reason=no-allow-audio`，界面无从打开——不是"没生效"，是**接线不存在**。
3. **两条路纵向堆叠**：NYCD-169 把「直连」与「信令服务器」摆成两块并列区块，理由是"两条路同时成立"。
   这个理由只对了一半：**事实**同时成立，但**字段**不需要同时显示。用户要的是主控页那种分段，
   一眼一类事。上一版没有分段，是因为把"同时成立"误当成"必须同时显示"。
4. **错误文案指向一个用户到不了的地方**：手机端被拒时写的是「需要在被控端启动时加 --allow-camera」，
   但手机用户根本看不到电脑端的命令行参数，也没有手改宿主启动参数的手段。

为什么以前的修法没碰到：NYCD-169 的验收只覆盖"端口就地可改 + 两份设置同步"，
没有一条断言把媒体授权从设置页搬到被控页，也没有一条断言把 `allowRemoteAudio` 落到宿主参数上。
`controlledHostArguments()` 的"每一项设置都能在参数里找到落点"那条用例，列的是当时的字段——
新字段没人加进那张清单，所以"改了但没作用"的假开关不会被测试抓到。

## 2. 改了什么

| 文件 | 位置 | 内容 |
|---|---|---|
| `apps/desktop_ui/lib/src/settings/desktop_settings.dart` | `:209` `allowRemoteAudio`（默认 false）、`:303/:318` copyWith、`:334` toJson、`:366` fromJson（缺字段 / 类型不对 → false）、`:399/:405` ==/hashCode、`:412` 起的 `kAllowRemoteCamera*` / `kAllowRemoteAudio*` 共享文案 | 媒体授权的唯一字段与唯一文案 |
| `apps/desktop_ui/lib/src/controlled/controlled_host.dart` | `:372` `--allow-camera` 注释更新、`:378` `if (settings.allowRemoteAudio) arguments.add('--allow-audio')` | 麦克风通路 |
| `apps/desktop_ui/lib/src/controlled/controlled_page.dart` | `:101` `_mode`、`:107/:140` `_mediaRestartPending` 与控制器监听（宿主每次新启动即清）、`:247` 分段 + 条件渲染、`:336` `_buildModeSelector`、`:324` 常驻摘要说明、`:685` `_currentPairCode`、`:982` `_buildServerRoute`、`:1010` `_buildMediaPermissionSection`（两行开关 + 重启提示/按钮）、`:1075` `_applyMediaPermission` | 分段布局、媒体授权、重启提示 |
| `apps/desktop_ui/lib/src/settings/settings_page.dart` | `:152` `didUpdateWidget` 同步端口 / 摄像头 / 麦克风、`:174` `_learnControlledField`、`:1177` 起改用共享文案并新增麦克风开关 | 两页同一字段同一文案，且不会互相冲掉 |
| `apps/android/.../session/MediaSwitch.kt` | `:166` 起 `deniedHint()` | 拒绝文案指向电脑端的具体位置 |
| `docs/ui-ia.md` | §3.2 字段表 + §4 被控端段落 + §5 实现 | 文档与实现同口径 |

## 3. 红 → 绿

### 3.1 Android（先写断言再改）

先改测试（`MediaSwitchTest.kt`：新增精确文案断言，旧断言从 `--allow-camera` 改成路径）：

```
MediaSwitchTest > 被拒的文案指出电脑端的具体路径，而不是让人去加命令行参数 FAILED
    org.junit.ComparisonFailure: expected:<[被控端尚未允许打开摄像头：请在电脑端『被控端 → 直连 → 允许主控端查看本机摄像头』打开后重试]>
    but was:<[对方未允许打开摄像头：需要在被控端启动时加 --allow-camera]>
MediaSwitchTest > 被控端拒绝时说明去哪开开关，而不是只说失败 FAILED
    java.lang.AssertionError: 被拒的下一步是去电脑端的具体位置开授权：对方未允许打开摄像头：需要在被控端启动时加 --allow-camera
11 tests completed, 2 failed
```

改 `MediaSwitch.kt` 后（全量）：

```
BUILD SUCCESSFUL in 1m 40s
tests=1038 failures=0 errors=0 skipped=3
```

（基线 1037/0/3；本轮 +1 条用例，故 1038。）

### 3.2 Dart：参数单测（新增字段、还没接线）

```
controlled_host_arguments_test.dart: 麦克风默认不给：不加 --allow-audio（与摄像头互不牵连） [E]
  Expected: contains '--allow-audio'
    Actual: [
              '--serve', '--listen', '0.0.0.0:7812', '--print-port', '--video',
              '--fps', '30', '--require-code', '310002', '--pair-code', ...
```

在 `controlledHostArguments()` 里加上 `--allow-audio` 后转绿。

### 3.3 Dart：页面（先加字段与文案常量，UI 还没做）

```
controlled_page_test.dart: 角色与两种方式… [E]
  Expected: exactly one matching candidate
    Actual: _KeyWidgetFinder:<Found 0 widgets with key [<'controlledModeDirect'>]: []>

controlled_page_test.dart: 分段：默认只摆「直连」一组… [E]
  Expected: exactly one matching candidate
    Actual: _KeyWidgetFinder:<Found 0 widgets with key [<'controlledModeSelector'>]: []>

controlled_page_test.dart: 两行媒体授权默认关… [E]
  Actual: _KeyWidgetFinder:<Found 0 widgets with key [<'controlledAllowCameraSwitch'>]: []>

controlled_page_test.dart: 切到「信令服务器」只摆那一组… [E]
controlled_page_test.dart: 授权改动提示「重启才生效」… [E]
controlled_page_test.dart: 信令那一行说清楚… [E]
controlled_page_test.dart: 信令只有一句话一个状态… [E]
controlled_page_test.dart: 已注册信令：单列一条「经服务器」… [E]
settings_page_test.dart: 媒体授权：设置页与被控页用同一个字段、同一份文案 [E]
settings_page_test.dart: 被控页改了媒体授权后，设置页不会拿旧值把它冲回去 [E]
```

实现后：

```
flutter test -j 1 test/controlled_page_test.dart test/controlled_host_arguments_test.dart test/settings_page_test.dart
…
All tests passed!
```

## 4. 验证

| 项 | 命令 | 结果 |
|---|---|---|
| Flutter 全量 | `cd apps/desktop_ui && flutter test -j 1` | **694 通过 / 2 跳过**（基线 687/2；本轮 +7 条） |
| Flutter 静态 | `cd apps/desktop_ui && flutter analyze` | `No issues found!` |
| Android 单测 | `cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks` | **1038 / 0 / 3**（基线 1037/0/3） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**；dup `ratio=0.014684`，`tokens=20078/1367296`，`cap=20509`，**headroom=431**，`input_digest=887316ebc172`（与基线不可比：代码变了，基线未刷新，见 §6） |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK** |
| 截图 | 真实 Windows 窗口（release 构建） | 见 `renders/NYCD-172/`，三张 |

截图（`renders/NYCD-172/`，1280×1100 的真实 Windows 窗口，release 构建，`PrintWindow` 抓整窗）：

| 文件 | 抓图时刻 | 窗口里能读到什么（Windows OCR `zh-Hans-CN`，字符有识别误差） |
|---|---|---|
| `controlled-direct.png` | 启动后直接停在「被控端」 | 分段「直连 / 信令服务器」；「两条路同时成立…下面的分段只切换你看哪一组」；监听端口 `7812`；配对码（未设置）；**「媒体授权」**下两行：**允许主控端查看本机摄像头**、**允许主控端听本机麦克风**，各带一句风险/后果（含「改完要重启被控才生效」） |
| `controlled-signaling.png` | 切到信令组（与页面上点击走同一个 `onSelectionChanged`） | 分段选中「信令服务器」；「信令：未配置（未读信令 signaling.json）」；「经服务器」缺失时的如实说明；配对码（未设置）；「媒体授权在『直连』组里设置：宿主是同一个进程，开关与走哪条路无关」。**没有**监听端口 / 7812 / 两行开关 |
| `controlled-back-direct.png` | 切回直连 | 与第一张 **sha256 逐字节相同**（`28290327…fe9912`）——同一状态下重渲染出同一画面，且状态摘要与两行开关都在 |

截图构建 = 本分支工作树 + 三行只影响**初始状态**的临时钩子（环境变量选初始页 / 定时切一次组），
抓完已还原：`grep -rn "NYCDESK_SHOT" apps/desktop_ui/lib` 为空，`git status` 无 `main.dart` /
`app_shell.dart` 改动。控件与文案本身全部来自分支代码。

## 5. 边界与未验证

- **没有真机验证**：Android 拒绝文案的真实显示未在手机上点过（`DEFERRED`）。三步验法：
  ① 电脑端被控页关掉「允许主控端查看本机摄像头」并「立即重启被控」；② 手机连上后点摄像头；
  ③ 手机上应显示新文案，按文案路径在电脑端打开开关、重启后重试应成功。
- **没有起真实宿主做媒体链路验证**：本轮按任务边界"不要真起用户的宿主"，只验证到参数接线与页面行为。
  `--allow-audio` 在宿主侧的实现在 NYCD-154 已落地（`native/host/main.cpp:813`），本线程没有改宿主。
- **主控页不是 Flutter 的 `SegmentedButton`**：`pairing_page.dart` 目前用「实心 tonal + 描边」两枚按钮
  做同一个二选一（`_modeButton`）。被控页按要求改用 `SegmentedButton`；两者是同一交互语义，
  但像素不完全一致。若要主控页也换成同一个控件，需要另开一小批（会动 `pairing_page` 与其测试）。
- **设置页没有"立即重启"按钮**：设置页那两行仍是"保存后生效"的旧路径（不改），被控页是新的主入口。
  两处写同一份字段，设置页会通过 `didUpdateWidget` 跟上被控页的改动（有单测）。
- 门禁 dup 的 `ratchet[stale]`：代码变了，基线未刷新。是否 `--update-baseline` 由合并者决定；
  本轮没有改阈值、也没有删断言。

## 6. 用户从零要几步

**四步**：电脑端打开「被控端」→ 在「直连」组里打开「允许主控端查看本机摄像头」和「允许主控端听本机麦克风」
→ 点「立即重启被控」（若被控已在运行）→ 手机上点摄像头 / 声音。之前是"两步都找不到入口、麦克风永远不通"。
