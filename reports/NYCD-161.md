---
status: active
as_of: 2026-12-07
scope: NYCD-161 三端界面统一：信息架构 + Android + Windows/Linux（桌面端 Flutter 共用一份）
---

# NYCD-161 三端界面统一：角色 × 连接方式

## 结论

Android 与桌面端（Windows / Linux 同一份 Flutter 代码）都已按**「本机角色（主控端 / 被控端）×
连接方式（直连 / 信令服务器）」**重排：角色与方式各有一组入口，切换方式时整组字段换掉，
状态区只有四个词（未连接 / 连接中 / 已连接 / 失败），主界面只有一个主操作，
pin / 端点 / 诊断收进「详情」；任何一端的详情都能读出**这次走的是直连还是信令、哪台服务器、pin 从哪来**。

同时必须说清一条**推翻了任务前提**的事实：

- `码@主机:端口` 里的 `主机:端口` 一直是**信令服务器**，不是被控端（`ConnectCode.kt:102-140`）；
  Android 今天没有任何「不经信令直接拨被控端」的路径。
- 桌面端反过来：主控只有直连，没有 lookup 路径。
- 被控端只有桌面端有，而且**直连与信令同时成立**（宿主既监听本机端口，也按启动配置注册信令）。

所以三端今天各实现了主控的一半、被控端只有桌面端。界面按事实写「本端暂不支持」并给一条能点的出路，
不画假入口。**Android 无信令直连**按 Captain 2026-12-07 的决定另开线程做，设计口径见
`docs/ui-ia.md` §6；桌面主控的信令 lookup 仍未实现。

## 1. 能力表（今天的事实，不是路线图）

| 角色 / 方式 | Android | Windows / Linux |
|---|---|---|
| 主控端 / 直连 | **缺**（无跳过信令的分支） | 可用（`pairing_page` → `connectTls(host, port, code, pin)`） |
| 主控端 / 信令服务器 | 可用（`lookup` + `SessionPath`） | **缺**（`grep lookup apps/desktop_ui/lib` 只命中 FFI 符号） |
| 被控端 / 直连 | **缺**（整端未实现） | 可用（`controlled_page` + `--serve`） |
| 被控端 / 信令服务器 | **缺** | 可用（启动时挂信令即注册，`controlled_host.dart` 的 `--signal` 参数） |

证据：`apps/android/.../net/ConnectCode.kt:102-140`、`MainActivity.kt:4234`/`:4460-4502`、
`apps/desktop_ui/lib/src/shell/status_bar.dart:128-155`、`docs/ui-ia.md` §4。

## 2. 改了什么

| 文件 | 位置 | 内容 |
|---|---|---|
| `apps/android/.../view/ConnectScreen.kt`（新） | `:51` `Capability`、`:107` `plan()`、`:135` `fieldsFor()`、`:153` `statusLine()` | 角色 × 方式 → 字段、主操作、能力说明、出路、是否给详情。纯 Kotlin |
| `apps/android/.../MainActivity.kt` | `:1114` 角色卡片、`:1181` 连接卡、`:1372` 详情首行、`:3320` 被控端页、`:4234` 守卫、`:6867/6878/6893/6946` 切角色/方式/渲染/状态 | 按模型摆控件；详情首行写「连接方式：… · 当前服务器：…」 |
| `apps/desktop_ui/lib/src/connect/link_mode.dart`（新） | `:1` 起 | 与 Kotlin 一一对应的 `planFor(role, mode, capability)`、四态状态词、两张能力表 |
| `apps/desktop_ui/lib/src/pairing/pairing_page.dart` | `:125` `_mode`、`:647` 连接卡、`:834` 方式按钮、`:843` 切方式、`:943` 详情卡 | 主控页：方式分段、按模式换字段、能力说明 + 出路、详情三行（连接方式/信令服务器/身份来源），详情可收起 |
| `apps/desktop_ui/lib/src/controlled/controlled_page.dart` | `:187` `_buildRoleCard`、`:225` 信令状态词 | 被控页：写两行事实（直连端口 / 信令注册状态），不用假开关 |
| `apps/desktop_ui/lib/src/shell/app_shell.dart` | `:259` | 导航项「控制端」→「主控端」（与 Android、文档同一套词） |
| `apps/desktop_ui/lib/src/shell/status_bar.dart` | `:128-155` | 状态词统一为四词；「会话结束」显示「未连接 + 一句怎么结束的」 |
| `docs/ui-ia.md` | 全书 | 骨架、文案、字段、能力表、直连语义与第二阶段验收、「详情」硬要求 |
| `docs/lan-direct.md` | §1 末 | 入口说明指向 `docs/ui-ia.md`：「信令服务器」才是本文那条链路，「直连」是另一条路 |
| `DOC/STATUS.md` | §1 新增界面行、§2 新增 2026-12-07 两行 | 数字与证据 |

