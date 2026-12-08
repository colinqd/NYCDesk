---
status: active
as_of: 2026-12-08
scope: NYCD-174 媒体授权（摄像头 / 麦克风）从被控页「直连」分段搬出，成为分段之外的独立卡片
---

# NYCD-174（媒体授权卡移出分段）—— 完成报告

## Outcome

「媒体授权」（允许主控端查看本机摄像头 / 听本机麦克风）不再属于任何一段：它是被控页上
**分段控件之外**的一张独立卡片，直连与信令两种模式下都停在同一位置、同一份内容，且只渲染一份。
分支 `feat/NYCD-174-media-card-shared`，从 main `252b1151` 起，**本地提交，未 push、未开 PR**。

根因：NYCD-172 把两个开关放进「直连」组，是把"宿主是同一个进程、两条路共用授权"当成了"属于直连的字段"。
实际它们是**会话级授权**——主控端不管走直连还是经信令服务器连进来，都受同一份授权约束。藏在其中一段里，
用户切到信令组就找不到，还会反推出"走信令不受它管"。

改动（file:line）：

- `apps/desktop_ui/lib/src/controlled/controlled_page.dart:245-252`：`_buildMediaCard` 插在
  「仍在被控」警示卡 / 「本机已有宿主」卡之后、`_buildModeSelector` 之前——分段之外。
- `controlled_page.dart:1016`：`_buildMediaCard`（原 `_buildMediaPermissionSection`）改成一张
  `Card(key: Key('controlledMediaCard'))`：
  - 标题「媒体授权」+ 作用域说明 `Key('controlledMediaScopeNote')`：
    「与连接方式无关：直连或经服务器连接进来的主控端都受这两个开关约束。默认关闭。」
  - 两行开关沿用 `kAllowRemoteCamera*` / `kAllowRemoteAudio*` 文案与
    `ControlledSettings.allowRemoteCamera/allowRemoteAudio` 同一字段（与设置页「高级」共用，未出现第二套规则）。
  - 「改完需重启被控生效」提示与「立即重启被控」按钮整段照搬 NYCD-169 的既有机制，未新造。
- `controlled_page.dart` 直连组内旧调用已删；信令组里那句「媒体授权在『直连』组里设置…」
  （`controlledSignalingMediaNote`）也删了——卡片就在它上方，留着反而说反了。
- `apps/desktop_ui/test/controlled_page_test.dart:863`：新用例「媒体授权卡在分段之外」——直连与信令
  两种模式下 `controlledMediaCard` / 两个开关 key 计数均为 1，且卡片 y 在角色摘要之下、分段控件之上。
  原用例标题从「写在『直连』组里」改为「卡片在分段之外」（断言不变）。
- `docs/ui-ia.md:66,133,136`：§3.2 表格删掉直连行里的「媒体授权」，表下补一句「媒体授权不属于上表任何一行」；
  §4 的分组说明改为「媒体授权卡在分段之外（NYCD-174）」，并把 NYCD-172 那段的定义改成
  「不是任何一种连接方式的字段，而是被控端的会话级授权」。

放置顺序有一处对任务书「建议」的调整：任务书建议把卡直接放在摘要之下、分段之上。照做后实测
「断开被控」被挤出**最小窗口**（900×640）首屏——widget 测试在 800×600 下点不到它
（`Offset(109.2, 822.0) is outside the bounds ... Size(800.0, 600.0)`），这是会话中的紧急动作。
所以卡片下移一张（仍在分段之外、摘要之下），并把两条既有用例恢复原样（没有靠 `ensureVisible` 糊过去）。

红→绿原文（先写测试、后改实现）：

红（改前，`flutter test -j 1 test/controlled_page_test.dart --plain-name '媒体授权卡在分段之外'`）：

```
00:00 +0: 直连区块：端口就地可改，默认 7812 媒体授权卡在分段之外：直连与信令两种模式下都在同一位置，且各只渲染一份
Expected: <1>
  Actual: <0>
直连模式下媒体授权卡必须在，且只有一份
00:01 +0 -1: ... [E]
```

绿（改后）：

```
00:00 +0: ... 媒体授权卡在分段之外：直连与信令两种模式下都在同一位置，且各只渲染一份
00:01 +1: ... 两行媒体授权默认关，卡片在分段之外，文案与设置页同一份
00:01 +2: All tests passed!
```

