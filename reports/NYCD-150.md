# NYCD-150：WGC 路径出黑帧 + 客户端对未知推送误判失败

分支 `fix/NYCD-150-wgc-black-push`（本地，未 push）。取码基线 `ca2606ca`。

## 结论先讲

1. **B（1220 字节）推翻了任务书的定性**：它不是 147/148/149 新增的推送，**是一条视频关键帧的
   0 号分片**（20 字节媒体包头 + 1200 字节载荷）。客户端代码与 `5358f554` **逐字节相同** ——
   它一直不会容忍媒体分片，改前只是靠「回包赢得竞速」侥幸通过。修法按任务书要的方向做了：
   **未知消息 = 跳过并计数，永不 Internal**；只有「action 对得上、字段解不出来」才算坏回包。
2. **A（WGC 黑帧）在本机复现不出来**，而且我实测证明 `gpu_scale` 这条快路在这台机器上是好的
   （见 §2 的六组数字）。我改的是**「三层指标全绿而画面全黑」的成因本身**，两条，都能先红后绿：
   - 判黑看的是**源帧**，而 CPU 缩放把要发出去的 pixels 换成了另一块内存；缩放器交出全 0
     时源帧有内容 → `capture_black frames=0`、`capture_degraded=0`、对端全黑。
   - 按需 IDR 的闸门在**静止桌面**上永久闩死：旧判据 `frames_since_idr < 30` 在静止桌面上恒成立，
     于是对端每秒一次的 `keyframe_request` 全被压成 `keyframe_suppressed reason=backoff`
     —— 对端一旦没收到首帧就**永远**黑，而主机侧指标全绿。
3. 现场那个「WGC 采集只有 1 fps」的直接成因我**没有**在真机上定位到（本机 WGC 稳在 30/s）。
   §7 给两条「现在好了没有」的判据，其中一条专门分辨它是哪一类。

## 1 取证：1220 字节是什么

本机复现（真宿主 + 新 CLI，回环、明文）：

```
$ nycdesk_client.exe --host 127.0.0.1 --port 35850 --code ABCDEF --insecure-plaintext --count 3
srp_ok method=srp6a group=rfc5054-2048 role=client
{"event":"session.start",...}
client: 探针回包无法解码（1220 字节）
```

在 `client_runner.cpp:1635` 的失败分支临时打印前 24 字节（**取证后已删除**，`git diff` 为空）：

```
TEMP hex size=1220 media=1: 02 00 01 00 00 00 00 00 00 00 42 00 00 00 00 00 00 00 00 00 00 00 00 01
```

按 `protocol/schema/protocol.toml` 的 `[media.header]`（小端、20 字节）解开：

| 字段 | 值 |
|---|---|
| version | 2（= `kProtocolVersion`） |
| kind | 0 = Video |
| flags | 0x0001 = Keyframe |
| frame_id | 0 |
| frag_index / frag_total | 0 / 66 |
| timestamp_ms | 0 |
| stream_id / display_id | 0 / 0 |
| 载荷前 4 字节 | `00 00 00 01`（Annex-B 起始码，随后 `67` = SPS） |

`media::LooksLikeMediaPacket()` 对它返回 1。66 片 × 1200 ≈ 79 KB —— 与同一会话里宿主自己打的
`video_tx frames=1 bytes=77621 keyframes=1` 对得上。

**谁发的、为什么新客户端不认识**：宿主在会话一建立就无条件发首帧（`must_send` 里
`video_tx_frames == 0` 那一项）。CLI/桌面壳的 count 模式（回声/预检）只认
`UnlockServiceState` + 5 种 JSON 推送白名单，**命中不了就 `return Status::Internal`**
（`client_runner.cpp` 改前 1627–1636）。`git diff 5358f554 ca2606ca -- client_runner.cpp` 为空，
所以"新客户端不认识"这句话不成立：它从来就不认识；`5358f554` 那次是在回包（~10 ms）先到的情况下
跑完的，**竞速**而已。NYCD-148 的无条件首帧 / `peer_norecv` 强制发送让视频更早出现，竞速输掉。

## 2 A：本机实测（为什么这里不是"gpu_scale 坏"）

现场机就是本机（NVIDIA RTX 4050 + AMD 780M，显示器挂 NVIDIA）。全部用 `ca2606ca` + 本轮改动前的
产物实测：

