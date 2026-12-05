# NYCD-148：WGC 双显卡抓到全黑 / 黑帧没被计到

分支 `fix/NYCD-148-wgc-black`（本地，未 push）。取码基线 `5358f554`。

## Outcome

**两个根因都有结论，其中第一个推翻了任务书的前提；第二个的洞不在"顺序"而在"判据"。**

### 根因 1（推翻前提）：`requested=0` 是对的，本机 WGC 现在就在出真画面

现场日志 `capture_diag backend=wgc_display stage=Adapter requested=0 adapter="NVIDIA GeForce RTX 4050"` 被读成
「设备建在适配器 0，而显示器由核显合成，所以跨适配器拿到黑的 surface」。**在本机实测，这条不成立。**

本机就是现场机（`Get-CimInstance Win32_VideoController`）：`NVIDIA RTX 4050 Laptop GPU` + **`AMD Radeon(TM) 780M`**
（不是 Intel）。我用一个只读的 DXGI 探针（`~/.capy/work/nycd148/probe.cpp`）读出原始拓扑：

```
adapter[0] "NVIDIA GeForce RTX 4050 Laptop GPU" vendor=0x10DE device=0x28E1 luid=00000000:00011165
  output[0] "\\.\DISPLAY1" rect=(0,0)-(1920,1080) attached=1 parent=00000000:00011165 parent_is_same_adapter=1
adapter[1] "AMD Radeon(TM) 780M"                vendor=0x1002 device=0x1900 luid=00000000:0000F7E5   （一块输出都不报）
default_device hr=0x00000000 adapter="NVIDIA GeForce RTX 4050 Laptop GPU"
```

三点推论：

1. `requested=0` 不是写死的 index，也不是枚举顺序撞巧：`MatchOutputAdapter` 命中的是**唯一一块挂桌面的输出**
   （`AttachedToDesktop=1`），而 `IDXGIOutput::GetParent` 给出的父适配器 LUID 就是 0 号那块自己。
   也就是说**改前的实现已经满足「设备建在被采集输出所属的适配器上」**；
2. `CreateDeviceBundle(-1)`（默认设备）在这台机器上同样落在 NVIDIA；
3. 再做一个只读的 WGC 探针（`~/.capy/work/nycd148/wgcprobe.cpp`），把同一个 monitor item 的帧池分别建在
   NVIDIA 设备与 AMD 设备上各抓 1.2 秒：

```
=== wgc attempt adapter_index=0   (NVIDIA)   frames=58 distinct=4  first: mean=241.64 non_black=0.9998
=== wgc attempt adapter_index=1   (AMD)      frames=57 distinct=2  first: mean=241.61 non_black=0.9998
```

两块适配器都出真画面、帧内容还在变（4 个/2 个不同帧）。产品自己的探针（MSVC 构建的 `win_capture_probe`）在
本机同样正常：

```
capture_diag backend=wgc_display stage=Adapter requested=0 adapter="NVIDIA …" vendor=0x10DE device=0x28E1 verified=1 matches=1 reported=0
{"level":"wgc-display","width":1920,"height":1080,"frames":20,"fps":48.17,"non_black_ratio":0.9999,"mean_luma":247.45,"errors":0,"timeouts":0}
{"level":"gdi", … "fps":67.60,"non_black_ratio":0.9999,"mean_luma":247.45 …}
```

所以「跨适配器 → 全黑」在这台机器上**不是**现场那一场全黑的原因。（DXGI `DuplicateOutput hr=0x887A0004` 是真的，
但那是另一件事：桌面复制的合成适配器与输出的父适配器不是同一个，WGC 不走那条路。）

**仍然做了加固**，因为"按枚举序"与"按身份"在克隆投屏/驱动异常时确实是两件事，而这两种情况目前只会表现为"慢"或"永远不变"：

