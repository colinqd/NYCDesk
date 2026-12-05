# NYCD-156 — Android 主控端工具条：可拖动 + 解锁按钮取代详情 + 缩小按钮并加摄像头/声音开关

## Outcome

用户 2026-12-05 提的三条界面要求，逐条落在代码上：

| # | 用户原话 | 落地结果 |
|---|---|---|
| 1 | 「1页面的菜单栏应该可以随意拖动。」 | 底栏变成**可拖浮条**：尺寸只由槽位数决定，位置由归一化锚点（`ToolbarAnchor`）算并**落盘**（`dock_anchor`）。手势是**整条可拖、长按起步**（理由见 §3.1）。抽屉跟着底栏开在空间大的那一侧，永不压住它。 |
| 2 | 「2详情按钮改为远程解锁按钮，详情按钮放到更多菜单里面。」 | 底栏那一格换成「远程解锁」；「详情」成为「更多」抽屉里的一行（`ROW_DETAIL`）。解锁的可用性来自**服务真值**（`unlock_service_state` 的 running/available，即 NYCD-153 的 `service=… available=…` 语义），并且**不可用时点得动、点一下说原因**（不静默压灰）。 |
| 3 | 「3整体按钮缩小后，增加开关摄像头和声音的按钮」 | 槽位 56dp → **48dp**（触摸下限，仍是可点面积 ≥48dp）；新增「相机」与「声音」两枚独立开关。摄像头真的走 `session.camera_start/stop` + `camera_state` 回执；声音按协议命名约定接好调用点，但**本基线上没有 `audio_*` 消息**，故返回明确原因 + `TODO(NYCD-154)`，不造平行协议。 |

**必须写在前面的两件事实**（否则这份交付会被读成「三件都做完了」）：

1. **这一版没有摄像头预览窗口。** Android 侧从来没有第二路流的解码/显示（NYCD-140 的桌面侧做了
   `CameraWindow`，Android 侧一直没做）。本批做到的是：发 start/stop、按 `camera_state` 显示真值、
   把 `stream_id=1` 从桌面那一路**分出去**（否则开摄像头会把桌面画面弄坏，见 §3.2），并在底栏小字上
   显示实测帧率（「相机 12/s」）作为「真的在来帧」的证据。**画面本身需要另一批活**。
2. **声音开关在本基线上必然是「不可用」。** NYCD-154（被控端麦克风，schema_rev 24）尚未合入 main；
   本分支只留了接缝 `MediaLink` 与 `TODO(NYCD-154)`，用户点它会看到「这一版主控端没有麦克风控制消息」。

另外**为满足 ≥48dp 与 360dp 屏宽**，「画面」槽（倍数读数 + 点一下适应屏幕）**撤销**：8 枚 48dp 放不进
360dp（8×48 = 384 > 344 可用宽）。撤销后倍数读数落到「更多 → 适应屏幕」那一行的右侧（`ROW_FIT`），
「点一下适应屏幕」仍在「更多」里。这是把 **NYCD-140 早就写好的设计**（「摄像头入口落地时替换画面槽」）
真的用上了，不是新发明 —— 但它确实是用户没明说的一处「减项」，已单独列进 §7 请 Captain 决定。

## PR

无（CREW：不 push、不开 PR）。分支 `feat/NYCD-156-toolbar`；功能提交 `31c2c766`、合并 main 的提交 `36bf2f49`，其后是记录与文档提交 —— **分支 head 以 `git rev-parse feat/NYCD-156-toolbar` 为准**。

提交序列（本分支自己的，不 push）：

| sha | 内容 |
|---|---|
| `31c2c766` | 功能提交（基 `ca63a895` = NYCD-155 合并后的 main） |
| `36bf2f49` | 把 `main@5ae5227b`（NYCD-152b 组帧水位线）合进来 |
| `a98a86c1` | 合并后刷新的门禁 metrics 报告（纯记录，无逻辑） |