| 测量 | 命令 | 结果 |
|---|---|---|
| WGC 探针（不走 gpu_scale） | `win_capture_probe --level wgc-display --frames 60` | `fps=49.62 mean_luma=239.91 non_black=0.9998 timeouts=0` |
| 产品 WGC + gpu_scale，1216×684 | `frame_pipeline_probe --level wgc-display --gpu-scale --out-width 1216 --frames 60` | `capture_diag ... stage=gpu_scale status=ready src=1920x1080 out=1216x684`、`geometry_frames=60 timeouts=0 p50=18ms ceiling=47.4fps` |
| 产品宿主 WGC 1216×684（软编）→ 客户端解码 | `host --capture wgc --video --max-width 1216` + `client --receive-sec 3 --save-frame` | `video_rx frames=83 fps=27.4 decode_errors=0`，落地 BMP `1216x684 mean_luma=241.24 non_black=0.9996` |
| 同上，**硬件编码** | `host --encoder auto` | `encoder_choice requested=auto actual=mf_hardware`，BMP `1216x684 mean_luma=241.72` |
| 整帧 1920×1080 | `host --capture wgc`（不降规格） | `video_rx frames=74 fps=18.4`，BMP `mean_luma=235.17` |
| 连续 10 次会话后是否饿死帧池 | `--serve`，8 次 count=1 再收一段 | `capture=27~30/s`（10 次 `capture_diag stage=ready`），无退化 |

**所以「WGC + gpu_scale 产出黑帧」在这台机器上不成立。**现场的黑必须是别的成因，而我能证明的是
**判据看不见它**。两条机制如下。

### 2.1 机制①：判黑看源帧，发出去的是另一块内存

`host_runner.cpp` 的判黑点在几何处理**之前**，看的是 `capture->Acquire` 交出来的源帧；而 CPU
缩放（`frame_scaler->Scale`）会把 `pixels` 换成 `scaled_frame.data` —— **两块不同的内存**。
缩放器交出一块"尺寸正确、内容全 0"的缓冲（未初始化的目标 buffer / HALFTONE 目标 DC 没配好 /
GPU 读回失败后填零）时：源帧有内容 → `capture_black frames=0`、`capture_degraded=0`、
`video_static` 一切照常，**对端拿到纯黑**。这就是"三层指标全绿而画面全黑"。

（GPU 快路 `capture_delivered` 不在此列：那条路上 `pixels` 仍是 `frame.data`，判过的就是发出去的。）

### 2.2 机制②：按需 IDR 的闸门在静止桌面上永久闩死

旧判据（`request_idr_gated`）：

```cpp
const bool still_losing = frames_since_idr < 30ull &&
                          last_on_demand_idr_us != 0 && video_tx_frames > 0;
```

静止桌面上 `video_tx_frames` 停在 1–2，`frames_since_idr` **永远是 1** → `still_losing` 恒成立
→ 对端每秒一次的 `session.keyframe_request` 全部 `keyframe_suppressed reason=backoff`。
对端只要没收到首帧（丢包、解码器起步失败、组帧超时），它**永远**恢复不了：Android 的占位
「PARTIAL：等待远端 H.264 画面」停在那儿，而主机侧 `capture_black=0 / capture_degraded=0 /
video_peer recv_frames=104`（104 是"组好的帧"，不是"解出来的画面"）。

**这是"帧数少"这个不可观测量的误用**：帧数少的两种成因（画面没变 / 对端没收到）处置**相反**。

## 3 先红后绿（红证据原文）

### 3.1 B：`echo_probe_skips_media_and_unknown_pushes`

夹具在**回包之前**注入一条真媒体分片（1220 字节，`PackMediaHeader` 生成）+ 一条未知 JSON 推送。
改前：

```
client: 探针回包无法解码（1220 字节）
echo_probe_push: status=Internal probes=3 media=3 unknown=3
  FAIL ...echo_probe_test.cpp:349 CHECK_EQ 失败: static_cast<int>(status) == static_cast<int>(Status::Ok)，实际 6，期望 0
[  FAILED  ] echo_probe_skips_media_and_unknown_pushes（1 处断言失败）
```

改后：

```
client: 本轮跳过非回包消息 media=3 known=0 unknown=3
echo_probe_push: status=Ok probes=3 media=3 unknown=3
[       OK ] echo_probe_skips_media_and_unknown_pushes
```

**线上端到端**（同一台真宿主、同一条命令，改前/改后）：

```
改前：client: 探针回包无法解码（1220 字节）
改后：client: 本轮跳过非回包消息 media=4 known=1 unknown=0
      {"client":"done","sent":3,"received":3,"ordered":true,...,"skipped_media":4,"skipped_unknown":0}
```

### 3.2 A-机制②：`idr_gate_static_desktop_does_not_latch_forever`

