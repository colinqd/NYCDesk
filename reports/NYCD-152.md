# NYCD-152 几何第三次复报 + 捏合「固定档位」 + 二次连接黑屏（首帧无 IDR）

## Outcome

分支 `fix/NYCD-152-geom-zoom-idr`（基于 `48bc90b0`，本地提交，未 push、未开 PR）。
真机 **DEFERRED**（没碰任何手机），三步验法与判据在 §7。

三件事各自的根因如下。**其中两件推翻了任务书的假设**，先写推翻的部分，因为它决定修哪里。

### 0. 推翻任务书的两条假设

**(a)「`fit()` 的输入/输出被另一个尺寸覆盖」不成立。** 现场读数那一行是**内部自洽**的：

```
画面 796×1080 · 缩放 1.5x · 已偏移 · 裁剪 591,0 906×1080 → 906×1080 (Normal, 原生像素) · 绘 853×1157 等比 四周黑边
```

`853/1157 = 0.7372`，而 `796/1080 = 0.7370` —— `绘` 的宽高比**就是帧的宽高比**，`frameRect` 的护栏在起作用，
`等比` 这两个字没有说谎。真正的矛盾在**上游**：ack 说这一块是 `906×1080`，解码器却报了这一帧是 `796×1080`。
两者不是同一个形状。而几何把**桌面**宽高比算成 `帧宽高比 × source.h / source.w`
（`RemoteViewport.applySizeFacts`，NYCD-149 起的口径），于是桌面被算成 1.5625 而不是 1.7778：

| 量 | 现场值 | 真值 |
|---|---|---|
| 桌面宽高比 | 1.5619 | 1.7778 |
| 裁剪槽位（视口 1205×2400、1.5x） | 853×1157 | 853×1017 |
| 槽位左边界 | x=557（视口宽 1205 → 右侧被裁掉 205px） | 同左（位置是 pan 的事实） |

用户看到的「画面不全」= 这一帧被摆进一个比它覆盖的桌面块**高 13.8%** 的槽位里，并且右侧出界。

**(b)「捏合被量化到档位」不成立。** 我把真实代码驱动起来量过（临时探针，已删）：
`TouchGestureTracker.zoomStep` 每帧发 `span/lastSpan`，`RemoteViewport.applyPinch` 只做 `scale × factor`
再夹 `[0.5, 4]` —— **没有四舍五入、没有档位表、不是"松手时应用一次"**。40 帧捏合实测 `scale`
1.3195 → 2.2080 连续单调，每帧恰好 ×1.02。
被量化的是**读数**：`geometryLabel` 用 `%.1fx`，于是 1.51 / 1.53 / 1.55 全显示成 `1.5x` ——
"像固定档位"有一半是读数造成的。另一半是下面第 1 条（槽位随 ack 换形状/换尺寸，画面在 ack 边界上换值）。

### 1. 几何：桌面形状不再由「帧 ÷ 裁剪窗口」反推（① + ② 的共同根因）

改法（`VideoGeometry.desktopAspectFor`，`apps/android/app/src/main/java/com/nycdesk/app/view/VideoGeometry.kt:99`）：

* **整帧**（`source.isFull`）：仍是帧的像素说了算（NYCD-149 的现场：ack 把桌面说成主控端渲染区尺寸，
  帧一到当场失效）——`VideoGeometryTest` 那三条 149 用例逐条保住。
* **裁剪帧**：桌面比例取 **ack 声明的桌面尺寸**（`source_width:source_height`，一条消息里的两个数、
  会话内恒定）。理由：`帧 ÷ 裁剪窗口` 把**两条独立消息**（ack 与媒体帧）的误差乘在一起；现场那次
  796 帧配 906 裁剪块就是这么来的。画面的形状仍然只来自帧（`frameRect` 不动），
  所以这条改动**不可能**引入变形，只可能让画面位置/槽位更接近它覆盖的那块桌面。
* `remoteWidth` 同口径（真机上「100%」的密度不再被错的帧宽带偏）。

### 2. 几何要能自我证明（①）

