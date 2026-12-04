# NYCD-125：边缘拖动变糊 + 变清楚慢

分支 `fix/blur-on-motion`（base `main @ 5f8cfa01`，本地提交，**未 push、未开 PR**）。
本文件同时放在仓库 `reports/NYCD-125.md` 与 `~/.capy/drive/captain-captain/reports/NYCD-125.md`。
head sha = 本报告所在提交（`git log -1 --format=%h -- reports/NYCD-125.md`），汇报消息里也给了。

所有现场数据都是在本 worktree 里重建的 `nycdesk_host.exe` / `nycdesk_client.exe`
（`bash tools/build/build_win_media.sh`，MSVC `/W4 /WX` 零告警）上抓的，宿主一律
`--profile test --identity-dir <独立目录> --instance-dir <独立目录> --settings-file <独立目录>`
+ `--echo-only`（不建注入后端）。**用户正在跑的 7812 那个宿主一次都没碰**，也没往真实桌面注入过任何输入：
"拖动"的载荷用 `--stimulus-seq` 合成（宿主根本不建捕获，桌面一个像素都没读）。

---

## 0. 结论一句话

**这段糊 100% 来自 (a) 码率目标被砍成该分辨率档的地板，而砍它的判据本身是错的**——
旧判据把「编码器本来就没想发满目标码率」当成「链路塞不下」，于是在**零丢包的回环链路上**、
在只有一个光标在动的画面上，把 8000 kbps 直接降到 1200 kbps（缩放时到 400），而升档条件
（实测 > 目标×1.15）在被目标封顶的编码器上**永远不成立**，所以降下去就再也上不来。
分辨率档位 (b) 与帧率 (d) 在这次现场一次都没动过；客户端陈旧帧 (c) 是 49ms，不是主因。

---

## 1. 归因数字（真链路实测）

### 1.1 抓取方法

```bash
# 宿主：隔离档位 + 合成载荷（不读真实桌面、不建注入后端）
nycdesk_host.exe --profile test --identity-dir <tmp>/id --instance-dir <tmp>/inst \
  --settings-file <tmp>/host-settings.json --require-code ABCD12 \
  --listen 127.0.0.1:0 --print-port --video --bitrate 8000 --fps 30 --print-state --echo-only \
  --stimulus-seq <tmp>/stim/<载荷>
# 客户端：真 TLS 1.3 + 真 SRP，每秒回一条 video_feedback
nycdesk_client.exe --host 127.0.0.1 --port <port> --code ABCD12 --peer-tls-pin <pin> \
  --receive-sec 12 --stats-interval 2 [--viewport-rect ...]
```

脚本在 `~/.capy/work/nycd-125/run.sh`（`STIM=cursor|window|pan|static|noise`），载荷由
`mkstim.py` / `mknoise.py` 生成。每次运行的完整宿主/客户端日志在 `~/.capy/work/nycd-125/run/<tag>/`。

四种载荷对应四种现场动作：

| 载荷 | 像什么 |
|---|---|
| `static` | 什么都不动（对照） |
| `cursor` | **边缘拖动时的真实形态**：桌面基本不动，只有一个 64×64 的光标在滑 |
| `window` | 拖一个窗口（400×300 在动） |
| `pan` | 整帧每帧平移 8px = 每个像素都在变（可视区在滑、滚动一屏文档） |

### 1.2 修前（`main @ 5f8cfa01` 的控制器）

| 场景 | 链路事实（宿主/客户端两侧） | 控制器干了什么 | 判定 |
|---|---|---|---|
| `e1_static` 8s | — | `adaptive sample_ignored reason=static_state`，**0 次 step** | 静止路径是对的（11-30 那条修在） |
| `e2_cursor` 12s | `video_tx bytes=360776` / `video_rx bytes=360250`（**99.86% 到达**）、`lost=0`、`dropped=0`、`send_queue=0`、`fps=30.2`、`gap_p95=47ms` | `video_live kbps=230 target_kbps=8000` → **`adaptive step=bitrate from=8000 to=1200 reason=rate measured_kbps=232`** + `adaptive floor=1200`，之后 10 秒**没有任何 recover** | **(a) 成立，且是误判**：链路一个字节没丢 |
| `e3_pan` 12s | `tx 5396399` / `rx 5383940`（**99.77%**）、`lost=0`、`fps=30.3` | `8000→3844→2588→(recover)3075→1859`，四步、来回抖 | **(a) 二次证实**：需要 4845 kbps 的载荷被判成"链路只有 4845" |
| `e4_zoom` 14s（带可视区） | `viewport crop=270,270,540x270 out=540x270 apply_ms=25`；客户端 `viewport_switch latency_ms=49` | 缩放后立刻 **`adaptive step=bitrate from=8000 to=400 reason=rate measured_kbps=380`**；同一块区域的 IDR `video_keyframe bytes=1256`（前一颗 13062） | **(a) 直落地板**；(c) 只有 49ms，不够解释"清楚得慢" |

