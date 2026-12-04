# NYCD-128：码率地板按实测重算 + 编码器码率硬上限 + 真拥塞端到端

分支 `fix/bitrate-floor-and-cap`（base `main @ af5834d6`，本地提交，**未 push、未开 PR**）。
head sha = 本文件的提交（`git log -1 --format=%h`）；汇报消息里带同一个值。

---

## 0. 结论

**事项 1（地板）做到了。** 地板改成三档 `≥1600 → 2300`、`900–1599 → 1700`、`<900 → 850`，
边界对齐真实阶梯（1920 / 1280 / 960）与手机竖屏最常见的 1080。**旧表把 1080 判进 400 kbps 是最贵的错**：
实测 1080×608@30 的密集文字页在送达 680 kbps 时 `cer_body=0.436`（将近一半字符错），
真正可读要先到送达 ≈1900 kbps。

**事项 2（硬上限）做到了，但不在编码器里。** 软件 H.264 MFT 的八个 CodecAPI 配置产出**逐字节相同**的
2,013,705 B（20,137 kbps，目标 8000），NVENC 给 1.26×，所以编码器侧没有能咬住的上限。
改成**发送端 1 秒滑动窗口**（`bitrate_budget`）：实测 15 个窗口全部 ≤ 9200 kbps，最高 8747（**1.093×**）；
把上限失效后同一份负载冲到 **23,572 kbps**。

**事项 3（真拥塞）只做到一半，另一半按实测记为不可证。**
限速代理把链路压到 400 kbps 后，画面从 30 fps 掉到均值 3.01 fps、送出 496.6 kbps，放开后 4 秒恢复到
1080 宽 / 30 fps / ≥6400 kbps——**这段能证，且能造红**。
但**自适应控制器的降档在真拥塞下不会发生，也不会被观察到**：三条降档证据在这条路径上全为 0，
且反馈样本本身被同一 TCP 上的视频堵住（40 秒会话只到达 2 个）。见 §3.4，这里不留假断言。

---

## 1. 事项 1：地板表按真实档位重算

### 1.1 前提核对（代码事实）

- 旧实现 `native/common/src/media/adaptive_rate.cpp` 的 `ResolutionBitrateFloor`：
  `0 或 ≥1600 → 1200`、`≥1100 → 700`、`else → 400`。
- 真实阶梯 `kWidthLadder = {1920, 1280, 960}`；主控端 `SetMaxWidth` 可以把目标宽度设成任意值，
  手机竖屏最常见的是 **1080**。1080 < 1100 → 落进 `else` = **400 kbps**。
- 也就是说：**最常遇到的那一档拿到的是最低的地板。**

### 1.2 测量方法（为什么可信）

仪器三层，互相独立：

1. **产品编码器 + 产品解码器**：`tests/hil/gcad0/probe/seq_roundtrip_probe.cpp`
   读 BMP 序列 → `CreateVideoEncoder`（与宿主同一份 `encoder_mf.cpp`）→ Annex-B →
   `CreateVideoDecoder`（与客户端同一份）→ 逐帧与**同一帧的源图**比 Y 平面。
   不用现成的 `mf_encode_probe`/`mf_decode_probe`：它们的激励是 `pattern.hpp` 的色块渐变，测不出文字。
2. **指标口径在 common**：PSNR/SSIM 走 `nycdesk/media/quality.hpp`（与会话端同一条公式）。
3. **文字判据三条**（`tools/bench/layout_quality.py`）：
   - 文字行矩形内 Y-PSNR（矩形来自生成器 `mkdesk.py` 的**真值**，不是检测器猜的）；
   - 墨迹 IoU：行矩形内 |像素 − 行中位数| > 48 视为笔画，算参考与解码的笔画集合 IoU；
   - **Windows OCR（zh-Hans-CN）逐行识别 + 字符错误率**——唯一直接回答「读不读得出来」的证据，
     与被测链路完全无关（不是同一份代码）。
   可读判据：`iou_body ≥ 0.90 且 cer_body ≤ 0.15`。

