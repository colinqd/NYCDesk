# NYCD-182 桌面端（Windows + Linux）：信令服务器列表 + 删掉设置里的信令设置

> 本文件的 drive 副本：`~/.capy/drive/captain-captain/reports/NYCD-182.md`。
> 截图：`reports/assets/NYCD-182-controlled-list.png`、`reports/assets/NYCD-182-pairing-selector.png`
> （drive 副本在 `captain-captain/renders/NYCD-182/`）。

## Outcome

**做完，本地提交在 `feat/NYCD-182-signaling-list`，未 push、未开 PR。** 只动 `apps/desktop_ui/`。
基点 `57e445ac`（main 在任务书写的 `678dbae0` 之后多了 NYCD-180 的 `DOC/STATUS.md` + `reports/NYCD-180.md`，
纯文档，未碰；`STATUS.md` 本批未改）。

规格 §1 的每条规则都落地并有单测；设置页那段信令设置与 `ControlledSettings` 的三个字段**已删除**；
被控页与配对页共用同一份列表控制器；宿主启动参数按选中项给 `--via-signaling`/`--tls-pin`。

### 根因（为什么以前是"设置里手填 + 一个开关"）

上一版的信令配置是**单端点**模型：`ControlledSettings.signalingHost/Port/Pin` 三个标量 + 一个
`signalingEnabled` 派生 getter，默认值靠产物目录的 `signaling.json` 补齐（`withSignalingDefaults`）。
它只回答"挂不挂"，回答不了"挂哪一台"：换服务器要改三格、没有 pin 的条目无从表达、主控页与
被控页对"当前那台"各有一份理解（`signaling-last.json` 只记地址）。规格 §1 要的是**一台一 pin 的表 +
一个选中项**，于是三个标量没有存在的位置——留着不用就会变成"设置里改了、列表里不认"的第二份真相，
所以按任务书要求**删掉**而不是留着。

## PR

无（按 CREW.md：用户 2026-11-26 明示暂不同步 GitHub）。分支 `feat/NYCD-182-signaling-list`。

## 改法（file:line）

### 1. 新模型（纯 Dart，零 Flutter）

- `apps/desktop_ui/lib/src/connect/signaling_servers.dart:150` `SignalingServerList`：
  不变量全在 `_normalized`（去重 / 按 `last_used` 降序 / ≤16 台 / 选中项必须在表里且有 pin），
  `selected` 存 **addr 不是下标**（规格 §1：表会按最近使用重排）。
- `:183` `refusalFor` —— 没有 pin 的唯一理由句（`kSignalingMissingPinReason`，界面与测试共用一句）。
- `:200` `select` —— 无 pin 原样返回；`:248` `remove` —— 删当前项时选中落到表里最近使用的那台，空表 → null。
- `:271` `decode` —— 坏 JSON / 未知 schema / `servers` 不是数组 → 空表 + 原因（读永不抛）；
  单条读不懂只丢那条；**pin 写了但不是 64 hex 的整条丢弃**（不静默降级成"没有 pin"）。
- `:379` `SignalingServerListPaths.forCurrentPlatform` —— 目录只由 `ServerBookPaths.sibling(...)` 推出
  （NYCD-179 的白屏就是自己切字符串切出来的，这里一行字符串切割都没有）。
- `:395` `SignalingServerListStore` —— 坏文件按空表读并把原文件留一份 `.bak`（已有 `.bak` 不覆盖）；
  `:468` `importLegacyAddress` —— 旧 `signaling-last.json` 一次性导入成一台（pin 留空 = 界面标"不能使用"），
  判据是**新文件不存在**而不是"表为空"（否则用户删掉那台之后每次启动又会被塞回来）。
- `apps/desktop_ui/lib/src/connect/signaling_servers_controller.dart:12` `SignalingServersController`：
  被控页、配对页与宿主启动参数读的**同一份**；`:41` `load` 顺带跑迁移，`:56` `select` 拒绝时返回 false，
  `:71` `saveSuggestion` 把建议值存成普通记录。

### 2. 删掉设置页那一整段

- `lib/src/settings/desktop_settings.dart`：删 `signalingHost/Port/Pin`、`signalingEnabled`、
  `withSignalingDefaults`、`kLegacySignalingHosts`、`migrateLegacySignalingHost` 与 `toJson/fromJson/copyWith` 里的对应项。
  `SettingsStore.load` 处补注释说明旧文件里的 `signaling_host/port/pin` 现在是**未知键**（忽略、下次保存自然消失）。
