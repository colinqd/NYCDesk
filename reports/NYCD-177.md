# NYCD-177 被控页文案压缩（说明进问号）+ 进度文件更新

分支 `feat/NYCD-177-controlled-copy`，从 main `931cb984` 起，**本地提交、未 push、未开 PR**。
判据沿用 NYCD-176 写进 `docs/ui-ia.md` §8 的那句：**能改变用户下一步动作的信息留在界面；
只影响理解的搬进问号。** 组件复用 `apps/desktop_ui/lib/src/shell/info_tip.dart` 的 `InfoTip`。

用户反馈原话（2026-12-08）：「摄像头和声音开关的说明太占页面」。

## 1. 对照表（位置 / 原文字 / 去处 / 为什么）

| # | 位置 | 原文字（关键句） | 去处 | 为什么 |
|---|---|---|---|---|
| 1 | 媒体授权卡·摄像头开关（`controlled_page.dart` `_buildMediaCard`） | 「开启等于允许对方打开并看你这台电脑的摄像头。默认关闭；关闭时对方的请求会被明确拒绝（对方看到「被控端尚未允许打开摄像头」，而不是一直转圈）。改完要重启被控才生效。」（3 行） | 界面只剩「默认关闭；关闭时对方的摄像头请求会被明确拒绝。」；其余进标题旁问号 `controlledAllowCameraTip`（`kAllowRemoteCameraHelp`） | 多数用户在拨这个开关前要知道的是「默认关、关了就拒绝」；「对方看到什么」「何时生效」是理解，不是下一步动作 |
| 2 | 媒体授权卡·麦克风开关 | 同上（麦克风版，3 行） | 界面一句 + `controlledAllowAudioTip`（`kAllowRemoteAudioHelp`） | 同上 |
| 3 | 媒体授权卡·作用域说明 | 「与连接方式无关：直连或经服务器连接进来的主控端都受这两个开关约束。**默认关闭**。」 | 压成一行「与连接方式无关：直连或经服务器连进来的主控端都受这两个开关约束。」；「默认关闭」直接删（两条副标题已各写一遍）；「为什么这张卡在分段之外」进卡片标题问号 `controlledMediaScopeTip` | 作用域是安全确认（不许收）；「默认关闭」是第二遍 → 删；卡片为什么在分段外是设计理由 → 问号 |
| 4 | 直连段·监听端口输入框 | `kListenPortHelperText` 三句 + `helperMaxLines: 4`：「留空 = 默认端口 7812；也可以填 1–65535 …宿主不接受随机端口…改完要重新「允许被控」才换端口」 | 界面只剩「留空 = 默认端口 7812。」；其余进 `suffixIcon` 的 `controlledDirectPortTip`（`kListenPortExplanation`），与设置页同一份 | 与 NYCD-176 在设置页定下的口径对齐：范围与原因属理解 |
| 5 | 角色卡·两条路摘要 | 「两条路同时成立：宿主一边听本机端口，一边（可选）注册信令。下面的分段只切换你看哪一组设置，不是二选一。」（2 行） | 界面留一行「两条路同时成立，下面的分段只切换看哪一组设置（不是二选一）。」；「宿主怎么同时做两件事」进 `controlledBothRoutesTip` | 两行事实摘要（`controlledRoleDirect` / `controlledRoleSignaling`）已经把事实写出来了，这段是解释 |
| 6 | 直连段·「把这个告诉控制端」 | 「主控端在「连接与配对」里粘一行就能连：配对码@地址:端口（下面的复制按钮已经是整行）。分项填也可以。」（2 行） | 整段删掉，标题旁 `controlledTellHostTip` 保留「粘一行就能连 / 分项填也可以」；地址行与「复制整行」「复制全部」按钮**原样不动** | 「下面的按钮已经是整行」与按钮文字重复；「粘一行就能连」是解释 |
| 7 | 状态卡·未设配对码 | 「需要先在「设置」里设定 6 位配对码（**长期有效，直到你修改**）——它是唯一的进门凭证。」 | 删掉括号那半句，留「需要先在「设置」里设定 6 位配对码——它是唯一的进门凭证。」 | 与设置页问号（`settingsPairCodeTip`）重复，按 §8「说过第二遍的直接删」 |
| 8 | 设置页·两行媒体授权开关 | 标题 `Text(kAllowRemoteCameraTitle)` / `Text(kAllowRemoteAudioTitle)`，副标题为同一对 3 行长常量 | 标题换成 `MediaPermissionTitle`（标题 + `InfoTip`，键 `settingsAllowCameraTip` / `settingsAllowAudioTip`），副标题同第 1/2 条 | 两页共用常量：改一处两页同时生效，不能一页收一页不收 |

