# 决策台账（coord/decisions.md）

> 状态：`已定`（lead 有权直接执行，用户可否决）｜`待批`（必须用户签字后才能推进）
> 规则：任何 `待批` 项未定前，相关主体工作只能做**不依赖该决策**的部分。

| # | 事项 | 状态 | 决定 / 选项 | 理由与影响 |
|---|---|---|---|---|
| **D-001** | 是否给仓库建 git 基线 | **已定（13:30 用户批准并执行）** | 已 `git init -b main` → 基线提交 **`b4465df`**（工作树 clean，pack 2.17MiB）；`.gitignore` 增补 `reports/evidence/p1-hil/capture/*.bmp`（与 gcad0-local 同源同画面）与 `.screenshots/`；`core.autocrlf=false`。**提交权归 lead 独占**：执行体不得 `git reset/checkout/clean/stash`，不得改 `.gitignore` | 双写者 + 无版本控制 = 覆盖不可恢复；今天已发生多次同文件交叉写。任何回滚以基线为锚点 |
| **D-002** | P1-4 TLS 选型 | **已定（13:32 用户批准 A）** | **A：Windows 客户端用 Schannel（OS API）；SRP-6a 在应用层（TLS 通道内）做，不做 TLS external PSK；Linux TLS 随 P2 另选（mbedTLS/GnuTLS）；`reports/p1-4-spike.md` 正名为 `reports/stage-p1-tls-spike.md`；安全报告必须写明偏离 D8 的理由与残余风险（PSK 不验、Linux 未验、证书链两道校验在产品侧补）**。计划 D8/§P1-4 需按下方修订文本替换原文 | 计划 `DOC/plan/P1-implementation-tasks.md:310` 明文禁止 SChannel，但本机出网不可达（github/pypi 失败）使 vendored mbedTLS 不可执行；Schannel 已实测 TLS 1.3 握手成功（`0x00002000` / TLS_AES_128_GCM_SHA256）。选 A 的代价是「每平台一份 OS TLS」，必须由「SRP 在 common、协议栈一份」来抵消架构分裂风险，并在外部评审时主动披露 |
| **D-003** | 写者边界 | **已定** | 按 `README.md` §3 执行；`protocol/**`、`native/**`、`server/**`、`tests/**`、`tools/ci/**`、`docs/**` 归 workbuddy；`reports/evidence/p1-hil/**`、`tools/hil/android_probe/**`、`reports/stage-p1-hil.md`、`reports/stage-p1-android-baseline.md` 归 trae；`coord/**` 归 lead | 两流已交叉写 `tools/hil/`、`reports/evidence/`、`build/`；无 git 下这是唯一低成本隔离手段 |
| **D-004** | G-CAD-0 唯一结论报告 | **已定** | **`reports/stage-c-gcad0-realtime.md`（13:10 轮）为唯一 G-CAD-0 结论**；`reports/stage-p1-hil.md` 改为「整机链路验证」口径，引用前者，不再下 G-CAD-0 判定；两处 fps 差异必须标轮次/时间 | 现有两份报告对同一验收项给不同数字（50.06/71.00/28.20 vs 48.44/70.71/39.32），读者无法判断哪份为准；G-CAD-0 只应有一个 PASS/FAIL |
| **D-005** | 环境表更新 / 范围是否扩张 | **已定（13:32 用户批准：范围不变）** | P1 范围**不变**：Flutter/Android 产品壳仍属 P2；本次只把 `D:\flutter`、Android SDK/NDK/真机登记为「P2 已解锁前置」，并在 `status.md` 记录实测事实，不改 P1 任务矩阵 | 计划 §0.3 写「Flutter/Android 全无」，实测二者均存在（Flutter 3.29.3、Android SDK+NDK+真机）；若据此扩张 P1 范围，会在 P1 尾巴重新制造 P0 的「范围过大」死因 |
| **D-006** | spike 报告命名 | **已定** | 保留 `reports/p1-4-spike.md` 内容，但须补/改名为 `reports/stage-p1-tls-spike.md`（计划 §P1-4 指定路径），两文件不得各写一套结论 | 计划要求「spike 结论必须落在 `reports/stage-p1-tls-spike.md`」；文件名不符会让 G1 检查对不上账 |
| **D-007** | P1-5 与 P1-4 主体顺序 | **已定** | **P1-5（媒体编码管线）优先于 P1-4 主体**；P1-4 只先做 SRP-6a 纯算法（RFC 5054 附录 B 向量），不依赖 TLS 库 | 「可联调 Demo」= E1–E6，其中 E3（1080p30 画面）是唯一能证明产品存在的一条；loopback 演示按 D2 允许 `--insecure`。SRP 可并行且不依赖选型裁决，先做算法不吃亏 |
| **D-008** | 429 限流后的产能 | **已定（告知）** | workbuddy 的 teammate 曾全部 429 失败，13:21:57 已恢复 1 个 **QA teammate `qa-delta`**；新增产能**只准用于证伪/复核**，不再派开发；可并行的只读验证仍优先转 trae | 单点串行会把 P1-2/P1-5 的关键路径串成一条；qa-delta 13:25 的 FAIL 报告证明「独立证伪」这条路立刻就能产出真问题（F-5） |
| **D-009** | 监督节奏 | **已定（13:32 用户选 ①）** | 每 30 分钟自动快照：跑 `coord/check.ps1 -Hours 1`（含证据复算），**只在有变化/红项/新报告时**更新 `status.md` 并向用户≤5 行汇报；无变化只回一行。任务仅在工作时段内有效（今日 22:00 截止），需要更久时由用户续期 | 决定 lead 的检查频率与通知方式 |
| **D-010** | qa-delta 5 项发现的处置 | **已定** | 优先级 **F-5 > F-3 > F-2 > F-1 > F-4**，全部由 workbuddy 修（文件均在 WB 域）；修完各贴原始命令输出。**F-5 未修前，P1-2 不算收口、D-6 不算关闭**。qa-delta 只做复核，不接手修 | F-5 是当前唯一 P1：契约声称的「3% 可靠下界」在 910p 会破 0.025 地板，属「测试写得比结论窄」；F-3 会让审阅者把解锁后的真桌面证据误读为锁屏截图，直接损害 G-CAD-0 的可信度；F-2/F-4 是报告口径与证据留痕，不影响当前结论但会被外部评审抓 |

