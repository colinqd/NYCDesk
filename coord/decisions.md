# 决策台账（coord/decisions.md）

> 状态：`已定`（lead 有权直接执行，用户可否决）｜`待批`（必须用户签字后才能推进）
> 规则：任何 `待批` 项未定前，相关主体工作只能做**不依赖该决策**的部分。

| # | 事项 | 状态 | 决定 / 选项 | 理由与影响 |
|---|---|---|---|---|
| **D-001** | 是否给仓库建 git 基线 | **待批** | 推荐：`git init` + 首次基线提交；`.gitignore` 增补 `reports/evidence/**/capture/*.bmp`（与 gcad0-local 重复的 16MB）；保留 `gcad0-local/*.bmp` 作为交付证据 | 双写者 + 无版本控制 = 覆盖不可恢复；今天已发生多次同文件交叉写。成本 5 分钟；风险：`git status` 会显示大量文件，需通知两流 |
| **D-002** | P1-4 TLS 选型 | **待批** | **A（推荐）**：Windows 客户端用 Schannel（OS API），SRP-6a 改在**应用层**（TLS 通道内握手，不做 TLS external PSK）；Linux TLS 随 P2 另选；修订计划 D8/§P1-4 与安全报告。<br>**B**：坚持 D8（vendored 单栈）→ 需用户提供 mbedTLS 3.6 离线源码包或开放出网，补做 PSK spike，+2~4 天，且「TLS 1.3 external PSK 在 mbedTLS 可用」尚未验证。<br>**C**：P1-4 主体暂缓，先做 P1-5 | 计划 `DOC/plan/P1-implementation-tasks.md:310` 明文「**不允许**退回 SChannel（Win-only，会分裂 Linux 实现）」；`reports/p1-4-spike.md` 却已把 Schannel 定为选型 → 属越权选型，必须补签字。环境事实：本机出网不可达（github/pypi 均失败），B 选项当前不可执行；Schannel 已实测 TLS 1.3 握手成功（`0x2000`） |
| **D-003** | 写者边界 | **已定** | 按 `README.md` §3 执行；`protocol/**`、`native/**`、`server/**`、`tests/**`、`tools/ci/**`、`docs/**` 归 workbuddy；`reports/evidence/p1-hil/**`、`tools/hil/android_probe/**`、`reports/stage-p1-hil.md`、`reports/stage-p1-android-baseline.md` 归 trae；`coord/**` 归 lead | 两流已交叉写 `tools/hil/`、`reports/evidence/`、`build/`；无 git 下这是唯一低成本隔离手段 |
| **D-004** | G-CAD-0 唯一结论报告 | **已定** | **`reports/stage-c-gcad0-realtime.md`（13:10 轮）为唯一 G-CAD-0 结论**；`reports/stage-p1-hil.md` 改为「整机链路验证」口径，引用前者，不再下 G-CAD-0 判定；两处 fps 差异必须标轮次/时间 | 现有两份报告对同一验收项给不同数字（50.06/71.00/28.20 vs 48.44/70.71/39.32），读者无法判断哪份为准；G-CAD-0 只应有一个 PASS/FAIL |
| **D-005** | 环境表更新 / 范围是否扩张 | **待批** | 推荐：**P1 范围不变**（Flutter/Android 仍属 P2）；本次仅把 `D:\flutter`、Android SDK/NDK/真机登记为「P2 已解锁前置」，不把 P1-7/P1-8 产品壳纳入 P1 | 计划 §0.3 写「Flutter/Android 全无」，实测二者均存在（Flutter 3.29.3、Android SDK+NDK+真机）；若据此扩张 P1 范围，会在 P1 尾巴重新制造 P0 的「范围过大」死因。范围变更需用户签字，不由执行者自行扩 |
| **D-006** | spike 报告命名 | **已定** | 保留 `reports/p1-4-spike.md` 内容，但须补/改名为 `reports/stage-p1-tls-spike.md`（计划 §P1-4 指定路径），两文件不得各写一套结论 | 计划要求「spike 结论必须落在 `reports/stage-p1-tls-spike.md`」；文件名不符会让 G1 检查对不上账 |
| **D-007** | P1-5 与 P1-4 主体顺序 | **已定** | **P1-5（媒体编码管线）优先于 P1-4 主体**；P1-4 只先做 SRP-6a 纯算法（RFC 5054 附录 B 向量），不依赖 TLS 库 | 「可联调 Demo」= E1–E6，其中 E3（1080p30 画面）是唯一能证明产品存在的一条；loopback 演示按 D2 允许 `--insecure`。SRP 可并行且不依赖选型裁决，先做算法不吃亏 |
| **D-008** | 429 限流后的产能 | **已定（告知）** | workbuddy 的 teammate 曾全部 429 失败，13:21:57 已恢复 1 个 **QA teammate `qa-delta`**；新增产能**只准用于证伪/复核**，不再派开发；可并行的只读验证仍优先转 trae | 单点串行会把 P1-2/P1-5 的关键路径串成一条；qa-delta 13:25 的 FAIL 报告证明「独立证伪」这条路立刻就能产出真问题（F-5） |
| **D-009** | 监督节奏 | **待批** | 选项：① 每 30 分钟自动快照 + 只在有变化时汇报（推荐）；② 每小时；③ 仅在任务收口时；④ 只在用户询问时 | 决定 lead 的检查频率与通知方式；不选则默认 ④（用户询问时） |
| **D-010** | qa-delta 5 项发现的处置 | **已定** | 优先级 **F-5 > F-3 > F-2 > F-1 > F-4**，全部由 workbuddy 修（文件均在 WB 域）；修完各贴原始命令输出。**F-5 未修前，P1-2 不算收口、D-6 不算关闭**。qa-delta 只做复核，不接手修 | F-5 是当前唯一 P1：契约声称的「3% 可靠下界」在 910p 会破 0.025 地板，属「测试写得比结论窄」；F-3 会让审阅者把解锁后的真桌面证据误读为锁屏截图，直接损害 G-CAD-0 的可信度；F-2/F-4 是报告口径与证据留痕，不影响当前结论但会被外部评审抓 |

---

## 待用户回复的最小集

1. **D-001**：是否 `git init`（是 / 否 / 只建基线不提交）
2. **D-002**：A / B / C（B 需同时解决出网或离线源码）
3. **D-005**：P1 范围不变 / 把 Flutter+Android 产品壳纳入 P1
4. **D-009**：监督节奏 ①/②/③/④

> D-003/D-004/D-006/D-007/D-008 已按 lead 职权执行；如不同意，请在下一轮直接否决，我会回滚对应约束。
