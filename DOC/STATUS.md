---
status: current
as_of: 2026-11-24
owner: project-maintainer
head_commit: 7373cad
scope: 全仓库「当前状态」的唯一入口；历史报告保留但不得冒充当前状态
---

# NYCDesk 当前状态（唯一入口）

> 规则：**状态只写在这里**。README / 各平台 README / 计划文档只写稳定事实，并链接回本表，不复制状态。
> 每行必须给出可点击的证据路径；没有证据的项一律 `BLOCKED-EXTERNAL` / `DEFERRED`，不写通过。

## 1. 子系统状态

| 子系统 | 状态 | 证据 | 最后更新 | 备注 |
|---|---|---|---|---|
| 协议事实源 `protocol/schema` | ✅ 可用 | [protocol/README.md](../protocol/README.md)、[manifest.json](../protocol/gen/manifest.json)、[evidence](../reports/evidence/w1-1-schema/20261124/) | 工作区（未提交） | `protocol_version=2`、`schema_rev="3"`；**23 条消息**（session 1–11、signaling 101–112），17 错误码；媒体头 20 B；W1.1 已落地 |
| 代码生成（C++/Go/Dart） | ✅ 可用 | [gen --check 证据](../reports/evidence/w1-1-schema/20261124/)、[codegen/README.md](../protocol/codegen/README.md) | 工作区（未提交） | 三语言生成 JSON 编解码；12 个生成文件与 schema 一致（schema_rev=3） |
| 门禁（dup/boundary/contract/metrics/secret） | ✅ 绿 | [stage-b-metrics.md](../reports/stage-b-metrics.md)、[evidence](../reports/evidence/p2-a-ui/20261124/) | 工作区（未提交） | runall **5/5**：dup 3786/4000、secret 0、contract **28 项**、metrics 0.8349（阈值未改） |
| 门禁自测 `--selftest` | ✅ 17/17 | 同上 | 工作区（未提交） | 每个违规夹具都能被检出（contract 自测 11/11） |
| Windows 原生 `native/common` + `win_media` | 🟡 可用（有已知缺口） | [ctest 证据](../reports/evidence/w1-3-session/20261124/) | 工作区（未提交） | ctest **28/28**、MSVC `/W4 /WX` 零告警；TLS 1.3 优先 + 1809 回退 1.2；**R-10（TOFU 未接入）/R-11（TLS 分片）未修** |
| TLS 总 deadline 与诊断 | ✅ 已落 | [p2-tls-fragmentation](../reports/evidence/p2-tls-fragmentation/20261124-112000/) | `28692f7` | Timeout/Eof/IoError 可区分；缺口：1.2-legacy 需 `.92`、多 record/extra 明文无专门用例 |
| 信令服务器 `server/signaling` | 🟡 可用（单实例） | [coord/status.md §34](../coord/status.md) | `24b7565` | register/lookup/connect/candidate/ping/error + 5 条 reply；**candidate 只落库不推送、relay 未接线、connect 不校验身份**（F-04） |
| 会话层双向化 | ✅ 已落（W1.3） | [证据](../reports/evidence/w1-3-session/20261124/README.md)、[spec](specs/w1-3-session/spec.md) | 工作区（未提交） | `InputGrant` 租约 + `PeerSession` 双向 pump/媒体按 `stream_id` 分流/每方向释放/版本校验（修 F-05）；runner 暂 `grant_required=false`，三端升级后翻 true |
| viewer / 本地输入（渲染与采集） | ❌ 未开始 | 实施方案 §5.1 | — | 全仓库无 Present / 无本地输入采集（F-09/F-10）；W1.5 交付契约 + offscreen 参考实现 |
| Flutter 桌面 `apps/desktop_ui` | 🟡 P2-A 静态页 | [p2-a-ui 证据](../reports/evidence/p2-a-ui/20261124/README.md) | 工作区（未提交） | 连接/配对页 + 会话只读壳；错误文案取自生成物 `ProtocolErrorCode`（F-14 部分缓解）；`analyze` 0、`test` 6/6、Windows Debug 构建通过；**无 ffi/websocket/纹理，真实对接待 W1.5/W2.1/W2.2**（D-051） |
| Android | ❌ 仅 README | [apps/android/README.md](../apps/android/README.md) | — | SDK/NDK/许可证就绪；无工程、无 APK；`maven.google.com` 超时需镜像 |
| Linux `native/linux_media` | ❌ 仅 README | [native/linux_media/README.md](../native/linux_media/README.md) | — | 0 LOC；五个源文件 W3.x 才创建 |
| G1 出口（P1） | 🟡 待外部签字 | [stage-p1-g1-exit.md](../reports/stage-p1-g1-exit.md) | `24b7565` | E2/E6 PASS（P1 口径）；E8 ctest 25/25、dup 1.57%、metrics 0.8249 |
| E9 外部安全评审 | 🔶 BLOCKED-EXTERNAL | [e9-security-review-package.md](../reports/e9-security-review-package.md) | `24b7565` | 材料齐，缺评审方/窗口期/签字；解锁条件见 [p1-closeout-conditional.md](../coord/p1-closeout-conditional.md) |
| A4 跨机 / E7-1809 真机 | 🔶 BLOCKED-EXTERNAL | [coord/decisions.md D-035/D-039](../coord/decisions.md) | `24b7565` | `.92` 关机 + 无凭据；解锁条件：开机 + 登录 + `NYCDESK_LAN_PASSWORD` |
| 三平台互控（G4） | ❌ 未开始 | [实施方案](../DOC/plan/NYCDesk-三平台互控-实施方案-2026-11-24.md)、[任务卡](../DOC/plan/agent-task-cards.md) | — | 6 条方向 0 条有证据；前置 W0 + W1 |

## 2. 当前数字（一次改全，不要各处各写）

| 项 | 值 |
|---|---|
| 协议版本 | `protocol_version=2`、`schema_rev="3"` |
| 消息数 | 23 = 11 会话（id 1–11）+ 12 信令（id 101–112） |
| 错误码 | 17（9 原始 + 8 新增：VERSION_UNSUPPORTED / PAIR_CODE_INVALID / PAIR_CODE_EXPIRED / RATE_LIMITED / ROLE_CONFLICT / GRANT_DENIED / CAPABILITY_UNSUPPORTED / LEASE_EXPIRED） |
| 契约门禁项数 | 28 |
| ctest | 28/28 |
| 门禁 | 5/5；dup 3786/4000（1.51%）；secret 0；metrics 0.8349；selftest 17/17 |

## 3. 下一批（按依赖，不并行抢写）

1. **W1.1 + W1.2 + W1.3**（已落地，未提交）：schema v3 + codegen + 契约门禁 28 项 + 会话双向化。
2. **W1.4–W1.6**：transport 抽象、viewer 契约、信令补齐。
3. **P2-A 静态页已落**（连接/配对 + 会话壳，未提交）；完整业务 UI 待 W1.5 + W2.1/W2.2。
4. 之后才并行 Windows / Linux / Android 三条平台线（W2/W3/W4）。