现场形态：对端每秒请求一次、共 9 次，桌面不动、对端一帧没收到。改前（判据照抄旧逻辑）：

```
  tick=0 verdict=Backoff
  ...（tick=1..8 同）
  FAIL ...idr_gate_test.cpp:93 CHECK_EQ 失败: allowed == 9，实际 0，期望 9
  FAIL ...idr_gate_test.cpp:94 CHECK_EQ 失败: backoff == 0，实际 9，期望 0
[  FAILED  ] idr_gate_static_desktop_does_not_latch_forever（2 处断言失败）
```

改后 9 次全 `Allow`，6/6 绿（雪崩防线那两条对照用例仍要求 `Backoff`/`Merge`，见 §4.2）。

### 3.3 A-机制①：`host_black_frame_scaler_output_is_judged_before_encode`

真跑 `RunHost`（真 TCP、真 SRP、真会话循环），捕获后端交**有内容的棋盘**，缩放替身交**全 0**。
把新判据临时关掉（`if (false && pixels_scaled ...)`）后：

```
  acquires=31 host_state=[host_state capture_level=wgc capture_degraded=0 encoder=none]
  capture_black=[capture_black frames=0 skipped=0 threshold=8 degradations=0]
  video_tx=[video_tx frames=3 bytes=2700 keyframes=1 ... skipped=28]
  FAIL ... CHECK 失败: !line.empty()          （capture_scale_black 这一行根本不存在）
  FAIL ... CHECK 失败: Field(line, "src_luma") > 30
  FAIL ... CHECK_EQ 失败: capture_degraded == 1，实际 0，期望 1
  FAIL ... CHECK 失败: HasLine(run.log, "video_scale disabled=1")
[  FAILED  ] host_black_frame_scaler_output_is_judged_before_encode（5 处断言失败）
```

改后：

```
host: 缩放后端交出全黑帧（源 luma=127.2，输出 luma=0.0），本次会话不再缩放
  host_state=[host_state capture_level=wgc capture_degraded=1 encoder=none reason=scale_black]
  capture_black=[capture_black frames=0 skipped=0 threshold=8 degradations=0]
  video_tx=[video_tx frames=3 ... skipped=27]
  scale_black=[capture_scale_black frames=1 src_luma=127.2 sent_luma=0.0 sent=32x32 verdict=UniformBlack level=wgc]
[       OK ] host_black_frame_scaler_output_is_judged_before_encode
```

注意 `capture_black frames=0` 依然成立 —— 那正是机制①：源帧是好的。新的账在 `capture_scale_black`。

## 4 修法

### 4.1 B：`native/common/src/session/client_runner.cpp`

- `:1641-1672` 回包判别的失败分支改成三分类：`LooksLikeMediaPacket` → `skipped_media`；
  `LooksLikeUnlockServiceState`（新，`protocol_dispatch.hpp:512` 用一个判别键问"action 是不是
  unlock_service_state"）→ 真坏回包，`Internal` + 明确文案；其余 → `skipped_unknown`
  （前 3 条打 size，之后只计数）。**永不因未知消息整轮失败。**
- `:1571-1577` 超时行带 `media=/known=/unknown=`；`:1689-1693` 收工前一行"本轮跳过…"；
  `:1698` `session.done` 增 `skipped_media/skipped_unknown`。
- 原来那 5 条 JSON 白名单保留为 `skipped_known_push`（"好东西存在"的断言用它）。

### 4.2 A-机制②：`native/common/include/nycdesk/media/idr_gate.hpp`（新）+ `host_runner.cpp:1550-1591`

判据提成纯函数 `DecideIdrRequest()`：

- `Merge`：距上一颗被答应的 IDR < 500ms（雪崩防线的速率窗口，原样保留）；
- `Backoff`：`frames_since_idr < 30` **且**对端自报的 `recv_frames` 自上一颗 IDR 之后**涨了**
  （= 证据：这颗 IDR 到了，还是很快要下一颗）；
- 其余 `Allow`。没有证据（老客户端不发反馈）时不退避，只把节奏放到 1s
  （`kIdrNoEvidenceRepeatUs`）—— 对端发来的 `keyframe_request` 本身就是"我没有画面"的唯一出口，
  把这条信号按"没有证据"丢掉，代价是对端永久黑屏。
- `host_runner` 新增 `peer_recv_at_last_idr`（`:449`），在**答应**一次请求时记下当时的对端累计值。

雪崩防线的两条对照断言仍在：`idr_gate_backs_off_when_idr_was_delivered_and_still_needed`、
`idr_gate_merges_within_window`。

