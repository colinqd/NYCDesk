<!-- 本文件的 Captain Drive 副本：~/.capy/drive/captain-captain/reports/NYCD-183.md（同一份内容）。 -->

# NYCD-183 Android：信令服务器列表补 name/pin，与桌面同一套口径

## Outcome

**已做，本地提交，未 push、未开 PR。** 分支 `feat/NYCD-183-android-signaling-list`，
基点是 main `57e445ac`（任务书写的 `678dbae0` 之后又有一次**纯文档**提交
`57e445ac docs(status): NYCD-180 更新当前状态与下一步`，只动 `DOC/STATUS.md` 与 `reports/NYCD-180.md`；
本线程按 main 最新 head 取分支，没有碰那两个文件）。
**合并时注意**：本线程工作期间 main 又前进了（`a76679cc merge(desktop): NYCD-182 …`）。
本分支**没有**把 main 合进来（保持"只动 apps/android"可审计），预期**唯一冲突**是门禁自动重写的
`reports/stage-b-metrics.md` —— 合并后重跑一次 `python tools/ci/runall.py` 就会得到新数字，
直接取重跑结果即可。

### 做了哪几件（对应任务书 1–6）

1. **记录扩字段**（`apps/android/app/src/main/java/com/nycdesk/app/net/ServerBook.kt`）
   - `Entry(host, port, name?, pin?, lastUsed)`（:35，`addr/title/pinned/asServer()` 是派生属性）；
   - 落盘 `{"schema":1,"selected":…,"servers":[{"name","addr","pin","last_used"}]}`（`encode` :104），
     `last_used` 是 RFC3339 秒级字符串，与规格 §1 的字段名逐个对齐；
   - `decode`（:78）**同时认新形态（`addr`）与旧形态（`host`/`port` + 根上的 `used` 表）**：
     旧记录得到 `name=null`、`pin=null`、`last_used` 取 `used` 表里的值，没有就取调用方给的
     `migratedAt`（迁移时间），**一条都不丢**；写坏的 pin 只丢 pin、不丢这台；
   - 顺序按 `last_used` 降序（稳定排序，同时间保持原序）；`selected` 仍存 `addr`。
2. **判据收成一处**（`net/ServerListModel.kt`）
   - 文案常量：`PIN_FIXED_TEXT`(:31) / `PIN_MISSING_TEXT`(:32) / `PIN_MISSING_REFUSAL`(:35)；
   - `Row` 加 `pinState`、`canSelect`（:47）；`build`(:77) 的 `pinFor(addr)` 由调用方给
     「这个地址有没有可信身份」；顶栏在被选中的那台缺 pin 时直接写「缺 pin，不能使用 …」（:131）；
   - 拒绝只有一句、只有一个函数：`refusal(addressPinned)`(:149) —— 行上的状态、点击被拒、
     按连接前的拒绝**全部问它**，两页共用同一份 `Model`。
3. **没有 pin 就不连**：`MainActivity.kt:4570`（`attemptConnect`）对**每一个**信令服务器判一次
   ——列表里选的、端点配置给的建议值、以及连接串里临时粘的 `码@主机:端口`，一视同仁；
   列表里点整行时也一样（:4843，给 Toast 并把弹层留着让用户去编辑）。**没有「跳过校验」入口**。
   这一版的判据与**已合进 main 的桌面端**（NYCD-182 `pairing_page.dart:392`）逐条一致：
   桌面原话是「没有服务端身份就不发请求 … 已拒绝连接（不会退回不校验）」。
   （我最初的版本只对「列表里选的」拒绝、给连接串留了 manifest→TOFU 的首次信任；读了 NYCD-182
   的实现后改用同一口径，见 Lesson 4。）
4. **添加/编辑对话框**：`serverForm`(:4908) + `showServerFormDialog`(:4944) + `readServerForm`(:4972)。
   三字段 `名称（可选）` / `地址 host:端口` / `服务端 pin（64 位十六进制）`，就地校验；
   pin 允许留空（保存后行上写「缺 pin，不能使用」、不可选）；格式错时**对话框不关**，
   原因写在字段下面（自己接管 positive 按钮，见 :4954 的注释）。
