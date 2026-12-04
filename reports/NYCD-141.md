# NYCD-141 第一段：Android 主控端「发文件给对端」+ 错误路径诚实化

- 分支：`feat/android-file-send`（从 `main@ec3d2584` 切出）
- 本段范围：**发送方向**（client → host）与**接收要约的入口/处置**；接收端的落盘实现是第二段（另开线程）
- 协议：未改 schema（仍是 `schema_rev = 22`，文件族 26..31 是 rev 21 就有的）

## 0. 结论

| 项 | 数字 |
|---|---|
| Android 单测 | **736 / 0 失败 / 2 跳过**（基线 689 / 0 / 2；本批新增 47 条） |
| 门禁 `tools/ci/runall.py` | **10/10 PASS** |
| `runall.py --selftest` | **44/44 DETECTED -> OK** |
| `protocol/codegen/gen.py --check` | **12 file(s) up to date**（schema_rev=22, messages=49, errors=31） |
| dup | 15713 / 1066467 = **1.4734%**，cap 15997，**headroom 284**，input_digest `65c667867e28`，ratchet=stale（按红线未刷基线） |
| APK | `:app:assembleDebug` BUILD SUCCESSFUL（1,257,668 B） |
| 真机 | **DEFERRED**（三步验法见 §7） |

## 1. 根因：为什么 Android 侧一行都没有

协议早就有了（`protocol.toml` rev 21 的 26..31 + `FileRejectReason` + `file_transfer` 能力位），
Windows 宿主与桌面主控端也各自实现完了。Android 缺的不是"协议定义"，而是三件互不相同的东西：

1. **消息层**：`protocol/Msg.kt` 是手写出站构造器，只覆盖主控端真正会发的那些（输入/文本/锁屏/
   viewport/视频反馈）。六条文件消息既**双向对称**又要**解析**，放进 `Msg` 会让"出站字段改动"
   与"入站解析"共用一处，所以单独成文件（`FileMsg.kt`）。
2. **写路径**：`SessionClient` 的写队列只有两类 —— 输入（过期即丢）与控制（不许丢）。
   文件块属于第三类：**不许丢，但可以晚**。缺这一类的表现正是用户点名的那个病：
   要么文件块挤掉一条待发的输入（手指迟滞），要么按输入处理被丢掉（对端永远等不到）。
3. **UI**：会话界面没有任何"发送文件"的入口，也没有任何地方能显示一次文件的进度与结局。

以前的修法没碰到它，是因为这条通道在 Android 上**根本不存在**——它不是"某个 bug 修了五次"，
而是一整条链路第一次落地。

## 2. 改动清单

### 2.1 协议层（纯 Kotlin，零 Android 依赖）

| 文件 | 内容 |
|---|---|
| `apps/android/.../protocol/FileMsg.kt:17` | `FileMsg`：六条消息的 id(26..31)、`CAP_FILE_TRANSFER`、两个 direction wire 值、`CHUNK_BYTES=64KB` |
| `:44` `:63` `:72` `:81` `:96` `:107` | `offer` / `accept` / `reject` / `chunk` / `done` / `cancel` 的编码（键名与 `protocol.toml` 逐字一致） |
| `:118` | `parse`：按**键集合**判别（顺序与 native `ClassifyFileMessage` 逐条对齐：crc32c → ok → window_bytes → direction+name → reason 能否解析成枚举） |
| `:176` | `FileRejectReason`（NoSpace/Denied/Busy/TooLarge/Unsupported，wire 名 = 成员名） |
| `:190` | `FileInbound`：六条入站消息（第二段直接复用 Offer/Chunk/Done） |
| `apps/android/.../protocol/Crc32c.kt:14` | CRC32C 查表实现，与 native `common/crc32c.cpp` 同构（`java.util.zip.CRC32C` 在 minSdk 24 上的可用性不确定，真机崩一次就是整次传输失败） |
| `apps/android/.../crypto/Srp6a.kt:162` | 会话 `HELLO` 的 `capabilities` 从空数组改成 `["file_transfer"]` —— Android 侧唯一带能力位的消息就是它（不另造一套） |

### 2.2 发送状态机与控制器

