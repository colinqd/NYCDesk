---
status: current
as_of: 2026-11-24
owner: project-maintainer
head_commit: b4078bd
scope: 全仓库「当前状态」的唯一入口；历史报告保留但不得冒充当前状态
---

# NYCDesk 当前状态（唯一入口）

> 规则：**当前状态只写在这里**。`coord/status.md` 只追加批次历史，不得自称最新基线；README / 各平台 README / 计划文档只写稳定事实，并链接回本表，不复制状态。
> 每行必须给出可点击的证据路径；没有证据的项一律 `BLOCKED-EXTERNAL` / `DEFERRED`，不写通过。

## 1. 子系统状态

| 子系统 | 状态 | 证据 | 最后更新 | 备注 |
|---|---|---|---|---|
| 协议事实源 `protocol/schema` | ✅ 可用 | [protocol/README.md](../protocol/README.md)、[manifest.json](../protocol/gen/manifest.json)、[evidence](../reports/evidence/w1-1-schema/20261124/) | `7373cad` | `protocol_version=2`、`schema_rev="3"`；**23 条消息**（session 1–11、signaling 101–112），17 错误码；媒体头 20 B；W1.1 已落地 |
| 代码生成（C++/Go/Dart） | ✅ 可用 | [gen --check 证据](../reports/evidence/w1-1-schema/20261124/)、[codegen/README.md](../protocol/codegen/README.md) | `7373cad` | 三语言生成 JSON 编解码；12 个生成文件与 schema 一致（schema_rev=3） |
| 门禁（dup/boundary/contract/metrics/secret） | ✅ 绿 | [stage-b-metrics.md](../reports/stage-b-metrics.md)、[evidence](../reports/evidence/p2-a-ui/20261124/) | `7373cad` | runall **5/5**：dup 3786/4000、secret 0、contract **28 项**、metrics 0.8349（阈值未改） |
| 门禁自测 `--selftest` | ✅ 17/17 | 同上 | `7373cad` | 每个违规夹具都能被检出（contract 自测 11/11） |
| CI / CMake Presets | 🟡 workflow 未在远端运行 | [p2-b-ci 证据](../reports/evidence/p2-b-ci/20261124/README.md) | 工作区（P2-B，待提交） | 六个 job（门禁 / Linux GCC·Clang / Windows MinGW·MSVC / Go / Flutter）；本机等价复跑全绿；Actions 首次运行待 push 后补链接 |
| Windows 原生 `native/common` + `win_media` | 🟡 可用（有已知缺口） | [ctest 证据](../reports/evidence/w1-3-session/20261124/) | 工作区（P2-B，待提交） | ctest **29/29**、MSVC `/W4 /WX` 零告警；TLS 1.3 优先 + 1809 回退 1.2；**R-10（pin/TOFU 未接入 `TlsProvider::PeerPin`）/R-11（记录层分片用例缺，见计划 §4.4）** |
| TLS 总 deadline 与诊断 | ✅ 已落 | [p2-tls-fragmentation](../reports/evidence/p2-tls-fragmentation/20261124-112000/) | `28692f7` | Timeout/Eof/IoError 可区分；缺口：多 record/extra 明文无专门用例（1.2-legacy 已在 1809 实机 `.91` 通过） |
| 信令服务器 `server/signaling` | 🟡 可用（单实例） | [coord/status.md §3](../coord/status.md)、[reports/p1-1-tls.md](../reports/p1-1-tls.md) | `7373cad` | register/lookup/connect/candidate/ping/error + 5 条 reply；**candidate 只落库不推送、relay 未接线、connect 不校验身份**（F-04） |
| 会话层双向化 | ✅ 已落（W1.3） | [证据](../reports/evidence/w1-3-session/20261124/README.md)、[spec](specs/w1-3-session/spec.md) | 工作区（P2-B，待提交） | `InputGrant` 租约 + `PeerSession` 双向 pump/媒体按 `stream_id` 分流/每方向释放/版本校验（修 F-05）；runner 暂 `grant_required=false`，三端升级后翻 true |
| viewer / 本地输入（渲染与采集） | ❌ 未开始 | 实施方案 §5.1 | — | 全仓库无 Present / 无本地输入采集（F-09/F-10）；W1.5 交付契约 + offscreen 参考实现 |
| Flutter 桌面 `apps/desktop_ui` | 🟡 P2-A 静态页 | [p2-a-ui 证据](../reports/evidence/p2-a-ui/20261124/README.md) | `b4078bd` | 连接/配对页 + 会话只读壳；错误文案取自生成物 `ProtocolErrorCode`（F-14 部分缓解）；`analyze` 0、`test` 6/6、Windows Debug 构建通过；**无 ffi/websocket/纹理，真实对接待 W1.5/W2.1/W2.2**（D-051） |
| Android | ❌ 仅 README | [apps/android/README.md](../apps/android/README.md) | — | SDK/NDK/许可证就绪；无工程、无 APK；`maven.google.com` 超时需镜像 |
| Linux `native/linux_media` | ❌ 仅 README | [native/linux_media/README.md](../native/linux_media/README.md) | — | 0 LOC；五个源文件 W3.x 才创建 |
| G1 出口（P1） | 🟡 待外部签字 | [stage-p1-g1-exit.md](../reports/stage-p1-g1-exit.md) | `24b7565` | E2/E6 PASS（P1 口径）；P1 E8 基线（`24b7565`）：ctest 25/25、dup 1.57%、metrics 0.8249；当前数字见 §2 |
| E9 外部安全评审 | 🔶 BLOCKED-EXTERNAL | [e9-security-review-package.md](../reports/e9-security-review-package.md) | `24b7565` | 材料齐，缺评审方/窗口期/签字；解锁条件见 [p1-closeout-conditional.md](../coord/p1-closeout-conditional.md) |
| A4 跨机 / E7-1809 真机 | ✅ 已闭环 | [A4](../reports/evidence/p1-lan-a4-cross/20261124-a4cross/)、[E7-1809](../reports/evidence/p1-e7/20261124-074410-1809/) | `24b7565` | 笔记本（现 192.168.110.91）已完成 A4 跨机与 1.2-legacy 验证；`.92` 不再作为依赖 |
| 三平台互控（G4） | ❌ 未开始 | [实施方案](../DOC/plan/NYCDesk-三平台互控-实施方案-2026-11-24.md)、[任务卡](../DOC/plan/agent-task-cards.md) | — | 6 条方向 0 条有证据；前置 W0 + W1 |