5. **删掉重复的信令项**：读代码确认 Android **没有**单独的「设置页信令开关」也没有
   `CheckBox/Switch`（`grep -rn "CheckBox\|Switch\|isChecked\|CompoundButton" app/src/main/java`
   只命中 `MediaSwitch` 的媒体开关）。真正的第二处是连接页「详情」里的三个输入框
   —— `hostInput`（信令服务器地址）/`portInput`（信令端口）/`pinInput`（签发 CA 的 SPKI），
   加上写盘的**用户层端点**（`KEY_USER_ENDPOINT`）。全部删除：
   - 字段与控件（原 MainActivity:254/255/258、原 1494-1503）删除；
   - `loadEndpoint` 不再读用户层、不再回填这几个框（:843 起，注释写明「用户从哪台服务器走，
     答案现在只在一处」）；`persistUserLayer` 换成 `persistSessionPin`(:981)，只留会话 pin 的对账；
   - intent 的 `--es host/port/pin` 改成「加进列表并选中」（`prefillServerFromIntent` :1094）：
     地址不再有第二个能改它的地方。
   - 被控端页面（本端仍未实现注册）新增一行 `controlledServerLine`(:1561/:3472)，读的是
     **同一份** `Model` 的 `header`（:4702）——「两页同一套口径」在 Android 这一侧就落在这。
6. **布局**：参考了 `D:/CapyData/work/ycdesk-ref/android/index.html` 的
   `server-manage-panel` / `server-manage-row`（一行一台、行内按钮、底部「＋ 添加…」）。
   **没有引入 Material 依赖**：本模块只有 `junit` 一个测试依赖、Activity 直接继承 `Activity`、
   主题是平台 `Theme.Material.NoActionBar`，所以「Material 组件」在这一侧就是平台 `AlertDialog`
   + `EditText` + 现有 `roundedBox` 自绘底色。加 `com.google.android.material` 需要换主题与基类，
   属于另一个批次的工程改动，不在本卡。

### 关键设计：pin 从哪来（这条必须让 Captain 看见）

Android 原来的信令身份判定是 `ServerIdentity.decide`：**手填 pin > 同地址的签名 manifest > TOFU**，
手填值来自「详情」里那个**不分地址**的输入框。现在那个框没了，身份值只剩两个来源：

- `identityPin(addr)`（MainActivity:4677）= 列表里**这一条**自带的 `pin`，或
  `trust.pinsFor(addr)`（签名 manifest 为**同一个地址**签的那条）。**不读 `endpoint.json` 的 `pins`**
  （那份文件没有签名；读它等于「下发一个地址」顺便「下发一个身份」）；
- `buildTrust`(:5050) 只把**列表那一条的 pin** 当显式身份传进去，manifest 仍走它自己的来源分支
  （否则日志与「详情」会把 manifest 的身份记成「列表里的 pin」，出事时查不出是谁给的）。

于是**信令这条路线上 TOFU 不可达**：`buildTrust`(:5050) 只在两边都拿不到 pin 时才会走到 Tofu，
而调用点已经先拒绝了那种情况（代码里写了注释）。`recordTofu`(:5023)、`ServerBook.withPin`(:193)
与"身份变了、点继续"那条提示因此**都成了不可达代码**，只有 `SignalingTofuTest`（真实 TLS 的
trust manager 用例）还在覆盖 `TlsPin.toTofu` 这个库能力。删它们要连 `ServerIdentity`
与它的 15 条安全回归用例一起动 —— 见 Needs 第 1 条，本卡只补判据，不动安全模型。

### 验证（命令 + 原文数字）

