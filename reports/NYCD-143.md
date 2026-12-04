# NYCD-143：pin 按地址选取 —— 配置里别的端点的身份不许用来校验当前地址

分支 `fix/nycd-143-pin-by-address`，**代码 head `099828d9`**，base `91f6c87e`（local main）。
本文件同时放在仓库 `reports/NYCD-143.md` 与 `~/.capy/drive/captain-captain/reports/NYCD-143.md`。
工作树：`C:/Users/DHL/.capy/worktrees/jam_01M90F4M3M5XJAB6ERGRMC7BPP/repo`；主工作区未动。

## Outcome

**一句话**：现场失败不是"服务端换了证书"，而是**身份（pin）脱离了地址在流传** ——
`files/endpoint.json` 里为 `192.168.110.228:39000` 列的那条 pin（`c4086715…`）被继承、预填、
最后当成"用户为当前地址填的身份"，拿去校验 `signal.aisvr.asia:8443`（实际签发 CA `b4dda2d5…`，
手机 TOFU 里本来就有）。修完之后：**身份只按地址取**；配置里别的端点的 pin 不参与当前地址的校验；
陈旧 `endpoint.json` 在覆盖安装后照样存在也没关系，**不需要用户清输入框、也不需要清应用数据**；
换证书仍然必须报（有真 TLS 用例钉住）。

### 1. 根因：取值链与地址维度丢失的那一步

行号均为 base `91f6c87e`（`git show 91f6c87e:<path>` 可复现）。

| # | 环节 | 位置 | 地址维度 |
|---|---|---|---|
| 1 | 解析端点配置（`filesDir/endpoint.json` 或内置默认） | `EndpointConfig.kt:292-344` | 文档里有 `endpoints[]`，每条自带 host/port |
| 2 | 配置层取**第一条**当建议地址与"配置层身份" | `EndpointConfig.kt:304`、`322` | 只用 `endpoints.first()` |
| 3 | **用户层改地址时无条件继承配置层 pins / session_pins** | `EndpointConfig.kt:338-344` | **丢掉**：继承与地址无关 |
| 4 | 验签后取 manifest 的"第一条"身份 | `ManifestTrust.kt:123`（`Verified.endpoint = document.endpoints.first()`）、`141-142`（`Resolved.pins`） | **丢掉**：同一份文档的多端点只认第一条 |
| 5 | 把该身份**预填**进信令 pin 框 | `MainActivity.kt:689-691` | **丢掉**：框里看不出它属于谁 |
| 6 | 判定"是不是手填"只看文本是否等于预填值 | `MainActivity.kt:3914-3918` | 预填值没有归属地址；intent `--es pin` 直接写框、连预填标记都没有（`MainActivity.kt:873`） |
| 7 | 承接：`buildTrust` 把 `trust.verified.endpoint.addr` 与 `trust.pins` 分开交给 `decide` | `MainActivity.kt:3929-3934` | 两者可以来自不同端点 |
| 8 | P0 之前的版本：`resolvePins()` **直接读框里的文本**，等于把预填值当手填 | `46821621:MainActivity.kt:3525-3534` | **丢掉**：整条判定里没有地址 |

**为什么以前的修法没碰到它**：P0（`3fcccf21`，2026-12-03 17:26）加了 `ServerIdentity` 的地址闸
（`trustedAddr == targetAddr`）和"预填不算手填"，挡住的是 **manifest 那一支**的跨地址套用；
但 (3) 配置层→用户层的 pins 继承、(4) `first()`、(5) 预填、(6) 框里的值没有归属地址 —— 四条旁路都还在。
所以同一句话还能从别的入口出来（用户 20:14 在另一台手机上又报了一次，这正是旁路存在的证据）。