新增 `VideoGeometry.audit()`（同文件 `:170`）与 `frameLocked()`（`:260`），在
`MainActivity.applyVideoGeometry`（`apps/android/app/src/main/java/com/nycdesk/app/MainActivity.kt:4661`）
里**每帧**比较三个东西：算出来的矩形、真正交给渲染器的矩形、这一帧的像素。三条判据：

| 判据 | 不成立时 | 理由 |
|---|---|---|
| 算出来的矩形与帧等比（1e-6） | `video_geom_mismatch reason=aspect` + 改用 `frameLocked` | 护栏被绕过（第三次复报就是没人查这一层） |
| 上交的矩形 == 算出来的（±1px） | `reason=override` + 改用算出来的 | 被别的布局/旧值覆盖 |
| `scale ≤ 1` 时不许超出视口 | `reason=outside` + 改用算出来的 | 没放大却看不见全部，只能是几何错了 |

另加一条**只记不改**的诊断（`logGeomCropMismatch`，`MainActivity.kt:4726`）：
帧与它覆盖的桌面块形状不一致时打 `video_geom_mismatch reason=frame_vs_crop cage=… crop_drift=12.14% frame=796x1080 ack=1920x1080`。
现场那一对数字（796 vs 906）从此在日志里是一行可读的事实，而不是要人从"等比"两个字里推理。

`geometry=` 日志行追加 `|desktop=1.7778|audit=ok`（`MainActivity.kt:5327`）。
**没有开关**：自查永远开，不成立就上锁形后的矩形。

### 3. 读数：缩放显示两位小数（②）

`MainActivity.kt:5290` `缩放 %.1fx` → `%.2fx`。一位小数会把连续变化的倍数折叠成 0.1 一档 ——
用户读到的是"固定档位"，而代码里根本没有档位。

### 4. 首帧：会话开头必发 IDR + 主控端 1 秒兜底（③）

* **宿主**：每个会话的第一拍无条件请求一颗 IDR，绕过闸门，日志 `keyframe_force reason=first_frame_session_start`
  （`native/common/src/session/host_runner.cpp:1645`）。为什么必须有：`--serve` 每场都新建编码器，
  但"新编码器的第一包是不是 IDR"**从来没有判据**盯着 —— 换编码器/驱动、或者编码器从上一场继承了参考帧，
  首包就可能是 P 帧；而对端每场都是干净的解码器（现场 `收帧 30 · 首帧=无`）。
  为什么在这里而不是等对端来要：对端这时还不知道自己缺 IDR（帧还没到过），等它丢几帧再要就是几百毫秒到几秒的黑屏。
* **主控端**：`FirstFrameWatchdog`（`apps/android/app/src/main/java/com/nycdesk/app/media/FirstFrameWatchdog.kt:21`）
  在解码器启动 / 会话开始时武装，**1 秒还没有输出帧**就打
  `first_frame=none reason=no_output_in_1s waited_ms=… frames=… drop_timeout=… drops_keyframe=… decoder=… size=…`
  并发 `keyframe_request`，之后每秒一次；首帧上屏打 `first_frame=ok waited_ms=…` 并撤掉。
  接线在 `MainActivity.kt:4411 watchFirstFrame` / `:4460` / `:4548` / `:4515`。
  为什么按时间判：现场第二种形态是"帧在到、一个 IDR 都没有"（`收帧 30`），这时**没有任何"丢了什么"能当触发条件**。

## 我是怎么让它红的（先红后绿，逐条）

1. **③ 宿主**——先写用例、后改代码。用例 `session_first_frame_idr_on_every_session`
   （`tests/native/viewport_ack_truth_test.cpp:1008`，注册为 ctest `session_first_frame_idr`，
   `native/CMakeLists.txt:429`）连跑**两场**真会话（真 TCP / 真 SRP / 假编码器 + 假捕获后端）。改前实测红原文：

   ```
   FAIL … CHECK_EQ 失败: marks_total == 2，实际 0，期望 2
   FAIL … CHECK_EQ 失败: sessions_with_request == 2，实际 0，期望 2
   FAIL … CHECK 失败: first_log.find(kMark) != std::string::npos
   ```

   加 `first_frame_session_start` 之后 `[ OK ]`；同时断言 `packets ≥ 1`（两场都真有帧流出），
   不接受"没出现某行"被"什么都没跑"满足。
