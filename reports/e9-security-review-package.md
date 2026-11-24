# E9 外部安全评审包（NYCDesk G1 · 2026-11-24）

> **状态：评审包已就绪，等待外部评审方排期与签字（BLOCKED-EXTERNAL）。**
> 本文是**送审材料索引 + 范围界定 + 已知风险清单**，不是评审结论；任何一项在签字前都不得记为通过，
> G1 也不得据此整体签收（见 `coord/decisions.md` D-031/D-034 的同类先例）。
> 配套文档：[`docs/service-ipc-preprint.md`](../docs/service-ipc-preprint.md)（服务/凭据 IPC 预研，同样待过审）。

## 1. 评审范围

### 1.1 范围内（必须看）

| 域 | 内容 | 位置 |
|---|---|---|
| 密码学原语 | SRP-6a（RFC 5054，含与 RFC 的差异说明）、SHA-2、KDF、大数、CSPRNG、重放窗口、pin 存储 | `native/common/src/crypto/`、`include/nycdesk/crypto/` |
| TLS 传输 | Schannel 客户端 `DialTls`（1.3 优先 / 1.2-legacy 回退）、SPKI pin 校验、协商版本复核 | `native/win_media/tls_schannel.cpp`、`include/nycdesk/transport/tls.hpp` |
| 帧与通道 | 长度前缀帧、会话通道状态机 | `native/common/src/transport/{framing,channel}.cpp` |
| 信令服务 | Go 服务端 TLS 配置（默认 `-tls-min 1.3`，显式 1.2）、注册/心跳、候选地址下发 | `server/signaling/` |
| 会话认证 | SRP 配对成功/失败路径、错误码 `AUTH_FAILED`、配对码强度与重试 | `native/common/src/session/`、`reports/stage-p1-security-srp.md` |
| 输入注入边界 | UIPI/完整性级别导致的静默失败语义 | `native/win_media/input_win.cpp` 文件头 + `reports/evidence/p1-8-sendinput/README-20261124.md` |

### 1.2 范围外（本轮不评审）

- 媒体编解码链路（MF/WGC/DXGI/GDI）——功能与性能另列（E1/E3/E5）。
- Android 控制面基线实现（`apps/android*`），只评审其 TLS/SRP 参数是否与 Windows 端一致。
- 服务/凭据 IPC 的实现：**当前未实现**，只有预研稿；v0 落地后再单独送审。
- Linux、30 分钟长稳、产品 APK：P2，不作为 G1 评审对象。

## 2. 关键设计事实（评审方需先知道的口径）

1. **TLS 版本策略（D-026/D-027）**：TLS 1.3 优先；仅当本机 Schannel 无 1.3（Win10 < 1903，`0x80090331/0x8009030E`）
   才回退 `SCHANNEL_CRED + SP_PROT_TLS1_2_CLIENT + SCH_USE_STRONG_CRYPTO`；**任何路径都强制 SPKI pin，禁止明文**；
   日志打印 `tls=1.2-legacy` 以便区分。服务端默认 `-tls-min 1.3`，1809 部署需显式 `-tls-min 1.2`。
2. **认证模型**：当前产品用 `--tls-pin` 显式配置服务端证书 SPKI SHA-256（64 hex）；TOFU 落盘模块
   `crypto/pin_store` 已加固但**尚未接入产品路径**（见 R-10）；应用层 SRP-6a 用于会话配对。
   两者独立，pin 只解决「连的是不是同一个服务端」，不解决「对端用户是谁」。
3. **SRP 与 RFC 的差异（已文档化）**：K = H(PAD(S))；M1/M2 定长填充；SHA-1 仅用于 RFC 5054 附录 B 的 KAT，
   生产默认 SHA-256 + 2048 位组；a/b 与 salt 一律来自平台 CSPRNG（D-018：Windows `BCryptGenRandom`）。
4. **序号与重放**：`Input.seq` 单调递增 + 256 位窗口（`input_pipeline.cpp`）；`transport/replay_window` 另有帧级窗口。
   回退/重复一律丢弃并计数（`dropped_stale`），不放行重放。
5. **失败语义**：注入层把「被 UIPI 静默丢弃」翻成 `IoError`，不重试、不伪装成功；`ReleaseAll` 只释放自己按下的键。

## 3. 材料索引

