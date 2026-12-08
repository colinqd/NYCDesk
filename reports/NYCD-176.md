---
status: active
as_of: 2026-12-08
scope: NYCD-176 说明文字收进问号图标（桌面端设置 / 连接 / 会话 / 互传）
---

# NYCD-176 说明文字收进问号（InfoTip）

分支 `feat/NYCD-176-inline-help`（从 main `252b1151` 起；未 push、未开 PR）。
head sha 见交付汇报（放进提交里的文件写不了自己的 sha）。截图在 `renders/NYCD-176/`。

## 结论

界面上「只影响理解」的说明现在收在一枚问号里：鼠标停留、键盘聚焦、点按、触摸长按都会展开；
读屏拿到的是整段正文（`Semantics(label: 全文)`），不是「帮助」两个字。
**能改变用户下一步动作的信息（后果、风险、错误、状态、安全确认、空状态）一个字都没收走**——
逐条对照与保留清单见下。

判据（已写进 `docs/ui-ia.md` §8）：

> **能改变用户下一步动作的信息留在界面；只影响理解的搬进问号。**

## 1. 组件

`apps/desktop_ui/lib/src/shell/info_tip.dart`（新增，`class InfoTip`，`:17`）

- `Icons.help_outline` 18px、`colorScheme.onSurfaceVariant`；
- `Tooltip` + `WidgetSpan` 限宽 320（Flutter 3.29 的 `Tooltip` 没有 `constraints`，纯文本会拉满整窗），
  行高 1.5；底色/字色用 `inverseSurface`/`onInverseSurface`——Tooltip 默认配色在深色主题下是白底，
  写死白字会看不见；
- 悬停由 Tooltip 负责；聚焦 / 点按 / 长按走同一个 `FocusNode` + `ensureTooltipVisible()`；
- `Semantics(label: 全文, button: true, onTap: 展开)`，Tooltip 本体 `excludeFromSemantics: true`（避免读两遍）；
- 每个使用点都有 `Key`，测试按 Key 定位（`test/info_tips_test.dart`）。

## 2. 对照表（位置 / 原文字 / 去处 / 为什么）

| # | 位置 | 原文字（关键句） | 去处 | 为什么 |
|---|---|---|---|---|
| 1 | `settings_page.dart:756` 配对码 | 「长期有效，直到你修改；改码后旧码立即失效。填满 6 位即保存。」 | 有效期 → `InfoTip('settingsPairCodeTip')`；保留「填满 6 位即保存。」 | 保存是动作，有效期只影响理解 |
| 2 | `settings_page.dart:980` 端点区块底部 | 「连接页粘贴「配对码@主机:端口」就会记下服务器；这里只是运维下发的默认地址。」 | 整段 → 分组标题旁 `InfoTip('settingsEndpointTip')` | 地址从哪来属于历史/来源说明 |
| 3 | `settings_page.dart:1137` 捕获级别 | 「默认「自动」；画不出画面时才逐级换」 | `InfoTip('settingsCaptureTip')` | 参数含义 |
| 4 | `settings_page.dart:1184` 目标码率 | 「比地板低会被当场抬到地板；省流量请降分辨率」 | `InfoTip('settingsBitrateTip')` | 参数含义与建议；界面已自动纠正，不影响操作 |
| 5 | `settings_page.dart:1220` 监听端口 | `kListenPortHelperText` 三句（宿主拒绝随机端口 / 固定端口冲突会启动失败 / 改完重新允许被控） | 保留「留空 = 默认端口 7812。」；其余 → `InfoTip('settingsListenPortTip')` | 设计理由是解释；生效时机已由保存提示「下次点允许被控时生效」说了第二遍 |
| 6 | `settings_page.dart:1277` 信令（可选） | 「给宿主挂 --via-signaling 后…三项不齐就不挂信令。」 | 整段 → `InfoTip('settingsSignalingTip')` | 进阶用法 |
| 7 | `settings_page.dart:1439` 导入 manifest | 「选择一份运维下发的 manifest，先验签再写入 …。」 | 整段 → `InfoTip('settingsManifestTip')` | 流程解释 |
| 8 | `pairing_page.dart:997` 详情-配对码 | 「8 位字母数字，旧式 6 位数字仍可用（不分大小写、忽略空格与 -）」 | 值留「8 位字母数字」；兼容说明 → `InfoTip('pairingCodeFormatTip')` | 格式细节 |
| 9 | `pairing_page.dart:968` 详情-FFI 备注 | 「FFI v1 已接线：连接走 nycdesk_ffi.dll …（详见 docs/desktop-ffi-v1.md）。」 | 整段 → `InfoTip('pairingFfiNoteTip')`（挂在「详情」标题） | 构建/实现现状，排障才看 |
| 10 | `pairing_page.dart:987` 详情-信令服务器 | 「…（只用于配置展示；桌面主控不执行信令查找）」 | 值留地址；作用域 → `InfoTip('pairingSignalingTip')` | 作用域说明 |
| 11 | `session_shell_page.dart:743` 会话卡副标题 | 「 · FFI 纹理 #42」/「 · FFI 纹理未创建」 | `InfoTip('sessionTextureTip')` | 排障读数 |
| 12 | `control_panel.dart:511` 键盘输入 | 「文本框每次点击发送一段；物理键盘与输入法在会话页获得焦点时直接生效」 | `InfoTip('controlPanelTextTip')` | 用法说明 |
| 13 | `control_panel.dart:655` 使用本机输入法 | 「关闭时按键原样发给远端（默认）」 | 副标题 → `InfoTip('controlPanelLocalImeTip')` | 默认值说明（不是安全授权，授权不在这里） |
| 14 | `file_transfer_ui.dart:199` 接收确认框 | 「重名会自动加序号（如 " (1)"）。不选就是拒绝，对端会立刻停下来。」 | 序号规则 → `InfoTip('incomingFileNameTip')`；保留「不选就是拒绝，对端会立刻停下来。」 | 后果留在脸上，命名机制收起 |

