# NYCD-127：桌面设置页简化（首屏 4 项 + 一个「高级」折叠区）

分支 `feat/simplify-settings`，base `5f8cfa01`（按任务书 `git worktree add … main` 取码时的 main）。
全部工作在 worktree `C:\Users\DHL\.capy\worktrees\jam_01M8Z52AWHWSSNWCR0DV7N3KWK\repo`，
**没有在用户主工作区 `D:\MyProg\NYCDesk` 里跑过任何 flutter/构建**。本文件同时放在仓库
`reports/NYCD-127.md` 与 `~/.capy/drive/captain-captain/reports/NYCD-127.md`。

## Outcome

用户原话「简化桌面端的设置选项内容，不需要的内容可以删除」= 授权删。做完的形状：

1. **首屏 4 项**（不滚动就看全，1200×800 实测）：画面质量（一档预设 + 帧率）、配对码、
   登录时自动启动、接受远程解锁请求（后者仍只在 `unlockService != null` 时渲染）。
   这四项**改完立刻写盘**：取值全部来自固定候选，没有"改了一半"的中间态，于是首屏那个
   「保存被控端参数」按钮没有了——按钮只会换来一个"忘了按"的坑。
2. **一个「高级」区**（默认收起，一次点击）：端点地址、被控端参数（捕获级别 / 单独调分辨率与码率 /
   监听端口 / 允许远程输入 / TLS / 信令）、设备身份、信任清单、诊断叠加层。
   这些是运维下发或排障用的，删掉会让运维没路走，所以折而不删。
3. **删掉的东西**：端点 pin 编辑（4 个输入框 + 一大段解释 + "地址改了 pin 没改"的确认框）、
   「恢复配置默认」按钮、身份的目录/CNG 容器名/设备 ID 行、manifest 的版本/key_id/有效期/
   两条 pin 明细行、画质那段"分辨率和码率各管一件事…"的长文案。
4. **顺手修了一个我本来会放大的老 bug**：设置页每次都 `new DesktopSettings(...)` 整份重建，
   会把托盘那边写的 `close_to_tray_notice_disabled` 冲回 `false`（用户勾过"关窗不再提示"，
   来设置页调一下帧率就又会被问一次）。改成以盘上那份为底 `copyWith`（`settings_page.dart:282`），
   并把"改完即写"的频率上升算进这次修复的理由里。该用例我实测过能变红（§3.3）。

数字（全部本轮实测，见 §3）：`flutter test -j 1` **609 通过 / 2 跳过**（基线 608 / 2，多出来的
是我新增的用例）、`flutter analyze` 无问题、门禁 **10/10**、`--selftest` **44/44**、
`dup` **14806 tokens**（基线 14888，**降 82**）、headroom **670**（基线 603）。

## 1. 清点：每一项谁写、谁读、普通用户会不会碰、删掉会坏什么

「写入方」= 界面把值放到哪里；「读取方」= 生产代码里真正消费它的地方（`file:line` 指 base `5f8cfa01`
的行号，改到的地方在 §2 给新行号）。