2. **① 桌面比例**——把 `applySizeFacts` 改回帧优先（旧口径）后跑新用例，实测红：

   ```
   现场的数字下生产链路的桌面比例与槽位必须是 16 比 9 的
     expected:<1.7777777777777777> but was:<1.5619327937208733>
   ```

   （同时红掉的还有 149 那两条：`裁剪帧回来之后… expected:<0.8889> but was:<1.7778>` ——
   这正是"改口径会影响谁"的对照，见 §6。）
3. **① 自查**——把 `audit` 的两条等比判据一起短路，实测红：

   ```
   现场矩形 853x1157 对 906x1080 的帧判不成立且锁回帧形
     AssertionError: 13.8% 的宽高比偏差必须被判不成立
   ```

   注：只短路其中一条**不会红**（另一条仍然判 aspect）——那是有意的双保险，两条独立成立才放行。
4. **② 捏合连续性**——`捏合增量逐帧线性且画面宽度连续变化`：40 帧、每帧 ×1.02，断言
   `scale` 严格等于逐帧连乘（1e-12）、画面宽度每帧严格增大、相邻增量之比恒等于手势增量比（1e-6）。
   这条**改前就是绿的**（捏合本来就是连续的）——它守的是"以后不许有人加档位/吸附"。
   真正红的是读数与槽位：读数 `%.1f` 的量化由上面第 3 条（`%.2f`）消除，槽位形状由第 2 条消除。
5. **② 主控端兜底**——`FirstFrameWatchdogTest`（5 条，假时钟）。第一次写完跑出 4 条红：
   我把"没到点"判成了"到点"（删掉 `nowMs < due` 的那一行守卫），修完 5/5 绿 ——
   这一条是**我自己写错、被自己的用例当场抓住**的记录，也证明这些断言在检查东西。

## 验证数字（全部本树实测，2026-12-05）