**删掉的重复说明（不搬进 tooltip）**：`settings_page.dart` 保存被控端参数时的错误
「配对码必填：6 位数字（长期有效，改码后旧码立即失效）」→「配对码必填：6 位数字」。
有效期已在配对码那枚问号里有一份，错误行再说一遍只会让人分不清哪个是主。

### 必须留在界面上、本轮一个都没收的（抽查）

- 「允许远程输入（键鼠）」副标题「关闭后只传画面：对方能看到屏幕，但点不动、也打不了字」；
- 「会话通道使用 TLS」副标题 + 关闭后的明文红色警告；
- 摄像头/麦克风授权两行副标题（默认值与作用域）——由 `desktop_settings.dart` 的共享常量提供；
- 所有错误/失败原因（连接失败、验签失败、Host 未就绪、端口占用、UAC 提权失败）；
- 空状态：「还没有被控端，点右边的 + 添加」；
- 能力缺口：「本端暂不支持…」+ 能点的出路；
- 相机页（`camera/*`）：全文都是状态与错误（`对方未允许打开摄像头`、`正在看对端摄像头（关闭即停止）`、
  `本版本未接入摄像头后端`），**没有一条属于「只影响理解」，因此一处未动**。

## 3. 验证

| 项 | 命令 | 结果 |
|---|---|---|
| 新增测试 | `flutter test -j 1 test/info_tips_test.dart` | **8/8 通过** |
| Flutter 全量 | `flutter test -j 1` | **705 通过 / 2 跳过**（基线 697/2；本轮 +8） |
| 静态检查 | `flutter analyze` | `No issues found!` |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS** |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK** |
| dup | 同上 | `ratio=0.014832`，`tokens=20390/1374767`，`cap=20622`，**headroom=232**（绿，高于 200 线；基线报的是 189/黄线），`input_digest=93b1648bd616`，`ratchet[stale]`（代码变了，与旧基线不可比；未改阈值、未删断言、未 `--update-baseline`） |

既有断言只改了两处，都是**契约本身变了**而不是放宽：

- `pairing_page_test.dart`：4 条「FFI 纹理 #42/#99/#100」从 `find.textContaining` 改成读
  `sessionTextureTip` 的气泡文字（编号仍然被断言，只是从正文挪进了问号）；
- `settings_page_test.dart`：监听端口从「整段 helper 可见」改成「短句可见 + 气泡含两条关键语义 +
  整段原文不可见」。

### 红 → 绿（三条，都是真的跑红过）

1. **把端点那段说明放回页面**（保留问号）：
   ```
   Expected: no matching candidates
     Actual: _TextContainingWidgetFinder:<Found 1 widget with text containing 连接页粘贴「配对码@主机:端口」: [
               Text("连接页粘贴「配对码@主机:端口」就会记下服务器；这里只是运维下发的默认地址。", …)]>
   ```
   `设置页：七处说明收进问号，原文不再占版面` 失败 → 还原后转绿。

2. **把监听端口的 tooltip 改成「端口说明见文档。」**：
   ```
   Expected: contains '宿主不接受随机端口'
     Actual: '端口说明见文档。'
   settingsListenPortTip 的气泡文字没有含着原话
   ```
   → 还原全文后转绿。这一条证明「气泡文字有没有搬丢」被真的检查了。

3. **把捕获级别恢复成旧的 helperText、删掉 InfoTip**：
   ```
   Expected: exactly one matching candidate
     Actual: _KeyWidgetFinder:<Found 0 widgets with key [<'settingsCaptureTip'>]: []>
   缺少问号：settingsCaptureTip
   ```
   → 还原后转绿。

### 截图（真实 Windows 窗口，隔离 APPDATA/LOCALAPPDATA，`PrintWindow(PW_RENDERFULLCONTENT)`，不注入输入）

`renders/NYCD-176/`，1280×820 窗口，release 构建；窗口里的文字用 Windows OCR（zh-Hans-CN）核对：

