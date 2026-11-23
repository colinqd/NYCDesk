# NYCDesk P0 阶段总结报告

> 执行依据：`DOC/NYCDesk-评审结论与最终方案-v1.1.md`、`DOC/plan/P0-implementation-tasks.md`
> 团队：software-nycdesk（架构 / 工程 / QA），主理人独立复核
> 日期：2026-11-21　范围：Stage A（协议单一事实源+门禁）、Stage B（可离线核心）、Stage C（硬件在环清单，BLOCKED）

---

## 1. 结论

| 项 | 结果 |
|---|---|
| Stage A 协议/门禁 | **关闭**（4 道门禁可用，7 个违规夹具自测全命中） |
| Stage B 原生+信令核心 | **关闭**（9 CTest 套件 / 103 用例；Go 全包测试绿；双承载端到端通过） |
| Stage C 设备验证 | **未执行**（环境 BLOCKED，仅交付清单+可跑脚本+模板） |
| 代码规模 | 127 个交付文件；手写非空行 **16,891**（测试 7,913 ≈ 47%，产品 8,978） |
| 复用纪律 | dup **1.44%**（阈值 3%）、平台层越界 **0**、契约检查 **18 项**、生成物与 schema 零漂移 |

**P0 的"软件侧"已完成到可冻结点；"可见性生死门"仍未验证**——本机无 MSVC/Windows SDK、无 X11、无 Flutter，G-CAD-0/G-Screen-0 必须在真实工作站执行。Stage A/B 全绿 ≠ G0 通过。

---

## 2. 阶段与证据

### Stage A — 协议单一事实源 + CI 门禁

| 项 | 数据 |
|---|---|
| 事实源 | `protocol/schema/protocol.toml`（22 消息 / 94 字段 / 11 枚举 / 8 常量）、`errors.toml`（13 码）、`profiles.toml`（office/cad 各 11 参数） |
| 生成物 | 11 个（Go 4 / C++ 3 / Dart 3 / manifest），头部固定 `DO NOT EDIT`，`gen.py --check` 零漂移 |
| 门禁 | 复制（token 级，3%）、模块边界（5 条规则）、契约（18 项字段级断言）、指标 |
| 门禁自测 | `--selftest` **7/7 DETECTED**（重复块、跨平台互引、业务逻辑下沉、profile 下沉、手改生成物、错误码改名、哈希篡改） |
| QA | PASS-WITH-ISSUES → 4 个门禁缺陷已修（profile 派生字面量漏检、契约只比条目数、selftest 恒真、哈希截断） |

### Stage B — 可离线验证的核心

| 模块 | 内容 | 验证 |
|---|---|---|
| `native/common` | 黑帧检测（BGRA/RGBA/NV12）、捕获回退阶梯（4 级+退避+锁屏暂停）、多屏/DPI 映射（含误差扩散）、帧分片重组（NACK/关键帧/超时）、5 态会话机+正交标志、冻结媒体接口 | 9 个 CTest 套件，**103 用例**，`-Werror` 零告警 |
| `server/signaling` | `wire`（NDJSON + RFC6455 服务端/客户端 + 控制帧校验 + 关闭握手）、`registry`（配对码一次性/TTL/限流/心跳清理）、`app`（双承载）、双壳 main + signtool | `go vet` 干净；`go test ./... -race` 全绿（含 `test/qa`）；覆盖率 app **82.0%** / registry **90.4%** / wire **84.6%** |
| 端到端 | ndjson 与 ws 双承载；真子进程 `--transport ws`；signtool 全链路 | e2e 6 组用例 PASS；`smoke-signaling.sh` 双轮 PASS |

### Stage C — 硬件在环（BLOCKED）

- 交付 16 文件 / 3,217 行：`tests/hil/{gcad0,gscreen0,longrun}` 清单、`ssim_compare.py`、`longrun_summary.py`、`collect_env.ps1`、`power_request_check.ps1`、3 份报告模板。
- 可在本机执行的已实测：`ssim_compare.py --selftest` **15/15**；`longrun_summary.py` 对 215 行样本输出完整指标表。
- 关键判据发现：**全黑画面 SSIM=1.0**，只靠 SSIM 会把黑屏判成"完美"，必须叠加非黑像素比。
- 环境采集实测：本机有 RTX 4050 + SolidWorks 2026 SP0，但存在 Todesk 虚拟显示适配器，`ready_for_gcad0=false`。

---

## 3. 缺陷闭环（12 项修复，全部附回归用例）