激励 `tools/bench/mkdesk.py` 生成：`desk1080`（1080×608@30 密集文字页，62 行）、`w1920`/`w1280`/`w960`/`w540`
（四档阶梯）、`desk-scaled`（缩放态，7.3px 字）。全部为**合成**刺激，不采集用户桌面。

### 1.3 表 A：密集 1080×608 页的质量-码率曲线（软编 + 软解）

| 目标 kbps | 实测送达 kbps | iou_body | cer_body | 判定 |
|---|---|---|---|---|
| 200 | 292 | 0.791 | 0.427 | 不可读 |
| 300 | 658 | 0.784 | 0.436 | 不可读 |
| 400 | 680 | 0.784 | 0.436 | 不可读 |
| 500 | 751 | 0.791 | 0.437 | 不可读 |
| 700 | 936 | 0.850 | 0.289 | 临界 |
| 1000 | 1396 | 0.885 | 0.195 | 临界 |
| **1400** | **1936** | **0.915** | **0.121** | **可读** |
| 1800 | 1267 | 0.928 | 0.115 | 可读 |
| 2400 | 1276 | 0.928 | 0.115 | 可读 |
| 源图（不编码） | — | 1.000 | 0.111 | 参考底噪 |

两点必须一起读：

- **可读门槛在送达 ≈1900 kbps**（1400 目标送出 1936 才有 0.915/0.121）。400 kbps 档的 `cer_body=0.436`
  与源图自己的 OCR 底噪 0.111 相比是灾难性的。
- **1800/2400 目标只送出 1267/1276 kbps**：这个内容在 1400 目标之上就已经撞到编码器自己的质量下限，
  再抬目标不再加质量。所以「目标码率」与「实际质量」在高质量段不是同一件事。

### 1.4 表 B：四档阶梯每档在四个目标下的实测

| 档位 | 目标 kbps | 实测送达 kbps | iou_body | cer_body |
|---|---|---|---|---|
| w1920 | 700 | 2593 | 0.920 | 0.103 |
| w1920 | 1400 | 2670 | 0.920 | 0.103 |
| w1920 | 2000 | 2915 | 0.920 | 0.103 |
| w1920 | 2800 | 3728 | 0.920 | 0.103 |
| w1920 | 4000 | 4361 | 0.920 | 0.103 |
| w1280 | 700 | 1674 | 0.920 | 0.120 |
| w1280 | 1400 | 1995 | 0.920 | 0.120 |
| w1280 | 2000 | 2522 | 0.920 | 0.120 |
| w1280 | 2800 | 2880 | 0.920 | 0.120 |
| w1280 | 4000 | 3326 | 0.920 | 0.120 |
| w960 | 700 | 1433 | 0.922 | 0.121 |
| w960 | 1400 | 2076 | 0.922 | 0.121 |
| w960 | 2000 | 2418 | 0.922 | 0.121 |
| w960 | 2800 | 2584 | 0.922 | 0.121 |
| w960 | 4000 | 2616 | 0.922 | 0.121 |
| w540 | 700 | 964 | 0.930 | 0.217 |
| w540 | 1400 | 1298 | 0.930 | 0.217 |
| w540 | 2000 | 1322 | 0.930 | 0.217 |
| w540 | 2800 | 1323 | 0.930 | 0.217 |
| w540 | 4000 | 1338 | 0.930 | 0.217 |

**这张表的不对称必须说清楚**：四档在**每一个**目标下都已是可读（`iou_body ≥ 0.92`），
因为每档的送达码率都被编码器自己的质量下限托在 964–4361 kbps，从来没有低到不可读的点。
所以**逐档的「不可读阈值」在本机量不出来**，各档地板只能由「该档在最低目标下实测送达的码率 ÷ 1.15」外推。
这是外推，不是实测零界点 —— §1.5 的两个数就是这种外推。