---

## 已批复（2026-11-23 13:32）

| # | 批复 |
|---|---|
| D-001 | 建 git 基线 → 已执行，`b4465df` |
| D-002 | 条件接受 Schannel（选项 A） |
| D-005 | P1 范围不变 |
| D-009 | 每 30 分钟自动快照 |

> D-003/D-004/D-006/D-007/D-008/D-010 由 lead 按职权执行；如不同意，随时否决并回滚。

---

## 附：D8 / §P1-4 修订文本（待并入计划，用户签字后生效）

> 将 `DOC/plan/P1-implementation-tasks.md` 的 **D8** 与 **§P1-4「前置 spike」**替换为：

**D8（修订）**：C++ 侧 TLS 采用「每平台一份 OS/原生实现」，但**协议与身份层只有一份**：
- Windows：Schannel/SSPI（OS API，`native/win_media/tls_win.cpp`），TLS 1.3 强制，证书链校验 + SPKI pin 两道都做；
- Linux：P2 阶段选定 mbedTLS 或 GnuTLS 之一（届时二选一，不得两套并存）；
- **SRP-6a 在 `native/common/crypto` 内以应用层握手实现**，不依赖 TLS external PSK；
- 禁止自研密码学原语；TLS 头文件只允许出现在 `native/win_media/tls_win.cpp` 一个文件里（门面模式）；
- 安全报告必须写明：本机无出网导致 vendored 单栈不可行、Linux 未验证、PSK 路径未验证、证书链校验不得沿用 spike 的 `SCH_CRED_MANUAL_CRED_VALIDATION`。

**§P1-4 spike（修订）**：spike 结论落在 `reports/stage-p1-tls-spike.md`；判据从「mbedTLS + external PSK」改为
「① TLS 1.3 握手与协议强制 ② 应用层 NDJSON 加密往返 ③ SRP 会话密钥与 TLS 通道的组合方式」。三条全绿才允许开工主体。


---

## 14:00–16:20 检查点新增决策