### 4.3 A-机制①：`native/common/src/session/host_runner.cpp:2133-2180`

送编码器之前，若 `pixels_scaled`（这一帧的 pixels 被缩放器换过），对**最终 buffer** 再判一次：

- 不可读（`UniformBlack`/`NoData`/`BlankSurface` 或 `luma <= kUnreadableLumaMean`）→
  `capture_scale_black frames= src_luma= sent_luma= sent=WxH verdict=`（每 5s 一行）+
  `host_state ... capture_degraded=1 reason=scale_black`；
- **自愈**：`video_scale disabled=1 reason=black_output`，本次会话不再缩放
  （`scale_disabled` 同时关掉 `want_resample` 的几何请求与 CPU 缩放那一跳），退回整帧发送；
- 这一帧不送编码器（黑帧进编码器只会让对端多一张黑图）。

`capture_scale_black` 与 `capture_degraded` 的语义都写进了注释：为什么必须落在最终 buffer 上、
为什么自愈是"停用缩放"而不是"换捕获级别"（GDI 也走同一个 CPU 缩放器）。

## 5 验证（本分支的自报数字）

| 项 | 命令 | 结果 |
|---|---|---|
| MSVC `/W4 /WX` 全量 | `NYCDESK_WIN_MEDIA_BUILD_DIR=D:/CapyData/build/nycd150/msvc bash tools/build/build_win_media.sh` | `告警行数 0`，`PASS` |
| MSVC ctest | `ctest -E local_input`（`D:/CapyData/build/nycd150/msvc`） | **31/31 通过**（其中 `idr_gate` 是本轮新增的一条；其余 30 条是原集合） |
| MinGW ctest | `cmake --build --preset common-mingw-debug && ctest -E local_input` | **77/77 通过**（83.87s，与基线 77 同数） |
| 新增用例确实跑到 | `nycdesk_tests --filter=idr_gate` / `nycdesk_tests --filter=echo_probe` / `viewport_ack_truth_tests --filter=host_black_frame_scaler` | `6 个/2 个/1 个` 用例全 OK（按名字核过，不是"只有 PASS"） |
| 协议生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=23, messages=51, errors=31)` |
| 门禁 | `python tools/ci/runall.py` | 见 §6 |
| 门禁自检 | `python tools/ci/runall.py --selftest` | `SELFTEST 44/44 DETECTED -> OK` |

## 6 门禁与 dup

```
PASS dup [pass] ratio=0.014715 threshold=0.03 files=786 tokens=17060/1159361 cap=17390(ratio) headroom=330
     blocks=10 ratchet[stale] input_digest 4d19cbc66ff8 → fe67fc176df4
PASS boundary files=154 violations=0
PASS common_sync common=73 win=72 excluded=4 missing=0 stale=0
PASS contract checks=29 files=11 schema_rev=23
PASS scancode / secret leaks=0 / trustpin violations=0 / authgate unlisted=0
PASS metrics reuse=0.6988 (min 0.6) dup=0.014715 platform_loc=30987
PASS rules_guard files=2 keys=50 changed=0 added=0 removed=0
```

- **10/10 通过**，dup `headroom=330`（> 200，绿色）。
- `ratchet[stale]`：`input_digest` 变了（代码变了），本轮不报警。**合并者提交前需要
  `runall.py --update-baseline` 把 17060 写成新基线并重签 `rules.lock.json`** —— 这一步我留给你，
  因为它是合并动作的一部分（与 NYCD-148 的 `chore: 重签` 同一条）。
- `reports/stage-b-metrics.md` 是门禁自动重写的产物，我已 `git checkout` 还原，不混进本提交
  （它的变化里还夹着 Android 侧的漂移，不是本线程改的）。

## 7 真机验收 DEFERRED（不碰手机）+ 两行判据

**DEFERRED**：我没有安装任何 APK、没有 adb、没有读任何手机日志。用户自己按下面两步看。

判据只读两行，一行来自探针、一行来自宿主：

**第 0 步（先分清是哪一类）**：宿主照旧用 WGC 起，**不要**加 `--capture gdi`。

```bash
# ① 采集这一级本身有没有出帧（与产品同一份代码，但**不走** gpu_scale、不限速）
win_capture_probe.exe --level wgc-display --frames 60
#   期望：{"level":"wgc-display",... "frames":60,"fps":>40,"non_black_ratio":>0.99,"mean_luma":>200,"timeouts":0}
#   若这里就是 mean_luma 很低 / timeouts 很多 → 问题在采集级，不在产品管线（把这一行发我）