四者占比（按这次现场的数据）：

| 假设 | 是否发生 | 数字 |
|---|---|---|
| (a) 码率被砍 → 量化加重 | **是，唯一的一条** | 8000 → 1200（廉价内容）→ 400（缩放后）；1080p@30fps 下 0.129 → 0.019 → **0.0064 bpp** |
| (b) 分辨率档位被砍 | **否** | 所有 run 里 `width_target` 恒为 1080（或 0=未上报），`adaptive step=resolution` 0 次 |
| (c) 客户端 upscale 陈旧帧 | **否**（作为"主因"） | 可视区上报 → 新几何帧 **49ms**（宿主侧 crop 落地 25ms） |
| (d) 帧率被砍 | **否** | `fps_target` 恒 30，`fps=30.0–30.4` 全程 |

### 1.3 「码率目标到底 bind 不 bind」——单独量了一次

这是判 (a) 强度的关键：如果 MF 软编根本不看目标码率，把 8000 改成 400 就不会让画面变糊，
那就得重新归因。同一份载荷（`pan`，整帧在变）改 `--bitrate` 各跑一轮：

| 载荷 | `--bitrate` | 实测 `video_live kbps` | 结论 |
|---|---|---|---|
| `pan` | 8000 | 4845（内容需要这么多，没顶到目标） | 目标不是瓶颈 |
| `pan` | 1200 | 1225–1516 | **目标 bind**：被压到 ~1.0×，每像素比特少了 3.2–3.9× |
| `noise`（满屏随机，最坏情况） | 8000 | **40000** | 软编有质量地板，超出目标的 5× 也不肯再降质 |
| `noise` | 1200 | **39886** | 同上，target 对不可压内容不 bind |

所以：**普通桌面内容（文档、窗口、滚动）在目标被砍时会真的变糊；只有不可压内容才会顶穿目标。**
而用户在拖动时看到的正是前者。

### 1.4 「清楚得慢」的那一半

旧控制器升档要「实测 > 目标 × 1.15」且连续 3 秒。编码器被 `target_bitrate_kbps` 封住之后
实测最多等于目标，**那个条件永远不成立**——`e2`/`e4` 里 10 秒内 0 次 recover step，
`e3` 里那一次 recover 是内容瞬间顶到 3075 > 2588×1.15 的偶然。更糟的是 `peer_peak_kbps_`
每降一步就被覆盖成"当前目标"（`adaptive_rate.cpp` 旧 163 行），于是升档上限
（峰值×80%）跟着当前目标往下走，降到 400 时上限就是 400 —— **数学上不可能升回去**。

---

## 2. 改了什么

口径按任务书：**降档只认拥塞证据；升档 3 秒一档不变；「变清楚」用撤销降档 + 请求 IDR，
不靠缩短 AIMD 窗口。** 一行新开关都没加，改法是**删判据**。