- `lib/src/settings/settings_page.dart`：删三个输入框、两个校验分支、`settingsSignalingTip` 与三个 controller。

### 3. 被控页

- `lib/src/controlled/controlled_page.dart:630` `_buildSignalingServersCard`：**在分段之外**（媒体授权卡之后、
  分段控件之前），可收起（`:664` 折叠按钮，收起时标题显示"当前哪台 / 共几台"）；列表本体与对话框在
  `lib/src/connect/signaling_servers_ui.dart:17`（两页共用同一份行、拒绝理由与二次确认文案）。
- `lib/src/controlled/controlled_host.dart:415`：选中项有 pin 才追加 `--via-signaling <addr> --tls-pin <pin>`；
  无 pin 一个参数都不给（列表层已挡住，这里再挡一次——半个配置等于"以为注册了其实没有"）。
- `lib/src/controlled/controlled_session_controller.dart:202` `signalingAddress` 改为读
  **本次授权启动时的那一台**（`:592` 快照）：用户中途换服务器不会让界面写着 B、宿主注册在 A。

### 4. 配对页信令分段

- `lib/src/pairing/pairing_page.dart:929` 顶部加同一个 `SignalingServerListCard`（`keyPrefix: 'pairing'`）；
  选中项变化只在**选中项本身**变了时同步进服务器框（`pairing_page.dart:720` `_onSignalingServersChanged`），不冲掉手填值。
- `:336` `_signalingPinFor`：列表同一台 → 建议值（同地址）→ 运维下发的 pin（仅当目标就是端点配置里那台）。
  找不到就当场拒绝（"本端没有信令服务器的身份（pin）…不会退回不校验"）。
- 没有选中也没有手填 → `'还没有选信令服务器：从上面的列表里选一台，或直接填「主机:端口」'`（不再静默失败）。
- 手填 `码@主机:端口` 仍然覆盖选择（有测试钉住），pin 仍须来自上面三处之一。

### 5. `signaling.json` 降级为建议值

`lib/main.dart:157` 把它包成 `SignalingSuggestion` 传给控制器；界面上只显示成
「建议值 · 还没保存」+「保存这台」，保存后它就是一条普通记录，后续换文件不再影响任何行为。

### 6. 旧设置文件仍能读

`desktop_settings.dart` 的 `fromJson` 只认已知键；`test/desktop_settings_test.dart` 新增用例：
带 `signaling_host/port/pin` 的旧文件读出来其它设置全在、`loadWarning` 为 null，保存一次后旧键消失。
（被删掉的 `migrateLegacySignalingHost` 原本负责"历史默认值清空"，现在整类键都不读了，它没有存在意义。）

### 顺带抽出的公共段（dup 余量）

`lib/src/shell/confirm_dialog.dart`：三处 `AlertDialog`（信令删除确认 / 服务器身份变了 / 托盘缺配对码）
按钮结构一字不差，抽成 `showConfirmDialog`。这是为把 dup 压回闸下做的，不是顺手重构：
不抽的话本批实测 **21296 / cap 20990（headroom −306）判红**。

### 新增的编译期开关（截图用，会写在报告里）

`lib/main.dart:44` `kInitialTabDefine`：`--dart-define=NYCDESK_INITIAL_TAB=controlled` 让壳启动时停在
「被控端」页。理由：验收要在**真实窗口**里截被控页，而点导航等于往真实桌面投递输入（2026-11-30 事故后一律禁止）。
它是 `String.fromEnvironment` 编译期常量，发布包没有这个 define 时行为与没有这段代码完全一致，
**不是运行期开关**。配对页那张不需要它（主控页就是默认页，用既有的 `NYCDESK_AUTOCONNECT` 进信令分段）。

## 验证

### 先红后绿（原文）

1. **新模型单测在旧实现上红**：把 `signaling_servers.dart` 临时移走（= `main` 的状态：没有这个类），
   `flutter test test/signaling_servers_test.dart -j 1`：

   ```
   test/signaling_servers_test.dart:12:8: Error: Error when reading 'lib/src/connect/signaling_servers.dart': 系统找不到指定的文件。
   test/signaling_servers_test.dart:22:1: Error: Type 'SignalingServerEntry' not found.
   lib/src/connect/signaling_servers_controller.dart:15:9: Error: Type 'SignalingServerListStore' not found.
   ```