| 文件 | 内容 |
|---|---|
| `apps/android/.../net/FileSender.kt:17` | `FileTransport`：`sendControl` / `sendBulk` / `inputPending` / `linkBytesPerSecond` 四个口子（优先级只能由发送口决定） |
| `:32` | `FileSource`：随机偏移读（断点续传从对端认可的起点读） |
| `:44` | `FileSendFailure`：Rejected / PeerCancelled / LocalCancelled / SourceBroken / PeerResumeAhead / VerifyTimeout / ChannelClosed |
| `:83` | `FileSender`：`Idle → Offering → Sending → Done/Failed/Cancelled` |
| `:140` | `offer`：发 `file_offer`（带调用方算好的整文件 SHA-256） |
| `:175` | `onAccept`：Offering 阶段允许 `resume_from` 前移（续传）；Sending 阶段前移 = 中间有缺口 → `PeerResumeAhead` + `file_cancel`；**`window_bytes=0 && resume_from>=size` 是唯一的成功信号** |
| `:235` | `pump`：每轮 ≤ `MAX_CHUNKS_PER_PUMP`(8) 块、≤ `MAX_BYTES_PER_PUMP`(512 KB)，且**每块之前**检查 `inputPending()`，有输入就立刻让路 |
| `:276` | `chunkBytes`：按实测链路速率折成约 50 ms 的字节数，clamp 到 [1 KB, 64 KB]；速率未知时从 1 KB 起步 |
| `:284` | `sendChunk`：读一块 → 组 JSON（CRC32C 在同一处算）→ `sendBulk`；队列满返回 0，下一拍重读同一块 |
| `:308` | `sendDone`：发 `file_done(ok=true)` 后进「等对端校验」（60s 超时 → `VerifyTimeout`） |
| `:213` | `cancel`：先发 `file_cancel`（对端据此删 .part），再落 `Cancelled` |
| `:371` | `SessionFileTransport`：把四个口子接到 `SessionClient` |

| 文件 | 内容 |
|---|---|
| `apps/android/.../net/FileTransferController.kt:54` | 控制器：自己的推进线程（`nycdesk-file-send`），所有 `FileSender` 访问在锁内，`onChanged` 在锁外 |
| `:113` | `send(source)`：UI 线程立刻返回；SHA-256 在推进线程上算 |
| `:139` | `onFileInbound`：会话读线程转来的文件族消息（accept/reject/cancel → 状态机；offer → 面板） |
| `:162` | `decideOffer`：**接收在本版如实回 `Unsupported`**（假装接受会让对端一直等一个永远不来的 chunk），拒绝回 `Denied` |
| `:195` | `pumpLoop`：有进展就连续推进，等信用时 4 ms 一拍，空闲 100 ms；被 `send`/入站/取消叫醒 |
| `:369` | `publish`：进度约 150ms 一次，阶段变化（含要约）立刻推 |
| `:10` `:17` `:33` `:36` | `TransferStage` / `TransferRow` / `IncomingOffer` / `FileTransferSnapshot`（UI 只画，不做判断） |
| `apps/android/.../net/FileTransferText.kt:14` | **「原因 → 文案」对照表**（见 §3），另有进度行/状态句/字节与时长格式化 |
| `apps/android/.../net/ContentFileSource.kt:23` | SAF `content://` 源：`openFileDescriptor` + `FileChannel` 定位读；名字/大小取自 fd（`statSize`）而不是 URI |

### 2.3 写队列（「不拖累视频与输入」的落地点）

| 位置 | 内容 |
|---|---|
| `net/SessionClient.kt:238` | `FrameClass { INPUT, CONTROL, BULK }`：BULK **绝不挤掉任何帧**，队列满就拒收 |
| `:790` | `queueFileFrame`（BULK）/`:799` `sendFileControl`（CONTROL）/ `:804` `inputFramesPending` / `:808` `linkBytesPerSecond` |
| `:810` | `enqueueFrame`：三类各自的满队列策略（输入丢最旧、控制挤输入或等、大宗直接拒收） |
| `:916` | `evictOldestInputLocked(cls)`：BULK 不参与挤人（用"可以晚点的数据"推迟"用户的手指"方向正好反了） |
| `:731` | `trackLinkRate`：250ms 滑窗估链路速率（文件块大小的来源） |
| `:305` | `onFileMessage`：入站文件族走读线程回调，**不进 `pending`**（100 MB = 几千条消息，而文件会话没人调 `readEcho`） |

### 2.4 UI（一级可见的入口 + 面板骨架）

