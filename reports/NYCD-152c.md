# NYCD-152c 拖放显示不全（裁剪态平移露空洞）+ 稳态每 8 秒丢一颗关键帧

## Outcome

分支 `fix/NYCD-152c-first-frame-budget`（基于 `5ae5227b` = 上一批合并后的 main，含真机已验的 `caef3b5d`），
本地提交，未 push、未开 PR。真机 **DEFERRED**（没碰手机）。

上一批（NYCD-152b）真机复测已出画面：`first_frame=ok waited_ms=13505`，前 4 秒
`frames=0 drop_timeout=0 drops_keyframe=0` —— 判死不再是自激励，这条得到现场确认。
本批处理它暴露出来的两件事。

### 一、拖放显示不全：裁剪把「还没编码过的像素」当成「用户看得见的地方」

现场（17:07:43 / 17:10:15 两行 logcat）：客户端在缩放/平移后把 **crop 视口**发给宿主，
宿主只发那一块。用户一平移，新露出的那块桌面**根本还没被编码过**，要等一次
`viewport_out → ack → 强制 IDR` 的往返（中继 RTT 869 ms）才有内容 —— 拖动期间那块是背景色。

**修法（无开关，默认整帧）**

| 位置 | 改法 |
|---|---|
| `view/CropPolicy.kt`（新） | 判据 `decide(idleMs, targetKbps)`：目标码率 0（自适应未启用/未回报）→ 整帧；≥ 2500 kbps → 整帧；用户还在动（< 2 s）→ 整帧；只有「静止 ≥ 2 s **且** 目标码率 < 2500」才裁。 |
| `view/ViewportReport.kt` | `report(box, box, mode = Full)`：整帧模式发 `0,0,10000,10000` + **整块桌面该有的像素**（`fullDevicePixels`：可视像素 ÷ 可视区占桌面的比例，上限是桌面自己的像素）。1x 时与改前的可见像素逐值相同（升级不改稳态）；2x 时 1260×2200 屏上要 1920×1080。`mode` 进 `ViewportReport`，因为**它本身是几何**：不让去重闸门把"带宽好起来了"当成"没变"。 |
| `view/RemoteViewport.kt` | `fullDevicePixels()`；`freezePanUntilCovered()`：从裁剪态切回整帧时**冻结平移/缩放**，直到盖得住视口的那一帧上屏。切换窗口里画面一动不动（旧的那一块仍铺满视口），帧一到就放开。 |
| `MainActivity.kt` | `noteLocalTransform`/`finishGesture`/`applyAbsoluteScale` 维护静止计时；`currentViewportReport()` 一处算模式（去重与真发**必须**同一个函数，否则模式变化会被去重掉）；两行日志 `viewport_mode full\|cropped reason=… idle_ms=… target_kbps=… frozen=…`、`viewport_out … mode=… why=…`。 |
| `net/SessionClient.kt` | `targets` 由 private 改为 `@Volatile var … private set`（读线程写、UI 线程读，裁剪判据要用它）。 |

**带宽代价（如实说）**：整帧下发时 1920×1080 的桌面在全帧面积上摊同样的 6 Mbps，
可见区域的画质会低于只发可视区那一块 —— 这是用户接受的代价（Captain 2026-12-05 决定）。
省回来的东西是**没有空洞**与**平移不需要往返**：整帧模式下一次平移一个新包都不发。

### 二、稳态每 8 秒丢一颗关键帧：组帧器把两路 media 流当成了同一条帧序列

现场：整场 `keyframe_request sent reason=dropped` **10 次 / 80 秒**。

**根因不是"真乱序"，也不是"判据太宽"，而是判据用错了坐标系。** 桌面上线走 `stream_id=0`、
摄像头走 `stream_id=1`，两路**各有自己的 `frame_id` 递增序列**（两个编码器）；改前的
`VideoFrameAssembler` 按 `frame_id` 单键存在飞帧、水位线也是**全局一个**
`highestCompletedFrameId`。于是摄像头那一路的帧一完成，就把桌面那颗还在拼的关键帧判成
「被越过」→ 丢 → 要 IDR → 那颗 IDR 又被下一颗摄像头帧越过。仓库自己的 native 参考实现
（`native/common/include/nycdesk/common/frame_assembler.hpp`）就是**每路一份 `StreamState`**，
头注释写着「摄像头流的一次超时不该被当成桌面丢帧」「两路交错时那份『最近』会属于另一路」——
Kotlin 移植时把这条结构丢了。

**修法**