**现场数据自洽**：`c4086715…` 同时是 debug 源集里开发身份的 CA pin
（`apps/android/app/src/debug/java/com/nycdesk/app/net/DevTrust.kt:21-23`，`signal.aisvr.asia:3000`），
说明那条 `endpoint.json` 是开发/局域网时期下发的，之后地址被改到生产域名而身份没跟着改；
服务端日志「TLS 会话已建立、之后没有 `lookup`」与「客户端在发请求前被自己的 pin 拒绝」完全吻合。

### 2. 改了什么

| 位置 | 改动 |
|---|---|
| `net/ServerIdentity.kt:70` | 判定里**唯一一处**地址过滤：`trusted.firstOrNull { it.addr == targetAddr && it.pins.isNotEmpty() }` |
| `net/ServerIdentity.kt:20-45` | 新类型 `Identity(addr, pins, 来源)`；`Decision.source` 区分 手填 / manifest / 本机记录（TOFU）/ 首次信任 |
| `net/ServerIdentity.kt:84-90` | `typedValue(text, boundAddr, targetAddr)`：框里的值**带归属地址**，归属别的地址就**不算手填** |
| `net/ServerIdentity.kt:98-112` | `describe(addr, decision)`：一行日志「地址 + 来源 + 指纹前 8 位」 |
| `net/ManifestTrust.kt:131`、`154`、`166` | `Verified.endpointFor(addr)`、`Resolved.pinsFor/sessionPinsFor/identities()`；删掉 `verified.endpoint` 与 `Resolved.pins`（"第一条"不再是答案） |
| `net/EndpointConfig.kt:357-395` | 配置层的 pins / session_pins **只在它描述的就是这个地址时**继承；否则一个都不给，并带出 `identityElsewhere`（那条身份属于谁） |
| `net/EndpointConfig.kt:63-71`、`109-130` | `Source.NONE`（这一层没有身份）；删掉 `pinFromDifferentSource`；新增 `identityElsewhereNote` 文案 |
| `net/TrustResolver.kt:44-60` | `trust.resolved` 打的是 **manifest 描述的地址**，不再只报"pin=N 条" |
| `MainActivity.kt:687-710` | **不再**把配置层的 pins 预填进信令 pin 框（配置层不是这一跳的信任源）；身份属于别的地址时打一行 `endpoint.identity.elsewhere` |
| `MainActivity.kt:3936-3960` | 预填只来自 manifest 里**当前地址**那一条，并记下 `autoSignalingPinAddr` |
| `MainActivity.kt:3967-3978` | `typedSignalingPin(addr)` 走 `ServerIdentity.typedValue`；被忽略时打 `identity.typed.ignored addr= owner=` |
| `MainActivity.kt:3985-4000` | `buildTrust` 传 `trust.identities()`；日志 `identity addr=… source=… fingerprint=…` |
| `MainActivity.kt:869-890` | `mismatchHint` 重写：说清"这条 pin 来自哪、属于哪个地址"，不再出现「地址与身份来自不同来源」 |
| `MainActivity.kt:852-862` | 「高级」信息行改成「端点来源：… · **本次身份**：… · 地址」，身份按刚做完的判定显示 |
| `MainActivity.kt:893-910`、`916-922` | intent `--es pin` 带进来的值同样**记归属地址** |
| `docs/endpoint-config.md` §1、§2.3、§4.2、§4.3、§4.5 | 旧口径（"用户只改 host、pin 继承配置层"、"只使用 `endpoints[0]`"）正是这个 bug 的说明书，已按新口径改写；桌面 `merged` 仍是另一半，如实标注 |

### 3. 红证据（三条，各自一次，都是「删掉那一步就红」）

命令（每条都是）：`cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks --tests "…"`。

**红 A：删掉 `ServerIdentity.decide` 里的地址过滤**（`it.addr == targetAddr` 删掉）