**合并已完成、冲突已解**（Captain 只需要把这条分支合进 main）：
唯一冲突是 `VideoFrameAssemblerTest.kt` —— 我把媒体包夹具抽成了 `MediaPacketFixtures.kt`，
NYCD-152b 在同一文件里重写了用例。解法：**保留 main 的用例全文**，删掉它本地那份 `pkt` 构造器，
调用点改名成共用的 `mediaPacket()`（夹具只留一份，符合 dup 门禁的「复用夹具」要求）。
合并后重跑：Android **847/0/2**、门禁 **10/10**（数字见 §4）。

## 根因（为什么以前是那样）

- **底栏拖不动**不是「少装了一个手势」，而是 NYCD-142 重建归类时把底栏**定义成**「贴底/贴右的一条」：
  `SessionDockLayout.bar()` 直接按舞台宽高算出坐标，位置是**几何推导出来的**，没有可写的状态。
  上一版那套归一化锚点只留给了鼠标面板（NYCD-142 的「减少浮窗」把其余六个锚点删了）。
  所以这次不是加手势，而是**把「尺寸」与「位置」拆开**：`bar()` 只回答尺寸，位置交给已有的
  `FloatingToolbar.place()`（同一套数学、同一份持久化格式）。
- **详情占着底栏**是因为它在 NYCD-142 里被归到「一级入口（信息类）」；用户现在要它退到「更多」，
  于是它的槽位让给解锁，抽屉里补一行。
- **开摄像头会弄坏桌面画面**：`VideoFrameAssembler` 按 `frame_id` 索引分片，而 `dispatchFrame` 只看
  「首字节是不是媒体包」、**不看 stream_id**。摄像头是第二路流（`stream_id=1`），两路 `frame_id`
  各自从 0 起 —— 一开摄像头，同号帧就会彼此吃分片。这不是观感问题，是**桌面画面直接坏掉**。
  所以「加一个摄像头按钮」的前提是先修这条分流。
- **解锁按钮静默变灰**：`applyUnlockUi()` 只按 `canAttempt`（= 锁着没有）压灰，而「服务没跑」「没有
  交互会话」这两个真值只显示在抽屉里那一行上；底栏那一格从来不需要解释自己。

## 1. 改动清单（file:line）

主代码（7 个文件，1 个新文件）：