* 键改成 `(stream_id, frame_id)`，水位线 `highestCompletedByStream` 每路一份（`prune` 只拿**同一路**的水位线比）。
* 顺手补掉同源的一个更严重的洞：**编码器重建后 `frame_id` 从 0 重来**，旧水位线还在几百帧上，
  这一路之后**每一帧**都会被判成"被越过"（画面永久停住，且计数与链路丢帧长得一样）。
  现在离得够远（高 30 帧）且这一路没有在飞帧时，认定序号重来并重置水位线（`streamRelaunchCount` 计数）。
* **可观测日志**（Captain 要求的「哪一帧被谁越过」）：
  ```
  keyframe_superseded stream=0 frame_id=182 by=190 missing=2/84 from=82 tail=true age_ms=210 inflight=2 relaunched=0
  ```
  `missing=k/total`、`from=`缺的第一片、`tail=`缺的是不是**末尾连续一段**（`true` = 像被截断，
  `false` = 中间有洞）。三种成因（换编码器 / 尾巴被吃 / 中间丢片）处置不同，这一行能分开它们。

## 我是怎么让它红的

变异跑一：把「默认整帧」退回「默认裁剪」+ 去掉冻结那两行（逐字节还原，`sha256sum -c` OK）：

```
ViewportModeTest > 默认上报是整块桌面，1x 时像素与可视区一致 FAILED
    java.lang.AssertionError: expected:<Full> but was:<Cropped>
ViewportModeTest > 放大 2x 时整帧按用户看的密度要像素，上限是桌面自己的像素 FAILED
    java.lang.AssertionError: expected:<Full> but was:<Cropped>
ViewportModeTest > 裁剪切回整帧时冻结几何：帧还在路上也不许露出背景色 FAILED
    java.lang.AssertionError: 冻结期间平移不许生效
```

变异跑二：把组帧器退回「单键 + 全局水位线」（`FrameKey(0, frameId)`、水位线读写都取 `[0]`；
逐字节还原，`sha256sum -c` OK）：

```
VideoFrameAssemblerTest > 摄像头那一路的帧完成不许把桌面那颗关键帧判死 FAILED
    java.lang.AssertionError: expected:<0> but was:<1>
VideoFrameAssemblerTest > 两路的同号帧不许互相拼接 FAILED
    java.lang.AssertionError: expected:<0> but was:<1>
```

（第一次变异我只改了读、没改写，那一轮 `摄像头…` 没红 —— 变异不彻底就等于没验。改彻底之后才红。
这条记进 Lesson。）

**新增/改写的用例**

* `view/ViewportModeTest.kt`（新，10 条）：`CropPolicy` 四象限；默认上报整块桌面；2x 时按用户密度
  要 1920×1080；**整帧模式下平移不改线上窗口**；裁剪模式下平移必须前移窗口；裁剪切回整帧时冻结
  几何（并断言"可视矩形仍落在手上这一帧的 source 之内"）；以及一条**坏输入**：不冻结的话同一段
  拖动会让可视矩形跑到 source 外面（= 用户看到的空洞）。
* `media/VideoFrameAssemblerTest.kt`（+5 条）：摄像头那一路的帧完成不许把桌面关键帧判死；
  两路同号帧不许互相拼接；序号从头重来之后这一路还活得下去；被判越过时要报出
  「被谁越过、缺了哪几片、是不是截断」；中间有洞不算截断。
* `view/ViewportReportTest.kt`：上报改成显式 `ViewportMode.Cropped`（去重语义的用例都描述裁剪态），
  并新增 `mode` 断言。**契约改动**：旧口径「平移之后视口变了就必须上报」只在裁剪态成立，
  整帧态下平移**不许**改线上窗口 —— 这正是本批要的行为，用例按新口径写。

## 验证数字（本树实测，2026-12-05）

| 项 | 结果 |
|---|---|
| Android `:app:testDebugUnitTest --rerun-tasks` | **876 通过 / 0 失败 / 2 跳过**（rebase 后 main 基线 861，本批 +15） |
| MinGW ctest `build/ci/common-mingw-debug` | **82/82 passed / 91.43s**（rebase 后本树重新 configure + build，单跑无并发） |
| MSVC `/W4 /WX` 构建 + ctest `build/win_media` | 构建 **PASS，零告警**（`CMAKE_BUILD_PARALLEL_LEVEL=1`）；ctest **32/32 passed / 101.48s** |
| `gen.py --check` | 12 file(s) up to date（**schema_rev=24**, messages=55, errors=34） |
| `runall.py` | **10/10 PASS**；dup `ratio=0.014749` cap `18233` headroom **+306**（高于黄色线 200，但比上一批的 +779 薄 —— 下一批开工前先抽公共段），`input_digest=fdbd3b7238ce`（已 `--update-baseline`） |
| `runall.py --selftest` | **44/44 DETECTED -> OK** |

