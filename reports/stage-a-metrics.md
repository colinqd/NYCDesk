# Stage A 规模与复用率报告

> **已归档的 Stage A 快照**：本文件是 Stage A 验收时的指标输出，保留作历史对照，请不要手改。
> 当前门禁输出改写到 `reports/stage-b-metrics.md`（`rules.toml [metrics].report_path`），
> 需要重出本快照可执行 `python tools/ci/metrics.py --report reports/stage-a-metrics.md`。
> 注：本文件里的「复用率 100%」是平台层 LOC=0 时的退化值，Stage B 起已改为 `n/a`（见 stage-b-metrics.md §1）。
> 阈值来源：`tools/ci/rules.toml`；LOC 口径 = 非空非注释行；重复率口径 = `dupcheck.py` 的 token 窗口法。
> 协议 schema_rev = `1`。

## 1. 复用率（阈值 ≥ 60%）

### 1.1 平台无关（共享）代码

| 目录 | 文件数 | 代码行 |
|---|---|---|
| `native/common` | 23 | 2372 |
| `apps/desktop_ui/lib` | 3 | 945 |
| `server/signaling/internal` | 18 | 3362 |

共享合计：**6679** 行。

### 1.2 平台适配层代码

| 目录 | 文件数 | 代码行 |
|---|---|---|
| `native/win_media` | 0（本阶段为空） | 0 |
| `native/linux_media` | 0（本阶段为空） | 0 |
| `apps/android/android` | 0（本阶段为空） | 0 |

平台合计：**0** 行。

**复用率 = 6679 / (6679 + 0) = 100.0%** → PASS（阈值 ≥ 60%）

> 说明：Stage A 尚未落地任何平台适配层代码（`native/win_media`/`native/linux_media` 为 BLOCKED，`apps/android/android` 未开始），因此分母只有共享代码，复用率退化为 100%。
> 该指标从 P1 平台层落地起才有区分度；本阶段记录基线值，避免「阶段结束才发现复用率不达标」。
> 另需注意：Stage A 的共享代码目前**全部是三语言生成物**（同源于 `protocol/schema/*.toml`），手写共享逻辑要从 Stage B（`native/common` 的 C++ 核心）才开始落地。

## 2. 复制检测（阈值 ≤ 3%）

重复 token：2419 / 45589，重复率 **5.31%** → FAIL；报告重复块 10 个（详见 `runall.py` 的 dup 行）。

诊断口径（额外纳入 Python 工具链）：4579 / 72696 token，**6.30%**。
Python 工具链（`protocol/codegen`、`tools/ci`）是构建期工具，不在任务书 §1 A5 列出的门禁语言（C++/Dart/Go/Kotlin）内，故不参与 3% 判定；这里列出是为了可复现、可追踪。
已做的降重：抽出 `tools/ci/gatelib.py`（rules/参数/输出骨架）、`model.py` 的三语言类型映射与`banner_lines`、媒体包头读写表驱动化；工具链重复率由 15.98% 降至 6.30%。剩余重复集中在三个语言 emit 模块的同构循环上，进一步下降需要模板驱动生成器（收益有限、可读性下降），P0 阶段不做。

> 生成物（`*_gen.*`、`protocol/gen/**`）与违规夹具（`tests/fixtures/**`）按 `rules.toml` 排除：
> 协议只有一份源，生成物重复不构成「抄两份」；夹具是故意重复，用于门禁自测。

## 3. 各目录代码行（LOC）

| 目录 | 文件数 | 代码行 | 归属 |
|---|---|---|---|
| `native/common` | 23 | 2372 | 共享 |
| `apps/desktop_ui/lib` | 3 | 945 | 共享 |
| `server/signaling/internal` | 18 | 3362 | 共享 |
| `native/win_media` | 0 | 0 | 平台 |
| `native/linux_media` | 0 | 0 | 平台 |
| `apps/android/android` | 0 | 0 | 平台 |
| `protocol` | 10 | 2139 | 工具/文档（不计入复用率） |
| `tools` | 10 | 1125 | 工具/文档（不计入复用率） |
| `tests` | 16 | 1652 | 工具/文档（不计入复用率） |
| `docs` | 0 | 0 | 工具/文档（不计入复用率） |

平台目录单目录上限 15000 行 → PASS。

## 4. 门禁判定汇总

| 指标 | 实测 | 阈值 | 结论 |
|---|---|---|---|
| 复用率 | 100.0% | ≥ 60% | PASS |
| 重复率（门禁口径） | 5.31% | ≤ 3% | FAIL |
| 重复率（含 Python 工具链，诊断） | 6.30% | — | 观测项 |
| 平台目录 LOC | 0 | ≤ 15000 | PASS |

> 数字可由以下命令复现：`python tools/ci/metrics.py`（本文件即其输出）。