| 文件:行 | 改动 |
|---|---|
| `apps/android/app/src/main/java/com/nycdesk/app/view/SessionDock.kt:37-51` | 槽位 id 换血：新增 `AUDIO`/`UNLOCK`、`CAMERA` 转正、`VIEW` 删除；`SLOT_MAX` 6 → 7 |
| `…/view/SessionDock.kt:123` | `slots(unlockLabel, cameraLabel, audioLabel)`：7 枚，顺序 键盘→文件→鼠标→声音→相机→解锁→更多；三枚开关的小字由调用方按真值传入 |
| `…/view/SessionDock.kt:113,168` | `ROW_DETAIL` 与「更多」抽屉里的「详情」行；`rows()` 改成**逐组 flatMap**（不再依赖 `sortedBy` 比较器，见 §5.3） |
| `…/view/SessionDock.kt:258` | `bar()` 只返回**尺寸**（左上恒为 0,0），位置交给锚点；小屏夹取留在这里 |
| `…/view/SessionDock.kt:309` | `sheet()` 开在底栏**空间更大的一侧**（底栏在上半屏就往下开），保证永不压住底栏 |
| `…/view/UiPalette.kt:86,89` | `SLOT_DP`/`DOCK_DP` 56 → 48（= `TOUCH_DP`，触摸下限） |
| `…/session/RemoteUnlockState.kt:9,244,261,281` | `UnlockGate` 八态 + `gate()`/`gateReason()`/`gateLabel()`（三态为可用/服务未运行/无交互会话） |
| `…/session/MediaSwitch.kt`（新，257 行） | 摄像头/麦克风共用的状态机 `MediaSwitch`/`MediaSwitches` + 发送端接口 `MediaLink`；文案分「被拒 / 无设备 / 被占用 / 版本不支持」 |
| `…/protocol/Msg.kt:389,413` | `cameraStart`/`cameraStop` 的裸 JSON（判别键照宿主：start 有 width+height 且无 session_id/role/profile/left/top；stop 有 camera_id、无 width/height、原因叫 `detail` 不叫 `reason`） |
| `…/protocol/RemoteControlAck.kt:160,197,242` | `RemoteControlInbound.CameraState` + `parseCameraState`（按 `state` 取值认，不按 action） |
| `…/net/SessionClient.kt:175,178,344,671` | 两路流各自组帧：`assembler` 只收 stream_id=0、`cameraAssembler` 只收 1；越界流号走桌面那一路被计成 `droppedStream` |
| `…/net/SessionClient.kt:327` | `onCameraFrame` + `cameraFrames` 计数（这一版没有预览，帧组好后计数丢弃，绝不混进桌面） |
| `…/net/SessionClient.kt:1443,1446,1458,1468` | `MediaLink` 实现：摄像头真发；麦克风返回 `AUDIO_UNSUPPORTED` + `TODO(NYCD-154)`；发送失败**返回原因**而不是抛 |
| `…/MainActivity.kt:270,3705,1916,1922` | 底栏锚点 `dockAnchor` + `KEY_DOCK_ANCHOR` + 默认右下（= 改前的位置）+ 落盘/读回 |
| `…/MainActivity.kt:1370` | `installAnchoredDrag()`：鼠标面板与底栏共用的拖动安装器（`startDelayMs` 区分「越过 slop 就拖」与「长按起步」） |
| `…/MainActivity.kt:1877` | `placeSheet()`：尺寸 → 锚点 → 像素，拖动中跳过重排 |
| `…/MainActivity.kt:1689-1760` | 槽位点击分派：相机/声音/解锁三个动作；`applyMediaUi()` 统一刷小字+强调色+读屏文案 |
| `…/MainActivity.kt:5880` | `applyUnlockUi()` 增加底栏那一格：小字取 `gateLabel()`，描述取 `gateReason()`，`READY` 才点亮 |
| `…/MainActivity.kt:4561` | 进会话即查一次解锁服务真值（`requestUnlockServiceState()`），不让用户先点一次空手而归 |
| `…/MainActivity.kt:5937` | `camera_state` 回执 → 状态机；被拒/失败弹原因 |
| `…/MainActivity.kt:5978` | 断开前把摄像头/麦克风都停掉（别在别人机器上留一支亮着的摄像头） |
| `res/drawable/ic_dock_audio.xml`、`ic_dock_unlock.xml`（新） | 两枚自绘图标；删除 `ic_dock_view.xml`（随之没有任何引用了） |

测试（新增 3 个文件、改 6 个文件；Android 侧用例 814 → **847**，其中 27 条是本批新增、6 条来自合并进来的 NYCD-152b）：

- 新 `MediaSwitchTest.kt`（10 条）：开关真发/真停、只认回执、四种拒绝各有出路、迟到回执不复活、断开两条都停。
- 新 `SessionMediaStreamTest.kt`（4 条）：两路流同 frame_id 不串、交错单片各自成套、越界流号计数、没人接也绝不混进桌面。
- 新 `CameraMsgTest.kt`（4 条）：`camera_start`/`stop` 的键结构与宿主判据一致、`camera_state` 与 `lock_state` 不互相吃。
- 新 `MediaPacketFixtures.kt`：媒体包夹具**抽成一份**，`VideoFrameAssemblerTest` 改为复用它（dup 余量反而涨了，见 §6）。
- 改 `SessionDockTest`（7 枚/顺序/详情在抽屉里/解锁紧挨更多/三枚开关小字）、`SessionDockLayoutTest`（尺寸只由槽位数决定、11 个拖动位置 × 横竖屏都不压不越界、拖上半屏时抽屉改从下方开、落盘读回）、`RemoteUnlockStateTest`（三态 + 顺序 + 小字）、`SessionOverlayTest`（动作槽不是面板）。

## 2. 先红后绿（原文）

### 2.1 红色（编译级，2026-12-05 08:37）

测试先写、对着旧代码跑：新的常量/类还不存在，编译即红 —— 证明这些用例钉的是**新契约**，不是把旧行为描述一遍。