2. **规则本身能变红**（证明断言在检查行为，不是只断言"类存在"）：把 `refusalFor` 里
   `if (!entry.hasPin)` 临时改成 `if (false)`：

   ```
   00:00 +3 -1: 显示与可选性 没有 pin 的条目能被保存，但不能被选中，并给出明确理由 [E]
     Expected: false
       Actual: <true>
   00:00 +13 -1: 坏文件当空表 selected 指向没有 pin 的那台：同样视为没有选中
     Expected: false
       Actual: <true>
   ```

   还原后 `00:00 +26: All tests passed!`。

### 数字（本分支自报）

- `flutter analyze` → **No issues found!**
- `flutter test -j 1` → **756 通过 / 2 跳过**。
  基线 722 / 2。新增 37 条：`signaling_servers_test.dart` 26、被控页 4、配对页 4、
  `controlled_host_arguments_test.dart` +2（1 条改成 3 条）、`desktop_settings_test.dart` +1；
  删掉 3 条旧信令设置用例（`signaling_file_test.dart` 的「手填设置优先」+「历史默认值迁移」两条）；
  净 +34。
- `python tools/ci/runall.py` → **10/10 PASS**。
  `dup` 是 **PASS [yellow]**：`20930 / 1399285`，cap `20989`，**headroom 59**，
  `input_digest f8322aec55d6`，`ratchet=stale`（基线 `71a8dc959c2e` 是代码变更前的，
  按工具自己的口径本轮不报警；**没有跑 `--update-baseline`，也没改 cap/阈值/断言**——
  任务书禁止改基线，是否刷新留给合并者）。
  `metrics` 门禁会改写 `reports/stage-b-metrics.md`，本批已用 `git restore --source=HEAD` 还原，
  仓库里那一份仍是 main 的数字。
- `python tools/ci/runall.py --selftest` → **44/44**。

### 真实窗口截图（隔离 APPDATA / LOCALAPPDATA，未注入输入）

- 隔离环境：`~/.capy/work/nycd182/shot/{appdata,localappdata}`；`APPDATA` 下预置三台服务器
  （一台有 pin 且选中、一台有 pin、一台**没有 pin**），exe 同目录放一份**自造的** `signaling.json`
  （测试用 pin `abab…`，不是生产值）让「建议值 · 还没保存」那一行出现。
- 进程：`flutter build windows --debug`，`--dart-define` 只用于选初始页；`Start-Process` 带隔离环境变量。
- 取证：`EnumWindows` 找到本进程的 `FLUTTER_RUNNER_WIN32_WINDOW`，`SetWindowPos` 改窗口尺寸，
  `CopyFromScreen` 截窗口矩形（裁掉任务栏），再用 Windows OCR（zh-Hans）逐行回读文字确认内容。
  **没有** `SendInput` / `keybd_event` / `mouse_event` / `SendKeys`；也没有对任何窗口 `PostMessage` 点击。
- 两张图：
  - `reports/assets/NYCD-182-controlled-list.png`：被控页「信令服务器」卡展开——三台（生产 / 家里 /
    备用（缺 pin）· 缺 pin，不能使用）、建议值行、「保存这台」、行内的「使用中 / 选择」与编辑、删除图标。
    OCR 回读逐行确认（含 `relay.example.net:8443 · 缺 pin，不能使用`）。
  - `reports/assets/NYCD-182-pairing-selector.png`：主控页切到「信令服务器」分段——同一份列表在
    服务器/码两格之上，`＋ 添加服务器…` 与建议值行都在。
- 已知限制（如实写）：屏幕工作区 1920×1032，窗口放不下整页，**被控页那张的「＋ 添加服务器…」
  按钮落在任务栏之下，截图里看不到**（列表本体、三行、建议值、保存按钮都在）。配对页那张是全的。

### 未验证 / 不做

- **Linux 未实机验证**：同一份 Dart 代码，`forCurrentPlatform` 走 `ServerBookPaths`（已有 POSIX 用例），
  本机只跑 Windows。按规格 §3 如实标注。
- 未在真实信令服务器上跑注册/查找（本批只改配置来源与界面；连接路径的既有 e2e 未受影响，也未重跑）。
- 未碰 `native/`、未改 `DOC/STATUS.md`、未改 dup 阈值/断言/基线、未 push、未开 PR。

## Needs

无。合并时机与是否跑 `dupcheck.py --update-baseline`（刷新 dup 棘轮基线）由 Captain/用户决定。

## Cost

无外部费用。本机：Flutter 构建 4 次（每次 10–20 s，产物在 worktree 的 `build/`，随 worktree 删除）、
门禁 2 轮、全量 `flutter test -j 1` 2 轮（各约 1.5–2 min）。

## Lesson