另有一个**不是码率问题**的发现：`desk-scaled`（fit-to-window，字高 7.3px）在**任何**码率下都不可读，
连源图自己的 OCR CER 都是 0.97。这是缩放态的字太小，不是码率不足，所以它不进地板推导。

### 1.5 地板值与推导

| 档位（目标宽度） | 地板 kbps | 推导 |
|---|---|---|
| ≥1600（1920 档） | 2300 | 该档最低目标（700）实测送达 2593 ÷ 1.15 ≈ 2255 → 取整 2300（外推） |
| 900–1599（含 1080、1280 档） | 1700 | 密集页实测可读门槛 ≈1900 送达 ÷ 1.15 ≈ 1652 → 取整 1700 |
| <900（960 / 540 及以下） | 850 | 540 档最低目标实测送达 964 ÷ 1.15 ≈ 838 → 取整 850（外推） |

代码：`native/common/src/media/adaptive_rate.cpp` 的 `kFloorWideWidth=1600`、`kFloorMidWidth=900`、
`kFloorWideKbps=2300`、`kFloorMidKbps=1700`、`kFloorNarrowKbps=850`（`adaptive_rate.cpp:35-39`，
分档在 `:55-58`）；边界与单调性由单测钉住（含 1600 / 1599 / 900 / 899 四个边界用例）；头文件文档同步改。

**语义保持不变**：地板仍是「到这儿就停，不许再往下调」的硬底，不是软提示；
`ResolutionBitrateFloor` 只依赖宽度，与内容无关（内容贵的场景由发送端预算与既有降档处理）。

### 1.6 红证据（能造红才留）

- 单测钉住：`tests/native/adaptive_rate_test.cpp` 已按新值重写（部分用例改基到实测值，
  例如「实测的 80%」用 4000→3200，因为 2000 的 80% 已低于新地板）。`adaptive_rate` 21/21 通过。
- **反证**：把常量改回 `1600/1100 + 1200/700/400`，同一套单测产生 **50 行 FAIL**；
  改回实现值后 21/21 全绿。

---

## 2. 事项 2：编码器码率硬上限

### 2.1 测量：编码器侧没有任何能咬住的旋钮

负载：不可压缩噪声 `noise1080`（1080×608@30），`--bitrate 8000`，软件 `H264 Encoder MFT`。

| 配置 | 实测 |
|---|---|
| PC-VBR | 20,137 kbps（2,013,705 B，**逐字节相同**） |
| PC-VBR + max=target | 同上（逐字节相同） |
| CBR | 同上 |
| CBR + buffer | 同上 |
| Quality=20 | 同上 |
| Quality 模式 q=30 | 同上 |
| MinQP 35 | 同上 |
| MinQP 45 | 同上 |
| 先设 rate control 再 BEGIN_STREAMING | 34,343 kbps（更差） |
| 硬件 NVENC（target 8000） | 10,110 kbps = **1.26×** |

读回证明旋钮**存进去了**却没被遵守：`encoder_mf rate_ctrl_readback mode=1 max_kbps=12000`
（读回是永久改进，留在 `native/win_media/encoder_mf.cpp`）。
结论：软件 MFT 在不可压缩内容上无视目标码率，硬件编码器也超 1.15×。**上限必须由发送端兜。**

### 2.2 实现：发送端 1 秒滑动窗口

- 新文件 `native/common/include/nycdesk/media/bitrate_budget.hpp` + `native/common/src/media/bitrate_budget.cpp`：
  1 秒滑动窗口，放行条件 `窗口内已放行字节 + 本帧估计 ≤ 目标 × 115% / 8`；
  `kBudgetOvershootPercent=115`、`kBudgetWindowMs=1000`、`kBudgetWindowEntries=240`；
  单帧大于整个窗口额度时，只允许在窗口为空时放行（否则死锁）。
