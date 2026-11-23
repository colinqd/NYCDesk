# NYCDesk 双流协作规则（coord）

> 建立：2026-11-23 13:28（Asia/Shanghai）｜维护者：lead（本协调者）
> 适用：**workbuddy**（team-lead，pid 22404，会话 `7f393c9e…`，cwd `D:/MyProg/NYCDesk`）
> 　　　**trae**（SOLO 工作区 `0c6c93e9…`，cwd `D:/MyProg/NYCDesk`）
> 　　　**lead**（协调 / 监督 / 裁决；只写 `coord/**`，不改产品代码）
> 本目录是**唯一协调状态源**；产品范围与验收口径仍以 `DOC/plan/P1-implementation-tasks.md` 和 `DOC/NYCDesk-评审结论与最终方案-v1.1.md` 为准。
> 事实优先级：**仓库内原始证据 > 报告结论 > 会话日志摘录**。

---

## 1. 四条原则

1. **一个文件同一时刻只有一个写者**（single-writer），边界见 §3。跨边界写入前，先在 `coord/status.md` 登记一行并说明原因。
2. **一个验收项只有一份「结论报告」**，其余只能写成「复核 / 补充」，并显式引用主报告；不得各自下结论。
3. **能生成的不手写**：`protocol/**` 生成物只由 `python protocol/codegen/gen.py` 产出；手改即作废。
4. **无 git 期间「覆盖即丢失」**：不做「先删后建」，不在对方正在写的文件上追加；证据只进自有目录。
   （13:30 起已有 git 基线 `b4465df`，但**提交权归 lead 独占**：执行体不得 `git reset/checkout/clean/stash`，不得改 `.gitignore`。）

---

## 2. 角色与主线

| 流 | 角色 | 主线 | 当前焦点（13:28） |
|---|---|---|---|
| workbuddy | 开发主线 | P1-1/2/3/4/5/6/11 实现 + G-CAD-0 结论 | P1-2 收口报告；P1-4 选型待裁决 |
| trae | 验证主线 | P1-10 真机/HIL、Android 与 LAN、独立复核 | Android→Win 控制面基线、30min 长稳 |
| lead | 协调/监督 | 状态板、写者边界、证据复核、决策升级 | 本目录 |

> 背景事实：workbuddy 的 teammate 本轮因 429 频率限制失败，现为**单点串行**；可并行的只读验证类工作应转给 trae（见 `broadcast.md`）。

---

## 3. 写者边界（single-writer）

| 路径 | 写者 | 说明 |
|---|---|---|
| `protocol/**` | workbuddy | **只有 workbuddy 可跑 `gen.py`**（含 `--check` 以外的写模式） |
| `native/**`、`server/signaling/**`、`tests/native/**`、`tests/contract/**` | workbuddy | 产品代码与契约 |
| `tools/ci/**`、`tools/build/**`、`docs/**` | workbuddy | 门禁与构建工具 |
| `tools/hil/gcad0_local_accept.sh`、`tools/hil/black_frame_sweep.py` | workbuddy | G-CAD-0 验收工具 |
| `reports/stage-c-gcad0-*.md`、`reports/evidence/gcad0-local/**` | workbuddy | G-CAD-0 结论与证据 |
| `tools/hil/android_probe/**`、`tools/hil/build_android_probe.ps1` | trae | Android 探针 |
| `reports/stage-p1-hil.md`、`reports/stage-p1-android-baseline.md`、`reports/evidence/p1-hil/**` | trae | P1 真机/HIL 与 Android 基线 |
| `coord/**` | lead | 协调板 |
| `reports/<任务号>-*.md` | 对应任务 owner | 命名见 §5 |

**未列出的路径 = 共享只读。** 需要写时：先在 `coord/status.md` 加一行「请求：<路径>，<理由>，<预计时长>」，等对方确认或 10 分钟无异议后再写。

---

## 4. 资源分配

| 资源 | workbuddy | trae |
|---|---|---|
| 构建目录 | `build/native`、`build/native-werror`、`build/win_media`、`build/p1-hil`、`build/spike` | `build/lan-test`、`build/android-probe` |
| 监听端口 | **3100–3199** | **39000–39099** |
| 临时目录 | `%TEMP%/nycdesk-wb/` | `%TEMP%/nycdesk-trae/` |
| 真机（Redmi K40） | 仅通过 trae 安排 | 独占；使用前在 `status.md` 登记 |

- 共用二进制（`build/p1-hil/signaling-windows.exe`）只由 workbuddy 重新构建；trae 只运行，不改。
- 长驻服务必须打印实际端口并写入证据，禁止默认端口静默占用。
- **独占锁（硬规则）**：任何会启动 `nycdesk_host.exe` / `nycdesk_client.exe`、占用真机或上述端口的测试，跑前必须在
  `coord/locks/` 写锁文件（`owner` / `machine` / `purpose` / `start` / `expected_end` / `ports`），结束删除；
  发现他人锁 → 排队，不得并行（两个测试的 `taskkill /IM nycdesk_host.exe` 会互杀，已造成 E6 假失败风险）。
- **E6 长稳**另按 [`e6-protocol.md`](e6-protocol.md) 执行：必须落盘 `run.log` + `diagnose-before/after.json`，否则本轮作废。

---

## 5. 报告规范

- 文件名：`reports/p1-<任务号>-<slug>.md`；spike 固定为 `reports/stage-p1-tls-spike.md`（计划 `DOC/plan/P1-implementation-tasks.md` §P1-4 明文要求）。
- 必含五段：一句话结论 / 交付物与任务书对照 / **验收原始输出** / 未覆盖与阻塞（显式）/ 三条复现命令。
- 所有指标必须标注**轮次与时间**（例：13:09 轮）；不同轮次数字不同时并列，不互相覆盖。
- 禁止「失败重试到绿」；SKIP 必须写明原因，不得计为 PASS。

---

## 6. 检查点与升级

| 触发 | 动作 |
|---|---|
| 任务收口 | 报告落盘 + `coord/status.md` 更新该行 + 通知 lead |
| 每小时（可选） | lead 跑 `coord/check.ps1` 快照，与本板比对后更新 |
| 阻塞 > 30 分钟 | 写 `coord/decisions.md`「待批」并通知用户 |
| 需要改计划 / 选型 / 范围 | 同上；**未批不得开工** |
| 发现写冲突 | 立即停手，写 `coord/conflicts.md`，由 lead 裁决 |

---

## 7. 当前强制冻结（至 G1）

1. `protocol/schema/**` 只允许 v2-P1 既定项（`scancode_extended_bit`、`tls_min_version`），其余 schema 变更须先批。
2. **P1-4 主体不得按 Schannel 直接开工**——与计划 §P1-4 明文冲突，等待 `decisions.md` D-002 裁决；SRP-6a 纯算法可先行。
3. 不再产生第二份 G-CAD-0 结论报告（D-004）。
- **A4 LAN 双机**按 [`lan-protocol.md`](lan-protocol.md)：`.92` 自环不算 A4；报告必须写明 host/client 各在哪台机器、两端 exe sha256、防火墙与时钟偏差。