| 文件 | 改动 |
|---|---|
| `native/common/src/media/adaptive_rate.cpp` | ① 删掉 `kDegradeRatioPercent` / `kImproveRatioPercent` 两条比值判据；`OnFeedback` 现在只看一个量：本窗口有没有拥塞证据（有→`Degrade` 一档，没有→`Improve`）。② `Degrade` 开头加"没有证据就一帧不降"的闸。③ `peer_peak_kbps_` 从"每步覆盖"改成只记**最高**那次失败。④ 新增 `RestoreResolution(now_ms)`。 |
| `native/common/include/nycdesk/media/adaptive_rate.hpp` | 头注释第 2 条按现场改写；`OnFeedback` 的第 4 个参数由 `lost_frames` 更名 `congestion_evidence`（含义从"客户端报的丢帧"扩成"本窗口的拥塞证据条数"）；新增 `RestoreResolution` 与 `last_evidence_`。 |
| `native/common/src/media/feedback_gate.cpp` / `.hpp` | 证据从两条扩到三条：客户端序号跳空 / **发送队列 ≥2 条**（与 `host_runner` 丢帧判据同一口径，旧的是 ≥1）/ **本端因队列满丢帧 ≥3 帧/秒**（新增字段 `dropped_stale_in_window`）。三条取最大。 |
| `native/common/src/session/host_runner.cpp` | ① `frames_dropped_stale` 的窗口差分进 `gate_input`；`sample_ignored` 日志多打 `stale=`。② 可视区上报时 `RestoreResolution()`，真的改了就补一行 `adaptive step=resolution … reason=viewport`。 |
| `tests/native/adaptive_rate_test.cpp` | 21 例（原 17）。两条旧用例的**前提**被现场推翻，改喂"同样的低实测 + 拥塞证据"，断言（降级顺序、地板、升档上限）一条没删，见 §3.1。新增 4 条（净 +4：17 → 21）。 |
| `tests/native/feedback_gate_test.cpp` | 10 例（原 7）。新增 stale 门槛、队列门槛、静止态优先三条。 |
| `tests/native/viewport_ack_truth_test.cpp` | 新增 `viewport_clear_budget_report_to_full_frame`：上报可视区 → 按新几何编码的那一帧 ≤300ms。 |
| `native/CMakeLists.txt` | 为上面那条注册 ctest `viewport_clear_budget`（用例名不含 `viewport_ack_truth`，不单独注册就等于"注册了但一条都没跑"）。 |
| `reports/stage-b-metrics.md` | 门禁 `metrics` 自己重跑出来的（+37 行代码，复用率 69.4% → 69.5%），不是手改。 |

**300ms 这个数怎么来的**：宿主侧 `viewport crop … apply_ms=25`（上报到裁剪落地），
客户端 `viewport_switch … latency_ms=49`（上报到收到新几何帧）。产品承诺取 300ms：
30fps 下一拍 33ms，预算给到 9 拍，既覆盖真机上的 RTT/重传，又不是"钉死一拍"的脆断言。
在**没有拥塞证据**的链路上，目标恒在 8000，一颗 1080p IDR（60–120 KB）0.12–0.24 s 就能走完，
所以这个上限在健康链路上有结构性的余量；链路真的窄时它做不到——这一条写进 §5。

---

## 3. 红证据（每条新断言都造过红）

| # | 断言 | 怎么造的红 | 红了什么 |
|---|---|---|---|
| R1 | `adaptive_rate_low_sample_alone_does_not_degrade` | 把 `OnFeedback` 尾部换回旧的两条比值判据，并去掉 `Degrade` 开头的证据闸 | `adaptive_rate_test.cpp:107` `CHECK !Feed(...,232,...,0)` ×7，`target().kbps == 8000u 实际 400`，`fps == 30u 实际 10`，`width == 1920u 实际 960`（**18 处**）——完整复现了现场：廉价内容被打到底 |
| R2 | `adaptive_rate_recovers_without_overshoot` | 同上（旧的升档条件） | 15 处：`Feed(实测=目标)` 永不升档、`width` 停在 960 |
| R3 | `adaptive_rate_peak_does_not_follow_the_descent` | 只把 `peer_peak_kbps_` 改回"每降一步覆盖" | 9 处：`kbps > 2400u` 不成立，第二次失败的峰值把上限压到当前值 |
| R4 | `adaptive_rate_viewport_restores_resolution` | 让 `RestoreResolution` 直接 `return false`（空操作） | 5 处：`width == 1080u 实际 960`、`reason == "viewport"` 不成立 |
| R5 | `feedback_gate_stale_drops_need_a_burst` / `..._single_queued_message_is_not_backlog` | 把 `kStaleDropEvidenceFrames` 3→1、`kQueueBacklogMessages` 2→1 | 3 处：`lost_evidence == 0u 实际 1/2` —— 证明门槛真的在筛 |
| R6 | `viewport_clear_budget_report_to_full_frame` | 把用例的帧率从 30 改成 2（500ms 一拍） | `viewport→新几何帧 用了 500 ms（预算 300）`，`CHECK elapsed_ms <= 300ull` |

R1–R2 是同一次改动（旧的 `OnFeedback` 就是那两条判据），失败用例名分别是
`adaptive_rate_low_sample_alone_does_not_degrade`、`adaptive_rate_degrades_fps_then_resolution`、
`adaptive_rate_recovers_without_overshoot`、`adaptive_rate_peak_does_not_follow_the_descent`、
`adaptive_rate_loss_reason_is_distinguishable`、`adaptive_rate_floor_never_exceeds_configured_bitrate`
（共 49 处断言失败）——**6 条用例同时红，说明覆盖是重叠的，不是一条断言在撑场面。**