**保持不动**：`CandidateRouting` / `SessionPath` / `SignalingClient` / `SessionClient` / 协议与生成物 /
`dup_baseline.json` / `rules.lock.json` / `reports/stage-b-metrics.md`（按 Captain 指示取 main 的版本）。
Android 的 `attemptConnect` 与桌面的 `_onSubmit` 各加了一条「本方式本端不支持」的守卫，
防止 `auto_connect` / 自动连接之类的入口绕过界面去走一条不存在的分支。

## 3. 红 → 绿

**Android（测试先写）**：

```
e: ConnectScreenTest.kt:3:29 Unresolved reference: ConnectScreen
（compileDebugUnitTestKotlin FAILED → 实现后 6/6 绿）
```

**Android 变异验证**（改坏一处 → 跑 `ConnectScreenTest`）：

| 变异 | 被点红 |
|---|---|
| 直连字段列表多塞 `SERVER` | 3 条（两张能力表 + 字段不相交） |
| `primaryEnabled` 恒为 true | 2 条（两张能力表） |
| 去掉角色级缺口判断 | 1 条（`unsupportedRole_blamesTheRoleNotTheMode`） |
| `statusLine` 丢掉细节 | 1 条（`statusWords_areTheSharedSet`） |

**桌面端变异验证**（改坏一处 → `flutter test -j 1`）：

| 变异 | 被点红 |
|---|---|
| `fieldsFor` 的直连多塞 `server` | 3 条（桌面表 / Android 表 / 字段不相交） |
| 去掉角色级缺口判断 | 1 条（角色级缺口不能被说成方式缺口） |
| `switchMode` 变成空操作 | 2 条（切到信令 / 出路切回） |

## 4. 数字（本分支实测）

| 项 | 基线 | 本分支 |
|---|---|---|
| Android `:app:testDebugUnitTest --rerun-tasks` | 982 / 0 / 3（`main@e65368fa`；本线程第一版基线是 973） | **988 / 0 / 3** |
| Flutter `flutter test -j 1` | 630 / 2 | **646 / 2**（`All tests passed!`） |
| `flutter analyze` | No issues | **No issues** |
| `python tools/ci/runall.py` | 10/10 | **10/10** |
| dup | tokens 18695，headroom 555（`f0ca1369`） | **tokens 19242 / total 1323745，ratio 0.014536，cap 19856，headroom 614，blocks 10，files 911，digest `b632da224422…`** |
| `runall.py --selftest` | 44/44 | **44/44** |
| `python protocol/codegen/gen.py --check` | — | 12 个生成文件 up to date（schema_rev=25、messages=55、errors=34） |

上面的数字是在 `main@e65368fa` 上 rebase 后实测的（分支 head `361d793c` 之后的报告提交）。dup 在 main 的基线（digest `b44552b9a51c…`）上显示 `ratchet[stale]`：本轮代码变了，digest 必然不同；
按 Captain 2026-12-07 的指示**不动** `dup_baseline.json` / `rules.lock.json` / `stage-b-metrics.md`，
所以这里只报实测值，不刷基线。headroom 614 > 200（黄色阈值），下一批仍有余量。
`reports/stage-b-metrics.md` 也被门禁在每次运行时重写（它量的是工作区），按 Captain 指示**不改**，
收尾已还原成 main 的版本；下一次合并刷新时自然会带上本分支的行数。