| 行为键 | 缺陷 | 级别 | 修复 |
|---|---|---|---|
| `lookup-device` | 信令回包绕过协议事实源，PascalCase 且泄漏 `last_seen/addr` | **P1** | 5 条 reply 进 schema（108–112），snake_case，内部类型唯一转换点，e2e 断言键集合 |
| `ctrl-len` | 控制帧长度 >125 被接受 | P2 | 扩展长度解析后、掩码校验前用 `length` 判断 |
| `ctrl-fin` | 分片控制帧被接受 | P2 | 控制帧必须 FIN=1 |
| `close-frame` | Close 后对端只见 EOF（close 帧被 `beginWrite` 拒后吞错）；后续修掉 TOCTOU | P2 | 发帧先于置关闭位 + `sync.Once`；闸门进 `writeMu`，close 为最后一帧 |
| `ws-unwired` | `NewWebSocketServer` 生产调用点为 0，却声称走 WS | P2 | `--transport ndjson\|ws` + 真子进程 e2e + 冒烟双轮 |
| `ladder-backoff` | 切换失败每帧重试 Init（16 帧 9 次） | P2 | 500ms 冷却，16 帧仅 1 次；置 0 可复现 9 次（反证） |
| `black-vs-nodata` | 真黑判 NoData、7px 采样共振 | P2/P3 | 语义收窄 + 双素数/逐行相位采样 |
| `rel-drift` | 150% 相对鼠标 ±1 净漂 1px | P3 | 误差扩散，往返净位移 0 |
| `lock-black` | 锁屏"合法黑帧"触发无谓换级直至 GiveUp | P2/P3 | `SetPeerLocked` 期间只豁免 Black，NoFrame 仍计数 |
| `bye-fake` | `signtool bye` 只本地打印 | P3 | 真连接发送并断言服务端关闭 |
| `header-bytes` | 媒体头字节序/越界/对齐无回归 | P3 | `protocol_header_test.cpp` 8 用例；变异大端 → 5 红 11 断言失败 |
| 门禁 4 项 | profile 派生漏检、契约只比条目、selftest 恒真、哈希截断 | P2/P3 | 规则 5 + 字段级断言 + 真 FAIL 路径 + 完整哈希 |

**仍存（不阻塞 P0 关闭）**：`retry_after_ms: 0` 恒存在（语义待清）；`wire` 覆盖率 0.1pp 抖动（噪声）；`relay(105)` 无正面用例；结构体字段 `required` 无语义门禁（e2e 兜底）。

---

## 4. 主理人独立复核（本轮亲自执行，未采信任何成员输出）

```
runall.py           → dup 1.4418% / boundary 0 / contract 18 / metrics n/a   EXIT 0
runall --selftest   → 7/7 DETECTED -> OK                                     EXIT 0
ctest               → 100% tests passed, 0 failed out of 9
go vet ./...        → OK
go test ./... -race → app / registry / wire / e2e / test/qa 全部 ok
smoke-signaling.sh  → ndjson + ws 双轮 PASS（exit 0）
```

---

## 5. 阻塞清单与解锁条件

| 项 | 阻塞原因 | 解锁条件 |
|---|---|---|
| G-CAD-0 可见性（生死门） | 无 MSVC + Windows SDK 10（C++/WinRT），WGC 头不存在 | 安装 VS 2022 Build Tools + SDK；验收机禁用 Todesk 虚拟显示 |
| G-Screen-0 黑屏/无头/锁屏 | 无 dummy plug、无真锁屏交互会话 | HDMI/DP dummy plug + 可 Win+L 的机器 |
| `native/linux_media` | Windows 主机，无 X11 头/库 | Linux 机器或 WSL2 |
| `apps/desktop_ui`、`apps/android` | 无 Flutter/Dart/Android SDK | 安装 Flutter 3.x + Android SDK |
| 30min/8h 长稳 | 依赖真实捕获+注入+传输 | P1 传输层 + 平台媒体实现 |
| Dart 生成物编译 | 无 SDK，仅结构级断言 | `dart analyze` 在有 SDK 机器补跑 |
| 远程解锁（v1.0 范围） | Windows 服务/凭据提供程序需 MSVC + 外部安全评审 | P2 最小链路 + P3 硬化 + 人类/外部评审签收 |

---

## 6. 下一步建议

1. **先解 G-CAD-0**：装 Build Tools + SDK，禁用虚拟显示，按 `tests/hil/gcad0/capture_matrix.md` 跑三路径 × 应用矩阵；黑屏即停，不进入媒体优化。同时用 Sunshine/Parsec 做 2 天基线。
2. **P1 前置**：`ws` 承载已可用，但 TLS 1.3/PAKE 未做；`transport` 仍是 TCP，UDP+FEC 在 P2。P1 可先做 Flutter UI 骨架（需 Flutter）+ 平台媒体适配器接口实现（需 MSVC）。
3. **带进 P1 的尾巴**：`relay` 正面用例、`retry_after_ms` 语义、结构体 `required` 运行时校验（或明确长期由 e2e 兜底）。
4. **门禁维护**：dup 是比值型，分母随测试增长会稀释；建议下轮增加"绝对重复 token 上限"作为辅助判据，不替换现值。

---

## 7. 交付物索引

- 协议/门禁：`protocol/`、`tools/ci/`、`docs/contracts.md`
- 原生核心：`native/common/`（10 头 7 源）、`tests/native/`（10 套件）
- 信令：`server/signaling/`（wire/registry/app/cmd/e2e/qa）
- HIL：`tests/hil/`、`tools/hil/`
- 报告：`reports/stage-a-{gates,metrics,qa}.md`、`stage-b-{native,signaling,metrics,qa,qa-fix}.md`、`stage-c-BLOCKED.md`、本文件