| 设置项 | 写入方 | 读取方（生产路径） | 普通用户会碰吗 | 删掉会坏什么 | 处置 |
|---|---|---|---|---|---|
| 画面质量预设（`max_width`+`bitrate_kbps`） | `settings_page.dart` → `desktop-settings.json` | `controlled_host.dart:361-366` → `--max-width/--bitrate` | **会**（"糊不糊"是唯一天天有感的东西） | 弱网下没有可调的旋钮，用户只能受着 | **留首屏**，改完即写 |
| 帧率 | 同上 | `controlled_host.dart:350` → `--fps` | **会**（弱网省带宽） | 同上 | **留首屏** |
| 配对码 | 同上 | `main.dart:161` → `ControlledSessionController.fixedPairCode`；`controlled_host.dart:352-356` → `--require-code/--pair-code` | **会**（唯一凭证，要念给对方） | 没码起不了被控；被控页只有一句"去设置里设" | **留首屏**，6 位即写 |
| 登录时自动启动 | HKCU `Run\NYCDesk` | `autostart.dart`（查/写注册表与计划任务） | **会**（"重启后还在不在"） | 被控端重启后回不来 | **留首屏** |
| 接受远程解锁请求 | SCM（`unlock_ctl service on/off`） | `unlock_service_control.dart` | **会**（要不要接受解锁） | 远程解锁进不去 | **留首屏**（条件不变：`unlockService != null`） |
| 端点 host/port | `endpoint-user.json` | `endpoint_config.dart` 的 `resolve` → 配对页预填（`pairing_page.dart:175-200`） | 不会（连接页粘贴一次就记住） | 运维下发地址被覆盖后没地方改回来 | **折进高级** |
| 端点 pin（4 个输入框） | `endpoint-user.json` 的 `pins` | **没有**：`desktop_trust.dart:53-60` 的 `merged` 用 manifest 的 pins/sessionPins 覆盖端点层；连接路径只读 `merged.sessionPins`（`pairing_page.dart:193`） | 不会 | **什么都不坏**（用户层 pins 在生产路径上无消费者） | **删**（§2、§4.2） |
| 「地址改了、pin 没改」确认框 | —— | 无（保护的是 pin 输入框自己造出来的矛盾） | 不会 | 删掉 pin 入口后它只会在每次改地址时弹一次 | **删** |
| 「恢复配置默认」按钮 | `EndpointStore.clearUser()` | 配对页「高级」里已有同一动作（`pairing_page.dart:779` `endpointResetButton`） | 不会 | 无（重复入口） | **删** |
| 捕获级别 | `desktop-settings.json` | `controlled_host.dart:367-371` → `--capture` | 不会（画不出画面才逐级换） | 平台档位选错时没有兜底开关 | **折进高级** |
| 单独调分辨率 / 码率 | 同上 | `controlled_host.dart:361-366` | 不会（就是用户被绕进去的那个坑） | 预设都不合适时运维没法细调 | **折进高级** |
| 监听端口 | 同上 | `controlled_host.dart:339-346` → `--listen` | 不会（0=系统分配） | 端口被占或要固定端口时没路 | **折进高级** |
| 允许远程输入 | 同上 | `controlled_host.dart:372-379` + `:466`（`--no-input` / `NYCDESK_ALLOW_INJECT`） | 极少（看屏/演示） | 只想让对方看屏的人没法关 | **折进高级** |
| 会话通道 TLS | 同上 | `controlled_host.dart:380-383` → `--insecure-plaintext` | 不会（全是开发选项） | 联调没有明文通道 | **折进高级**（红字警告保留） |
| 信令地址/端口/pin | 同上 | `controlled_host.dart:384-393` → `--via-signaling/--tls-pin`；`main.dart:157` | 不会（运维下发 `signaling.json` 为主） | 自建服务器没法临时指别处 | **折进高级** |
| 设备身份的**短指纹** | 无（只显示） | `identity_probe.dart` → `--print-identity` | 不会，但**支持时要念** | 排障少了唯一能核对的身份 | **折进高级** |
| 身份的**目录 / CNG 容器名** | 无 | 无（只显示） | 不会，也没有任何可操作的动作 | 无（要路径看日志） | **删** |
| 身份的**设备 ID** | 无 | 无（只显示） | 不会 | 无：它就是 `nycdesk-host-` + 短指纹（`identity_probe.dart` 的输出形状） | **删** |
| 重新生成身份 | `--reset-identity` | `identity_probe.dart` | 不会（变了要重新配对） | 身份泄露时无法自救 | **折进高级** |
| 信任清单的来源 | 无（只显示） | 无 | 不会 | 排障时看不出"现在信的是哪份" | **折进高级** |
| manifest 的 版本/key_id/有效期/**两条 pin 明细** | 无（只显示） | 无 | 不会 | 无（日志里有） | **删** |
| 导入 manifest（验签+写入） | 复制到 `%PROGRAMDATA%\nycdesk\endpoint.json` | `desktop_trust.dart` | 不会（运维动作） | 运维换身份没入口 | **折进高级** |
| 诊断叠加层 | `desktop-settings.json` | `app_shell.dart:316` → `showDiagnostics` | 极少（排障才开） | 排障时看不到"设置 vs 生效" | **折进高级** |

判据：**"没人读"或"只被显示、从不影响行为"的项直接删**（pin 编辑、目录/容器名/设备 ID、
manifest 明细、恢复配置默认）；有读取方但普通用户不碰的**折进高级**；日常要调的四项留在首屏。

## 2. 三元表（删了什么 / 折叠了什么 / 留了什么）

### 2.1 删了什么

| 删掉的东西 | 旧位置（base `5f8cfa01`） | 为什么能删 |
|---|---|---|
| 4 个 pin 输入框 + "签发 CA 的 SPKI"说明段 | `settings_page.dart:998-1041` | 用户层 `pins` 在生产路径无消费者（§1 表、§4.2）；校验仍在 `endpoint_config.dart` |
| "地址改了、pin 没改"确认框 `_confirmPinStale` | `settings_page.dart:290-327` | 入口没了之后它每次改地址都弹，保护的是界面自造的矛盾（`docs/desktop-settings.md` §3.1 已改） |
| `endpointPinsLikelyStale()` / `listEquals` 依赖 | `desktop_settings.dart:673-690` | 只被上面那个确认框用 |
| `EndpointDraft.pins / effectivePins / pinsError / spec` | `desktop_settings.dart:600-670` | 只服务 pin 输入框；草稿现在只管 host/port（`desktop_settings.dart:604`） |
| `pinEntryError()` | `endpoint_config.dart:26-36` | 只被 `EndpointDraft.pinsError` 用；`kPinPattern` 与 `_normalisePins` 都留着（校验不删） |
| 「恢复配置默认」按钮 | `settings_page.dart:1053-1057`、`_resetEndpoint` `:329-340` | 与配对页 `endpointResetButton`（`pairing_page.dart:779`）等价；设置页把地址填回配置层同样会 `clearUser()`（`settings_page.dart:201-268` 保留这条） |
| 身份 设备 ID / 身份目录 / 密钥容器 三行 | `settings_page.dart:1366-1370` | 设备 ID = 前缀 + 短指纹；另外两个用户无从操作 |
| manifest 内容版本 / key_id / 有效期 / 信令 pin / 会话 pin 五行 + `_isoDate` | `settings_page.dart:1436-1451`、`:1521-1528` | 只在排障时有用，日志里都有；「来源」与「候选被拒」保留 |
| 画质长文案（"分辨率和码率各管一件事…"）与 pin 说明长文案 | `settings_page.dart:1097-1101`、`:1001-1007` | 压成一行或删掉：档位本身就是答案 |
| 设置页的「保存被控端参数」按钮在首屏的那一份负担 | `settings_page.dart:1342-1346` | 首屏三项改完即写；按钮搬进高级，只服务于有跨字段校验的监听端口/信令 |

### 2.2 折叠了什么（一个「高级」区，默认收起）

`settings_page.dart:926` `settingsAdvancedSection`（`Card` + `ExpansionTile`），里面按
`_groupTitle` 分五组：

| 组 | 内容 | 新位置 |
|---|---|---|
| 端点地址 | 源标签、host、port、保存端点 | `settings_page.dart:965`（`settingsEndpointSection`） |
| 被控端参数 | 捕获级别、单独调分辨率/码率、监听端口、允许远程输入、TLS（红字警告保留）、信令三件套、保存被控端参数 | `:1050` |
| 设备身份 | 短指纹、重新生成（两次确认、后果逐条照旧） | `:1239` |
| 信任清单 | 来源、候选被拒原因、导入 manifest（先验签再落盘） | `:1298` |
| 诊断叠加层 | 开关（立即写盘） | `:946` |

### 2.3 留了什么（首屏）

| 项 | 新位置 | 说明 |
|---|---|---|
| 画面质量（预设 chips）+ 当前生效 + 迁移/纠正说明 | `settings_page.dart:641`（`settingsQualityGroup`） | 三档预设与 `custom` 原样保留 |
| 帧率 | `:688`（`settingsFpsSelector`） | 与标签同一行，省一行高度 |
| 配对码 | `:706`（`settingsPairCodeField`） | 填满 6 位即写（`:311` `_onPairCodeChanged`） |
| 登录时自动启动 | `:734` | 值仍实查注册表/计划任务 |
| 接受远程解锁请求 | `:753` | 状态/原因/提权入口照旧；"重新查询/以管理员授权"只在状态不对时出现 |

## 3. 验证

### 3.1 首屏断言（能造红）

`apps/desktop_ui/test/settings_layout_test.dart`。口径写死在文件开头：首屏的"设置项"= 人会去拨的
控件（开关、文本框、单选/多选、下拉；同一行的 ChoiceChip 组算一项；ExpansionTile 是入口不算）。
`firstScreenItemCount()` = 声明项（`kFirstScreenItemKeys`，≤4）+ **不在声明项里的控件**（每个各算一项），
后半段保证"多留一个下拉框也超"。

**怎么红的（改动前，同一测试方法、同一窗口 1200×800）**：

```
$ flutter test -j 1 test/settings_layout_test.dart      # 在未改动的设置页上
Expected: a value less than or equal to <4>
  Actual: <16>            ← 接上启动两格时首屏 16 项
...
Expected: <2>
  Actual: <14>            ← 不接启动两格时 14 项
```

**改后**：同一命令 `+4: All tests passed!`；并且断言里还多一条"「高级」入口底部 ≤ 800"——
改动过程中它先红过一次（`Actual: <894.0>`，因为启动卡那一段把入口顶到屏幕外），
据此把启动卡的副标题去掉、"重新查询/提权"改成条件渲染、卡片内边距 20→16、帧率标签与分段控件同行，
最终 `782 ≤ 800`。这条红是我实测的，不是推演。

### 3.2 Flutter

```
$ cd apps/desktop_ui && flutter analyze
No issues found! (ran in 2.0s)

$ flutter analyze（首次跑在改完页面、还没改测试时）
20 issues —— 全部是旧测试引用已删的 API（EndpointDraft.pins / pinsError / spec / endpointPinsLikelyStale），
即"预期红"，已改测试，没有把控件加回来。

$ cd apps/desktop_ui && flutter test -j 1
01:11 +609 ~2: All tests passed!
```

基线实测：在 main 的 detached worktree（`5e51efe1`）上跑同一命令 `01:17 +608 ~2: All tests passed!`。
多出来的 1 条是我新增的"关窗提示不被冲掉"用例。

### 3.3 我修的那个老 bug 能造红

```
$ flutter test -j 1 test/settings_page_test.dart --plain-name "关窗提示已关闭"
（把 _snapshot 的底改回 const DesktopSettings() 之后）
Expected: true
  Actual: <false>
```

改回实现后该用例绿。这条不是本轮任务，但"改完即写"会让这个数据丢失从"每次点保存"变成
"每次拨一下档位"，不修就是我引入的回归。

### 3.4 门禁与 dup

```
$ python tools/ci/runall.py
PASS dup ratio=0.01435 threshold=0.03 files=691 tokens=14806/1031751 cap=15476 headroom=670 (10 道全 PASS)
PASS boundary / common_sync / contract(29, schema_rev=22) / scancode / secret / trustpin / authgate / metrics / rules_guard

$ python tools/ci/runall.py --selftest
SELFTEST 44/44 DETECTED -> OK
```

dup 对比（同工具、同口径，分别在各树里跑 `dupcheck.py --json`）：

| 树 | dup_tokens | total_tokens | headroom | input_digest |
|---|---|---|---|---|
| base `5f8cfa01` | 14888 | 1032741 | 603 | `b70b5e2a4e73…` |
| 本分支 | **14806** | 1031751 | **670** | `3a573205e9a4…` |

`ratchet` 报 `stale`（digest 必然不同），按任务书**没有改 `dup_baseline.json` / `rules.lock.json`**，
留给合并者刷。中间出现过的两次小涨（+226、+8）都是我把测试搭台复制成三份造成的，已按 CREW 规则
抽成 `test/support/settings_page_harness.dart` 与 `test/support/window.dart`，最终为净降。
`reports/stage-b-metrics.md` 由 `metrics.py` 在门禁里重新生成（`desktop_ui/lib` 18613 → 18388 行），
没有手改。

### 3.5 截图

`renders/NYCD-127/settings-first-screen.png`（1200×800）。**口径说明**：这是 widget 层渲染的
golden 图（同一棵组件树、同一个 `nycDeskTheme`、装的是系统 SimHei 字体），不是真机窗口截图——
这台是用户工作机，起真窗口会抢焦点。生成命令（临时测试文件已删，不留脚手架）：

```
flutter test -j 1 <临时测试> --update-goldens    # 内部：useFixedWindow(1200×800) + loadSimHeiFont
```

**我本人没有目视确认这张图**（本模型路由不能看图，`read` 对 PNG 返回"this route does not support
image tool results"）。我能给的证据是：PNG 为 1200×800 RGBA，按 100px 分带统计非背景像素占比
`[0.014, 0.020, 0.051, 0.102, 0.033, 0.035, 0.047, 0.018]`（每一带都有内容，即整页有字），
以及 §3.1 那些在组件树上成立的版面断言。**像素级"好看不好看"未验证**，请 Captain 或用户开图看一眼。

### 3.6 未验证 / 边界

- **真机点击未验证**：没有在 Windows 上真点一遍设置页（会抢焦点、会改这台机器的自启/服务状态）。
  真机口径按 CREW 记 `DEFERRED`。
- 未编译原生/未跑 Android 测试：本轮只动 Dart UI 与文档，且门禁不编译任何 C++/Kotlin。
- `main.dart:184-193` 那条"关窗不再提示"的写入口没改（不属于设置页）。

## 4. 根因

**为什么设置页会长成六段全展开**：每次新能力（画质档位、画质地板、启动自启、解锁服务、诊断叠加层）
都是"在页面末尾再加一段"，没有一条断言管"首屏到底有几项、要不要滚"。证据不是我猜的：
`settings_startup_test.dart` 里有两句前人留下的注释——「设置页多了「画面质量」分区后这一节更靠下：
先滚到可见再点（断言不变）」——说明页面早就在下沉，而处理方式是**改测试去滚**，不是问要不要收。
这一轮的修法是把"首屏 ≤4 项、不滚动看完、高级入口也在首屏"变成断言（§3.1），下次加东西时它会先响。

**为什么 pin 编辑入口能活这么久**：`docs/desktop-settings.md` §3 那张表只写了"落到哪里"
（`saveUser()` → `endpoint-user.json`），没写"谁读"。真正读身份的是信任层，而信任层
**永远用 manifest 覆盖端点层**（`desktop_trust.dart:53-60`），连接路径只读 `merged.sessionPins`。
所以"落到哪里"成立、"谁读"是空的，一个写进磁盘却没人读的字段就这样在界面上活了两个迭代。
这一轮把"谁读"补进了 `docs/desktop-settings.md` §3.1 与代码注释，并且把版面判据写进测试
（`test/settings_layout_test.dart`）而不是只写在文档里。

## 5. 偏差与需要 Captain 知道的事

1. **文档改了两份**（`docs/desktop-settings.md` §1/§2/§3/§3.1/§4.1/§6、`docs/endpoint-config.md` §4.2
   的引用段）。任务书写"只动桌面 UI 与其存储层"，但这两处明文写着"设置页有 pin 输入框/弹确认"，
   不改就是"注释与实现反向"（CREW 的硬教训）。改动只限这些句子，没有顺手重写别的章节。
2. **动了 `test/control_panel_test.dart` 3 行**：只为把重复的视口设置换成
   `support/window.dart` 的 `useFixedWindow()`（dup 那 +45 token 就来自这里）。零行为变化。
3. **保存语义变了**：首屏三项从"点保存"变成"改完即写"。这是删掉首屏保存按钮的唯一诚实做法
   （否则按钮就是第五项）。高级里的监听端口/信令仍是显式保存，因为它们有跨字段校验。
4. **不 push、不开 PR**，按要求只提交本地分支。

## 6. 下一步建议

- 合并时由合并者跑 `dupcheck.py --update-baseline` 刷新棘轮（本轮按任务书没动基线文件）。
- 若要更短：高级里的"信令三件套"可再收一层（它只给自建服务器用），但那会让"一次点击看到"变成两次，
  与任务书的目标形态冲突，所以这轮没做。
