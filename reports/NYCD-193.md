# NYCD-193 Android 被控端 · 输入注入 + 信令注册

- 分支 `feat/nycd-193-android-host-input-signaling`（从 `main@12d605bc` 起）
- 收尾前并入 `main@0833cba5`（含 NYCD-191 会话宿主、NYCD-192 采集编码、NYCD-196 日志页重写），合并提交 `5ad2e75f`
- 代码提交：`5a91c0fd`（注入）、`53f6c10d`（注册）、`ae4e25cc`（DEVICE_OFFLINE）、`8ec208d4`（实现 InputSink）、`4d14e2cf`（TlsWire 抽公共传输）
- 报告提交在代码之后；`git log -1` 就是分支 head
- 只动 `apps/android/.../input/**`、`net/HostRegistration.kt` 与对应测试；未改 `net/host/**`、`MainActivity.kt`、`media/**`、`AndroidManifest.xml`

## 1. 一句话结论

被控端的两个最小能力都落地了：`AccessibilityInputSink` 实现 `net/host/InputSink`（点击/滑动/长按/文字/返回，
坐标按当前旋转换算、拖动按帧合并成一条手势、服务断开立刻拒绝），`HostRegistration` 按 schema_rev 19 注册到
信令服务器（TLS + 服务器 pin、缺 pin 不连、心跳失败自动重连重注册、pin 不匹配是终态）。
真机与真实信令服务器联调写 `DEFERRED`（按 CREW 口径不碰手机）。

## 2. 根因

这不是「某个函数写错」，是**被控端整条链上的两个缺口**，以及四个一写就会重犯的坑：

| # | 坑 | 后果 | 本批怎么挡住 |
|---|---|---|---|
| 1 | 坐标口径：协议是「视频帧归一 0..10000」，宿主 `HostInput` 已除以 10000 变成 0..1；注入层若再按 10000 或按像素解释 | 点击整体偏移 / 落在屏外，日志一切正常 | `ScreenGeometry` 只接受 0..1，测试用宿主那一侧的换算值；`AccessibilityInputSink` 注释写明「不要先乘屏幕宽高」 |
| 2 | 转屏：拿会话开始时的宽高缓存去算 | 90°/270° 横坐标落到屏幕外、180° 两轴镜像 | 每次注入读当前 `Display` 的旋转与尺寸，`orientedBounds` 四方向单测；「用错方向结果必然不同」单测 |
| 3 | 逐帧派发手势 | 拖动变成一串独立短滑，手机端卡顿 | `InjectionEngine` 从 DOWN 攒到 UP 只发一条 `GestureDescription`，同帧 move 只留最后一点 |
| 4 | 缓存「无障碍可用」 | 服务被系统关掉后仍显示在注入，屏幕上没反应 | 每次调用前读 `NycdeskAccessibilityService.connected`；`onUnbind`/`onDestroy` 立刻置空 |
| 5 | 注册只做一次、心跳失败就退出 | 服务端 30s Sweep 掉设备，主控端查不到，界面却正常 | `RegistrationCore` 心跳失败带 1s→2s→…→30s 退避重连并重新注册 |
| 6 | 把 pin 不匹配塞进退避循环 | 用户看到「正在重连」永远转，真正原因（证书不对）被洗掉 | `refusalOf()` 白名单分类：证书类与服务端明确拒绝是终态 `Refused` |

## 3. 交付内容

| 文件 | 位置 | 内容 |
|---|---|---|
| `input/ScreenGeometry.kt` | `:21` / `:49` / `:64` | 自然尺寸 + 旋转 → 当前方向宽高；0..1 → 像素（夹紧到 `width-1`） |
| `input/InjectionEngine.kt` | `:29` `:131` `:190` `:227` `:276` | 手势攒批/合并、滚轮短滑动、按键翻译、`releaseAll`、未就绪拒绝 |
| `input/AccessibilityInputSink.kt` | `:31` `:35` `:58` | 实现 `net.host.InputSink`；`dispatchGesture` + `ACTION_SET_TEXT` + `performGlobalAction` |
| `input/NycdeskAccessibilityService.kt` | `:27` `:49` `:77` | 只申请注入必需能力；断开置空 `connected`；`isEnabled()` 供 UI 区分「没勾选」与「被系统停了」 |
| `net/TlsWire.kt` | 全文 | TCP→TLS 1.3→按行读写；`SignalingClient` 与 `TlsRegistrationLink` 共用一份 |
| `net/HostRegistration.kt` | `:65` `:192` `:198` `:218` `:336` `:460` | 注册驱动、状态机、错误分类、`signaling.register` 线格式 |
| 测试 | `test/.../input/ScreenGeometryTest.kt`、`InjectionEngineTest.kt`、`net/HostRegistrationTest.kt`、`HostRegistrationTlsTest.kt`、`RegistrationFixtures.kt` | 39 条新用例 |