**留在界面上一条没少**（照清单逐条核过）：

- 公网直连那句「需要你在路由器上做端口映射…跨网络请让主控端走信令」——原样保留（`controlledPublicNote`）。
- 「媒体授权已保存…点「立即重启被控」让它现在生效」——原样保留，它是动作（`controlledMediaRestartNotice`）。
- 监听端口改完要重启：`listenPortRestartNotice` / 「立即重启被控」按钮未动。
- 安全确认一条未收：TLS 与明文各自的后果、允许远程输入「关闭后只传画面」、授权默认值与作用域、
  「被控只能由你在这里发起 / 授权不做持久化」、未设配对码时按钮不可点及原因。
- 页脚「关窗 = 收进托盘 / 「退出」= 先断开再退出 / 「停止被控」= 只结束这次授权」**未动**
  （NYCD-176 报告 §5 曾建议把 quit/stop 定义收进问号；本轮按任务书第 7 条「安全确认不收」
  与本条属「离开时会发生什么」的动作语义，选择留在界面上，见 §5）。

## 2. 代码位置

| 文件 | 改动 |
|---|---|
| `apps/desktop_ui/lib/src/settings/media_permission_title.dart`（新增） | 标题行组件：标题 + `InfoTip`，两页共用一个形状（`Flexible` + 6 px 间距 + 问号） |
| `apps/desktop_ui/lib/src/settings/desktop_settings.dart:412-427` | `kAllowRemote*Subtitle` 缩短为一句后果；新增 `kAllowRemote*Help`（问号正文）；注释写明两页共用 |
| `apps/desktop_ui/lib/src/controlled/listen_port.dart:23-35` | `kListenPortHelperText` 改为「留空 = 默认端口 7812。」；新增 `kListenPortExplanation`（范围/原因/何时生效） |
| `apps/desktop_ui/lib/src/controlled/controlled_page.dart` | 第 325 行（两条路摘要 + 问号）、441 行（端口 helper + 问号）、534 行（告诉控制端 + 问号）、1057 行（媒体授权卡：作用域一行 + 卡片标题问号 + 两条开关标题行）、1650 行（删重复半句） |
| `apps/desktop_ui/lib/src/settings/settings_page.dart:1207/1234/1246` | 端口说明改用两个共享常量；两条媒体授权开关的标题换成 `MediaPermissionTitle` |
| `apps/desktop_ui/test/support/controlled_page_harness.dart`（新增） | 被控页搭台（`pumpControlledPage` / `showControlledSignalingMode`），`controlled_page_test.dart` 的私有辅助改为转调它 |
| `apps/desktop_ui/test/info_tips_test.dart` | 数据驱动对照表 +2 组（被控页「直连组」2 条、「分段外」4 条；设置页媒体授权 2 条），共 8 条新对照项 |
| `DOC/STATUS.md` | 见 §6 |
| `docs/ui-ia.md` §8.1（新增） | 把被控页这批的落地口径写进判据旁边，下一批照用 |

## 3. 红→绿（每条都真跑红过，原文照抄）