截图：`renders/NYCD-174/controlled-media-direct.png`、`controlled-media-signaling.png`
（随报告的交付目录在 Captain drive 的 `renders/NYCD-174/`；仓库不跟踪截图二进制）。1280×1000 真实 Windows 窗口（release 构建），
隔离 `APPDATA` + `LOCALAPPDATA`（单实例锁在 `LOCALAPPDATA/NYCDesk/.instance.lock`），
`PrintWindow(PW_RENDERFULLCONTENT)` 抓整窗；**没有向真实桌面注入输入**，没有起用户真实宿主
（不点「允许被控」）。分段初始态由只影响初始状态的临时环境钩子选择，抓完已还原：
`grep -rn 'NYCDESK_SHOT\|TEMP-SHOT' apps/desktop_ui/lib apps/desktop_ui/test` 为空。

截图的像素证据（不是"我看着像"）：两张图在 y<690 区域逐像素 diff = **0**（状态卡 / 角色摘要 /
媒体授权卡 / 分段上方的 tagline 完全一致），差异从 y=732 开始——那是分段控件的选中态与下方两组字段
（直连的端口/地址/配对码 vs 信令的注册状态/经服务器/配对码）。两张图 OCR 都读到
「媒体授权 / 与连接方式无关…默认关 / 允许主控端查看本机摄像头 / 允许主控端听本机麦克风」。

验证（最终树，`C:\Users\DHL\.capy\work\nycd174\repo`）：

- `flutter analyze` → `No issues found! (ran in 18.5s)`
- `flutter test -j 1` → **698 通过 / 2 跳过**（基线 697/2，本批新增 1 条）
- `python tools/ci/runall.py` → **10/10 PASS**；
  dup `20398/1372789`，cap `20592`，**headroom 194（yellow）**，blocks 10，
  `input_digest b7077b169729`（与基线不同 = 代码变了，ratchet[stale] 不报警）。
  黄色不是本批造成的：基线 headroom 就是 189，本批 dup 绝对值一个 token 都没加（只有总 token +292），
  `blocks` 仍为 10。
- `python tools/ci/runall.py --selftest` → **44/44 OK**
- 回归：`controlled_host_arguments_test.dart` 的两个放行参数用例（`--allow-camera` / `--allow-audio`）
  随全量通过。
- boundary：`native/win_media` 15099/15100（余 1 行未变，本批没动 `native/`）。

未验证 / 未做：真机 UI（本批不碰真机，DEFERRED）；未 push、未开 PR（用户 2026-11-26 口径）。
截图来自"本分支工作树 + 一行只影响初始分段的环境钩子"的构建，钩子不在提交里。

## PR

无（用户 2026-11-26 明确暂不同步 GitHub）。分支 `feat/NYCD-174-media-card-shared`，从 main
`252b1151` 起，本地提交；head sha 见交付汇报（放进提交里的文件写不了自己的 sha）。

合并后建议 Captain 跑一次 `python tools/ci/dupcheck.py --update-baseline`（或 `runall.py` 的
对应入口）刷新 dup 棘轮基线：现在 `ratchet[stale]` 只因 digest 变了，合并后需要把新实测值记为基线。

## Needs

无阻塞。何时合入本地 main 由 Captain 决定。

## Cost

约 45 分钟（release 构建 4 次约 3 分钟、全量 `flutter test -j 1` 3 次、门禁 86s、selftest 22s、
截图 3 轮含一次 PrintWindow 黑面排查）。

## Lesson

1. **"放哪儿"要用最小窗口验，不能用大截图验。** 任务书建议把卡放在摘要正下方；照做后「断开被控」
   在 900×640 最小窗口下被挤出首屏，两条既有用例在 800×600 里直接点不到（红在"点不到"而不是断言上）。
   产品判断：会话中的紧急动作优先，卡片下移一张，仍在分段之外。
2. **PrintWindow 抓 Flutter 窗口，先确认拿到的是哪个进程、哪个 rect。** 这台机器上有一个用户正在跑的
   `nycdesk_desktop_ui.exe`（`~/.capy/work/NYCDesk-release`，单实例锁在默认 LOCALAPPDATA）；
   不隔离 `LOCALAPPDATA` 时新进程直接退出，抓到的是别人/桌面的画面（大片黑）。
   屏幕截图会把终端一起抓进来，不能当证据。
3. **截图构建的临时钩子只许改初始状态，并在提交前用 grep 证明已还原**（本次 `NYCDESK_SHOT_MODE` /
   `NYCDESK_SHOT_TAB` 两条，`grep` 为空）。同时 Python 改写 Dart 文件会把 LF 变 CRLF，
   提交前要把换行还原（`git diff --stat` 多出一整文件就是它）。