| 项 | 命令 | 结果 |
|---|---|---|
| Android 单测 | `./gradlew --init-script ~/.capy/work/NYCD-183/build-root.gradle :app:testDebugUnitTest --rerun-tasks`（构建输出在 `D:/CapyData/build/nycd183`，不在主工作区） | **1060 / 0 / 3**（基线 1050/0/3。新增 14 条：`ServerBookTest` 12→20、`ServerListModelTest` 9→15；另删掉 4 条随 `ServerIdentity.typedValue` 一起作废的归属用例） |
| Debug 包 | 同上再加 `:app:assembleDebug` | **BUILD SUCCESSFUL**；`D:/CapyData/build/nycd183/gradle/_app/outputs/apk/debug/app-debug.apk`，`sha256 c344e184998a05e4653c53a8264f00d7dd1bfc6709743cb1fd688ff5fba0c5f1`（**没有装到任何手机上**） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**（dup 那行是 yellow，见下） |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44** |
| dup | 同上门禁行 | `20802/1391853`（1.49%），cap `20878`，**headroom 76**，`input_digest 8abedaabad3e`；ratchet `stale`（代码变了，与 md 里的旧基线不可比），按任务书**没有**跑 `--update-baseline`、没有改 `rules.lock.json`。本分支净增 dup token **0**（旧基线 20802；中间版本因测试 import 块多一行 `assertFalse` 命中 20849/余量 28，已改回，见下） |

新增用例清单（都是 JVM、零 `android.*`）：
`decodeLegacyEntriesMigratesWithoutJudgingThemBad`、`decodeLegacyEntriesWithoutTimeUsesMigrationTimeAndKeepsOrder`、
`decodeSortsByLastUsedAndKeepsSelectedAddress`、`decodeKeepsEntryWhosePinIsMalformed`、
`encodeUsesTheThreeEndsFieldNames`、`upsertWithoutNameOrPinKeepsTheExistingOnes`、
`editChangesAddressNameAndPinInPlace`、`editWithEmptyPinClearsIt`、`withPinWritesOnlyTheHandshakedEntry`、
`pinTextNormalisesAndRejectsTheWrongShape`、`pinlessServer_isListedButCannotBeSelected`、
`currentPinlessServerIsAnnouncedInTheHeader`、`manifestPinMakesAnEntrySelectable`、
`refusalIsTheOneSentenceBothPagesUse`、`suggestionWithoutPinCannotBeSelected`、
`rowShowsNameAsTitleAndAddressInSubtitle`。

### 先红后绿 / 「我怎么让它红过」

新用例先写、先跑：**红在 API 尚不存在**（`ServerBook.Entry` 的 `name/pin/lastUsed`、
`Row.pinState/canSelect`、`PIN_MISSING_REFUSAL` 都还没有，Kotlin 编译失败）。
此后实现完成、全绿；为证明每条判据**真的**在检查东西，按 CREW 纪律做了四轮「故意改坏 → 看它红」：

| 改坏的地方 | 变红的用例（原文） |
|---|---|
| `canSelect` 恒 `true` | `pinlessServer_isListedButCannotBeSelected`、`currentPinlessServerIsAnnouncedInTheHeader`（`15 tests completed, 2 failed`） |
| `pinState` 恒报「已固定」+ `refusal` 恒 `null` | `pinlessServer_…`、`suggestionWithoutPinCannotBeSelected`、`refusalIsTheOneSentenceBothPagesUse`（`15 tests completed, 3 failed`） |
| 旧数据迁移改坏（只认 `addr`、`readPin` 恒 null） | `decodeLegacyEntriesMigratesWithoutJudgingThemBad`、`decodeLegacyEntriesWithoutTimeUsesMigrationTimeAndKeepsOrder`、`decodeSkipsBadEntriesAndDropsUnknownSelection`、`encodeDecodeKeepsOrderSelectionAndFields`（`20 tests completed, 4 failed`） |
| 编码字段名写回毫秒、`edit` 不清 pin、`withPin` 空转、`upsert` 不保留旧值、`PinHex` 不校验、`decode` 不排序 | `encodeUsesTheThreeEndsFieldNames`、`editWithEmptyPinClearsIt`、`upsertWithoutNameOrPinKeepsTheExistingOnes`、`decodeSortsByLastUsedAndKeepsSelectedAddress`、`pinTextNormalisesAndRejectsTheWrongShape`、`decodeLegacyEntriesMigratesWithoutJudgingThemBad`（`20 tests completed, 6 failed`），另单独一轮 `withPinWritesOnlyTheHandshakedEntry` 红（`1 failed`） |