### 3.1 坐标口径（以 191 的 `HostInput` 为准）

`HostInput` 把 `x_norm/y_norm` 除以 10000 后传 0..1；`action` 是 `MOVE=0 / DOWN=1 / UP=2`；
`button` 是 `NONE=0 / LEFT=1 / RIGHT=2 / MIDDLE=3 / X1=4 / X2=5`；`onKey` 用 `KEY_DOWN=0 / KEY_UP=1 / KEY_TEXT=2`。
`InjectionEngine` 的常量逐值照抄（单测与实现都读这一份）。右键映射成 Android 的长按（上下文菜单），
其余键无法用无障碍表达，返回 false —— 不假装注入。

### 3.2 注册字段（schema_rev 19 原样）

`HostWire.registerBody` 产出：`device_id`、`pub_key`（base64 SPKI）、`pair_code`（规范化后）、
`candidates[]`、`capabilities[]`、`profile`、`session_pin`。键集合在真 TLS 用例里逐字断言。
没有 `displays`（191 的采集侧才有屏表；本批不新增，留空即「单屏」语义）。

## 4. 验证

### 4.1 Android JVM 单测

```
$ cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks --console=plain
BUILD SUCCESSFUL in 2m 29s

（合并 191 后的最终树：1255 tests / 0 failures / 0 errors / 3 skipped）
```

- 本批自身的增量（并入 191 之前、从基线 1162 起）：**1201 / 0 / 0 / 3**，即 **+39 条**
- 基线（任务书）：1162 / 0 / 3
- 合并 `main@cc761abc`（含 191）后：**1255 / 0 / 3**；再并 `main@0833cba5`（含 192）后：**1324 / 0 / 3**
- **连跑两次**（`--rerun-tasks`，两次都是 0 失败）：RUN1 **1324 / 0 / 0 / 3**，RUN2 **1324 / 0 / 0 / 3**
- 数字来源：`app/build/test-results/testDebugUnitTest/*.xml` 逐文件汇总

新增用例覆盖：四个旋转 + 不同分辨率 + 错方向必须不同（`ScreenGeometryTest` 6 条）；
拖动只发一条手势、点数远少于 move 数、长路径抽稀保留首尾、长按时长、`releaseAll` 清场后不再注入、
无障碍未开零注入、文字只落一次、Ent/Esc/退格/不支持键、滚轮方向与非法双轴（`InjectionEngineTest` 14 条）；
缺 pin/坏配对码/身份不可用同步拒绝、成功状态字段、1s→2s 退避后成功、心跳失败重注册、
`DEVICE_OFFLINE` 重注册、pin 不匹配终态、`PAIR_CODE_TAKEN` 终态、`RATE_LIMITED` 重试、stop 后不再推进
（`HostRegistrationTest` 11 条）；真 TLS pin 不匹配拒绝且零 register、真 TLS 注册字段与断线重注册
（`HostRegistrationTlsTest` 2 条）。

### 4.2 APK

```
$ sha256sum apps/android/app/build/outputs/apk/debug/app-debug.apk | cut -c1-16
bab1614c13f629fc
```

可装副本（worktree 删除后仍保留）：`~/.capy/work/nycd193/nycdesk-android-nycd193.apk`，同一个 sha。

### 4.3 门禁

```
$ python tools/ci/runall.py
PASS dup ratio=0.014707 files=1055 tokens=21876/1487485 cap=22312 headroom=436 blocks=10 (pass)
PASS boundary files=194 violations=0
PASS common_sync common=80 win=81 excluded=4 missing=0 stale=0
PASS contract checks=29 files=11 schema_rev=25
PASS scancode 102 条共用期望
PASS secret files=1151 leaks=0
PASS trustpin files=632 violations=0
PASS authgate files=1271 declarations=40 unlisted=0
PASS metrics reuse=0.7095 dup=0.014707 platform_loc=36651
PASS rules_guard files=2 keys=50 changed=0 added=0 removed=0

$ python tools/ci/runall.py --selftest
SELFTEST 44/44 DETECTED -> OK

$ python protocol/codegen/gen.py --check
codegen check: 12 file(s) up to date (schema_rev=25, messages=55, errors=34)
```