每一条造红之后都从备份还原并重编，工作树里 `grep -rn "RED-125" native tests` 为空（见 §5.1）。

### 3.1 两条旧用例的口径变更（不是删断言）

- `adaptive_rate_low_sample_degrades_bitrate_first` → **改名并加料**
  `adaptive_rate_low_sample_alone_does_not_degrade`：原来是"喂 192 kbps 就该降到地板"，
  现在把同一份低实测拆成两段——**没有证据 → 一个数都不许动；有 3 条丢帧证据 → 才降到地板**。
  断言（`last_from/last_to/last_floor_hit/fps/width`）全部保留，多了一条反向断言。
- `adaptive_rate_floor_stops_degrade_and_is_reported` → **改名** `adaptive_rate_floor_caps_bitrate_under_backlog`：
  原来靠"低实测"走到地板并断言"帧率不许掉"；现在帧率**会**掉（有积压时那是设计），
  断言改成"码率一步都不许低于 1200"+"确实 drop 到 10fps"+"`last_floor_hit()` 为真"。
- `adaptive_rate_floor_never_exceeds_configured_bitrate`：多了一条"有证据时只让帧率、不让码率"。
  少了的那条 `CHECK(!Feed(...))` 换成同义的"无证据时不变"，覆盖没少。

这两条的前提是 Captain 2026-12-03 现场推翻的（"喂不饱是编码器的问题，不是链路的问题"），
改的是前提不是门槛；门禁阈值与 `rules.lock.json` 一个字节没动。

---

## 4. 绿数字

修后同一批载荷、同一套命令（`f2`/`f3`/`f4`）：

| 场景 | 修前 | 修后 |
|---|---|---|
| `cursor`（边缘拖动形态） | 8000→1200，10s 无恢复 | **0 次 step**，`target_kbps=8000` 恒，`kbps=233` |
| `pan`（整屏在动） | 8000→3844→2588→3075→1859，抖 | **0 次 step**，`target_kbps=8000`，`kbps=4855` |
| `zoom`（可视区切换） | 8000→400 | **0 次 step**；`viewport_switch latency_ms=49 first_after_ms=3` |

测试与门禁（本 worktree、`5f8cfa01` + 本分支改动）：