| 位置 | 内容 |
|---|---|
| `MainActivity.kt:1737` | 常驻条的入口**由 `ResidentBarLayout.entries` 一处决定**（键盘 / 信息 / 📁 文件），点一次进面板 |
| `MainActivity.kt:1767` | `onResidentEntryTapped`：入口 id → 行为（键盘 / 信息 / 文件）一一对应 |
| `MainActivity.kt:2013` | `setFilePanelOpen` / `:2038` `placeFilePanel`（与信息面板同一套归一化锚点 + 夹取） |
| `MainActivity.kt:2070` | `pickFileForSend`：SAF `ACTION_OPEN_DOCUMENT` + `CATEGORY_OPENABLE`，类型通配 |
| `MainActivity.kt:2082` | `onActivityResult`：选完文件 → `startFileSend` |
| `MainActivity.kt:2094` | `startFileSend`：`openFileDescriptor` 与建源放后台线程（主线程碰 I/O = NYCD-100 同款） |
| `MainActivity.kt:2123` | `renderFileSnapshot`：转发列表 + 接收要约 + 入口按钮上的数量 |
| `MainActivity.kt:2138` | `fileRowView`：文件名 / 进度（已发·总量·速率·剩余）/ 状态（红=失败、黄=取消、绿=完成、蓝=进行中）/ 取消发送 |
| `MainActivity.kt:2186` | `fileOfferView`：**接收 / 拒绝** 两个显式按钮 + "接收需要下一版"的说明 |
| `MainActivity.kt:2221` | `buildFilePanel`：标题栏 + 「发送文件…」 + 要约区 + 传输列表 |
| `MainActivity.kt:3856-3862` | 面板锚点/宽度、`REQ_PICK_FILE` |
| `MainActivity.kt:4710` | `attachFileTransfer`：每条会话重建控制器（写队列属于 SessionClient，一连接一实例） |
| `MainActivity.kt:6003` | `closeSessionResources`：断开会话时 `fileTransfer.stop()`（取消进行中的传输并通知对端） |
| `view/ResidentBarLayout.kt:17` | 入口排布数学：`entries` / `widthOf` / `rowWidth` / `layout` / `fits`（纯 Kotlin，JVM 可算） |

## 3. 「原因 → 文案」对照表（COL-98）

`FileTransferText.rejectReason`（`net/FileTransferText.kt:16`），五条**互不相同**，
每条都同时给出"发生了什么"与"下一步做什么"：

| `FileRejectReason` | 用户看到的话 |
|---|---|
| `NoSpace` | 对方磁盘空间不足（清理空间或换一个接收目录后重试） |
| `Denied` | 对方拒绝接收（被控端可能未开启文件接收，或文件名被安全策略拒绝） |
| `Busy` | 对方正忙，暂时不能接收（稍后重试） |
| `TooLarge` | 文件超过对方允许接收的大小上限（换一个更小的文件，或让对方调高上限） |
| `Unsupported` | 对方版本不支持文件传输（被控端需要升级到支持文件通道的版本） |

非 `file_reject` 的结局（`FileTransferText.failure`，`:25`）：

| 结局 | 用户看到的话 |
|---|---|
| `PeerCancelled` | 对方中止了传输（原因串） |
| `LocalCancelled` | 你取消了发送 |
| `SourceBroken` | 本机读取源文件失败：具体原因 |
| `PeerResumeAhead` | 对方要求的续传起点超过已发送字节，中间有一段没收到；请重新发送 |
| `VerifyTimeout` | 文件已发出，但等不到对方校验完成的确认（超时）…请稍后再发一次 |
| `ChannelClosed` | 会话通道已断开，文件没有发完 |
| 成功 | **只有** `stage == DONE`（对端校验并落盘后的确认）才显示「已完成（对方校验通过）」 |

三道"不许糊弄"的闸：
- `TransferStage.VERIFYING`（已发完、等对端校验）与 `DONE` 是两句不同的话，前者不许出现"已完成"；
- 被拒（`FAILED` + `Rejected`）与中断（`CANCELLED` + `PeerCancelled`）文案不同；
- 进度行拿不到速率时**不写**速率与剩余时间（写 0 会让用户以为传完了）。

## 4. 红证据（每条新断言都造过红）

方法：逐条把实现改成"坏的那一版"，只跑对应用例类，记下红；再还原并复核（详见 §4.1 的教训）。
日志：`~/.capy/work/NYCD-141/red/*.log`。