**10/10 全绿；dup 回到绿色：headroom 436（≥ 200），input_digest `faf75d939ffb`，未抬 cap、未改基线。**

本轮按 Captain 的硬线做了两处抽公共段（提交 `4d14e2cf`）：

1. `net/TlsWire.kt`：把 `HostRegistration.kt` 与 `SignalingClient.kt` 各自建 socket / 设 TLS 1.3 /
   包 BufferedReader 的那 73 token 重复收成一份，两边复用它（行为逐字不变）。
2. `RegistrationFixtures.StateLog`：两个注册 Harness 里各写一份的
   `Collections.synchronizedList` + 等待工具收成一份（与 191 `HostTestSupport.waitUntil` 同口径）。

合并 191 后的 105 → 抽完 436；**本批主代码与夹具的重复块为 0**。`dupcheck` 里仍然会看到
`HostRegistrationTest.kt:1` / `InjectionEngineTest.kt:3` 这些位置，那是**所有 123 个 Android 测试文件
共有的 `package` + `org.junit` import 前缀**（40 token 窗口），不是夹具复制；没有用通配 import 去
"消掉"它（那只是把指标做绿，不是少写重复）。
`dup_baseline.json` 保持原样，所以 ratchet 显示 stale —— 门禁按设计不报警，刷新基线是合并者的动作。

## 5. 191 需要在 `AndroidManifest.xml` / 资源里加什么

清单里**没有新权限**（`BIND_ACCESSIBILITY_SERVICE` 是系统持有、由服务声明）。加三处：

```xml
<!-- 无障碍服务：只申请注入必需的两项能力。stopWithTask 不需要：它由系统绑定，随服务开关。 -->
<service
    android:name=".input.NycdeskAccessibilityService"
    android:exported="true"
    android:label="@string/accessibility_service_label"
    android:permission="android.permission.BIND_ACCESSIBILITY_SERVICE">
    <intent-filter>
        <action android:name="android.accessibilityservice.AccessibilityService" />
    </intent-filter>
    <meta-data
        android:name="android.accessibilityservice"
        android:resource="@xml/accessibility_service_config" />
</service>
```

新建 `res/xml/accessibility_service_config.xml`：

```xml
<?xml version="1.0" encoding="utf-8"?>
<accessibility-service xmlns:android="http://schemas.android.com/apk/res/android"
    android:accessibilityEventTypes="typeWindowStateChanged"
    android:accessibilityFeedbackType="feedbackGeneric"
    android:notificationTimeout="100"
    android:canPerformGestures="true"
    android:canRetrieveWindowContent="true"
    android:description="@string/accessibility_service_description" />
```

`res/values/strings.xml` 加两条：

- `accessibility_service_label` = `NYCDesk 输入`
- `accessibility_service_description` = `允许主控端点击、滑动与输入文字。只在「允许被控」期间可用；在系统设置里关闭后立即失效。`

说明：`canRetrieveWindowContent` 是 `ACTION_SET_TEXT` 的前置（要拿到焦点输入框节点）。不加它就只能点、不能打字。
`accessibilityFlags` 不写（= 0），代码里 `onServiceConnected` 也只设事件类型/反馈类型/超时，不申请任何额外能力。

## 6. 191 的接线（一行 + 完整片段）

一行：

```kotlin
hostEngine.inputSink = AccessibilityInputSink()
```

完整片段（被控页「允许被控」成功、端口与证书指纹已知之后）：

```kotlin
// 1) 注入后端（191 的 HostEngine 默认是 UnavailableInputSink）
hostEngine.inputSink = AccessibilityInputSink()

// 2) 注册（状态回调在后台线程，HostUiController/页面自己 post 到主线程）
private val hostRegistration = HostRegistration().attach { state ->
    runOnUiThread { renderHostRegistration(state) }   // 191 自己的渲染
}

// 3) HostUiController 进入 WAITING 后（snapshot().listeningPort/fingerprintHex 已有值）
hostRegistration.start(
    HostRegistration.Request(
        server = serverBook.selectedServer()!!,              // 必须有 pin；缺 pin 会被同步拒绝
        pairCode = code,
        listenPort = hostEngine.snapshot().listeningPort!!,
        sessionPin = hostEngine.snapshot().fingerprintHex,   // = HostIdentity.fingerprintHex
        capabilities = if (allowCamera) listOf("input", "video", "camera") else listOf("input", "video"),
    ),
)

// 4) 用户点「断开被控」/ onDestroy
hostRegistration.stop()
```