```
PinByAddressTest > changedAddress_usesTheIdentityOfThatAddress_notTheConfiguredOnesPin FAILED
    java.lang.AssertionError: 必须落 TOFU：Pinned(签名 manifest，1 条，c4086715)
PinByAddressTest > staleConfigAfterAnUpgrade_isHarmlessForTheAddressTheUserKept FAILED
    java.lang.AssertionError: 必须按该地址自己的记录走 TOFU expected:<b4dda2d5…> but was:<null>
PinByAddressTest > firstInstall_withOnlyTheBundledManifest_pinsNothingForAnotherAddress FAILED
    java.lang.AssertionError: 必须落首次信任：Pinned(签名 manifest，1 条，b4dda2d5)
ServerIdentityTest > manifestPinsDoNotApplyToOtherServers FAILED
ServerIdentityTest > addressIncludesThePort FAILED
ServerIdentityTest > theMatchingEntryWinsEvenIfItIsNotTheFirstOne FAILED
    expected:<[cccc…]> but was:<[dddd…]>
20 tests completed, 6 failed
```

第一条就是现场原样：**用成了 `c4086715`**。

**红 B：把 `EndpointConfig.resolve` 的按地址查找换回 `document.endpoints.firstOrNull()`**

```
EndpointConfigTest > resolve_prefersFileThenUserAndInheritsPinsOnlyForTheSameAddress FAILED
    java.lang.AssertionError: 改了地址之后配置层的身份不许跟过来：[aaaaaaaa…]
EndpointConfigTest > resolve_sessionPinsInheritWithinSameFieldAndOnlyForTheSameAddress FAILED
    java.lang.AssertionError: 换了地址之后会话 pin 不许跟过来：[aaaaaaaa…]
PinByAddressTest > changedAddress_… FAILED  ｜ 改了地址之后配置层的身份不许跟过来（否则它就成了「预填给这台的身份」）
PinByAddressTest > staleConfigAfterAnUpgrade_… FAILED  ｜ 陈旧配置的 pin 不许落在用户保留的地址上
19 tests completed, 4 failed
```

**红 C：`typedValue` 忽略归属地址**（`if (boundAddr == null || boundAddr == targetAddr)` 删掉）

```
ServerIdentityTest > typedValueBoundToAnotherAddressIsIgnored FAILED
15 tests completed, 1 failed
```

三次实验后均**逐字还原**（`git diff` 只剩本轮改动），再跑绿。

### 4. 绿证据（最终树）

- **Android 单测**：`cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks`
  → **769 用例 / 0 失败 / 2 跳过**（分支树实测；基线 756 + 新增 13）。两条跳过是既有的
  `SessionChannelTest.realHost_*`（按设计跳过，基线也是这 2 条）。
  新增/加严：`PinByAddressTest` 5 条（现场、首装、覆盖安装启动态、同地址仍生效、换证书仍要报）、
  `ServerIdentityTest` 7→15 条、`EndpointConfigTest` 两条继承用例改成按地址断言。
- **门禁**：`python tools/ci/runall.py` → **10/10 PASS**；`--selftest` → **44/44**。
  dup：`16177 / 1087509 = 1.4875%`，cap `16313`，**headroom 136（黄色，<200）**，
  `input_digest = 9b18bb4c666a`（与基线 `44854b5b36c6` 不同 → 门禁按 stale 处理，不报警）。
  顶 10 的重复块里没有本轮的新文件（前三是 `FileSenderTest`↔`FileTransferControllerTest`、
  `socket_linux.cpp`↔`socket_win.cpp` 那几对既有块）。
- **APK**：`C:/Users/DHL/.capy/work/nycd-143/nycdesk-android-nycd143.apk`
  （`./gradlew :app:assembleDebug --rerun-tasks`，debug 签名 —— 本仓库 `app/build.gradle.kts` 没有
  release signingConfig，release 包是未签名的、装不上）；
  `sha256 = 804d26b809468f30f1c11144da3754f9011d27e4a8c72299efeeff668821cc2a`（前 16 位 `804d26b809468f30`），
  构建于代码 head `099828d9`。**未安装到任何手机。**