```
e: .../SessionDockTest.kt:44:29 Unresolved reference: AUDIO
e: .../SessionDockTest.kt:46:29 Unresolved reference: UNLOCK
e: .../SessionDockTest.kt:67:59 Unresolved reference: ROW_DETAIL
e: .../SessionDockTest.kt:28:43 Too many arguments for public final fun slots(zoomLabel: String, cameraReady: Boolean = ...)
e: .../RemoteUnlockStateTest.kt:178:42 Unresolved reference: UnlockGate
e: .../RemoteUnlockStateTest.kt:174:39 Unresolved reference: gateReason
e: .../RemoteUnlockStateTest.kt:219:42 Unresolved reference: gateLabel
> Task :app:compileDebugUnitTestKotlin FAILED
```

（`MediaSwitchTest` / `SessionMediaStreamTest` / `CameraMsgTest` 同批，报 `Unresolved reference: MediaSwitches` 一类。）

### 2.2 红色（行为级，2026-12-05 08:47）

实现到一半时的真实失败 —— 这几条是**判据本身在说话**，不是编译错误：

```
SessionDockLayoutTest > 竖屏 1080x2400——默认位置贴右下，抽屉在它上方，互不重叠且都在屏内 FAILED
  java.lang.AssertionError: 竖屏·默认 第 0 枚槽位不在底栏里：DockRect(left=0, top=0, right=144, bottom=144)
    vs DockRect(left=48, top=2232, right=1056, bottom=2376)
SessionDockLayoutTest > 拖动落盘后读回仍停在松手那一点，并且转屏也还在屏内 FAILED
  java.lang.AssertionError: x 落点与松手处只差取整误差 expected:<196.0> but was:<24.0>
RemoteUnlockStateTest > gateLabelIsShortButNeverClaimsTheWrongState FAILED
  org.junit.ComparisonFailure: expected:<解锁[]> but was:<解锁[·?]>
MediaSwitchTest > 声音开关这一版没有协议消息时，必须说清楚而不是静默 FAILED
  org.junit.ComparisonFailure: expected:<...有麦克风控制消息（等 NYCD-154 [落地]）> but was:<...（等 NYCD-154 [的 schema_rev 24 落地后可用]）>
SessionDockTest > 抽屉按分组排好序，断开连接单独一行且排在最前面 FAILED
  java.lang.AssertionError: 分组必须按 GROUP_ORDER 升序
    expected:<[0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 3, 4, 5]> but was:<[0, 1, 1, 1, 1, 1, 4, 2, 2, 2, 2, 2, 3, 3, 3, 3, 5]>
```

前两条暴露的是**测试自己写错了假设**（7 枚底栏在 360dp 上横向只剩 24px 行程，不可能「停在 700px」；
`slots()` 本来就带偏移、不需要挪回原点），已按实际几何改写断言；后三条是实现的真错，按判据修实现。

### 2.3 红色（分流，2026-12-05 09:01）—— 「这条用例真的在守东西」

把 `dispatchFrame` 临时改回「一个组装器收两路」（`if (false)` 短路掉摄像头分支），同一条用例立刻红：

```
SessionMediaStreamTest > 两路流用同一个 frame_id 也不许串——桌面帧只进桌面回调，摄像头帧只进摄像头回调 FAILED
  java.lang.AssertionError: 摄像头这一路只能收到摄像头帧 expected:<[CAMERA]> but was:<[]>
SessionMediaStreamTest > 多片交错到达时两路各自成套——不是把对端的片拼进来 FAILED
  java.lang.AssertionError: expected:<1> but was:<0>
4 tests completed, 2 failed
```

还原后同一条用例绿（09:03）。这就是「开摄像头会不会弄坏桌面画面」那个问题的可执行判据。

## 3. 设计理由

### 3.1 拖动：整条可拖，但必须长按起步

- **为什么整条**：底栏上没有一个像素不是按钮（7 枚槽位 + 2dp 内边距），**没有空白可以当手柄**；
  另加一条专用手柄就要么挤掉一枚按钮、要么把每枚压到 44dp（破 48dp 下限）—— 7×48 = 336dp 已经把
  360dp 竖屏的可用宽（344dp）占到只剩 8dp。
- **为什么长按**：普通「按下即拖」会把「手指抖 10dp 的点击」变成「工具条挪了位、按钮没点到」，
  而「点一次就到位」是用户 2026-12-04 明确提过的硬要求。长按是这套手势里唯一不抢点击的起步方式。
  代码上它与鼠标面板共用**同一个**安装器 `installAnchoredDrag`，只在 `startDelayMs` 上分开
  （面板有掌托空白 → 越过 slop 即拖；底栏全是控件 → 长按）。