- `native/common/src/media/capture_plan.cpp:44` `PickCaptureAdapter`：命中输出的**父适配器 LUID** 一旦在适配器表里找到，
  就建在那块上（即使它不是枚举出这块输出的那块），`reported_adapter_index` 记录自报位置，`matches` 记录"同一矩形被报了几次"；
  LUID 取不到时退回枚举序并把 `owner_verified` 报成 false（**不假装验证过**）。
- `native/win_media/media_engine.cpp`：`EnumerateOutputRects` 用 `IDXGIOutput::GetParent` 填 `owner_luid`；
  `ReportCaptureAdapter` 在设备建好后拿**真实设备**的 LUID 与输出所属 LUID 比对，不一致另起一行
  `capture_diag ... cross_adapter=1 expected_luid=… device_luid=…`。
- `native/win_media/capture_dxgi.cpp`：重定向之后按「矩形 + 父 LUID」重新定位输出（`ResolveOutput`），
  找不到就如实失败 —— 在别的输出上开复制会把另一块屏的画面当成用户的屏发出去。

### 根因 2：不在"顺序"，在"判据只认一个布尔"

任务书的读法是「静止判据先吃掉了黑帧，判黑器根本没机会看见」。**改前的代码不是这样**：
`host_runner.cpp:1759` 判黑，`:2108` 才做静止判定，判黑本来就在前面（NYCD-133 已经搬过）。

真正的洞：判据只认 `FrameVerdict::UniformBlack` 这一个布尔（非黑占比 ≤ 2%），另外两种"对端没有画面"
**在账上根本不存在**，于是三层指标（`capture_black` / `video_static` / `capture_degraded`）全都可以为 0 而不矛盾。
我用现场形态的假捕获后端、在**未改动的 host_runner** 上跑真宿主（真 TCP、真 SRP、真会话循环），打出来的就是现场那一行：

| 注入的帧 | 改前宿主自己打的 |
|---|---|
| 暗屏（顶部 4.7% 亮带 → 占比过 2% 判据，整屏均值 0.94） | `capture_black frames=0 skipped=0 degradations=0`、`video_static enter`、`video_tx … skipped=22`、`host_state capture_degraded=0` |
| 短缓冲（`NoData`，缓冲装不下一帧） | 同上 `frames=0 / degraded=0`，而且这一帧**被送进了编码器**（`video_tx frames=3`） |
| 真全黑且注入两档阶梯 | 只报 `capture_black degradations=1` + `capture_degraded=1`，**一行 `capture_fallback` 都没有** —— 只"报"不"切" |

修法（`native/common/src/session/host_runner.cpp`）：

- **三档共用一本账**：`UniformBlack` / `NoData|BlankSurface` / 平均 luma ≤ `kUnreadableLumaMean`（12，来历写进
  `black_frame.hpp`）任一命中即「对端没有画面」，同一个连黑计数、同一个 `LadderPolicy::black_frames_to_fallback` 阈值；
- 进黑行带 `verdict=/luma_mean=/non_black=`（只说"黑"分不出"真全黑"与"暗到看不清"，而两者的下一步处置相反）；
- **静止心跳带上实测亮度**：`video_static skipped=… silent_ms=… luma_mean=… non_black=…` —— 现场那一行以后能直接
  回答"对端手里那张图是亮的还是黑的"；
- **连黑到阈值真的降一档**（`fallback_capture("black_frames")`）并补 IDR。现场 GDI 供货正常
  （`capture_level=gdi` 实测 `mean_luma=247.45`），所以降档是**当场就能恢复**的那条路；改前只能等下次会话。
  换级会重建后端（buffer 被释放），所以这一帧立刻作废并 `return`，绝不继续用 `pixels`；
- `NoData/BlankSurface` 帧**绝不送进编码器**（编码器按 `stride×height` 读一整帧，短缓冲那一下是越界读），
  只记账 + 打一行 `capture_unusable`。

### 顺带：把"对端到底有没有画面"接进来了