- **真机验证：DEFERRED**（用户明示「编译好 apk 我自己安装」，且 `.7` 已撤下）。三步验法：
  1. **保留应用数据**装新包（覆盖安装，别卸载、别清数据）：`adb install -r "C:/Users/DHL/.capy/work/nycd-143/nycdesk-android-nycd143.apk"`。
     装完先确认旧数据还在（应能看到那台局域网机器的配置）：
     `adb shell run-as com.nycdesk.app cat files/endpoint.json`。
  2. 打开 App →「高级」把地址填成 `signal.aisvr.asia:8443`（端口 `8443`）→ 连（需要配对码）。
     期望：**不再出现「地址与身份来自不同来源」**；`adb logcat -s NycDeskMain` 里有
     `identity addr=signal.aisvr.asia:8443 source=本机记录（TOFU） fingerprint=b4dda2d5`。
     这一步才是"通到哪一跳"的证据：信令握手过、服务端日志里应能看到 `lookup` 请求。
  3. **反向**：把 pin 框手填成 `0000…`（64 个 0）再连同一地址。期望：报 `TLS_PIN_MISMATCH`，
     文案里点名「这次用的是你手填的 pin」，且服务器给的值是 `b4dda2d5…` —— 证明校验没有被这次改动吞掉。

### 5. 发现但没动（同一病的另外半边，越界）

- **桌面端**：`apps/desktop_ui/lib/src/trust/desktop_trust.dart:53-59` 的 `merged` 用 **manifest 的 pins 无条件覆盖
  任意地址**（`endpoint.spec.copyWith(pins: resolved.pins, …)`），连地址比较都没有。
- **Go 工具链**：`server/signaling/internal/endpointconfig/config.go:396-404`，`--addr` 改地址后
  `base.Endpoint.Host/Port` 被替换，而 `Pins` / `SessionPinSource` 留在原地。
- **Android 会话 pin 框**：`MainActivity.kt:3761` 仍把 `sessionPinInput` 的原始文本当 `typed` 传下去，
  跨地址靠 `KEY_SESSION_PIN_ADDR` 对账 —— 与本轮同一类问题，但属于会话通道口径，未在本任务内改。

## PR

无。用户 2026-11-26 明示暂不同步 GitHub：本地分支 `fix/nycd-143-pin-by-address` + head `099828d9`，
由 Captain 决定何时合进本地 main。

## Needs

1. **合并决定**（Captain）。合并时请一并刷新 dup 基线（`python tools/ci/dupcheck.py --update-baseline`
   + 重签 `rules.lock.json`）—— 本轮按红线**没有**动 `dup_baseline.json` / `rules.lock.json`，
   所以门禁现在报 `ratchet=stale`、headroom 136 是相对旧基线算的。
2. **真机三步**由用户执行（见 §4 的 DEFERRED）。
3. 桌面 `desktop_trust.dart` 与 Go `--addr` 的同一病要不要开卡，请 Captain 定。

## Cost

`$0.00`（本线程模型走无计费路由），33.7M tokens（cache_read 33.4M），177 turns。

## Lesson

1. **「来源标签不同」不等于「身份不同源」。** 旧 `pinFromDifferentSource` 是 `source != pinSource`，
   在**一条 pin 都没参与**连接时也为真，于是 `mismatchHint` 对着 TOFU 连接说「换服务器必须同时换 pin」——
   用户读完只学会一件事：去清一个他从没填过的框。判定要落在"实际参与校验的那条 pin 属于谁"。
2. **pin 是地址的属性。** 任何让"身份"脱离地址单独传递的地方都是这个 bug 的温床：继承、预填、
   intent extra、`first()`。这次四个入口全中，所以修法只能在**唯一一处**做地址过滤，其余位置改成交出
   带地址的 `Identity`。
3. 现场"看起来像服务端换证书"的失败，先问一句：**这条期望值是谁给客户端填的**。本次答案是另一台机器的配置。