| # | 材料 | 用途 |
|---|---|---|
| M1 | `docs/contracts.md`（rev=2） | 跨端契约、输入编码、门禁判据 |
| M2 | `reports/stage-p1-security-srp.md` | SRP/配对的设计与证据说明 |
| M3 | `reports/p1-1-tls.md` | TLS 客户端与 pin 的实现说明 |
| M4 | `reports/p1-3-transport.md` | 帧/通道/重放窗口 |
| M5 | `reports/stage-p1-input-e2e.md` | 输入端到端（含 UIPI 边界） |
| M6 | `reports/stage-p1-g1-exit.md` | G1 出口清单与达成/未达成口径 |
| M7 | `coord/decisions.md` | D-005/D-013/D-018/D-026/D-027/D-031/D-034 等已定裁决 |
| M8 | `coord/status.md` §16–§26 | 逐项状态与原始证据指向 |
| M9 | `reports/evidence/p1-e2-srp/` | SRP 正/负路径原始日志 |
| M10 | `reports/evidence/p1-e7/20261124-074410-1809/` | 1809 真机 1.2-legacy（50/50，服务端 `ver=1.2`） |
| M11 | `reports/evidence/p1-a5-drain/` | 会话结束 drain，无 RST |
| M12 | `reports/evidence/p1-8-sendinput/README-20261124.md` | 真实注入取证 + 沙箱吞输入的根因 |
| M13 | `docs/service-ipc-preprint.md` | IPC v0 预研（待过审） |

## 4. 已知风险与处置

| 编号 | 风险 | 现状 | 处置/建议 |
|---|---|---|---|
| R-1 | `crypto/bignum_vendor.cpp` 为大数实现的 vendored 代码，来源、许可与已知漏洞未独立审计 | 未评审 | 评审方给出「可用 / 需替换」结论；必要时改为成熟库 |
| R-2 | `crypto/pin_store` 仍是「本地文件 + 单进程」语义：无文件 ACL、无锁（P1-4 遗留） | **模块已修（2026-11-24，P1-4）**：原子写（临时文件 + rename）、`FileLock` 首连互斥且不覆盖、Windows DACL（OWNER/SYSTEM FULL，Administrators 只读）/ POSIX 0600；证据 `reports/evidence/p1-4-hardening/20261124-082905/`（ctest 25/25、runall 5/5）。**产品接入：未接**（见 R-10） | 评审方确认 DACL 组合与「拿锁超时返回 Busy」语义可接受 |
| R-3 | SRP verifier 持久化未实现（当前只在内存/测试夹具） | **已实现存储模块（2026-11-24，P1-4）**：`crypto/verifier_store` 格式 v1（版本硬门禁、group/hash 白名单、salt 32 hex、verifier 512 hex）、损坏拒绝、原子保存；**未接 host 握手**——现有配对码为每会话一次性口令，持久化需产品决策 | 评审方确认格式/迁移/失败语义，并裁定「verifier 接入」是否作为 G2 条件 |
| R-4 | TLS 1.2 回退降低协议下限 | 已按 D-026 落地并有 1809 实机证据 | 强制 pin + 强套件 + 禁明文；评审方确认该组合可接受 |
| R-5 | SRP 的 K 定义与 RFC 5054 附录 B 的 `<premaster secret>` 不同 | 已在 `srp6a.hpp` 头注释说明 | 评审方确认「K = H(PAD(S))」不引入跨实现互操作风险 |
| R-6 | UIPI/完整性级别导致注入静默失效 | 已实测并文档化（低 IL/沙箱上下文） | 产品口径：失败即报错，不提权、不代注入 |
| R-7 | 候选地址、配对码可能进入日志 | 需逐点确认 | 评审方抽查日志脱敏；配对码与 pin 一律不落盘 |
| R-8 | 自签证书 + pin 是否关闭链验证、吊销如何处理 | 需评审方确认现有策略 | 明确「pin 为准、链验证仅辅助」的书面结论 |
| R-9 | Android 端 TLS 参数与 Windows 端一致性 | 基线已跑 | 评审方抽查 minSdk/CipherSuite/证书校验实现 |
| R-10 | pin_store TOFU 未接入产品：当前 pin 由 `--tls-pin` 显式传入；DPAPI 与「目录仅本用户可写」属 IPC 落地目标态（T-4/§4.4） | **口径已修（2026-11-24）**；代码未接 | 评审方裁定「模块就绪、产品未接」是否可接受；G2 前给出接入计划 |
| R-11 | TLS 记录读取未做分片缓冲：`Channel` 把 recv 超时设为 0，`ReadRecord` 先读 5 字节头再读体，体未到即返回 false 并丢弃已读头（`channel.cpp:52`、`tls_schannel.cpp:107-121`） | **未修（内部预审发现）** | 长跑/大帧可能错帧；评审方裁定是否 G1 前必修（建议 G1 前补缓冲 + 分片回归） |
| R-12 | rx 队列满时停止读（背压），但存活判定按「收到字节」计时（`channel.cpp:255-256`、`148-154`） | **已修（2026-11-24，R-12）**：队列满视为主动停读，`Tick` 前移存活计时并跳过判死；恢复读取后重新计时。证据 `reports/evidence/r12-backpressure/20261124-104537/`（ctest 25/25、runall 5/5、MSVC 零告警） | 评审方确认「背压期不判死」不会长期掩盖真实失联（应用永久卡死由上层看门狗处理） |
| R-13 | `InputPipeline::Flush()` 吞掉 `DeliverPendingMove()` 错误（`input_pipeline.cpp:205`）；SRP M1 不匹配时仍写出 `session_key`（`srp6a.cpp:830-837`，调用方必须 gate `ok`） | **已修（2026-11-24，R-13）**：`Flush()` 返回 `Status` 并新增 `delivery_errors`；移动失败时**不注入**后续 Button/Wheel/Key（ReleaseAll 仍执行）；SRP 失败时 `session_key`/`proof_m2` 清零。证据 `reports/evidence/r13-failure-semantics/20261124-103829/`（ctest 25/25、runall 5/5、MSVC 零告警） | 评审方确认「失败即报错、不点旧坐标」语义可接受 |