- 接线 `native/common/src/session/host_runner.cpp`：`Encode` 之前 `TryAdmit`，`drain_encoded` 之后 `Commit`，
  `apply_adaptive` 里 `SetTargetKbps`；每 30 次拒发打一行 `video_budget refused=`。
- **拒发不算拥塞证据**（刻意的）：把预算拒发喂给自适应曾导致 428 kbps / 1 fps 的螺旋下降。
  拒发是「内容比目标贵」的本地事实，不是链路问题。

### 2.3 表 C：硬上限实测（绿）

`tools/test/e2e/video_bitrate_cap_e2e.sh`，同一份不可压缩负载：

| 指标 | 数值 |
|---|---|
| 窗口数 | 15 |
| 全部 ≤ 9200 kbps（1.15×8000） | 是 |
| 最高窗口 | **8747 kbps = 1.093×** |
| 帧率 | 30.0 fps |
| 拒发日志 | 5 行 |
| 判定 | `PASS` / `RESULT: PASS` |

同一脚本在 `desk-scaled` 场景下也过：30 fps、8.3 Mbps、1 次拒发。

### 2.4 红证据（这一步差点又是假的，记下来）

1. 第一次想把闸门短路：`if (false && !TryAdmit(...))` → MSVC `/WX` **C2220 编译失败**，
   而脚本用的是**上一次构建的旧二进制**，于是打印了新二进制的 PASS。**假绿**。
2. 第二次改 `bitrate_budget.cpp`，但常量 `kBudgetOvershootPercent` 实际在**头文件**
   `bitrate_budget.hpp:37`（同一行还有一次用量匹配，替换断言没拦住），`.cpp` 没变，
   又跑了一遍旧二进制 → 又是 PASS。**第二次假绿**。
3. 第三次改头文件 `115 → 10000`（上限失效 100 倍），重新构建（零告警）再跑：

```
FAIL 有窗口超过 1.15×：23572.5 11097.4 12779.5 12786.0 12621.7 12769.3
RESULT: FAIL
```

改回 115、重新构建、重跑：15 个窗口全部 ≤ 9200、`RESULT: PASS`。

**教训（写进报告而不是只写在心里）**：红证据必须先证明「跑的是新二进制」——
本次两次假绿的共同点都是「构建失败或被跳过后脚本照常跑」。
以后造红一律先 `grep` 一下二进制里的常量或用构建时间戳确认，再跑断言。

---

## 3. 事项 3：真拥塞端到端

### 3.1 为什么要新造一个代理

`--max-recv-kbps` 实测不咬（预算 2 Mbps、实收 3.8 Mbps），`--drop-video-rate` 是发送前丢帧
（tx==rx、客户端 lost=0）——两者都绕过了「链路写不出去」这件事本身。
所以用 `tools/test/e2e/throttle_proxy.py`：宿主与客户端之间的**真实按字节限速** TCP 转发，
支持运行时改速率（`--rate-file`），不重启进程、不断连接，才能测到恢复路径。

代理自身的坑（都已修并验证）：`buffer_ms` 初始化顺序、`handle` 名字遮蔽、连上后 5 秒超时、
以及「付不起整块就丢」导致 600 kbps 只跑出 788 kbps 的死锁——现在是 `take_up_to` 发部分块。

### 3.2 表 D：真拥塞 → 恢复（绿）

`tools/test/e2e/video_congestion_e2e.sh --rate-kbps 400 --release-at 14 --receive-sec 30`

| 断言 | 数值 | 结果 |
|---|---|---|
| A1a 限速窗口均值 fps ≤ 12 | **3.01** | PASS |
| A1b 均值 kbps ≤ 1.6×限速（640） | **496.6** | PASS |
| A2a 放开后连续 3 行 ≥25 fps 且 ≥6400 kbps | 用时 **4 s** | PASS |
| A2b 恢复 ≤ 40 s | 4 s | PASS |
| A3 最后一帧 BMP 尺寸=1080、非全黑 | FRAME_OK=1 | PASS |