| 文件 | 抓图时页面 | OCR 能读到的关键差异 |
|---|---|---|
| `before-settings.png` / `after-settings.png` | 设置 → 高级（同一次滚动位置） | before：监听端口下方三行（`…也可以填 1–65535…宿主不接受随机端口…改完要重新「允许被控」`）；after：只剩「留空 = 默认端口 7812。」+ 问号 |
| `before-pairing.png` / `after-pairing.png` | 主控端连接页 | before：详情里「8 位字母数字…不分大小写、忽略空格与 -」与「FFI v1 已接线…docs/desktop-ffi-v1.md」；after：两段都不在页面上 |
| `before-session.png` / `after-session.png` | 界面预览（模拟）会话页 | before：控制面板里「文本框每次点击发送一段；物理键盘与输入法…」；after：该行消失，只剩标题 |
| `after-hover-listen-port.png` | 设置页，鼠标停在监听端口的问号上 | 气泡展开三行：「可填 1–65535 之间的固定端口。宿主不接受随机端口（端口每次变，对方记不住地址）…改完要重新「允许被控」才换端口。」（widget 渲染，真实字体 SimHei；悬停需要注入鼠标，按边界改用测试渲染） |

截图构建 = 本分支工作树 + 只影响**初始状态**的临时钩子（设置页初始页 / 高级默认展开 / 初始滚动 /
自动进"界面预览"），抓完已还原：`grep -rn "TEMP-SHOT" apps/desktop_ui/lib` 为空，
`git status` 里 `main.dart` / `app_shell.dart` 零差异。原生依赖（宿主/FFI DLL）取自已在本机的
`~/.capy/work/wtdel/build/win_media/`（同一提交 252b1151 的构建产物），没有重新编译原生层。

## 4. 边界与未验证

- **没有跑真机 / 没起真实宿主**：会话页截图来自应用自带的「界面预览（模拟）」，不是真实连接。
- **悬停态没有用真实鼠标截**：真实窗口抓图不注入输入，所以 `after-hover-listen-port.png` 是
  widget 渲染（`test/support/render_fonts.dart` 的 `capturePng`），能证明排版与换行，不证明 Windows
  真实 tooltip 的弹出延迟/位置。三步验法（交给用户）：① 打开设置 → 高级；② 鼠标停在「监听端口」的 ?；
  ③ 应出现三行气泡，移开后消失；用 Tab 走到 ? 也应展开。
- **深色主题只改了配色**：tooltip 用 `inverseSurface/onInverseSurface`（M3 保证对比度），但深色下
  没有出图核对（`theme_contrast_test` 覆盖的是主题配色对，不覆盖 Tooltip 组合）。
- 门禁 `ratchet[stale]`：代码变了，dup 基线与本次 `input_digest` 不可比。是否 `--update-baseline`
  属于合并者的决定，本轮没有动。
- **没有动 `controlled_page.dart`**（NYCD-174 在改那一页），清单见下。

## 5. 被控页清单（本轮不动，供下一批）

文件都是 `apps/desktop_ui/lib/src/controlled/controlled_page.dart`（行号按 252b1151 工作树）：

| 行 | 原段落 | 建议决定 |
|---|---|---|
| `:322` | 「两条路同时成立：宿主一边听本机端口，一边（可选）注册信令。下面的分段只切换你看哪一组」 | 设计理由 → 问号；关键词「两条路同时成立」可留在摘要里一行 |
| `:425` | `kListenPortHelperText`（`helperMaxLines: 4`，与设置页同一段三句） | 与设置页同口径：留「留空 = 默认端口 7812」，其余进问号 |
| `:511` | 「主控端在『连接与配对』里粘一行就能连…（下面的复制按钮已经是整行）」 | 「复制整行」是动作提示，留；「粘一行就能连」进问号 |
| `:1005` | 「公网直连需要你在路由器上做端口映射，本页不探测公网地址；跨网络请让主控端走信令」 | 后果 + 出路，**留**（一行以内） |
| `:1020`、`:1031` | 媒体授权「改完重启被控才生效」+「这两行是宿主的同意开关，与直连/信令无关」 | 重启生效是后果 → 留；「与两条路无关」是解释 → 问号 |
| `:1273`–`:1289` | 页脚一大段：授权不持久化 / quit 与 stop 的区别 / 登录自启不替你授权 | 安全确认（不持久化、每次要亲手允许）留一句；quit/stop 的定义进问号 |
| `:1422` | 接管判定三种情形（没有主人 / 与设置一致 / 不一致） | 状态与后果，**留** |
| `:1600` | 「需要先在『设置』里设定 6 位配对码（长期有效，直到你修改）——它是唯一的进门凭证」 | 动作前提留；「长期有效…」与设置页问号重复 → 直接删这半句 |
| `:1749` | 「已授权：端口已打开，还没有主控端接入。不需要了就『停止被控』」 | 状态 + 出口，**留** |

另：`kAllowRemoteCameraSubtitle` / `kAllowRemoteAudioSubtitle`
（`apps/desktop_ui/lib/src/settings/desktop_settings.dart:412` 起，被控页与设置页共用）目前各 2–3 行。
建议保留「默认关闭 + 开启等于允许什么 + 关掉时对方看到什么」里的前两项，把「对方看到『被控端尚未允许…』
而不是一直转圈」这句行为细节挪进问号——**因为两页共用同一常量，要和设置页同一批改**。