| # | 造的坏版本 | 变红的用例（数量） |
|---|---|---|
| r1 | `pump` 里 `available = totalBytes - nextOffset`（无视窗口） | FileSenderTest 3 条：完整时序 / 超窗必须被自己拒绝 / 断点续传起点 |
| r2 | `sendDone` 之后直接 `finish(true)`（不等对端确认） | FileSenderTest 4 条 + FileTransferControllerTest 1 条（含「等不到确认就是失败」「零字节文件」「时间片上界」） |
| r3 | `Rejected` 一律显示"传输失败" | FileSenderTest「五种拒绝原因文案两两不同」 |
| r4 | `cancel()` 不发 `file_cancel` | FileSenderTest「取消中途发送会发出 file_cancel」 |
| r5 | 去掉 `if (transport.inputPending()) return` | FileSenderTest「有输入排队时文件块立刻让路」 |
| r6 | `while (true)`（去掉单拍字节/块数上界） | FileSenderTest「单次 pump 有时间片上界」+「隔离断言」 |
| r7 | 从 `ResidentBarLayout.entries` 删掉文件入口 | ResidentBarLayoutTest 3 条（一级可见 / 四入口 / 宽度随文字变化） |
| r8 | `layout` 把每枚入口都摆在同一起点（重叠 bug） | ResidentBarLayoutTest 4 条（竖屏/横屏不重叠、四入口、装不下能报出） |
| r9 | `evictOldestInputLocked` 允许 BULK 挤人 | SessionFileQueueTest「文件块洪水不挤掉一条输入帧」 |
| r10 | 删掉 `SessionClient` 的入站文件族分流 | SessionFileQueueTest「入站 file_accept 走回调，不进 pending」 |
| r11 | `HELLO` 的 capabilities 改回空数组 | HelloCapabilityTest |
| r12 | `VERIFYING` 显示成"已完成（对方校验通过）" | FileTransferTextTest「只有 DONE 那一档说成功」 |

每一轮之后都做了复核：`grep` 确认 12 处变异全部还原，并重跑整套单测得到 736/0/2。

### 4.1 这次踩到的坑（写进规程，别再犯）

红证据脚本第一版用 `git checkout -- apps/android/app/src/main/java/com/nycdesk/app` 还原。
**本批新增的文件是 untracked 的，`git checkout` 什么都不做** —— 变异留在了工作树里；
更糟的是它把三个**已跟踪**文件的改动（`SessionClient.kt` / `Srp6a.kt` / `MainActivity.kt`）
一起还原成了 HEAD，一次性抹掉了三个文件里的全部改动（编译立刻红，所以没有把它当成"绿"放过）。
第二版改成"先把整棵 `apps/android/app/src/main` 快照到 `~/.capy/work/NYCD-141/backup`，
还原一律从快照拷回"，并逐文件 `grep` 复核。**结论：在脏树上做变异实验，还原只认快照，不认 git。**

## 5. 关键判据各自的用例

| 判据 | 用例（`apps/android/app/src/test/...`） |
|---|---|
| offer → accept → 按窗口发块 → done（时序） | `net/FileSenderTest.kt` 完整时序…（块 offset 0/64K/128K、done 的 size 与 sha、accepted 后才 DONE） |
| **超窗必须被自己拒绝** | `net/FileSenderTest.kt` 窗口 3000 < 一块 64 KB → 只发 3000；信用前移后上界 = `resume_from + window`；窗口放开后必须能继续 |
| **每个拒绝原因映射不同文案** | `net/FileSenderTest.kt`（任意两条不相等 + 各自含关键动作词）、`net/FileTransferTextTest.kt` |
| 取消中途发送 | `net/FileSenderTest.kt` 取消…（`file_cancel` 带原因、状态 Cancelled）、对端中止是中断不是被拒 |
| **隔离断言（大文件 + 持续入站帧/输入）** | `net/FileSenderTest.kt` 隔离断言（8 MB 传输中每轮入站帧全部处理、每轮都有输入机会、两次输入之间 ≤ 512 KB）+ `net/SessionFileQueueTest.kt` 文件块洪水不挤掉输入帧 / 只在写线程写 socket |
| 成功只有一个判据 | `net/FileSenderTest.kt` 对端确认才算成功 / 等不到确认就是失败；`net/FileTransferControllerTest.kt` 面板在确认前不出现 DONE |
| 入口一级可见、横竖屏不重叠 | `view/ResidentBarLayoutTest.kt`（竖屏 1080×2400 → 360×800dp、横屏 2400×1080 → 800×360dp；含摄像头入口的四入口排布；窄屏必须报"装不下"） |
| 协议键集合与 schema 一致 | `protocol/FileMsgTest.kt`（六条消息的键集合、base64/sha/u32 无符号、判别顺序、非文件族返回 null）、`crypto/HelloCapabilityTest.kt` |