逐秒轨迹（`video_live`）在限速期间是 0.8–10.9 fps / 197–1406 kbps，放开后一行之内回到 30.0 fps / 8520 kbps。
`target_kbps` 全程保持 8000 —— 没有任何一档被自动降下来（这正是 §3.4 的事）。

### 3.3 红证据

| 反证 | 做法 | 观察到的红 |
|---|---|---|
| A1a/A1b | `--rate-kbps 0 --expect clean`（同一套测量、不限速） | 均值 **29.32 fps / 7717.8 kbps** → 若照抄 A1 判据即假 |
| A2a/A2b | `--release-at 40 > --receive-sec 25`（一直不放） | `recovery: -1s` → A2a/A2b FAIL |
| A3 | 同上（整段没恢复） | `FRAME_OK=0` → A3 FAIL |

**顺带一个必须记的错**：这个脚本原先的 `check()` 用 `[ "$condition" = "1" ]` 比字符串，
而所有调用传的是**表达式**，于是**每条断言恒红**——之前几轮 5 条 FAIL 里有一部分是脚本自己造成的。
已改成 `eval`。这也说明**「红」本身要先验**：一个永远红的检查不比假绿更安全。

### 3.4 不可证的部分：自适应降档在真拥塞下不发生

这是本线程最重要的负面结论，按实测写清，不留断言。

**现象**：限速到 400 kbps 的 14 秒里，`adaptive step=` 一次都没有。

**三条降档证据的实测值（全部为 0）**：

| 证据 | 字段 | 限速期间实测 |
|---|---|---|
| 客户端序号跳空 | `lost_frames` | 0 |
| 发送队列积压 | `queue_messages` | 未达 ≥2 |
| 因队列满丢帧 | `dropped_stale_in_window` | 0 |
| 通道拒收 | `ChannelStats::send_rejected` | **恒为 0** |
| 发送被阻塞时长（本次新增插桩） | `tx_blocked_us` | **0 ms** |

**根因（两次猜测被实测推翻后才定下来）**：

1. 第一次猜「发送阻塞在写 socket」——插桩 `blocked_ms=` 后为 **0**，不成立。
2. 第二次猜「通道拒收」——`send_rejected` 用差分接进 `feedback_gate` 后仍为 **0**，不成立。
   （这条接线已按「造不出红的断言就删」的规矩**删掉**，只留下失败记录。）
3. 真正的原因：**反馈样本到不了**。40 秒会话里宿主只收到 **2 个** `adaptive` 样本，
   且都判成 `sample_ignored reason=rx_idle submitted=0`。客户端回报与它所描述的视频
   **挤在同一条 TCP 流上**，视频把链路塞满时反馈排在自己后面，
   到达时窗口差分早已失去意义（`submitted=0`、`lost=0`）。
   控制器看不见拥塞，不是判定规则写错，是**遥测被饿死**。

**这条留成缺陷而不是断言**：要修得给反馈通道单独优先级（或独立的 pacing/带宽估计），
那是协议与调度层的改动，超出本线程任务书范围。DELETE 掉 `blocked_send_ms` 判定分支，
保留 `blocked_ms=` 诊断量——它正是「不是阻塞」这个结论的证据。

复现命令：

```bash
bash tools/test/e2e/video_congestion_e2e.sh --rate-kbps 400 --release-at 14 --receive-sec 30 \
  --scene ~/.capy/work/nycd-128/desk-scaled --expect congestion
grep -c '^adaptive '      ~/.capy/work/nycd-128/e2e-congestion/host.log   # 2
grep 'sample_ignored'     ~/.capy/work/nycd-128/e2e-congestion/host.log   # reason=rx_idle, blocked_ms=0
grep '^video_live '       ~/.capy/work/nycd-128/e2e-congestion/host.log   # 30 → 0.8–10.9 fps
```

---

## 4. 没做到的 / DEFERRED