- **为什么要落盘**：用户挪开它是为了不挡画面；重进会话跳回右下角等于每次都要重挪一遍。存归一化
  而不是像素：转屏/换分辨率之后像素会跑到屏外，归一化只需重新乘一次（这条是 `FloatingToolbar`
  早就定下的口径，直接复用，没有造第三套位置存储）。
- **抽屉为什么跟着底栏开**：抽屉固定贴屏幕底边时，底栏拖到屏幕中段会被抽屉正好压住 —— 用户就没法
  用同一枚「更多」把它收回去。现在抽屉开在底栏**空间更大的一侧**，「永不压住」是几何成立的
  （11 个拖动位置 × 横竖屏各算一遍，`SessionDockLayoutTest`）。

### 3.2 摄像头：先分流，再谈按钮

`stream_id=0` 是桌面、`=1` 是摄像头（schema_rev 21），两路 `frame_id` 各自从 0 起。旧代码
`dispatchFrame` 不看流号，两路都喂同一个按 `frame_id` 索引的组装器 —— 于是「开摄像头」这个动作本身
就会让桌面画面丢帧或花屏（§2.3 的红就是它）。所以本批的顺序是：**先**两路各自组帧、越界流号计数，
**再**接按钮。这一版摄像头帧组好后只计数（`cameraFrames`），小字显示「相机 N/s」。

### 3.3 解锁：可用性只认服务真值，不可用要说原因

- 真值来源：`unlock_service_state.running/available`（SCM 实查，NYCD-153 的 `service=… available=…`）。
  `session.start.unlock_available` 至今**没有生产者**（NYCD-153 报告已记），所以不拿它当依据 ——
  一个没人填的字段会永远显示「不可用」。
- 三态 → 小字：「解锁」（可试，带剩余次数）／「解锁·停」／「解锁·无人」；点一下永远给一句能照着做的话
  （去开服务 / 去被控端登录一次 / 去本机键盘解锁）。**不压灰**：压灰只告诉用户「你点不了」。
- 顺序：先说当下事实（没锁 / 不知道锁没锁），再说拦路原因（服务停了 / 没人登录），最后才是次数与在途。
  反过来的话，用户会在「根本不需要解锁」的时候收到一条无关的服务告警。

### 3.4 声音：留接缝，不造协议

`session.audio_*` 属于 schema_rev 24（NYCD-154），本基线（schema_rev 23）的生成物里没有。所以：
`MediaLink.startAudio()/stopAudio()` 返回 `MediaSwitches.AUDIO_UNSUPPORTED`，界面显示
「这一版主控端没有麦克风控制消息（等 NYCD-154 的 schema_rev 24 落地后可用）」。
`SessionClient.kt:1451-1458` 有 `TODO(NYCD-154)` 指明换成什么调用；`RemoteControlAck.kt:166` 有
`audio_state` 的解析接点。**没有**在本分支手搓 audio JSON（那会与 NYCD-154 的 `AudioMsg` 撞车）。

## 4. 三端验证