# ② 产品这条路：会话里 grep 这四行
#   host_tick ... capture=<N>        ← N 应≥25（30fps 下）。长期 ≈1 说明帧池在饿死
#   capture_scale_black ...          ← 出现＝缩放器把好画面弄黑了（新账），会自动停用缩放
#   video_scale disabled=1           ← 自愈已发生（画面会回到整帧发送）
#   keyframe_suppressed reason=backoff total=  ← 与 keyframe_force reason=UserRequest 交替出现才算正常；
#                                                只有 suppressed 一路涨 = 对端要不到 IDR
```

**「现在好了没有」的判据（手机端）**：画面出现，且宿主日志里
`capture_scale_black` 不出现、`keyframe_suppressed` 不再单调上涨。

三条已知的「指标绿但画面黑」的形状，本轮之后各有自己的一行（以前它们全都不可见）：

| 形状 | 以前 | 现在 |
|---|---|---|
| 缩放器把好画面弄黑 | `capture_black frames=0`、全绿 | `capture_scale_black ... src_luma>30 sent_luma<=12` + `capture_degraded=1` + 自动停用缩放 |
| 对端黑屏、每秒请求 IDR | `keyframe_suppressed reason=backoff` 一路涨 | 每秒最多一颗 IDR 真的发出去（`keyframe_force`） |
| 会话通道上的媒体分片 | 客户端整轮 `Internal` | `本轮跳过非回包消息 media=N` |

## 8 没做到的 / 没验证的

1. **现场「WGC 采集 1 fps」的直接成因未定位**。本机 WGC 稳在 27–30/s（含连续 10 次会话、跨分辨率、
   硬件编码）。要么现场是"静止桌面 + WGC 无新帧"（这本身是正常语义，`capture=1` 就是它的样子），
   要么帧池真的在饿死。这两者用 §7 的 ① 一步就能分开：探针也低 = 饿死；探针 40+ 而宿主 1 = 宿主侧。
   **下一步建议**：用户下次复现时保留宿主 stderr（`capture_diag`/`capture_fault` 都在那儿），
   以及 `host_tick` 那一行（`tx_blocked_us`/`tick_max_us` 能区分"主循环被阻塞"与"真的没帧"）。
2. **「对端有没有画面」的判据用的是组好的帧数（`video_feedback.recv_frames`），不是解出来的画面数**。
   现场 `video_peer recv_frames=104` 与手机黑屏并不矛盾：那是 104 个组好的帧，可能一个都解不开。
   要根治得给 `session.video_feedback` 加一个"解出/上屏帧数"的可选字段（schema_rev 24）——
   **这是扩协议，我按 CREW 不动，报你拍板**。在此之前，§4.2 的改动让"对端要 IDR"这条已有的信号
   不再被吞，能覆盖现场这一类的恢复路径。
3. **真机端到端 DEFERRED**（§7）。
4. 桌面壳那条 `TIMEOUT: 超时：握手/心跳/IO 未在约定时间完成`：FFI 的 `connect/connect_ex`
   （非常驻）走的正是 §4.1 修的回声路径，同一个根因**可以**解释；常驻视频路径在本机是通的
   （74 帧、`decode_errors=0`）。要坐实需要桌面壳 stderr 里的一行 `client: ...`
   —— 那行现在会带"跳过 media/known/unknown"三个数，正好能一眼分辨。
5. 取证用的临时 hex 打印**已删除**（`git diff -- client_runner.cpp` 里没有它）。

## 9 复现环境（留给下一个人）

```
worktree  C:/Users/DHL/.capy/worktrees/jam_01M92D9ND3CHBNJW3E3F577EY4/repo
构建      D:/CapyData/build/nycd150/msvc（MSVC /W4 /WX）、repo/build/ci/common-mingw-debug（MinGW）
宿主      nycdesk_host.exe --listen 127.0.0.1:35850 --require-code ABCDEF --allow-input
          --insecure-plaintext --video --capture wgc --fps 30 --bitrate 1700 --serve --profile test
          --identity-dir C:/Users/DHL/.capy/work/nycd150/id --instance-dir .../inst
客户端    nycdesk_client.exe --host 127.0.0.1 --port 35850 --code ABCDEF --insecure-plaintext
          --count 3（→ 复现 B）/ --receive-sec 3 --save-frame f.bmp（→ 度量画面亮度）
```

宿主进程是自己起的，收工时按 `host_instance pid=` 精确停掉（没有 kill 任何别人的进程）。