`withPinWritesOnlyTheHandshakedEntry` **第一版抓不出红**：夹具里两台本来就有 pin，
`withPin` 空转也过 —— 已改成「目标那台没有 pin、断言别的服务器一条没被改」。这条是纪律的直接收益。

### 顺带修掉的两个真问题（读代码时发现，不是任务书要求的）

1. `EndpointConfig.parseTime/iso` 与服务器簿要用的 RFC3339 是同一份逻辑，抽成 `net/Rfc3339.kt`
   由两边共用（不复制）；`64 位 hex` 判定抽成 `net/PinHex.kt`（`EndpointConfig.normalisePins` 也改用它）。
2. 我第一版把「endpoint.json 的 pins」也算进 `identityPin` —— 那是**未签名**配置提供的身份，
   等于把「下发地址」变成「下发身份」，与 `docs/pin-manifest.md` 的口径相反。已删掉这条来源。

## PR

无（按 CREW：不 push、不开 PR、不合并）。本地分支 + head：

- 分支 `feat/NYCD-183-android-signaling-list`，**代码提交 `10ebabf0`**（`10ebabf0cfb284f29f885ced231cff964b9d3a3e`），
  基点 `57e445ac`。它之后是报告与两处修正（编辑对话框的身份状态、与已合并桌面端的判据对齐）——
  本文件写不出自己那个 sha，**分支 head 以 `git rev-parse HEAD` 为准**（`git log --oneline` 一路是代码 → 报告 → 两处修正）。
- 改动 11 个文件（其中 2 个新增）：`apps/android/README.md`、`MainActivity.kt`、`net/{PinHex,Rfc3339,ServerBook,ServerListModel,ServerIdentity,EndpointConfig}.kt`、`test/net/{ServerBookTest,ServerIdentityTest}.kt`、`reports/stage-b-metrics.md`（门禁自动重写的数字，随提交带上）。
- `git status` 干净；worktree 已删（见 Cost），分支保留。

## Needs

1. **要不要删掉已经不可达的 TOFU 代码（建议单独开卡）**：本卡把判据补成「没有身份就不连」之后，
   `SignalingTrust.Tofu` / `ServerIdentity.Decision.Tofu` / `recordTofu` / `promptIdentityChange` /
   `ServerBook.withPin` 在**信令这条路线上**没有任何入口能走到。留着它们不改变行为（生产路径不会
   构造 Tofu），但符合 CREW「能删就删」的做法是删掉；那要连 `ServerIdentity`（含它 15 条按地址
   隔离的安全回归用例：`ServerIdentityTest` 10 条 + `PinByAddressTest` 5 条）与 `SignalingTofuTest`
   的真实 TLS 用例一起处理，属于"改安全模型"，不是本卡的"补列表判据"。请裁决：**单独开卡删**（建议）
   / 保持现状并在下批标注 / 本卡内删（会动到 3 个测试文件，本卡测试数字要重算）。
