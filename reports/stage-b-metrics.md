# Stage B 规模与复用率报告

> 本文件由 `python tools/ci/metrics.py` 生成，**请勿手改**（下次运行会覆盖）。
> 阈值来源：`tools/ci/rules.toml`；LOC 口径 = 非空非注释行；重复率口径 = `dupcheck.py` 的 token 窗口法。
> 协议 schema_rev = `21`。

## 1. 复用率（阈值 ≥ 60%）

### 1.1 平台无关（共享）代码

| 目录 | 文件数 | 代码行 |
|---|---|---|
<<<<<<< Updated upstream
| `native/common` | 147 | 23490 |
| `apps/desktop_ui/lib` | 59 | 16715 |
| `server/signaling/internal` | 76 | 15241 |
| `apps/android/app/src/main/java/com/nycdesk/app/protocol` | 4 | 752 |
| `apps/android/app/src/main/java/com/nycdesk/app/net` | 15 | 2122 |
| `apps/android/app/src/main/java/com/nycdesk/app/crypto` | 2 | 239 |

共享合计：**58559** 行。
=======
| `native/common` | 121 | 18128 |
| `apps/desktop_ui/lib` | 48 | 13060 |
| `server/signaling/internal` | 75 | 15187 |
| `apps/android/app/src/main/java/com/nycdesk/app/protocol` | 4 | 728 |
| `apps/android/app/src/main/java/com/nycdesk/app/net` | 11 | 1833 |
| `apps/android/app/src/main/java/com/nycdesk/app/crypto` | 2 | 239 |

共享合计：**49175** 行。
>>>>>>> Stashed changes

### 1.2 平台适配层代码

| 目录 | 文件数 | 代码行 |
|---|---|---|
<<<<<<< Updated upstream
| `native/win_media` | 53 | 11931 |
| `native/linux_media` | 45 | 6616 |
| `apps/android/app/src/main` | 43 | 7718 |

平台合计：**26265** 行。

**复用率 = 58559 / (58559 + 26265) = 69.0%** → PASS（阈值 ≥ 60%）

> 判定依据：平台层 LOC = 26265，分母可区分。

## 2. 复制检测（阈值 ≤ 3%）

重复 token：13422 / 900919，重复率 **1.49%** → PASS；报告重复块 10 个（详见 `runall.py` 的 dup 行）。

诊断口径（额外纳入 Python 工具链）：17790 / 967882 token，**1.84%**。
Python 工具链（`protocol/codegen`、`tools/ci`）是构建期工具，不在任务书 §1 A5 列出的门禁语言（C++/Dart/Go/Kotlin）内，故不参与 3% 判定；这里列出是为了可复现、可追踪。
**降重记录（门禁口径 = C++/Dart/Go/Kotlin 产品代码）**

- Stage A：抽出 `tools/ci/gatelib.py`（rules/参数/输出骨架）、`model.py` 的三语言类型映射与 `banner_lines`、媒体包头读写表驱动化；工具链（Python）重复率由 15.98% 降至当前 1.84%。
=======
| `native/win_media` | 46 | 11156 |
| `native/linux_media` | 43 | 6303 |
| `apps/android/app/src/main` | 42 | 7577 |

平台合计：**25036** 行。

**复用率 = 49175 / (49175 + 25036) = 66.3%** → PASS（阈值 ≥ 60%）

> 判定依据：平台层 LOC = 25036，分母可区分。

## 2. 复制检测（阈值 ≤ 3%）

重复 token：11718 / 795509，重复率 **1.47%** → PASS；报告重复块 10 个（详见 `runall.py` 的 dup 行）。

诊断口径（额外纳入 Python 工具链）：16086 / 862761 token，**1.86%**。
Python 工具链（`protocol/codegen`、`tools/ci`）是构建期工具，不在任务书 §1 A5 列出的门禁语言（C++/Dart/Go/Kotlin）内，故不参与 3% 判定；这里列出是为了可复现、可追踪。
**降重记录（门禁口径 = C++/Dart/Go/Kotlin 产品代码）**

- Stage A：抽出 `tools/ci/gatelib.py`（rules/参数/输出骨架）、`model.py` 的三语言类型映射与 `banner_lines`、媒体包头读写表驱动化；工具链（Python）重复率由 15.98% 降至当前 1.86%。
>>>>>>> Stashed changes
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
<<<<<<< Updated upstream
  净效果：重复率由修复前的 1.83% 降到 **1.49%**（没有排除文件、没有调阈值）。
=======
  净效果：重复率由修复前的 1.83% 降到 **1.47%**（没有排除文件、没有调阈值）。
>>>>>>> Stashed changes

剩余重复（约 1.5%）的主体是 `ws.go` ↔ `ws_client.go` 的**镜像**代码（`readFrame` / `ReadMessage`：掩码校验方向相反、错误文案不同）。硬合成一份只会引入一个「角色开关」，比两份 20 行更难读，也更容易在 F2 的校验位置上出错，故保留并在代码注释里写明理由；其余是 Go 测试的断言样板（`if err := ...; !errors.Is(...) { t.Fatalf(...) }`），再抽 helper 会把期望值与上下文藏进参数。

> 生成物（`*_gen.*`、`protocol/gen/**`）与违规夹具（`tests/fixtures/**`）按 `rules.toml` 排除：
> 协议只有一份源，生成物重复不构成「抄两份」；夹具是故意重复，用于门禁自测。