这是唯一能解释现场全部数字的一环，也解释了为什么三层指标同时为 0：

- 手机那句占位提示的定义在 `apps/android/app/src/main/java/com/nycdesk/app/view/VideoDiagText.kt:21`：
  `PARTIAL：等待远端 H.264 画面（收到完整帧并解码上屏后自动撤掉此提示）` —— **它停在那里就等于对端一帧都没解开**；
- 主机侧三层指标量的都是**自己**的事（采到几帧、跳过几帧、有没有降级），没有一个字提到对端收到了什么；
- 于是最坏的组合成立：会话起来 → 首发帧在媒体通道武装之前丢掉 → 桌面静止 → 静止跳帧一帧都不再发 →
  对端永久黑屏，而主机日志全绿。

新增 `native/common/include/nycdesk/media/peer_picture.hpp`（纯状态机）：只认接收侧自报的**累计**
`video_feedback.recv_frames == 0`（协议 rev 18 就有，Android 每秒发一次，**不改协议**）；老客户端不发反馈 →
行为逐字节不变；连续 2 个样本才动手、两次强制之间 ≥1 秒；命中时打 `video_peer_norecv sent=… recv=0 samples=…
keyframe=1` 并强行发帧 + 补 IDR；收工行补 `video_peer recv_frames=… feedback_samples=… forced=…`。

### `gpu_scale` 那一跳（NYCD-114/136）是否参与

**从现场自己的计数器看，没有。** 判黑跑在 `Acquire` 交出来的那块 buffer 上，而 GPU 缩放生效时交出来的**就是缩放后那张**
（`capture_wgc.cpp` 的 `ReadWithGeometry` → `scaled_reader_.Read` → `buffer_`）。现场 `capture_black frames=0` 因此意味着
"编码器将要吃的那张 1216×684 的图"非黑占比 >2%、且缓冲合法 —— 也就是说缩放那一跳没有把它变黑。
本机探针同样给出 `mean=241.6/247.45`、"每帧都在变"。**结论：gpu_scale 不是那次全黑的原因**；它的读数在改后
（`luma_mean=` / `non_black=`）若再出问题，会被直接看见。

## 红证据（每条断言是怎么变红的）

命令都在 `D:/CapyData/build/nycd148/mingw`（MinGW）与 `D:/CapyData/build/nycd148/msvc`（MSVC）下跑，
原始输出存在 `~/.capy/work/nycd148/evidence/`。

1. **适配器 seam**（`tests/native/capture_plan_test.cpp`，假两适配器场景）
   拍红手法：把 `AdapterIndexForLuid` 临时改成恒返回 -1（= 改前"只按矩形、按枚举序"的行为）。
   ```
   [ RUN      ] capture_plan_pick_follows_output_owner_over_enumeration_order
     FAIL …:139 CHECK_EQ 失败: pick.adapter_index == 1，实际 0，期望 1
   [ RUN      ] capture_plan_pick_follows_measured_machine
     FAIL …:126 CHECK 失败: pick.owner_verified
   用例 12 个，失败 3 个，断言失败 4 处      →  恢复后：用例 12 个，失败 0 个
   ```
2. **三档判据 + 阶梯降档**（`tests/native/host_black_frame_test.cpp`，真 `RunHost`）
   拍红手法：`git checkout -- native/common/src/session/host_runner.cpp`（即改前的产品代码），测试不动。
   ```
   暗屏：capture_black frames=0 skipped=0 degradations=0  + video_static enter + host_state capture_degraded=0
   短缓冲：capture_black frames=0 … degradations=0；video_tx frames=3（坏帧被编码）
   连黑：capture_black degradations=1，无 capture_fallback
   用例 6 个，失败 3 个，断言失败 11 处     →  恢复后：用例 6 个，失败 0 个
   ```