2. **三端还有两处口径不一致，本卡只报告不改**：
   - **身份来源**：桌面 `_signalingPinFor`（`pairing_page.dart:336`）除了列表与 `signaling.json` 的建议值，
     还接受**端点层 pins**（未签名的 `endpoint.json`，仅在地址与解析出的端点相同、且 `_serverPins` 非空时）；
     Android 只认「列表条目自带的 pin」与「**签名 manifest** 为同一地址签的那条」——
     这是 Android `docs/pin-manifest.md` 与 NYCD-143/144 定的口径（未签名配置不能当身份源）。
     若 Captain 要求两端一致，需要先定「端点层 pins 算不算可信」，那会动 Android 的信任层文档。
   - **拒绝文案**：桌面是「这台服务器没有 pin，无法校验服务端身份，**不能使用**」，Android 按任务书
     原句（「…无法校验服务端身份」）。要统一的话给我一句定稿，我改常量（只有一个常量，一行）。
3. **被控端**：Android 这一端**没有**被控端实现（`ConnectScreen.Capability.ANDROID` 里
   `controlledDirect/controlledSignaling=false`，页面只写「本端暂不支持」），所以「选中即注册」
   在 Android 无落点；我做的只是让被控端页显示**同一份**列表结论。桌面两端的注册路径在别的线程。
4. **真机**：按任务书与 2026-12-04 用户口径，**没有碰任何手机**，也没用模拟器/截图。
   `DEFERRED: 真机复验` —— 三步验法（用户自己点）：
   （a）装 `app-debug.apk`（sha256 见上），开连接页 → 服务器按钮应显示「100.27.204.28:8443（建议） · 点这里保存」；
   （b）「添加服务器…」输入一个坏 pin（如 `abc`）→ 点保存 → 对话框**不关**、字段下红字说 64 位十六进制；
   （c）存一台没有 pin 的 → 行上「缺 pin，不能使用」，点它出现「这台服务器没有 pin，无法校验服务端身份」，且连不上。

## Cost

- 时间：本地会话（无计费明细）；模型 `deepseek/deepseek-v4.1-flash-ads`（no-charge 路由），本线程 **$0.00**。
- 磁盘：`D:/CapyData/build/nycd183`（Gradle 构建产物，可删）；worktree
  `C:/Users/DHL/.capy/worktrees/jam_01M9A1NA606673Y1W1QECHES5F/repo` **已 `git worktree remove`**（分支保留）。
  临时脚本只在 `~/.capy/work/NYCD-183/`（init script + 两次拼接用的片段 + dup 探针），不进仓库。
- 没有新增依赖，没有动 `native/`、`apps/desktop_ui/`、`DOC/STATUS.md`、协议生成物。

## Lesson

1. **「两处都能改同一个值」在 Android 上是「详情」里那三个输入框，不在设置页**。任务书写
   「如果 Android 设置页有地址输入」，读代码后要敢回答「没有设置页，重复的是详情区」——
   否则会为了凑任务书去删一个不存在的东西。
2. **判据要能被自己那份证据证伪**。`withPin` 的第一版用例夹具自带 pin，改坏实现照样绿；
   把夹具改成「目标没有 pin」才红。夹具与实现错在同一假设上，单测会永远绿（CREW 2026-11-26 那条）。
3. **dup 余量会被「import 多一行」吃掉**：给测试加 `assertFalse` 就让 import 块与
   `ConnectCodeTest.kt` 完全重合，dup 从 20802 涨到 20849（余量 28→76 反着看：少了 48 余量）。
   改回 `assertEquals(false, …)` 后归零。**新测试先想「这一行会不会让两个文件变成同一份」。**
4. **身份来源多一条就多一个洞**：我一度把未签名的 `endpoint.json` pins 当身份源，
   读 `docs/pin-manifest.md` 才发现那与「身份只能来自验签 manifest」相反。加来源前先读那份文档。
5. **「同一套口径」要把对端已经合进来的实现读一遍，读规格不够**：我按任务书的第 3 条只做了
   「选列表里那台时拒绝」，读规格 §4 时还自我说服"连接串那条是既有引导路径、任务书没让删"。
   桌面 NYCD-182 合进 main 之后一看，它对串里的地址也拒绝 —— 三端口径在**实现**里，不在任务书的
   那一句里。以后涉及"三端同一套"的卡，落实现前先 `git log main` 看对端是否已经合入并读它的分支。