数据驱动用例 `test/info_tips_test.dart` 的 `_expectRelocated` 同时断言三件事：**这个位置有 InfoTip /
气泡里含着原话 / 原话已不在界面上**。三条里任意一条被破坏就红。

1. 把 `kAllowRemoteCameraSubtitle` 还原成原来那段 3 行长文案：
   ```
   Expected: no matching candidates
     Actual: _TextContainingWidgetFinder:<Found 1 widget with text containing 而不是一直转圈: [
   Which: means one was found but none were expected
   settingsAllowCameraTip 的原文字仍然摆在界面上
   00:01 +0 -1: 设置页：七处说明收进问号，原文不再占版面 [E]
   ...
   controlledAllowCameraTip 的原文字仍然摆在界面上
   00:02 +3 -2: 被控页：说明收进问号，两种连接方式下媒体授权卡都在 [E]
   ```
   → 还原后 707 全绿。
2. 把「告诉控制端」的问号正文改成 `连接方式见文档。`：
   ```
   controlledTellHostTip 的气泡文字没有含着原话
   00:01 +4 -1: 被控页：说明收进问号，两种连接方式下媒体授权卡都在 [E]
   ```
3. 删掉媒体授权卡标题旁的问号：
   ```
   Expected: exactly one matching candidate
     Actual: _KeyWidgetFinder:<Found 0 widgets with key [<'controlledMediaScopeTip'>]: []>
   缺少问号：controlledMediaScopeTip
   00:01 +4 -1: 被控页：说明收进问号，两种连接方式下媒体授权卡都在 [E]
   ```
4. 把角色卡摘要还原成原来的 2 行长句：
   ```
     Actual: _TextContainingWidgetFinder:<Found 1 widget with text containing 宿主一边听本机端口，一边（可选）注册信令: [
   controlledBothRoutesTip 的原文字仍然摆在界面上
   00:01 +4 -1: 被控页：说明收进问号，两种连接方式下媒体授权卡都在 [E]
   ```

阳性/阴性对照（照 CREW「没有坏东西的断言必须配好东西存在的断言」）：

- 切到信令组后**同一个测试**再查一遍分段外的 4 个问号（证明卡片与问号没跟着分段走），
  同时断言直连组的 2 个问号**已经消失**（证明测的确实是"哪一组"而不是"整页"）。
- 被控页测试里「两条路同时成立」字样仍在（`controlled_page_test.dart:102` 老断言未改）。
- `listen_port_test.dart` 断言界面那句**不再含**范围、问号那句**仍含** `1–65535` / `不接受随机端口` /
  `允许被控`，两段都断言不含「自动分配 / 由系统分配」。

## 4. 验证