| 项 | 状态 | 原因 |
|---|---|---|
| 自适应在真拥塞下降档 | **未实现，不可证** | 反馈样本被视频堵在同一条 TCP 上（40 s 只到 2 个），三条证据全 0；见 §3.4 |
| 各档「不可读零界点」的实测 | **外推** | 四档在任何目标下都被编码器质量下限托在可读区，测不到零界（§1.4） |
| 缩放态（7.3px 字）可读性 | **不是码率问题** | 源图自身 OCR CER 0.97，任何码率都不可读 |
| MSVC ctest 的一次红 | **并发干扰，非代码** | 与事项 2 的 e2e 同时跑时出现一次 `Errors while running CTest`；单独重跑 28/28。具体用例未留（`LastTest.log` 被重跑覆盖） |
| `dup` 基线刷新 | **未做，交 Captain** | 门禁提示 `--update-baseline`，但基线是跨线程共享状态，本线程不动 |

---

## 5. 验证数字（本轮实测）

| 检查 | 命令 | 结果 |
|---|---|---|
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug -E local_input` | **66/66 通过** |
| MSVC 构建 | `bash tools/build/build_win_media.sh` | 零告警（`/W4 /WX`） |
| MSVC ctest | `ctest --test-dir build/win_media` | **28/28 通过**（单独跑；并发下出现过一次红，见 §4） |
| 门禁 | `python tools/ci/runall.py` | **10/10 通过** |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED → OK** |
| dup | 同上输出 | ratio=**0.014334** / cap=15582 / headroom=**692** / tokens 14890/1038793 / `input_digest=c7ce36aac1ff`（基线 `02531d888d1b`，**代码变了故不可比**，门禁判 stale 不报警） |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 个文件最新（schema_rev=22、messages=49、errors=31） |
| 地板单测 | `adaptive_rate_test` | 21/21 |
| 预算单测 | `bitrate_budget_test` | 6/6（新增套件） |
| 硬上限 e2e | `tools/test/e2e/video_bitrate_cap_e2e.sh` | PASS，最高 8747 kbps = 1.093× |
| 真拥塞 e2e | `tools/test/e2e/video_congestion_e2e.sh` | PASS（A1a/A1b/A2a/A2b/A3） |

新增/改动的测试套件数：MinGW ctest 65 → **66**（`bitrate_budget`）。

---

## 6. 改动文件清单

**产品代码**

- `native/common/src/media/adaptive_rate.cpp`、`native/common/include/nycdesk/media/adaptive_rate.hpp`：地板三档 + 推导注释
- `native/common/include/nycdesk/media/bitrate_budget.hpp`、`native/common/src/media/bitrate_budget.cpp`（新）：发送端 1 秒滑动窗口硬上限
- `native/common/src/session/host_runner.cpp`：预算接线、`video_budget refused=` 日志、`tx_blocked_us` 诊断量
- `native/win_media/encoder_mf.cpp`：`rate_ctrl_readback` 读回（永久诊断改进）
- `native/common/CMakeLists.txt`、`native/win_media/CMakeLists.txt`、`native/CMakeLists.txt`：新文件与探针目标登记

**测试与工具**

- `tests/native/adaptive_rate_test.cpp`：按新地板重写（含反证记录）
- `tests/native/bitrate_budget_test.cpp`（新）：6 个用例
- `tests/hil/gcad0/probe/seq_roundtrip_probe.cpp`（新）：序列往返质量探针
- `tools/bench/mkdesk.py`、`tools/bench/layout_quality.py`、`tools/bench/win_ocr.ps1`、`tools/bench/run_floor_sweep.sh`（新）
- `tools/test/e2e/throttle_proxy.py`、`tools/test/e2e/video_bitrate_cap_e2e.sh`、`tools/test/e2e/video_congestion_e2e.sh`（新）

**未改**（按任务书禁区）：`dup_baseline.json`、`rules.lock.json`、`reports/stage-b-metrics.md`、
用户主工作区 `D:\MyProg\NYCDesk`、运行中的宿主（端口 7812）。