## 2. 当前数字（一次改全，不要各处各写）

| 项 | 值 |
|---|---|
| 协议版本 | `protocol_version=2`、`schema_rev="3"` |
| 消息数 | 23 = 11 会话（id 1–11）+ 12 信令（id 101–112） |
| 错误码 | 17（9 原始 + 8 新增：VERSION_UNSUPPORTED / PAIR_CODE_INVALID / PAIR_CODE_EXPIRED / RATE_LIMITED / ROLE_CONFLICT / GRANT_DENIED / CAPABILITY_UNSUPPORTED / LEASE_EXPIRED） |
| 契约门禁项数 | 28 |
| ctest | 29/29 |
| 门禁 | 5/5；dup 3786/4000（1.51%）；secret 0；metrics 0.8349；selftest 17/17 |

## 3. 下一批（按依赖，不并行抢写）

1. **W1.1 + W1.2 + W1.3**（已提交 `7373cad`/`b00ade4`）：schema v3 + codegen + 契约门禁 28 项 + 会话双向化。
2. **W1.4–W1.6**：transport 抽象、viewer 契约、信令补齐。
3. **P2-A 静态页已落**（连接/配对 + 会话壳，`b4078bd`）；完整业务 UI 待 W1.5 + W2.1/W2.2。
4. **P2-B**：B1 CI/Presets、B2 结构化日志、B3 指标事件化已完成；B4 按「不另建测试二进制」收口（4 已覆盖/1 自动可测/2 部分/3 `DEFERRED`）；**B5 30 分钟门 PASS（6/6），8 小时门 `DEFERRED`**；四项证据 README 就位，提交见 [v2 执行方案](../DOC/NYCDesk-状态漂移清单与W1并行排期-2026-11-24.md) P0.7（待批准）。
5. 之后才并行 Windows / Linux / Android 三条平台线（W2/W3/W4）。