1. **"设置里的三个标量"和"一台一 pin 的表"不是同一个模型。** 前者只能表达"挂不挂"，后者才表达"挂哪台、
   凭什么信它"。换成表之后，`withSignalingDefaults` 这种东西就只剩"建议值"一种含义，留着会变成第二份真相。
2. **`PostMessage` 点自己的窗口也不安全。** 我用它试过一次导航栏点击，结果 Flutter 的指针位置取的是
   **真实光标位置**（`GetMessagePos`），点击落在了别处——当天就撞掉了列表里的一行。取证脚本要"点界面"，
   正确做法是改初始状态（编译期 define / 既有环境变量），不是伪造输入。
3. **截图必须回读验证。** 这张图我看不到（工具不返回图像），所以每张都用 Windows OCR 逐行读回；
   也正因为回读，才发现被控页那张少了一行（被我自己误删）与最后一次少了个按钮（被任务栏挡住）。
4. **dup 余量薄的时候，新写的每一个 AlertDialog 都在花预算。** 抽 `showConfirmDialog` 直接把 +306 → +59 余量。

## 四个数字

- 分支：`feat/NYCD-182-signaling-list`，head：见下方最终提交
- `flutter test -j 1`：**756 通过 / 2 跳过**
- `tools/ci/runall.py`：**10/10**
- `tools/ci/runall.py --selftest`：**44/44**
- dup：**20930 / 20989**（headroom **59**，`input_digest f8322aec55d6`，ratchet=stale）

---

# v2 追加提交（2026-12-08）：升级不再失效 + 身份来源收窄

## 根因：迁移只搬了地址，没搬 pin

升级前，被控端注册到产物目录 `signaling.json` 里那台服务器（pin 也来自那里），旧版只把
**地址**记在 `signaling-last.json`。迁移把它导入成一台**没有 pin** 的条目 → 不可选、
`selected` 为空 → **被控端不再注册信令，外网连不上**。这不是"提示不够"的问题，
是升级把人现有的配置弄失效了。

第二个根因：`pairing_page._signalingPinFor` 的第三档读的是 `trusted.merged.pins`，
而 `merged` 在**没有签名 manifest 时会回落成 `endpoint.json` 里未签名的 pins**——
等于让"改了本地文件的人"决定我们信任哪张证书，与 Android「身份只来自用户确认过的列表条目
或签名 manifest」的口径不一致。

## 改法

1. `signaling_servers.dart` `importLegacyAddress({SignalingSuggestion? suggestion})`：
   旧地址**就是**建议值那台时，把建议值的 `ca_pin` 写进导入的条目并把它 `select` 成当前项
   （升级前在用它，升级后继续用）；地址不同时仍按原口径 pin 留空、不可选、不选中。
   迁移仍只在**新文件不存在**时执行一次（判据没动）。返回值改成
   `SignalingLegacyImport{address, pinned, selected}`，控制器据此说清"能不能直接用"。
   —— 这是"沿用升级前已在用的配置"，不是放宽：那个 pin 升级前就在用于这条连接。
2. 去重：`hasUnsavedSuggestion` 已经按"表里已有同 addr"屏蔽建议值行，补用例 ③ 钉住，
   防止以后有人把判据改成只看 pin 是否为空。
3. `pairing_page._signalingPinFor` 只剩两档：**列表条目自带的 pin** → **签名 manifest 为
   同一地址签的那条**（`trusted.trust.pins`，不再用 `merged`）。删掉端点层 pins 与
   `signaling.json` 建议值两档；建议值要先「保存这台」进列表（或由迁移带进来）才参与连接。
4. 拒绝文案定稿为 `kSignalingMissingPinReason`（与 Android 逐字一致）：
   `这台服务器没有 pin，无法校验服务端身份，不能使用`。
5. 「服务端 pin」诊断行只说来源（列表条目 / 签名 manifest / 缺失），**不再印 pin 前缀**（规格 §4）。

## 迁移前后 JSON（真实运行输出，地址用示例域）

```json
// 迁移前：signaling-last.json
{
  "schema": 1,
  "server": "signal.example.com:8443"
}
```

```json
// 迁移后：signaling-servers.json（旧地址 == signaling.json 建议值那台）
{
  "schema": 1,
  "selected": "signal.example.com:8443",
  "servers": [
    {
      "name": "",
      "addr": "signal.example.com:8443",
      "pin": "abababababababababababababababababababababababababababababababab",
      "last_used": "2026-12-08T06:05:06.120891Z"
    }
  ]
}
```

`imported: address=signal.example.com:8443 pinned=true selected=true`