## 5. 评审问题清单（需逐条书面回答）

| 编号 | 问题 | 期望产出 |
|---|---|---|
| Q-1 | TLS 1.2-legacy 回退是否满足「禁明文 + 强制 pin」的安全目标 | 结论 + 理由 |
| Q-2 | 自签证书场景下，是否接受「pin 优先、链验证辅助」 | 结论 |
| Q-3 | SRP-6a 的 K/M1/M2 定义差异是否需要改实现或仅需文档 | 结论 + 整改项（如有） |
| Q-4 | `bignum_vendor` 是否可继续使用 | 结论 + 依据 |
| Q-5 | pin 文件 ACL/原子写/并发首连竞态的整改优先级 | 优先级 + 验收口径 |
| Q-6 | 重放窗口 256 位与 seq 单调策略是否足够（TCP 有序前提） | 结论 |
| Q-7 | 日志脱敏范围（配对码、pin、SID、候选地址） | 抽查结论 |
| Q-8 | 输入注入失败语义（IoError，不重试）是否可接受 | 结论 |
| Q-9 | 1809 支持带来的协议面扩大是否可接受 | 结论 |
| Q-10 | IPC v0 预研的威胁模型与 ACL 方案是否可作为实现基线 | 结论 + 修改意见 |
| Q-11 | 是否要求补充静态扫描/模糊测试证据（当前只有单测 + 门禁） | 要求清单 |
| Q-12 | 遗留项（R-2/R-3）是否可作为 G1 的条件签收项 | 明确「可/不可」 |

## 6. 复跑与取证（评审方可独立验证）

```powershell
# 构建（MSVC，Git Bash + LF 脚本）
& 'C:\Program Files\Git\bin\bash.exe' tools/build/build_win_media.sh

# 单测与门禁
ctest --test-dir build/native --output-on-failure      # 25/25
python tools/ci/runall.py                              # 5/5（dup/contract/secret/metrics/...）

# 输入端到端（echo-only，无注入）
python tools/... （见 reports/stage-p1-input-e2e.md 的命令清单）
```

注：`tools/build/build_win_media.sh` 为 LF 脚本，在 Windows 上必须用 Git Bash 执行；直接 `bash` 会命中 WSL。

## 7. 签字表（待填）

| 项 | 内容 |
|---|---|
| 评审方（姓名/组织） | |
| 评审窗口（起止时间） | |
| 评审范围确认（§1.1 / §1.2） | |
| 结论（通过 / 有条件通过 / 不通过） | |
| 条件项（对应 Q/R 编号） | |
| 签字与日期 | |

**退出标准（E9 判定）**：签字表齐全 + 高危项清零或有书面接受 + 评审记录归档到 `reports/`。
在此之前 E9 记 **BLOCKED-EXTERNAL**，`reports/stage-p1-g1-exit.md` 不得把 E9 记 ✅。

## 8. 本轮附带产出（2026-11-24）

- **P1-8 真实注入已取证**：鼠标 4/4 点位 + F24 按键；根因是 agent 沙箱 job 吞合成输入（非产品缺陷），
  证据与复现见 M12。该项仍需人工签字，故仍列 BLOCKED-EXTERNAL 的「签字」半边。
- **A4 跨机 / 1809 真机 E7 / A5 drain** 已闭环，证据见 M10/M11 与 `p1-lan-a4-cross/`。