## 5. 截图 / 渲染

`~/.capy/drive/captain-captain/renders/NYCD-161/`：

| 文件 | 方式 |
|---|---|
| `主控端-信令服务器.png` | Android 15 模拟器（API 34，headless，`-port 5560`）真机渲染，`adb install -r` 本分支 APK |
| `主控端-直连-本端暂不支持.png` | 同上：只读字段 + 原因 + 禁用的主操作 + 「改用信令服务器」 |
| `被控端-本端暂不支持.png` | 同上 |
| `主控端-信令-详情展开.png` | 同上；详情首行「连接方式：信令服务器 · 当前服务器：…」 |
| `桌面端-主控端-真实窗口.png` | **真实 Windows 窗口**（`flutter build windows` + 隔离的 APPDATA 启动，PrintWindow 截取） |
| `桌面端-主控端-直连.png` | 同一份控件树在 1280×860 下渲染（字体 SimHei；CREW 禁止向真实桌面注入输入，所以切换态用渲染） |
| `桌面端-主控端-信令-本端暂不支持.png` | 同上 |
| `桌面端-被控端.png` | 同上（允许被控 + 端口/配对码） |

核验方式：Android 用 `uiautomator dump` 逐节点核对文案与边界（全部在 1080×2340 内）；
桌面端用 OCR（Windows OCR，zh-Hans）读出截图里的中文与关键行（`本端暂不支持信令服务器…本次改用直连`、
`连接方式 / 信令服务器 / 身份来源`），并把真实窗口与渲染逐像素比对（灰度平均差 8.6/255，差异来自字体与抗锯齿）。

**真机 `DEFERRED`**：本轮没有在任何手机上点过。三步验法（交给用户）：
1. `adb install -r app-debug.apk`（用户自己装，不 uninstall）；
2. 打开 App：顶部「主控端 / 被控端」、下面「直连 / 信令服务器」；点「直连」应看到三样只读字段 +
   `本端暂不支持直连` + 能点的「改用信令服务器」；点「被控端」应看到 `本端暂不支持被控端` + 「回到主控端」；
3. 详情展开：第一行应是「连接方式：信令服务器 · 当前服务器：<地址>」，下一行是「端点来源…本次身份…」。

## 6. 没做到 / 边界

1. **Android 无信令直连**：不在本线程（Captain 已开新线程）。界面入口保留，标「本端暂不支持」。
2. **桌面主控的信令 lookup** 未实现：桌面「信令服务器」入口标「本端暂不支持」并给「改用直连」。
3. **桌面端没有真实可交付构建**：本批只改 UI，`flutter build windows` 为出图用占位 host exe 通过一次；
   可交付包走 `delivery` 技能。Linux 未单独截图（同一份 Dart 代码，Windows 渲染即代表两端）。
4. **详情是否收起**：桌面默认展开（宽度够，可一键收起），手机默认收起；差异写进 `docs/ui-ia.md` §5。
5. 合并时的 `DOC/STATUS.md` 与 `docs/` 冲突按 Captain 口径：谁先落谁写，另一侧 rebase 保留两边内容。

## 7. 下一步建议

1. 合并本分支（Captain 决定时机）；合并前若别的线程先改了 STATUS / docs，rebase 时两侧内容都保留。
2. Android 直连线程落地后，把界面能力表的 `controllerDirect` 打开（`ConnectScreen.kt` 与 `link_mode.dart`
   各改一处，表驱动测试会立刻指出还有哪些断言要跟着改）。
3. 桌面主控的信令 lookup 属于新功能，需另立任务（协议侧没有主控端 lookup 的桌面实现）。