对比修复前同一条路径（现场）：`{"schema":1,"servers":[{"name":"","addr":"100.27.204.28:8443","pin":"","last_used":"..."}]}`
—— 没有 `selected`、`pin` 为空。

## 先红后绿（v2 原文）

① **旧迁移（pin 一律留空、不选中）**：

```
00:00 +0 -1: 迁移：旧 signaling-last.json 只导入一次 ① 旧地址 == 建议值地址：导入时带上建议值的 pin，并选为当前（升级后继续用） [E]
  Expected: true
    Actual: <false>          # imported.pinned
```

还原实现后：`00:00 +5: All tests passed!`。

④ **旧口径（拿 `merged.pins` 当身份，= 未签名的 endpoint.json 也能连）**：

```
00:01 +0 -1: 信令服务器列表（选择器 + 手填覆盖） 端点配置里的 pins 只是建议值：同址但列表里没有该条目 → 不发请求 [E]
  Expected: exactly one matching candidate
    Actual: _TextWidgetFinder:<Found 0 widgets with text "这台服务器没有 pin，无法校验服务端身份，不能使用": []>
```

（旧实现直接拿端点层 pin 去连，界面上根本没有那句拒绝——所以这条用例在旧代码上是红的。）

②③ 是防"改过头"的守卫：② 保证地址不同时**不**瞎认身份；③ 保证同址不出重复建议值行
（这条在旧实现上本来就是绿的，作为回归断言留着）。

## 数字（v2，本分支自报）

- `flutter analyze` → **No issues found!**
- `flutter test -j 1` → **760 通过 / 2 跳过**（上一版 756/2；+4 = 迁移 ①/②/③ 三条替换 1 条旧用例 +2、
  控制器升级现场用例 +1、配对页端点层 pins 用例 +1）。
- `python tools/ci/runall.py` → **10/10 PASS**；`dup 20974 / cap 21004`，**headroom 30**（YELLOW），
  `input_digest 725c6d027c80`，`ratchet=stale`（本分支基点早于 main 刷新过的基线，按工具口径不报警）。
  相对上一提交：dup +44、总 token +979，净吃 30 余量。main 合并后的余量请以合并树实测为准
  （你报的 main 是 1488）。
- `python tools/ci/runall.py --selftest` → **44/44**。

## 这一版没做 / 边界

- 未碰 `native/`、`DOC/STATUS.md`、dup 阈值/断言/基线；未 push、未开 PR。
- `signaling.json` 的建议值仍然**只**出现在「建议值 · 还没保存」那一行；保存进列表之后才参与连接
  （迁移带入的条目除外，见上）。
- Android 侧同名口径由 NYCD-183 负责，本线程没有它的代码。

## v2 四个数字

- 分支：`feat/NYCD-182-signaling-list`，head：**`072a6d7f`**（v2；上一提交 `948cc522`）
- `flutter test -j 1`：**760 通过 / 2 跳过**
- `tools/ci/runall.py`：**10/10**
- `tools/ci/runall.py --selftest`：**44/44**
- dup：**20974 / 21004**（headroom **30**，`input_digest 725c6d027c80`，ratchet=stale）

## 真进程复核（release 包，本机）

光靠单测不足以证明"升级现场不失效"，所以用本分支打 `flutter build windows --release`，
隔离 `APPDATA`/`LOCALAPPDATA`，只放一份旧 `signaling-last.json`、exe 同目录放同址的
`signaling.json`（pin 为测试值 `abab…`，不是生产值），启动一次后直接读盘：

**第一种：旧地址 == `signaling.json` 那台**

```json
{
  "schema": 1,
  "selected": "signal.example.com:8443",
  "servers": [
    {
      "name": "",
      "addr": "signal.example.com:8443",
      "pin": "abababababababababababababababababababababababababababababababab",
      "last_used": "2026-12-08T06:11:48.270291Z"
    }
  ]
}
```

应用日志：`[nycdesk] 信令服务器列表：已从旧的「上次用的信令服务器」导入 signal.example.com:8443，并带上 signaling.json 的 pin（已设为当前服务器）`

**第二种：旧地址 != `signaling.json` 那台**（删掉新文件、把旧地址换成别的一台再启动）

```json
{
  "schema": 1,
  "servers": [
    {
      "name": "",
      "addr": "legacy.example.com:9443",
      "pin": "",
      "last_used": "2026-12-08T06:12:05.077272Z"
    }
  ]
}
```

应用日志：`…导入 legacy.example.com:9443：它没有 pin，补上之后才能使用`

两次都不是同一份文件的两次读，而是**两个独立进程**各写一次（进程退出后才读的盘）。