| 项 | 命令 | 结果 |
|---|---|---|
| Android 单测 | `./gradlew :app:testDebugUnitTest --rerun-tasks`（build 目录丢到 `D:/CapyData/build/nycd156`，**不在主工作区跑**） | 分支自身树 **841/0/2**（基线 814/0/2，净增 27，一条没删）；**合并 main@5ae5227b 之后 847/0/2** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=23, messages=51, errors=31)` |
| 门禁 | `python tools/ci/runall.py` | 合并后的树：**10/10 PASS**；dup `ratio=0.014376 threshold=0.03 tokens=17029/1184512 cap=17768 headroom=739 blocks=10 input_digest e0148ba7f452 ratchet[stale]`；boundary 156 文件 0 违规；contract 29 项；secret 0；（合并前同一分支：ratio 0.014391 / headroom 721 / digest 9a54b846168e） |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44** |
| Flutter | 未跑 | 本批**没有**动 `apps/desktop_ui`（`git status` 里零文件），按口径未跑 |

数字口径：841/0/2 是**本分支自己的树**测出来的（基 `ca63a895` + 本批改动），不是合并后的数。
dup 的 `ratchet[stale]` 是因为代码变了、digest 与基线不同（基线 `f5bdce8637cb` → 合并后 `e0148ba7f452`），
**合并者**在合并时跑一次 `--update-baseline` 并重签 `rules.lock.json`（本线程按规矩不动阈值）。

## 5. Needs（请 Captain 决定 / 需要人做的）

1. **「画面」槽被撤销这件事**要不要接受：8 枚 48dp 放不进 360dp 竖屏，本批按 NYCD-140 早已登记的
   设计（摄像头替换画面槽）执行，倍数读数移到「更多 → 适应屏幕」行。替代方案是让每枚 <48dp（破用户
   「保持可点面积」的要求）或改成两行/横向滚动（多一层手势）。
2. **摄像头预览窗口**是另一批活（Android 侧第二路解码 + 小窗 + 悬浮锚点）。本批只做到「发请求 /
   按回执显示真值 / 不弄坏桌面画面」，预览缺了它，用户点开摄像头看不到画面（小字只有帧率）。
3. **NYCD-154 合入顺序**：谁后合谁补 `SessionClient.startAudio/stopAudio` 与 `audio_state` 解析
   （合入后按钮自动生效，其余代码不用改）。
4. **真机验收**（我不碰任何手机，全部 DEFERRED）：装 APK 后三步 ——
   ① 长按底栏任一按钮拖到屏幕中段松手 → 底栏停在那里；退出重进会话仍在中段；转屏仍在屏内；
   ② 点「更多」→ 抽屉开在底栏上/下方且不压住它；点「更多 → 详情」有读数；点底栏「解锁」→
   服务没跑时看到「解锁·停」或点一下弹出「去『更多 → 解锁服务』打开」；
   ③ 连一台带摄像头、以 `--allow-camera` 启动的被控端 → 点「相机」→ 小字变「相机…」→ 回执后
   「相机 N/s」（N>0 证明帧真的到了）；被控端不带 `--allow-camera` → 点它必须显示「对方未允许打开摄像头」。

## 6. Cost

一轮实施：Android 单测 9 轮（约 75–115 s/轮，含 3 轮红证据与 1 轮排查），门禁 2 次（115 s + 16 s），
`gen.py --check` 1 次。最大的一笔是「排序不生效」那条**排查**：`rows()` 末尾的 `sortedBy` 在对象内**不排序**
（同一棵树上、测试里同样的表达式能排），为排除「缓存/陈旧类」跑了 4 轮构建（含清 Kotlin 增量缓存）、
读了 `javap` 字节码确认确实调了 `sortedWith`。最后不追编译器，改成**结构性的逐组 flatMap**——
排序意图写进结构里，不依赖比较器。

## 7. Lesson

- **「拖不动」往往不是缺手势，而是缺状态。** 上一版把底栏位置算成了几何推导值，于是「能拖」根本无从
  谈起。看到「用户要拖某块」，先问：这块的位置存在哪里？没有可写的状态，先补状态，再谈手势。
- **加一个开关之前，先查它那条路的入口是否存在。** 摄像头在协议、宿主、桌面壳三处都通了，Android 侧
  却连 `stream_id` 都没分过 —— 直接接按钮的后果是「开摄像头把桌面画面弄坏」（§2.3 的红）。
  NYCD-140 的教训（「下层都有 ≠ 这条路上有」）在 Android 侧又出现了一次，这次的表现是**分流缺失**。
- **排序意图要写进结构。** `sortedBy { 查表(it.group) }` 把一个可见的顺序交给了一个看不见的比较器；
  出问题时现象是「key 全对、顺序没动」，最费时间。`GROUP_ORDER.flatMap { g -> all.filter { it.group == g } }`
  没有这个问题，读代码的人也能一眼看出顺序就是表里的顺序。
- **测试会替你发现自己写错的假设**（§2.2 前两条）：7 枚底栏在 360dp 上横向只有 24px 行程，
  「拖到 700px 停在那里」这种断言本来就不可满足 —— 红的时候先怀疑断言，再怀疑实现。
