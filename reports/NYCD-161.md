---
status: active
as_of: 2026-12-07
scope: NYCD-161 第一阶段（信息架构 + Android 界面）；Windows/Linux 待 Captain 确认方向后推
---

# NYCD-161 三端界面统一：信息架构 + Android 第一版

## 结论

Android 连接页已经按「**本机角色（主控端 / 被控端）× 连接方式（直连 / 信令服务器）**」重排：
角色与方式各有一组分段入口，切换方式时整组字段换掉，状态区只有一套状态词，主界面只留一个主操作，
pin / 端点 / 诊断全部收进默认收起的「详情」。

同时必须说清一条**推翻了任务前提**的事实（证据在 §1）：

- `码@主机:端口` 里的 `主机:端口` 一直是**信令服务器**，不是被控端（`ConnectCode.kt:102-140`）；
  Android 今天**没有**任何「不经信令、直接拨被控端」的路径（`MainActivity.startRealConnect` 从
  `SignalingClient.lookup` 起手）。
- 桌面端（Windows/Linux）反过来：主控只有直连，没有 lookup 路径。
- 所以三端今天各实现了「主控」的一半。信息架构把两个角色、两种方式都摆正，缺口在界面上写明
  「本端暂不支持」并给出路，不画假入口。**无信令直连**按 Captain 2026-12-07 的补充范围放到第二阶段，
  设计口径已写进 `docs/ui-ia.md` §6（TOFU pin + 配对码 SRP 双要素、pin 变化必须拦截、断言「没有向信令
  发起连接」）。

## 1. 依据与能力表

| 角色 / 方式 | Android | Windows / Linux |
|---|---|---|
| 主控端 / 直连 | **缺**（无「跳过信令」分支） | 可用 |
| 主控端 / 信令服务器 | 可用（`lookup` + `SessionPath`） | **缺**（桌面主控无 lookup） |
| 被控端 / 直连 | **缺**（整端未实现） | 可用 |
| 被控端 / 信令服务器 | **缺** | 可用 |

证据：`apps/android/.../net/ConnectCode.kt:102-140`（`码@主机:端口` 的语义）、
`MainActivity.kt:4234`（`attemptConnect`）、`:4460-4502`（先 connect/lookup 再建会话通道）、
`grep -rn "lookup" apps/desktop_ui/lib`（只命中 FFI 符号，没有主控 lookup）。
仓库里没有独立的界面设计稿；本次重排的唯一依据是 [docs/ui-ia.md](../docs/ui-ia.md)（用户 2026-12-07 原话写在开头）。

## 2. 改了什么

| 文件 | 位置 | 内容 |
|---|---|---|
| `apps/android/app/src/main/java/com/nycdesk/app/view/ConnectScreen.kt`（新） | `:51` `Capability`、`:107` `plan()`、`:135` `fieldsFor()`、`:153` `statusLine()` | 角色 × 方式 → 字段、主操作文案/可用性、能力说明、出路、是否给详情。纯 Kotlin，零 `android.*` |
| `apps/android/app/src/test/java/com/nycdesk/app/view/ConnectScreenTest.kt`（新） | 6 个用例 | 表驱动：Android 能力表 4 组 + 桌面能力表 4 组，另加「出路必须可用」「角色级缺口不许说成方式缺口」「两种方式的字段不相交」「状态词固定」 |
| `apps/android/app/src/main/java/com/nycdesk/app/MainActivity.kt` | `:1114` `buildTabs`、`:1181` `buildConnectCard`、`:1405` `modeChip`、`:1418` `readOnlyField`、`:3320` `buildControlledPane`、`:4234` `attemptConnect`、`:6867` `showRole`、`:6878` `switchMode`、`:6893` `renderScreen`、`:6946` `renderStatus` | 顶栏只写产品名；角色卡片带「我在控制别人 / 允许别人控制我」；方式分段控件；直连组 = 被控端地址/端口/配对码（只读）；信令组 = 服务器 + 配对码；能力说明；状态区；单一主操作；「详情」默认收起；被控端页改成「本端暂不支持」+ 能照做的说明 + 「回到主控端」 |
| `docs/ui-ia.md`（新） | §2 骨架、§3 文案与字段、§4 能力表、§6 直连语义与第二阶段验收 | 三端同一张表；桌面端第二阶段照抄 |

**保持不动**：`CandidateRouting` / `SessionPath` / `SignalingClient` / `SessionClient` / 协议与生成物。
本次没有任何连接逻辑改动；`attemptConnect` 只在入口处加了一条「直连本端不支持」的守卫（`MainActivity.kt:4237`），
防止 `auto_connect` 之类的 intent 绕过界面去走一条不存在的分支。

## 3. 红 → 绿

**红（测试先写，实现未写）**：

```
e: .../test/java/com/nycdesk/app/view/ConnectScreenTest.kt:3:29 Unresolved reference: ConnectScreen
e: .../ConnectScreenTest.kt:27:27 Unresolved reference: Capability
e: .../ConnectScreenTest.kt:47:19 Unresolved reference: Role
（compileDebugUnitTestKotlin FAILED）
```

**变异验证**（实现写完后，故意改坏一处，跑 `--tests com.nycdesk.app.view.ConnectScreenTest`）：

