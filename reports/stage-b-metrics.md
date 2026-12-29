# Stage B 规模与复用率报告

> 本文件由 `python tools/ci/metrics.py` 生成，**请勿手改**（下次运行会覆盖）。
> 阈值来源：`tools/ci/rules.toml`；LOC 口径 = 非空非注释行；重复率口径 = `dupcheck.py` 的 token 窗口法。
> 协议 schema_rev = `38`。

## 1. 复用率（阈值 ≥ 60%）

### 1.1 平台无关（共享）代码

| 目录 | 文件数 | 代码行 |
|---|---|---|
| `native/common` | 278 | 52369 |
| `apps/desktop_ui/lib` | 123 | 36099 |
| `server/signaling/internal` | 107 | 23289 |
| `apps/android/app/src/main/java/com/nycdesk/app/protocol` | 16 | 2186 |
| `apps/android/app/src/main/java/com/nycdesk/app/net` | 86 | 12121 |
| `apps/android/app/src/main/java/com/nycdesk/app/crypto` | 4 | 332 |

共享合计：**126396** 行。

### 1.2 平台适配层代码

| 目录 | 文件数 | 代码行 |
|---|---|---|
| `native/win_media` | 72 | 16329 |
| `native/linux_media` | 53 | 8313 |
| `apps/android/app/src/main` | 126 | 18464 |

平台合计：**43106** 行。

**复用率 = 126396 / (126396 + 43106) = 74.6%** → PASS（阈值 ≥ 60%）

> 判定依据：平台层 LOC = 43106，分母可区分。

## 2. 复制检测（阈值 ≤ 3%）

重复 token：30548 / 2112348，重复率 **1.45%** → PASS；报告重复块 10 个（详见 `runall.py` 的 dup 行）。cap 31685 / 余量 1137，input_digest `c9de345cefb7`。

诊断口径（额外纳入 Python 工具链）：37038 / 2248604 token，**1.65%**。
Python 工具链（`protocol/codegen`、`tools/ci`）是构建期工具，不在任务书 §1 A5 列出的门禁语言（C++/Dart/Go/Kotlin）内，故不参与 3% 判定；这里列出是为了可复现、可追踪。
**降重记录（门禁口径 = C++/Dart/Go/Kotlin 产品代码）**

- Stage A：抽出 `tools/ci/gatelib.py`（rules/参数/输出骨架）、`model.py` 的三语言类型映射与 `banner_lines`、媒体包头读写表驱动化；工具链（Python）重复率由 15.98% 降至当前 1.65%。
- Stage B（本阶段门禁从「扫不到文件」变成「扫 45 个文件」后暴露的真实重复，全部按消除重复处理、没有放宽阈值）：
  1. `cmd/signaling-{windows,linux}/main.go` 逐行同构（184 token）→ flag 与生命周期收进 `internal/app/launch.go` 的 `Main`，两个入口各剩 10 行；
  2. `internal/app` 集成测试与 `test/e2e` 各自抄了一份「起服务/连接/收发/解析」夹具（354 token）→ 抽出 `test/harness`（单文件、只被 _test.go 引用）；
  3. `wire` 两个测试文件的「写入+判断+读取+判断」六行样板（209 token）→ `helpers_test.go` 的 `writeAll`/`readMsg`；
  4. `ndjson.go` 与 `ws.go` 的幂等关闭、加锁写帧两段同构代码（92 token）→ `conn.go` 的 `closer` 与 `writeFully`。
- QA 缺陷修复轮（F1–F9；新增 ws 测试客户端后又冒出三块重复，同样按消除重复处理）：
  1. RFC6455 「126/127 扩展长度」的编解码在「服务端组帧/服务端解帧/测试客户端组帧/测试客户端解帧」四处各写一遍 → 抽 `internal/wire/frame_length.go` 的 `EncodeFrameLength`/`DecodeFrameLength`（一处实现、四处调用；这类分歧的表现是「偶发解析错位」，最难查）；
  2. `harness.Dial` 与 `harness.DialWS` 的「拨号 + 失败即 Fatal」同构 → `harness.dialTCP`；
  3. 收尾轮（F10/F11）新增 ws 客户端 + 真子进程 e2e 后一度冲到 2.87%，继续按消除重复处理：
     三处「关闭幂等」→ `assertCloseIsIdempotent`、四处「协议错误 + 文案」→ `assertBadFrameMentions`、两处「跳握手 + 读帧」→ `readClientFrame`、两处 126/127 扩展长度 → `decodeTestFrameLength`（测试侧独立实现）、两处半关闭断言 → `assertServerClosedAfterHalfClose`、三处配对码失效 → `assertPairCodeInvalid`、生产侧帧组装 → `ws_frame.go`（`appendFrame`/`frameWriter`）。
  净效果：重复率由修复前的 1.83% 降到 **1.45%**（没有排除文件、没有调阈值）。

剩余重复（约 1.4%）的主体是 `ws.go` ↔ `ws_client.go` 的**镜像**代码（`readFrame` / `ReadMessage`：掩码校验方向相反、错误文案不同）。硬合成一份只会引入一个「角色开关」，比两份 20 行更难读，也更容易在 F2 的校验位置上出错，故保留并在代码注释里写明理由；其余是 Go 测试的断言样板（`if err := ...; !errors.Is(...) { t.Fatalf(...) }`），再抽 helper 会把期望值与上下文藏进参数。

> 生成物（`*_gen.*`、`protocol/gen/**`）与违规夹具（`tests/fixtures/**`）按 `rules.toml` 排除：
> 协议只有一份源，生成物重复不构成「抄两份」；夹具是故意重复，用于门禁自测。

## 3. 各目录代码行（LOC）

| 目录 | 文件数 | 代码行 | 归属 |
|---|---|---|---|
| `native/common` | 278 | 52369 | 共享 |
| `apps/desktop_ui/lib` | 123 | 36099 | 共享 |
| `server/signaling/internal` | 107 | 23289 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/protocol` | 16 | 2186 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/net` | 86 | 12121 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/crypto` | 4 | 332 | 共享 |
| `native/win_media` | 72 | 16329 | 平台 |
| `native/linux_media` | 53 | 8313 | 平台 |
| `apps/android/app/src/main` | 126 | 18464 | 平台 |
| `protocol` | 10 | 4410 | 工具/文档（不计入复用率） |
| `tools` | 128 | 26235 | 工具/文档（不计入复用率） |
| `tests` | 236 | 43472 | 工具/文档（不计入复用率） |
| `docs` | 0 | 0 | 工具/文档（不计入复用率） |

平台目录预算（`[boundary].platform_loc_budget`；未登记目录用默认 15100 行）→ PASS。

- `native/win_media` 16329 / 16750（目录登记） → PASS
- `native/linux_media` 8313 / 15100（默认） → PASS
- `apps/android/app/src/main` 18464 / 18520（目录登记） → PASS

## 4. 门禁判定汇总

| 指标 | 实测 | 阈值 | 结论 |
|---|---|---|---|
| 复用率 | 74.6% | ≥ 60% | PASS |
| 重复率（门禁口径） | 1.45% | ≤ 3% | PASS |
| 重复率（含 Python 工具链，诊断） | 1.65% | — | 观测项 |
| 平台目录 LOC | 43106 | 各目录 ≤ 其预算（默认 15100） | PASS |

> 数字可由以下命令复现：`python tools/ci/metrics.py`（本文件即其输出）。