| 项 | 结果 |
|---|---|
| `flutter analyze` | **No issues found** |
| `flutter test -j 1` | **707 通过 / 2 跳过**（基线 706/2；+1 = 新的被控页搬迁用例） |
| `python tools/ci/runall.py` | **10/10 PASS**（dup 见下） |
| `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK** |
| dup | tokens=**20352/1379137** ratio=**0.014757**（1.48%）cap=20687 **headroom=335**、files=951、`input_digest=d08ee23b41f2`、`ratchet[stale]`（代码变了，与旧基线 `12400db8d35c` 不可比，本轮不报警）；阈值未改、断言未删、未 `--update-baseline` |

### 截图（真实 Windows 窗口，隔离 APPDATA/LOCALAPPDATA，`PrintWindow(PW_RENDERFULLCONTENT)`，不注入输入）

`renders/NYCD-177/`，1280×820 release 构建（窗口尺寸由应用自己设定，`SetWindowPos` 拉高会被应用弹回）：

| 文件 | 抓图时 | 文字核对（Windows OCR zh-Hans-CN，`*.png.txt` 是 OCR 原文） |
|---|---|---|
| `after-controlled-direct.png` | 被控页 · 直连分段 | 媒体授权卡在分段之上；卡内只有「与连接方式无关：直连或经服务器连进来的主控端都受这两个开关约束。」+ 两条开关各一句「默认关闭；关闭时对方的摄像头 / 麦克风请求会被明确拒绝。」；「两条路同时成立，下面的分段只切换看哪一组设置（不是二选一）。」一行；页面上找不到「而不是一直转圈」「改完要重启被控才生效」 |
| `after-controlled-signaling.png` | 被控页 · 信令分段 | 同一张媒体授权卡、同一份文字、同一位置；分段下方换成信令组字段 |

窗口底部超出 820 px 的端口输入框没有进画面（应用固定了窗口尺寸，见上）；
端口 helper 的压缩由 `controlled_page_test` 与 `listen_port_test` 的断言钉住，不靠截图。

## 5. 边界与未验证

- **没有起用户真实宿主、没有注入输入、没有跑真机**：截图进程只渲染被控页静态样式，
  抓完 `Stop-Process`；`grep -rn TEMP-SHOT apps/desktop_ui/lib` 为空，`main.dart` 零差异
  （`git diff --stat` 为空），临时钩子只改初始页/初始分段。
- **没有 release 出包能力**：`flutter build windows --release` 需要 `NYCDESK_HOST_EXE`
  指向已有宿主产物（`windows/copy_runtime_deps.cmake:31`），本次用
  `~/.capy/work/wtdel/build/win_media/nycdesk_host.exe`（本机既有构建）满足它；这不是可交付包。
- **问号展开态没有出真实鼠标悬停图**：真实悬停要注入鼠标，按边界用 widget 测试证明展开
  （`info_tips_test.dart` 的点按 / 悬停 / 键盘聚焦三条用例，NYCD-176 建）。
- **页脚 quit/stop 定义未收**：见 §1 末条，按任务书第 7 条保留在界面上；若 Captain 要收，单开一条。
- dup `ratchet[stale]`：是否 `--update-baseline` 属合并者决定，本轮未动基线。

## 6. `DOC/STATUS.md` 改了哪几行

- 头信息 `as_of: 2026-12-03 → 2026-12-08`、`head_commit: 5b5b03cd → 931cb984`。
- §1 表·Flutter 桌面行：测试数字 548/2 → **707/2**（2026-12-08，基线 706/2），证据加 `reports/NYCD-177.md`。
- §1 表·远程升级行：改为**生产已跑通**（0.4.0→0.4.1 真 `--apply`：`applied=yes`、三个单元重启、exit 0；
  复查三组件 0.4.1 + `--check` exit 0），写明 `/upgrade/` 由 signaling 托管、`--ca`、
  「先只装 `nycdesk-upgrade` 工具再 `--apply`」，并如实标注**该次原始日志未入库**。
- §1 表·三端连接界面行：补媒体授权卡（NYCD-174）、可复制连接串（NYCD-168）、说明进问号（NYCD-176/177）、
  Android 服务器列表（NYCD-175）；缺口里点明**桌面主控的信令 lookup** 仍未实现（NYCD-178 做）。
- §1 表新增三行：**宿主持久身份（PKCS#12）**、**P2P（打洞与中继并发）**、**品牌图标（三端）**，
  各自带证据路径与 2026-12-08。
- §2 表：Flutter「2026-12-07 本分支 646/2」行改成 **2026-12-08 / 707 通过 / 2 跳过**；
  「2026-12-02 复跑 548/2」行标为**历史**（已被本表新行取代），不留与现状矛盾的口径。
- §3 新增「**3.0 当前批次（2026-12-08，用户三条反馈）**」7 行小表（170/172/173/174/175/176/177 → 报告链接）；
  原「3.0 当前批次（2026-12-02）」改名「3.0-旧 历史批次（2026-12-02）」。
- 未改：所有仍成立的反向口径（「桌面主控不支持信令查找」「Android 端无信令直连与被控端」
  「Linux 摄像头未实现」「长稳 RSS 5.64% 判 FAIL」等）原样保留，按约定下一批在 NYCD-178 里改。