3. **对端没有画面**（`tests/native/peer_picture_test.cpp`）
   拍红手法：把 `PeerPictureGate::Observe` 开头改成 `if (true) return decision;`（判据整条停掉）。
   ```
   FAIL peer_picture_test.cpp:50 CHECK_EQ: first.zero_samples == 1u，实际 0
   FAIL peer_picture_test.cpp:52 CHECK: second.force_send
   … 用例 5 个，失败 3 个，断言失败 8 处     →  恢复后：用例 5 个，失败 0 个
   ```

## 验证（全部在本分支 head 上实跑）

| 项 | 结果 |
|---|---|
| MinGW `ctest` | **73/73**（基线 72 + 新注册 `peer_picture` 一条；新增用例 13 条在这些 ctest 项里） |
| MSVC `/W4 /WX` 全量 | **211/211 目标，0 告警**（`--clean-first` 重建一次 + 增量一次都是 0） |
| MSVC `ctest` | **31/31** |
| Linux（WSL Ubuntu-22.04）`cmake --build --target nycdesk_common` | **exit=0，0 告警/错误**，`libnycdesk_common.a` 30 MB |
| `python protocol/codegen/gen.py --check` | 12 file(s) up to date（schema_rev=22，未动协议） |
| `python tools/ci/runall.py` | **10/10 PASS** |
| `python tools/ci/runall.py --selftest` | **44/44** |
| dup | `dup=16702 cap=16918 headroom=216 ratio=0.014809 input_digest=1d9699b00d6e`（已 `--update-baseline` 刷成新记录，并按 `rules_guard.py --update-lock` 重签；headroom 216 偏黄，见 Needs 4） |

提交顺序：`4ca50dd0` fix（产品 + 用例 + 夹具）→ `66b29505` docs（报告 + dup 基线）→ `906751fd` chore（重签 rules_guard）。
第一次提交后的门禁跑报 `rules_guard FAIL … dup_baseline.json abs_cap 16850 -> 16918` —— 那是**设计如此**：
基线文件的值也在签名单里，改了基线必须重签并写 why。重签后 10/10。

一次偶发红（记录在案）：提交后第一轮 `ctest -j 4` 有一条失败而 `tail` 里那行被截掉、`LastTest.log` 随后被
下一次运行覆盖，**没能留下用例名**。之后连跑三轮（`-j 4`、`-j 4`、`-j 1`）都是 **73/73**，串行那一轮零失败。
按 CREW「只出现一次先记录」，不作为回归处理；下次再见到同样的形态先抓全量输出。

`common_sync` 第一次跑是**红**的（`missing=1`）：新文件 `media/peer_picture.cpp` 没进 `native/win_media` 的手写清单。
这道门禁正是为这种事写的（2026-11-29 的 LNK2019 事故），补进清单后转绿 —— 记在这里是因为"补清单"这个动作本身
就是它要挡的那一步。

## DEFERRED：真机三步验法（只能由用户点，我不碰任何手机）

1. **适配器身份**：宿主机上 `.\win_capture_probe.exe --level wgc-display --frames 30 --out <目录> --no-stimulus`，
   看第一行 `capture_diag … stage=Adapter … verified=1 matches=N reported=M`。
   要求 `verified=1` 且 **没有** `cross_adapter=1` 那一行；若出现 `cross_adapter=1`，把那两行的 LUID 抄回来 ——
   这台机器的输出归属与设备不一致，需要单独排卡。
2. **看不清 → 降档**：全屏播放一段纯黑视频（或让屏幕进息屏）10 秒，同时宿主用默认阶梯（不带 `--capture`）跑。
   要求：`capture_black enter … verdict=UniformBlack luma_mean=0.0`，随后
   `capture_black degraded=1`、`host_state … capture_degraded=1`、**`capture_fallback from=wgc reason=black_frames to=dxgi`（或 `to=gdi`）**。
   对照组：正常桌面静止 30 秒 → 只允许出现 `video_static enter` 与 `video_static skipped=… luma_mean≈240`，不许出现任何 `capture_black`。