| 变异 | 被点红的用例 |
|---|---|
| 直连字段列表里多塞 `SERVER` | `androidCapability_controllerSignalingOnly`、`desktopCapability_controllerDirectAndControlledBothModes`、`fieldsNeverMixTheTwoModes`（3 条 AssertionError） |
| `primaryEnabled` 恒为 true | `androidCapability_controllerSignalingOnly`、`desktopCapability_controllerDirectAndControlledBothModes`（2 条） |
| 去掉角色级缺口判断（把「本端暂不支持被控端」说成「不支持这个方式」） | `unsupportedRole_blamesTheRoleNotTheMode`（1 条） |
| `statusLine` 丢掉细节 | `statusWords_areTheSharedSet`（`expected:<连接中：正在核实配对码> but was:<连接中>`） |

**绿**：`ConnectScreenTest` 6/6 通过；全量 979 通过 / 0 失败 / 3 跳过（见 §4）。

## 4. 数字（本分支实测）

| 项 | 基线（`f0ca1369`） | 本分支 |
|---|---|---|
| Android `:app:testDebugUnitTest --rerun-tasks` | 973 / 0 / 3 | **979 / 0 / 3**（+6，跳过数不变） |
| `python tools/ci/runall.py` | 10/10 | **10/10**（dup 在下面） |
| dup | tokens 18695 / total 1283352，headroom 555，digest `ece4e1e6…` | **tokens 18742 / total 1286671，ratio 0.014566，cap 19300，headroom 558，blocks 10，files 885，digest `5866d9423f41…`** |
| `runall.py --selftest` | 44/44 | **44/44** |
| `python protocol/codegen/gen.py --check` | — | 12 个生成文件 up to date（schema_rev=25、messages=55、errors=34） |
| Flutter `flutter test -j 1`（本批未改 Dart，取基线） | 630 通过 / 2 跳过 | **630 通过 / 2 跳过**（-j 1，`All tests passed!`） |

dup 基线已按仓库规程用 `--update-baseline` 刷新，并 `rules_guard.py --update-lock --why "…"` 重签；
**没有改任何阈值**（cap 由比例公式算出，headroom +3）。

## 5. 截图（模拟器，非真机）

`~/.capy/drive/captain-captain/renders/NYCD-161/`：

| 文件 | 状态 |
|---|---|
| `主控端-信令服务器.png` | 默认状态：角色=主控端、方式=信令服务器、服务器行 + 配对码、`未连接`、唯一主操作`连接`、`详情 ▸` |
| `主控端-直连-本端暂不支持.png` | 方式=直连：只显示被控端地址/端口/配对码（只读示例）、原因句、禁用的「本端暂不支持」+「改用信令服务器」 |
| `被控端-本端暂不支持.png` | 角色=被控端：`本端暂不支持被控端` + 缺什么 + 要用被控端去哪 + 「回到主控端」 |
| `主控端-信令-详情展开.png` | 详情展开：端点来源、信令服务器地址/端口、配对码、pin（在折叠线以下可滚） |

采集方式：本机新建的 Android 15（API 34）**模拟器** `nycd161`（`-port 5560`，headless），
`adb install -r` 本分支 `app-debug.apk`，`screencap`。**没有碰任何真机**（用户 2026-12-04 口径）。
像素抽检：方式选中态 `#2F81F7`、未选中 `#21262D`；角色卡片同理；被控端页背景 `#0D1117`。
`uiautomator dump` 逐节点核对了文案与边界（全部落在 1080×2340 内，无遮挡）。

**真机 `DEFERRED`**：本轮没有在任何手机上点过。三步验法（交给用户）：
1. `adb install -r app-debug.apk`（用户自己装；不 uninstall）；
2. 打开 App，看顶部是否是「主控端 / 被控端」两张卡片、下面是否是「直连 / 信令服务器」；
3. 点「直连」应看到三样只读字段 + `本端暂不支持直连` + 能点的「改用信令服务器」；点「被控端」应看到
   `本端暂不支持被控端` 与「回到主控端」。

## 6. 没做到 / 边界

1. **Android 无信令直连未实现**（第二阶段，见 `docs/ui-ia.md` §6）。界面入口已预留，标成「本端暂不支持」。
2. **Windows / Linux 未动**：按 Captain 的执行顺序，等本版方向确认后再推；桌面端主控的「信令服务器」
   入口届时同样会标「本端暂不支持」，除非同时补 lookup 路径。
3. **`docs/lan-direct.md` 未改**：那份文档在 NYCD-160 的分支上（`feat/NYCD-160-lan-direct`），main 里还没有；
   本次把 UI 文案与直连语义先写进 `docs/ui-ia.md` §3/§6，160 合入后再把 §1 的输入框说明指向它。
4. **STATUS.md 未更新**：合并时再改（分支未合入，STATUS 的「唯一入口」口径按合并后实测填）。
5. 真机截图/点按 `DEFERRED`（§5 三步验法）。

## 7. 下一步建议

1. Captain 确认本版信息架构（文案、字段、状态词、能力表的表达方式）。
2. 第二阶段：Android 无信令直连（`SessionClient` 已能接任意 `host:port`；要补的是
   「不建 `SignalingClient` 的入口分支 + 直连 TOFU pin 存储/首次确认 + 连接计数断言」）。
3. 第三阶段：桌面端（Windows/Linux 共用一份 Flutter 组件）按同一张表实现；同时评估是否给桌面主控补
   lookup 路径（否则桌面端的「信令服务器」只能是「暂不支持」）。