| # | 事项 | 状态 | 决定 | 理由 |
|---|---|---|---|---|
| **D-011** | 计划修订 A1–A5 | **已定（接受）** | A1（D8 改「单平台单份」）、A2（E3/E5 判据改图案/SSIM）、A3（捕获先探测后降级）、A4（G1 加严 LAN 复跑）、A5（host 优雅 drain）接受并视为生效；与 D-005（P1 范围不变）不冲突 | 修订文本在 `DOC/NYCDesk-进度复核与计划修订-2026-11-23.md`，已回写任务书；A4 是证据加严不是功能扩张 |
| **D-012** | E6 长稳失败 | **已定** | 先 1min 级复现定性（捕获 IoError / host 退出 / 监控误杀），再跑 30min；**E6 未过前 G1 不得关闭**；禁止用 10.5min 结果记 PASS | `loopback-30min` 证据只有 10.5min 且 ~7min 后无帧、host 无收尾（F-12） |
| **D-013** | dup 绝对上限红 | **已定** | 优先消重 / 把 `tests/spike/**` 与 probe 的非产品重复排除；**不得未经用户批准上调 `abs_max_tokens`**；排除清单变更需在报告写明并留证据 | 绝对上限是为防「分母稀释」而设，调阈值等于取消 P1-11 的核心判据 |
| **D-014** | gate 在 GBK 控制台崩溃 | **已定** | 门禁脚本输出改 ASCII（`[ok]`）或显式 `sys.stdout.reconfigure(encoding='utf-8')`；E8 验收必须在**未设置** `PYTHONIOENCODING` 的默认控制台复跑一次 | 门禁必须「一条命令可复现」；当前在中文 Windows 默认环境下自崩（F-13） |
| **D-015** | `coord/**` 写者边界 | **已定（重申）** | `coord/**` 仅 lead 可写；执行体把同步/复核内容写到 `reports/` 并通知 lead 合并；本轮 §8 保留不追责 | 避免状态板出现多作者、互相覆盖（F-16） |
| **D-016** | E6 判定协议 | **已定** | 采用 [`e6-protocol.md`](e6-protocol.md)：独占锁 + `run.log` 落盘 + before/after `diagnose` + 实跑 ≥1800s / 帧数 ≥48600 / 末段 5 个 interval fps ≥20 / RSS 采样非空率 ≥95%；不满足任一项的轮次作废，不得记 PASS/FAIL | F-12/F-17：现有轮次只有 10.5min、无判定文件、host 采样自相矛盾；不先修「怎么判」就重跑只会再产出一份不可审的证据 |
| **D-017** | 预协议 E6 轮次（loopback-30min-b） | **已定（一次性豁免，带条件）** | 该轮 16:09:30 启动、早于 16:14 的 `e6-protocol.md`，无 `run.log`/锁。豁免条件：① 实跑 ≥1800s；② `host.out` 有 `video_tx frames=` 且 host 自然退出；③ `client.out` 有 `video_rx frames=` 且 ≥48600；④ 最后 5 个 `interval_fps` ≥20；⑤ 跑完把控制台判定粘贴保存为 `run.log`；⑥ 期间无其它 host/client。任一条不满足即作废。下一轮（`LAN .92`）必须全协议执行 | 不浪费 30 分钟机器时间，但也不降低 G1 证据门槛；用可复算的三份原始文件补足缺失的判定文件 |
| **D-018** | E2 签收前置：CSPRNG | **已定** | **E2（SRP 配对）签收前必须把 `a/b/salt` 的随机源从 `std::mt19937_64` 换为平台 CSPRNG**（Windows `BCryptGenRandom`；Linux P2 `getrandom`），并通过 `RandomBytes` 门面注入（KAT 用固定值）；`mt19937_64` 只允许出现在测试/非安全路径。E2 报告必须贴「RNG 实现文件 + 一次实测随机性输出」 | `srp6a.cpp:171-178` 现为 `random_device + mt19937_64`；报告 §8.2 已自曝“随机数不是 CSPRNG”。SRP ephemeral 可预测会直接打掉会话密钥安全，安全评审必挂；这是**接 TLS/SecureChannel 的硬前置**，不能留到评审前 |
| **D-019** | E6 判定（loopback-30min-b） | **已定** | 判 **FAIL（1/8）**：client RSS 漂移 5.54% > 5%。处置：① workbuddy/trae 分工查 client 内存增长（帧缓冲/assembler/解码器，5 分钟粒度采样）；② 修复或证明为分配器 warm-up 后按 `e6-protocol.md` **重跑**（含 run.log）；③ **不得放宽 5%**——若数据表明判据需要“warm-up 窗口 60s→300s”，须用户批准并留修订记录 | 30 分钟、53920 帧、0 丢弃/0 重连已证明链路稳定；唯一硬缺口是 client RSS 一项，属于“可修可复验”的边际失败，但按 G1 口径不能签收 |
| **D-020** | P1 长稳口径（用户 16:56 裁决） | **已定** | **P1 = 5 分钟（300s）轮**，8 项判据（≥8100 帧、末 5 段 fps≥20、host/client RSS 漂移<5%、0 丢弃/0 解码错/0 重连、host 自然退出、RSS 覆盖≥95%、run.log）；**30 分钟推迟 P2**，G1 报告必须显式写「30min 未验证」 | 用户 16:54「尽量避免 30 分钟长稳测试，太浪费时间」；5 分钟足以抓「链路是否稳定 + 是否早期泄漏」，30 分钟批量回归留给 P2 |
| **D-021** | 判据变更：预热窗 60→120s、峰值→中位数 | **已定（否决并还原）** | 维持 **60s + peak-vs-first**；workbuddy 16:45 的改动（120s + 首/末 5 样本中位数）未经批准，已 `git restore`。中位数漂移可作为 **P2 proposal**，需附 30 分钟数据与用户批准 | 判据变更会直接改变 G1 结论；「先改判据再重跑拿绿」是治理红线。技术动机（MF 解码器惰性分配、GDI 瞬态工作集）成立，但要走提案流程 |
| **D-022** | 30min-b 的定位 | **已定** | 1800s 轮数据留作 P2 参考：53920 帧、0 丢弃/0 重连、host drift 3.96%、client drift 5.54%（60s 窗）→ **不计 P1 证据**；P2 的 L2 前必须解释 client 早期增长 | 该轮证明了链路能稳定跑满 30 分钟，但按现行判据不通过；不作为 P1 门禁 |
| **D-023** | 终止 loopback-30min-c | **已定** | 16:42 启动、16:54:44 终止（12.4 分钟），部分证据标 INVALID；**P1 不再启 30 分钟轮** | 执行用户 16:54 指令；避免继续占用机器 18 分钟 |
| **D-024** | E7 LAN（.92/1809） | **已定** | E7 LAN 在 `.92` **不适用**（Win10 1809 Schannel 无 TLS 1.3，0x80090331，`osenv` 证实）；**不加 TLS 1.2 回退**；G1 的 E7 以 Win11 loopback 为准，报告必须显式写「E7 LAN 在 1809 不适用（OS 无 TLS 1.3）」 | 这是 OS 能力边界，不是实现缺陷；用明文或 TLS1.2 冒充会破坏 A1/安全口径。F-29 已核证据与清理 |
| **D-025** | 产品支持矩阵是否含 Win10 1809 | **待批（用户）** | 选项：① 信令/TLS1.3 路径声明「仅 Win10 1903+」，1809 只支持明文媒体/输入；② P2 增加 TLS 1.2 回退（安全评审需重估）；③ 1809 不在支持矩阵 | 直接影响 G1 的「目标 OS 下限」与 E7 的 LAN 证据口径；需产品决策，不由执行者代选 |
| **D-026** | 支持 Win10 1809（用户 17:02 裁决） | **已定** | 支持矩阵下限 = **Win10 1809**。TLS 行为：**1.3 优先；仅当本机 Schannel 无 TLS 1.3（<1903）时回退 TLS 1.2**（`SCHANNEL_CRED` + `SP_PROT_TLS1_2_CLIENT` + `SCH_USE_STRONG_CRYPTO`），仍强制 SPKI pin，**禁止明文**；日志必须打印 `tls=1.2-legacy`。服务端默认 `-tls-min 1.3` 不变，新增显式 `-tls-min 1.2` 供 1809 部署；每会话记录协商版本。E9 安全评审范围**追加 1.2 回退路径** | 用户要求 1809 在支持矩阵内；1809 的 Schannel 无 1.3（F-29 已证），若不回退则 1809 无信令可用，只能用明文（不可接受）。证书 pin 保证认证不被降级破坏；1.2 路径必须进安全评审 |
| **D-027** | 计划修订 A6（TLS 版本策略） | **已定** | 将 A1/D8 的「Windows 只 Schannel TLS1.3」改为「**TLS 1.3 优先，Win10<1903 回退 TLS1.2+强套件，禁明文**」；E7 判据补「1809 上 `ver=1.2` 属预期，须在报告显式写明」；G1 支持矩阵写 1809 起步 | 支持 1809 必然带来版本回退，必须写进计划与评审，不能只在代码里偷偷降级 |
| **D-028** | E2 证据与签收 | **已定** | E2 **证据达标**（双端 `srp_ok` + 错码 `AUTH_FAILED` + ctest 24/24 + 五门禁 PASS）；但**签收仍卡两件**：① D-018 CSPRNG 未换；② schema 变更记录（4 个可选字段、保持 rev=2、兼容性说明）未写进 E2 报告。两件齐了才在 G1 清单里把 E2 记 ✅ | 计划判据已满足，但安全前置与变更留痕未完成；不能因“跑绿了”跳过 |
| **D-029** | E6（P1 5min）判定 | **已定（条件性通过）** | `p1-5min-a` 7/8 达标（300s/8908 帧/0 丢弃/0 重连/host 2.83%/client 0%/自然退出/覆盖 100%）；**只差 `run.log`**。把该轮控制台判定补存为 `run.log` 并在报告写明命令后，E6 记 **PASS（P1 5min 口径）** | 协议第 8 项就是判定落盘；缺它无法证明跑了哪 12 条断言。数据本身已满足其余 7 项 |
| **D-030** | dup 预算余量 | **已定** | `dup_tokens=3960/4000`（余量 40）已到红线：**新增代码前先跑 `dupcheck`，重复块优先抽公共实现；不得上调 `abs_max_tokens`**。E2 收口时至少把新引入的重复块消掉一部分，让余量回到 ≥150 | 门禁是防“抄两份”的最后一道；余量 40 意味着下一次提交就可能红，且容易被误判为“门禁不稳” |
| **D-031** | G1 报告的 E2/E6 状态 | **已定** | `reports/stage-p1-g1-exit.md` 的 **E2/E6 必须从 ✅ 降为 🟡**：E2 待 CSPRNG + schema 记录（D-028），E6 待 run.log（D-029）。报告可保留“代码与可复算证据项已达成”的表述，但出口清单不得把未满足签收条件的项记绿 | 签收条件是我与用户共同定的；把“证据差不多”写成“已达成”会让 G1 结论失真，外部评审一查 run.log/CSPRNG 就会打回 |
| **D-032** | E6（P1 5min）由 lead 亲跑并签收 | **已定** | 执行体 16:48/17:35 后全部停摆，lead 用**官方 harness** `longrun-video.ps1 -Minutes 5 -Tag p1-5min-b` 跑一轮并 `Tee` 落盘 `run.log`：12/12 PASS；`verify_longrun.ps1` 9/9 PASS。**E6 记 PASS（P1 口径）**，证据有效（脚本、判据、二进制与执行体所用一致）。若执行体恢复后想再跑一遍，**保留本轮为并行证据，不替换**。30min 仍按 D-020 推迟 P2 | 只差一个“判定落盘”的流程项，重跑成本 6 分钟；用户要求避免浪费机器时间，lead 代跑比等执行体恢复更划算。执行体停摆本身是运维事实，需用户重启 |
| **D-033** | 执行体停摆（运维） | **已定（告知）** | WorkBuddy 日志最后写入 16:48、Trae 最后命令 17:35 → 两条流当前**均未在跑**。后续待办（CSPRNG、schema 记录、TLS1.2、A4、E9）需要用户重启这两个工具或转发 `coord/broadcast.md` 的最新指令 | 协调不能替代执行；没有在跑的执行体，lead 只能做验证与文档，不能代写产品代码 |