本批**没有改一行 native 代码**（改动全在 `apps/android` 的 Kotlin 与文档），MinGW/MSVC 是本树重新
configure + 构建后重跑的，不是引用上一批的数字。

基线：`5afef02b`（rebase 前，基于 `5ae5227b`）与 `6d61c3e6`（rebase 后，schema_rev 24）上各跑过一轮，
下表是 **rebase 后**的数字；rebase 前那轮是 835/0/2、78/78、32/32。

## rebase 到 `6d61c3e6`（schema_rev 24）与两处解冲突

* `SessionClient.kt`：保留 NYCD-154 的**两个组帧器实例**（desktop / camera），两边共用同一套
  `keyframe_superseded` 取证行与同一个 `KeyframeResync` 限频窗口（`onKeyframeDropped(info, streamId)`）。
* **摄像头那一路的 `onKeyframeDropped` 接上了，但只记账、暂不发请求** —— 宿主
  `native/common/src/session/host_runner.cpp:3121` 的 `keyframe_request` 处理器**不看 `stream_id`**，
  一律落到桌面编码器；为摄像头发一条请求换回来的是**一颗桌面 IDR**，摄像头照旧冻着、桌面白吃一颗大包
  （正是本批在修的放大环）。等宿主按 `stream_id` 分派之后再打开（那一处只需去掉提前返回）。
  计数在 `cameraKeyframeDrops`，日志里有 `stream=1` 的 `keyframe_superseded`，一眼能看出它有没有在丢。
* 生成物三件套冲突取 main 版，rebase 后重跑 `runall.py → --update-baseline → --update-lock`。
* 154 把测试夹具 `pkt` 抽成了 `media/MediaPacketFixtures.kt:mediaPacket`（dup 纪律），本批新增用例改用共享夹具。
* 154 的 rebase 把组帧器拆成两个实例，与本批「每路一份状态」是**同一根因的两条修法**，合并后
  两层都在（实例各收一路 + 实例内部按路存状态），互不冲突。

## Needs

1. 真机复验（用户点）：
   * **拖动**：放大到 2x 后双指拖动 —— 视口里任何时刻都不许出现空白/背景色；logcat 里
     `viewport_out … mode=full`，`viewport_mode` 一行在开始拖动时应出现 `full reason=interaction`。
   * **关键帧丢弃**：整场结束后 grep `keyframe_superseded` —— 若还在出现，看 `tail=`：
     `tail=true` 说明大帧的尾巴被链路吃掉（下一步该查宿主/中继的发送队列），`tail=false`
     说明中间丢片；两者都不该再是每秒/每 8 秒一次。
   * 顺手把宿主日志里 `video_send_failures=` 的数发回来（>0 就是"半帧被发出去"的第二条路）。
2. 上一批的 `reports/NYCD-152b.md` §7 三步仍待真机确认（首帧、退避节律、兜底日志）。

## Cost

一条设备线程，墙钟约 100 分钟；Android 全量 ×1、单类 ×6、变异 ×2、native 全量 ×2。

## Lesson

1. **判据的坐标系必须与它描述的事实同源。** 两路视频是两个编码器、两条 frame_id 序列，
   拿一路的水位线判另一路，判掉的永远是"另一路正在拼的那颗关键帧"—— 而 native 实现
   早就把这条写进了头注释，是移植时丢掉的结构，不是设计分歧。
2. **变异要改彻底。** 第一次我只改了水位线的读、没改它的写，于是"全局水位线"这个变异
   并不成立（写还分路），一条该红的用例绿着。**变异不彻底等于没验**，必须让变异体在语义上
   真的等于改前形态。
3. **"空洞"的正确判据是"可视矩形落在手上这一帧的 source 之外"，不是"画面没铺满控件"。**
   黑边是桌面之外的地方，本来就该是背景色；把它算成空洞会让每条用例先假红一次，
   而真正的洞（桌面内那块被露出、却没有像素）反而被淹没。
4. **默认值就是设计。** 裁剪曾经是默认，于是"用户一动手就要等一个往返"成了常态；
   整帧是默认之后，平移在结构上不可能有洞（每个像素都在手里），裁剪退回成一条降级路径。