| 项 | 命令 | 结果 |
|---|---|---|
| MinGW 单测 | `cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug && ctest --test-dir build/ci/common-mingw-debug --output-on-failure` | **65/65 passed**（42.6s） |
| MSVC 构建 | `bash tools/build/build_win_media.sh` | **零告警**（`warning` 行数 0，`/W4 /WX`），`nycdesk_host.exe` / `nycdesk_client.exe` / `nycdesk_ffi.dll` / `win_capture_probe.exe` 全在 |
| MSVC 单测 | `ctest --test-dir build/win_media --output-on-failure` | **28/28 passed**（98.0s） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**；`dup ratio=0.014387 threshold=0.03 cap=15523 headroom=635`，`input_digest 5fd55f66f912`（与基线 `b70b5e2a4e73` 不同 → ratchet 判 stale、不报警，按要求**交合并者刷基线**，我没跑 `--update-baseline`） |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| 协议 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=22, messages=49, errors=31)` |

按用例名核对过真的跑了（不是只有 `ok`）：

```
./build/ci/common-mingw-debug/nycdesk_tests.exe --filter=adaptive_rate   → 用例 21 个，失败 0
./build/ci/common-mingw-debug/nycdesk_tests.exe --filter=feedback_gate   → 用例 10 个，失败 0
./build/ci/common-mingw-debug/viewport_ack_truth_tests.exe --filter=viewport_clear_budget → 用例 1 个，失败 0
ctest -N 里能看到 viewport_clear_budget（Test #57），不是只躺在二进制里
```

Flutter / Android / Go：**本批没有一行 Dart / Kotlin / Go 改动**，因此没跑那三套
（`git diff --stat` 只涉及 `native/` 与 `tests/native/`）。这不是"应跑未跑"，是不适用。

---

## 5. 遗留 / 异议

### 5.1 真机确认：DEFERRED

我接管不了用户的手机，所以**"用户真的看到了不糊"未验证**。已做的替代：真宿主二进制 +
真客户端二进制 + 真 TLS/SRP + 真 `video_feedback` 上行，只有"拖动"是合成载荷。
让用户验的三步：

1. 手机连上（同今天那次：空 pin + 配对码），停在**适应窗口**，先别放大。
2. 用一个手指把画面往边缘推，让视口跟着走 3–5 秒，然后**停手**——看画面是否**全程都是清楚的**（不是先糊再慢慢回来）。
3. 再双击放大到 1:1，慢慢平移；再缩回。**验收判据**：全程没有"由清晰变模糊"的瞬间；
   被控端宿主日志（`nycdesk_host.exe` 的控制台）里**不应出现任何 `adaptive step=`**。
   如果出现了，把那行连同前后 5 行发我——它现在只可能因为真拥塞（队列/丢帧）才出现。

### 5.2 发现但**没修**的两件事（要 Captain 拍板）

1. **MF 软编的 `peak_vbr` 不是硬上限。** 满屏随机内容、`--bitrate 8000`（max 12000）下实测
   **40000 kbps**，`--bitrate 1200` 下 **39886 kbps**（§1.3）。也就是说弱链路上唯一真正
   减少字节的手段是**降分辨率/帧率**，码率目标只能管到普通内容。
   影响：`host_runner` 里"按 1.5× 给 max"的假设对不可压内容不成立，链路上会出现远超目标的
   突发，靠发送队列丢帧兜底。要修就得碰 `encoder_mf.cpp` 的 VBV（`CODECAPI_AVEncCommonBufferSize`
   等），属于编码器调参，会改变画质/延迟的整体手感 —— 不在本单范围，**报给 Captain 定**。
2. **地板表把 1080 宽判成 540p 档（400 kbps）。** `ResolutionBitrateFloor(1080) = 400`
   （分界是 1100），而手机竖屏的可视区宽度正好是 1080 —— 产品最常见的那一档落在了最小的地板上
   （`e4` 里 `adaptive floor=400 … width_target=1080`）。改口径会动 Captain 2026-11-30 定的
   三个数（`adaptive_rate_floor_values_by_resolution` 钉着 `1099 → 400`），**没动**。
   现在它的杀伤力被本单削掉大半（没有拥塞就不会降到地板），但真拥塞时 1080 宽只剩 400 kbps 仍然太狠。

### 5.3 已知风险 / 边界

- **恢复步长仍是 3 秒一档 ×1.25**（按任务书，不缩短窗口）。从 400 爬回 1200 要 4 步 ≈ 12 秒，
  但那只会发生在**真拥塞打到底**之后；健康链路不再降档，也就不存在"等它变清楚"。
  升档上限仍是"最高那次失败峰值×80%"（既有用例 `..._caps_at_eighty_percent_of_peak` 钉着），
  所以**经历过一次真拥塞后，上限永久是 6400**（8000×0.8）。这是保留旧语义的代价，不是回归。
- **队列门槛从 ≥1 提到 ≥2**：与 `host_runner` 的丢帧判据对齐，避免"一条 IDR 正在写"被当成积压
  （一颗 1080p IDR 约 141 条消息）。这条改动降低了敏感度，靠的是新加的 stale-drop 证据补回来；
  在回环上**没能做出真拥塞**（`--max-recv-kbps` 实测不咬：预算 2 Mbps、实收 3.8 Mbps；
  `--drop-video-rate 15` 是发送前丢帧，tx==rx，客户端 `lost=0`），所以"真拥塞仍然会降档"
  只有单测证据，没有端到端证据。**这是本轮最大的一条空白**，建议下一批用真手机 + 限速路由验一次。
- **`Resolution` 降档路径没有删。** 任务书说"能证明没有正当理由就删"。我没能证明：
  在码率目标可能被编码器无视（§5.2 第 1 条）的前提下，降分辨率是唯一真的减少字节的手段，
  删掉它会让弱链路彻底收敛不了。改成"只在发送侧看得见的拥塞证据下才降 + 用户一上报可视区就撤销"。
- 用户主工作区 `D:\MyProg\NYCDesk` 全程只读；没在里面构建、没跑 flutter、没 stash/rebase；
  `7812` 上的宿主与用户桌面上的输入一个都没碰。
- 本 worktree 收尾时按 CREW 删掉（分支 `fix/blur-on-motion` 与该提交留在主仓库里）。