## 3. 各目录代码行（LOC）

| 目录 | 文件数 | 代码行 | 归属 |
|---|---|---|---|
<<<<<<< Updated upstream
| `native/common` | 147 | 23490 | 共享 |
| `apps/desktop_ui/lib` | 59 | 16715 | 共享 |
| `server/signaling/internal` | 76 | 15241 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/protocol` | 4 | 752 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/net` | 15 | 2122 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/crypto` | 2 | 239 | 共享 |
| `native/win_media` | 53 | 11931 | 平台 |
| `native/linux_media` | 45 | 6616 | 平台 |
| `apps/android/app/src/main` | 43 | 7718 | 平台 |
| `protocol` | 10 | 3002 | 工具/文档（不计入复用率） |
| `tools` | 70 | 12533 | 工具/文档（不计入复用率） |
| `tests` | 115 | 17190 | 工具/文档（不计入复用率） |
=======
| `native/common` | 121 | 18128 | 共享 |
| `apps/desktop_ui/lib` | 48 | 13060 | 共享 |
| `server/signaling/internal` | 75 | 15187 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/protocol` | 4 | 728 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/net` | 11 | 1833 | 共享 |
| `apps/android/app/src/main/java/com/nycdesk/app/crypto` | 2 | 239 | 共享 |
| `native/win_media` | 46 | 11156 | 平台 |
| `native/linux_media` | 43 | 6303 | 平台 |
| `apps/android/app/src/main` | 42 | 7577 | 平台 |
| `protocol` | 10 | 2896 | 工具/文档（不计入复用率） |
| `tools` | 68 | 12118 | 工具/文档（不计入复用率） |
| `tests` | 96 | 15021 | 工具/文档（不计入复用率） |
>>>>>>> Stashed changes
| `docs` | 0 | 0 | 工具/文档（不计入复用率） |

平台目录单目录上限 15000 行 → PASS。

## 4. 门禁判定汇总

| 指标 | 实测 | 阈值 | 结论 |
|---|---|---|---|
<<<<<<< Updated upstream
| 复用率 | 69.0% | ≥ 60% | PASS |
| 重复率（门禁口径） | 1.49% | ≤ 3% | PASS |
| 重复率（含 Python 工具链，诊断） | 1.84% | — | 观测项 |
| 平台目录 LOC | 26265 | ≤ 15000 | PASS |
=======
| 复用率 | 66.3% | ≥ 60% | PASS |
| 重复率（门禁口径） | 1.47% | ≤ 3% | PASS |
| 重复率（含 Python 工具链，诊断） | 1.86% | — | 观测项 |
| 平台目录 LOC | 25036 | ≤ 15000 | PASS |
>>>>>>> Stashed changes

## 5. QA 缺陷修复（F1–F11）对本报告指标的影响

本节由 `metrics.py` 生成，重跑不会丢；只记录**会改变指标**的那部分修复。

| 变化 | 修复前 | 修复后 | 对指标的影响 |
|---|---|---|---|
| 协议消息数（F1） | 17 条 / 66 字段（10 会话 + 7 信令） | **22 条 / 94 字段**（10 会话 + 12 信令，信令 101..112） | 三语言生成物各多 5 个结构体；`contract_check` 逐字段断言项 17→22、66→94；`kMessageCount`/`MessageCount` 17→22 |
| `internal/wire` 新增 `frame_length.go`（去重） | 帧长编解码 4 处各写一遍 | 1 处实现（`EncodeFrameLength`/`DecodeFrameLength`） | 重复率下降（见 §2 降重记录） |
| WebSocket **客户端**角色进 `internal/wire/ws_client.go`（F4/F11 收尾轮） | 客户端只在测试夹具里 | 生产实现，被 `cmd/signtool` 与测试夹具共用（不复制第二份） | 新增共享代码；`signtool -transport ws` 与冒烟脚本的 ws 一轮都依赖它 |
| 新增测试夹具 `test/harness/wsclient.go`（F4） | — | 只剩 20 行适配层（实现搬进 `internal/wire`） | 共享代码量中含该文件 |
| 新增 `tests/native/protocol_header_test.cpp`（F10） | — | 8 个用例覆盖媒体头字节序/越界/非对齐/布局 | 不影响本报告的代码规模指标（测试不计入共享 LOC） |
| 协议元数据：`lookup_reply.device` 标 `required = true`（生成器暂不消费） | 无 | 元数据已立、校验未自动生效 | 不影响生成物结构与门禁项（`checks=18` 不变）；e2e 兜底 |
| 平台层 LOC（未变） | 0 | 0 | 复用率仍然 `n/a`（分母为零，不判定） |
<<<<<<< Updated upstream
| 重复率（收尾轮） | 2.87%（新增 ws 客户端与真进程用例后） | **1.49%** | 靠抽 7 组 helper 真消除，未排除文件、未调阈值（见 §2 第 3 条） |
=======
| 重复率（收尾轮） | 2.87%（新增 ws 客户端与真进程用例后） | **1.47%** | 靠抽 7 组 helper 真消除，未排除文件、未调阈值（见 §2 第 3 条） |
>>>>>>> Stashed changes

结论：本轮修复没有放宽任何阈值，也没有把文件加进排除列表；重复率与共享代码量都是真实变化。

> 数字可由以下命令复现：`python tools/ci/metrics.py`（本文件即其输出）。