3. **对端有没有画面**：手机连上后立刻把 App 切到后台再切回（或中途关一次 Wi-Fi 再开），宿主应在一秒量级打出
   `video_peer_norecv sent=N recv=0 samples=2 keyframe=1`，并持续补帧；手机恢复画面后该行消失，收工行
   `video_peer recv_frames=` 必须 > 0。用不发 `video_feedback` 的老客户端时，这条线**一个字都不许出现**。

## Needs

1. **现场日志里 `fb_rx … recv_frames=` 那几行**（每秒一行）。若都是 `recv_frames=0`，"手机全黑"就实锤在接收侧
   （中继/解码），采集侧到此为止；若是正数，则要回到手机端 `VideoDiagText` 的读数上查解码。
   这一条只有 Captain/用户手上才有。
2. **要不要另开一张卡查接收侧**（中继 + Android 组帧/解码）。我这条判据已经把主机侧该做的自愈做完了，
   但"对端到底收没收到"这件事的下一步不在本线程的路径里。
3. `common/capture_ladder.cpp` 的 `CaptureLadder`（带锁屏豁免、1.5s 防抖、black→fallback 的完整状态机）
   **至今没有产品调用方**（`grep -rn 'CaptureLadder' native/` 只有它自己与注释）。我这次没有把它接进去：
   宿主已经有一条 `fallback_capture`（有 forced 语义、IDR 补齐、日志形状被脚本 grep），再接第二套会让
   "降级到底发生了没有"有两个答案。建议单独一张卡：要么把宿主那条换成它，要么删掉它（连带单测）。
4. `dup` headroom 216（黄）。下一批开工前先抽公共段（本批新增的夹具已经复用了 `tests/support`，没有复制粘贴）。

## Cost

$0.00（`deepseek/deepseek-v4.1-flash-ads`，no_charge 路由）。构建产物在 `D:/CapyData/build/nycd148/{mingw,msvc}`
（约 1.1 GB）与 `~/.capy/work/nycd148/linux-build`（约 200 MB），**都留在设备上**，没往 C: 的 `~/.capy/worktrees` 塞。
主工作区 `D:\MyProg\NYCDesk` 只被 `worktree add` 碰过（几 KB 的 .git/worktrees 记录），没在里面构建、没改、没提交。

## Lesson

**「标签读起来像因果」是最贵的一种误读。** `requested=0 adapter="NVIDIA"` 很容易被读成"设备建在独显、
而内屏归核显"，从而把一整轮修法压在"改选适配器"上；而 DXGI 自己给的父适配器 LUID 说那块屏**就是**独显的，
WGC 用它一帧不缺。现场的三层指标同时为 0、`capture_black frames=0`、`video_static skipped` 一路涨，
只有一种解释：**主机抓的是真内容、桌面静止所以不发、而对端一帧都没解开**。
所以"改之前先把那条日志里的每个字段问一遍它到底是谁报的"比"照着标签推断"值钱得多 ——
`capture_*` 全是主机自报，唯一说对端的那句话在手机上。

**第二个：判据是一个布尔时，它旁边的另外两种失败在账上不存在。** 现场"暗到看不清"与"缓冲不合法"都能让
`capture_black frames=0` 与 `capture_degraded=0` 同时成立 —— 一条 4.7% 的亮带就足以让占比判据放行。
判据要成对（占比管"有多少内容是亮的"、均值管"整体亮不亮"），而且**读数必须进日志**：只打进事件行不够，
静止心跳那一行也得带，因为出事的那些秒里往往一行事件都没有。

**第三个：`CaptureLadder` 写了、测了、注释写了一屏，产品里没有调用方。** 这是 NYCD-133 记过的同一个形态
（`BlackFrameDetector` 唯一调用者产品不走），一年之内第二次。以后看到"某组件已判 X"，先 `grep` 它的调用者。