| 项 | 结果 |
|---|---|
| Android `:app:testDebugUnitTest --rerun-tasks` | **814 通过 / 0 失败 / 2 跳过**（基线 802+2；本批 +12：`VideoGeometryTest` 19→26、新增 `FirstFrameWatchdogTest` 5） |
| MinGW ctest（`build/ci/common-mingw-debug`） | **78/78**（基线 77 + `session_first_frame_idr`） |
| MSVC `CMAKE_BUILD_PARALLEL_LEVEL=2 bash tools/build/build_win_media.sh` | **PASS，零告警**；`ctest build/win_media` **32/32** |
| `python protocol/codegen/gen.py --check` | 12 file(s) up to date（schema_rev=23） |
| `python tools/ci/runall.py` | **10/10 PASS**；dup `ratio=0.01467` cap `17490` **headroom +384**，`input_digest=fc22f8d7b939` |
| `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK** |
| Flutter | 未跑：本批没动 `apps/desktop_ui` |

口径说明：
* MinGW 第一次全量跑时 `host_parent_gone` 红过一次（同时 MSVC 在编、机器满载）；紧接着同一棵树上重跑 **78/78 全过**。
  判为并发负载下的 flake，不是本批改动（该用例与本批文件无交集）。
* 仓库里的 `reports/stage-b-metrics.md` 是 metrics 门禁自动重写的，随基线一起提交。

## 6. 契约变更（要 Captain 认可的一条）

NYCD-149 的用例 `裁剪帧回来之后：槽位按帧收敛，不按 ack 声明的桌面` 里有一段"ack 把桌面说成交付尺寸"：
**`aspectRatio` 现在取 ack 的声明值**（旧口径取帧反推值）。同一条用例里我一字没动的是 149 的底线：

* 画面形状**仍然只来自帧**（`drift == 0`，断言保留）；
* 谎报这件事**必须能被算出来**（新增断言 `VideoGeometry.cropDrift(...) > 1e-3`）。

也就是说：桌面被说错时，画面**不会变形**（149 的目标达成），代价是画面会小一圈（槽位按错的桌面算），
外加一行 `video_geom_mismatch reason=frame_vs_crop`。而现场那种"帧被量错"的形态（796 vs 906），
新口径给出的是**正确**的桌面比例。两种错各自的代价不对称，我选了"宁可小、不许变形、必须留痕"。
若 Captain 认为应当保持"帧优先"，回退点是 `VideoGeometry.desktopAspectFor` 一个函数。

## 7. 真机验收 DEFERRED（三步验法 + 判据，用户自己点，我没碰任何手机）

1. **几何**：连上后把画面捏到 1.5x 左右，看详情抽屉读数：
   * 判据 A：`绘` 的宽高比 == `画面` 的宽高比（读数末段的 `等比` 与 `非等比 x.xx%` 都别再出现非零偏差）；
   * 判据 B：日志 `geometry=` 行里 `|audit=ok`（出现 `video_geom_mismatch` 时把那**整行**发回来，
     它带 `frame= view= draw= src= desktop= crop_drift=`，能直接定位是帧、ack 还是几何算错）；
   * 判据 C：`绘` 的高度 == 桌面内容的高度（1.5x、竖屏 16:9 桌面时 ≈ 视口宽 × 1.5 × 9/16）。
2. **捏合无极**：捏合过程中盯着 `缩放` 读数（现在两位小数）：判据是**过程中出现连续不同的两位小数值**
   （例如 1.23 → 1.25 → 1.27），而不是同一档反复出现；同时 `gesture_out=zoom factor=` 在 logcat 里逐帧出现。
3. **第二次连接**：连上 → 断开 → 立刻再连。判据：**1 秒内出画面**；若 1 秒没出，logcat 必须出现
   `first_frame=none reason=no_output_in_1s …request=keyframe_request`，且宿主侧应出现
   `keyframe_force reason=first_frame_session_start`（会话开头那颗）或随后一颗 `keyframe_force reason=…`。
   两者都没有 = 本修法没覆盖到，把两侧日志发回来。

## Needs

1. **认可 §6 的契约变更**（裁剪帧的桌面比例改为声明优先）。若不认可，回退点只有一个函数。
2. **796 vs 906 这条上游不一致仍需要一次现场复现**：`video_geom_mismatch reason=frame_vs_crop` 会给出
   `frame= ack= src=` 三个数。若是解码器报错尺寸，要在 `VideoDecoder.reportOutputFormat` 那一跳加日志；
   若是 ack 与帧配错（stale ack），要在宿主侧把 ack 与帧号绑起来 —— 两者都不是本批能离线证明的。
3. 真机三步验法（§7）请用户自己点；本线程没碰任何手机。

## Cost

一条设备线程（deepseek-v4.1-flash-ads）。墙钟约 70 分钟，大头是 Android 全量 ×3、MinGW 全量 ×3、
MSVC ×1、门禁 ×3，以及两次变异取证。没有云机器、没有付费外部服务、没碰手机、没碰主工作区。
临时探针（捏合序列量测）与 JVM 崩溃产物（`hs_err_pid39156.log` / `replay_pid39156.log`）已删除，`git status` 无未跟踪文件。

## Lesson

1. **「读数自相矛盾」要先做一次算术，而不是先改代码。** 任务书里"等比与数字矛盾"这句话，
   拆开算一次就发现 `853/1157` 恰好等于 `796/1080` —— 读数没撒谎，撒谎的是它没写出来的那一对
   （帧 796 与 ack 的 906）。第三次复报之所以三轮都没修好，是因为每一轮都在改"哪个字段算形状"，
   没有人把**三个数**摆在同一行里比过。
2. **同一个量由两条消息拼出来，就必须留一条能证明它们不匹配的记录。** 桌面比例 = 帧 ÷ 裁剪窗口，
   这是两条独立消息的比值；它错的时候，画面仍然"自洽"（护栏按帧锁形），所以没有任何断言会红。
   `cropDrift` + `video_geom_mismatch reason=frame_vs_crop` 就是把"自洽但错"变成可观测。
3. **自查的判据要盯输出，不要盯输入。** `audit` 比较的是"真正交给渲染器的矩形"与帧像素；
   这是三轮修法唯一没人看过的一层（也是"修了输入、症状照旧"的机制）。
4. **用户说"固定档位"时，先量一遍再改。** 捏合本来就是逐帧连续的（实测每帧 ×1.02 分毫不差）；
   真正的量化在读数（`%.1f`）和槽位（随 ack 换形状）。把"手感问题"当成算法问题去改，
   会把一个本来正确的乘法改出档位来。