## 6. 未验证 / DEFERRED

1. **真机**：本轮没有装 APK（CREW 的共享设备规则：动手机先报 Captain）。三步验法见 §7。
2. **对端是 Windows 宿主**：本段只做了单测（假出站口 + 假源），**没有一次真实的 Android→宿主传输**。
   协议字段与 native 生成物逐字对齐，但"两份实现能互通"这件事只有真机能回答。
3. **接收端**：`file_offer` 的「接收」在本版如实回 `Unsupported`（隐藏一半功能比假绿便宜）。
4. **能力位只在 SRP 路径报出**：`HELLO` 只在有配对码时发送（`SessionChannel.runSrp`），
   所以"没码的会话"不会声明 `file_transfer`。这是 Android 既有形态（无码会话本来就不发 HELLO），
   本次没有扩大改动面。当前产品流程总是带码，故实际影响为零 —— 但它是**未验证**的假设。
5. **视频 fps 不受影响**：单测证明的是"发送端每拍有字节上界 + 输入优先"，不是"fps 不掉"。
   后者必须在真机上看（§7 第 2 步）。

## 7. 真机三步验法（DEFERRED）

前置：`adb -s 192.168.110.7:35053 install -r app/build/outputs/apk/debug/app-debug.apk`
（**只 `install -r`，绝不 `adb uninstall`**：MIUI 上一卸就可能装不回来）。
本包由 `feat/android-file-send` 的 head 构建，装之前先记下 `git rev-parse HEAD`。

1. **两台设备之间发一个 100 MB 文件**：手机连上电脑宿主（带 `--allow-file-transfer --recv-dir <目录>`），
   点会话常驻条上的「📁 文件」→「发送文件…」→ 选一个 100 MB 的文件。
   期望：面板里出现一行，进度到 100% 后显示「已发完，等待对方校验…」，随后变成
   「已完成（对方校验通过）」；同时在宿主的接收目录里 `Get-FileHash` 与源文件一致。
   **判据是宿主的确认**：手机上的"已完成"必须晚于宿主端的 `file_done`/改名。
2. **过程中看视频 fps 有没有掉**：传的过程中用手指拖动远端画面并滚动鼠标滚轮（输出来回）。
   期望：拖动跟手不顿、面板上的 fps 读数与不传文件时相当（工具条的「信息」面板就有 fps）。
   如果拖动明显发涩，先看 `logcat | grep nycdesk-file-send`：`windowWaits` 高说明是对端信用慢，
   而不是输入被文件挤（挤会是 `inputFramesPending` 让路导致的吞吐下降）。
3. **故意让对端拒绝看文案**：宿主**不带** `--allow-file-transfer` 启动，再发一次文件。
   期望：面板里那一行变红，文案是「对方版本不支持文件传输（被控端需要升级…）」这一档
   （或按宿主实际回的 `Denied`/`Unsupported` 显示对应那一句），**不是**"传输失败"、更不是"文件不存在"。
   反向再验一次：把一个超过对端上限的文件发过去，文案应变成「文件超过对方允许接收的大小上限…」。

## 8. 风险 / 下一步

- **第二段（接收）**：`FileInbound.Offer/Chunk/Done` 与 `file_accept`/`file_reject` 的编码都已就位，
  `decideOffer` 是唯一的替换点（把 `Unsupported` 换成真的接收状态机 + `.part` 落盘 + 校验后原子改名）。
- **每连接一个控制器**：断线再连会重建，进度条不会从上一次接着跑；但断线时的 `.part` 续传
  需要宿主侧保留 `.part`（native 已实现），本段只发送，`resume_from` 恒为 0。
- **单通道并发**：控制器同一时刻只发一份（`send` 返回 false 时 UI 提示"等这一份发完"）。
  窗口信用是整条通道的，并发只会互相拖慢。