渲染状态的口径（`HostRegistration.State`）：

- `Online`：显示「已在 <服务器> 注册」+ 配对码 + `addresses`；`addresses` 为空时显示 `note`（没有可公布地址）。
- `Reconnecting`：显示「重连中（第 N 次，<retryInMs>ms 后重试）：<reason>」——原因必须原样显示。
- `Refused`：显示 `reason` 与 `code`，**不给「重试」按钮**（重试也不会变）。
- `Connecting` / `Idle` / `Stopped`：沿用被控页现有状态词。

`HostUiController` 若只想要一个字段，就把 `State.Online` 折算成「信令在线」，其余折算成「信令离线 + 原因」。

## 7. 真机三步验法（DEFERRED，用户自己点）

前置：手机上装本批 APK（`apps/android/app/build/outputs/apk/debug/app-debug.apk`，sha256 前 16 `3175245e424c3579`）。

1. **注入**：设置 → 无障碍 → 打开「NYCDesk 输入」；回 App 点「允许被控」，把端口/配对码/指纹给主控端。
   主控端连接后：点图标、拖列表、长按出菜单、在输入框里打英文与中文、按返回。点哪儿落哪儿（转屏后再点一次四个角）。
2. **服务断开必须立刻失效**：在主控端连着的状态下，去系统设置把「NYCDesk 输入」关掉。主控端画面还在，
   但点击/输入不再生效；被控页/日志显示「无障碍服务未开启，去设置里打开 NYCDesk 输入」。重新打开后点击恢复。
   这一步验的是「不假装还能注入」：任何“注入计数照涨、屏幕没反应”的表现都算失败。
3. **注册与重连**：在「设置 → 信令服务器」选一台有 pin 的服务器，点「允许被控」。
   被控页应显示「已注册 + 配对码 + 候选地址」；主控端只输配对码能查到手机。
   然后把手机 Wi-Fi 关 10 秒再打开（或重启信令服务端）：页面应出现「重连中（原因）」并在恢复后回到「已注册」。
   再把服务器列表里这台 pin 改错一位：应立即显示 `TLS_PIN_MISMATCH` 且**不**自动重试。

## 8. 三问

三问：必须=是（被控端要能操作手机、要被主控端按配对码找到）；客户需要=是（用户明确要做 Android 被控端）；
缺了达不到要求=是（缺注入只能看不能操作；缺注册只能同网段直连，无法经服务器按码连接）。

## 9. 没做到 / 未验证

1. **真机一律 DEFERRED**：没有安装、没有点按、没有读 logcat（按 CREW 2026-12-04 口径不碰手机）。
   注入的“真的点到目标控件”没有设备证据；只有 JVM 决策层与 API 翻译代码。
2. **没有连过真实信令服务器**：注册路径只在 `TlsTestServer` 上跑过（真 TLS + 假 NDJSON 服务端），
   验证的是 pin、线格式与重连；服务端 `registry` 的 `pair_code` 冲突/Sweep 只在单测里用假连接模拟。
3. **拖动只在抬手时落地**：`dispatchGesture` 没有增量路径，按住期间的中间位移不会实时到设备。
   这是 AccessibilityService 的固有限制，已写进 `InjectionEngine` 注释与能力说明；要实时拖动只能走 Shizuku/root。
4. **方向键/功能键/组合键不支持**：无障碍没有按键通道，`onKey` 对它们返回 false。
   文字、Enter、Backspace、Tab、Back 可用。
5. **多屏**：`HostInput` 的 `display_id` 在 `InputSink` 签名里没有承载字段，本批按单屏处理；
   多屏要等接口扩字段（属于 191/规格的改动，不在本批）。
6. **dup 余量 436**：见 §4.3；本批主代码/夹具重复块 0，剩余是测试文件共有的 import 前缀。

## 10. 分支 + head + 数字

- 分支：`feat/nycd-193-android-host-input-signaling`
- head：报告提交在代码之后，`git log -1` 即分支 head（代码 head 为 `4d14e2cf`）
- Android 单测：连跑两次 **1324 / 0 / 3**（RUN1 = RUN2；本批自身增量 **+39**，基线 1162/0/3）
- 门禁：**10/10**，selftest **44/44**，`gen.py --check` 12 个文件最新
- dup：tokens 21876 / cap 22312 / **headroom 436**（digest `faf75d939ffb`）
- APK sha256 前 16：**bab1614c13f629fc**
