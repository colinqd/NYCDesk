# Stage P1 · G1 出口清单（lead 复核版）

> **结论：E1–E8 的代码与可复算证据项全部达成；G1 仍差 3 项外部/人工闭环。**
> 已闭环：E1–E8 判据、D-018（SRP 走平台 CSPRNG）、D-026（TLS 1.3 优先 + 1809 的 1.2-legacy 回退）、
> 双工具链构建、24 项单测、5 道门禁、E2/E6/E7 本轮复跑。
> 未闭环：**A4 跨机轮（缺 `.92` 凭据）**、**E9 外部安全评审排期**、**P1-8 真实注入人工确认**。
> 按裁决推迟 P2：Linux、30 分钟长稳、Flutter 壳/产品 APK、P1-9 结构化观测。
>
> 生成：2026-11-23 22:10（Asia/Shanghai）；基线：`coord/status.md` §16–§19 + 本轮原始证据。
> 读法：✅ = 有原始证据且满足判据；🟡 = 部分/受阻；⛔ = 未做。

---

## 表 A · E1–E9

| 判据 | 要求要点 | 证据 | 状态 | 备注 |
|---|---|---|---|---|
| **E1** | 宿主起、打印 `port=`、干净退出 exit 0、无残留 | 本机 loopback 1000/1000；`.92` 自环 `sent=1000 received=1000 ordered=true reconnects=0`（`reports/evidence/p1-lan-a4/20261123-161500-lan/`） | ✅ | Ctrl+C 路径无单独原始输出 |
| **E2** | SRP 配对；`srp_ok`；错码 `AUTH_FAILED`；D-018 CSPRNG | `reports/evidence/p1-e2-srp/20261123-2141/`（good/bad 双端日志）；`reports/evidence/p1-d018-rng/`（实现哈希、零命中、两次取样、单测）；`tools/test/smoke-e2e-srp.ps1` **13/13 PASS** | ✅ | 握手在全部业务消息之前；错码 host `input_rx`=0；schema 变更记录见 `reports/stage-p1-security-srp.md` §12 |
| **E3** | 帧数 ≥55/60s；SSIM ≥0.9 | 本机 60 帧 SSIM 0.9986；`.92` `ssim_y=0.9985`、写入 1920×1080 BMP | ✅ | 非跨机（见 A4） |
| **E4** | 键鼠可控无错位 | 本机 `--input-selftest` 15/15；`.92` 同项 15/15；Android 5 条 Input 6 项断言 | ✅ | 真实注入见 P1-8 |
| **E5** | 降级可见；1809 WGC 失败须 `capture_degraded=true` 且画面可见 | `.92` host：WGC `NotSupported` → **dxgi**，`capture_degraded=1`，`frames=90 dropped=0`，BMP 1920×1080；强制 `--capture gdi` 补轮 28.1fps | ✅ | 降级链与状态行同轮可见 |
| **E6** | 5min、无重连风暴、RSS 漂移 <5%、fps p05 ≥20 | `reports/evidence/p1-longrun/p1-5min-b/`：300s / 8997 tx / 8996 rx / p05 30 / 捕获失败 0 / host 漂移 **1.44%**、client **0.28%** / reconnects 0；`run.log` 含 `RESULT: ALL PASS` + 12 条 PASS；`coord/verify_longrun.ps1 -RunLog` → **VERDICT PASS** | ✅ | 30min 按 §12 推迟 P2 |
| **E7** | 信令建会话；1.3 优先，1809 回退 1.2-legacy（D-026） | 原生复跑 `reports/evidence/p1-e7/20261123-2143-rerun/`：host/client `tls=1.3`、信令 `ver=1.3`、200/200 有序；Go TLS smoke `reports/evidence/p1-e7-tls/20261123-2142/`；错 pin/明文反证沿用 `p1-e7` 旧证据 | ✅ | 1.2-legacy 代码路径 + e2e（`TestRealProcessTLS12MinVersionIsExplicitFallback`）已验；**1809 实机未复跑**（A4 缺凭据） |
| **E8** | `runall` 全 PASS + `--selftest` ≥10/10 | 本轮：5/5 PASS（dup **3960**/4000 = 1.79%、contract 21、secret 0、metrics reuse 0.8237）；selftest 10/10；ctest **24/24**（MinGW；MSVC 产品构建 0 测试项） | ✅ | dup 旧冲突已裁决（D-013 排除 hil/spike 脚手架） |
| **E9** | 外部安全评审排期 + IPC 预研过审 | 只有评审清单，无评审方/窗口/范围签字 | ⛔ | 人类项；范围含 TLS 1.2 回退路径 |

---

## 表 B · P1-1..P1-11 与 A1–A5

| 项 | 要求 | 证据 | 状态 | 备注 |
|---|---|---|---|---|
| **P1-1** | 信令 TLS 1.3 优先 + 1.2 回退 + 配对码硬化 | E7 证据；默认 `-tls-min 1.3` 拒 1.2 客户端；显式 `-tls-min 1.2` 可启动并可握手（e2e）；错码/错 pin 反证 | ✅ | 服务端默认仍是 1.3；1.2 只由显式 flag 打开 |
| **P1-2** | 编解码 + 22 消息 + Go↔C++ + codegen 零漂移 | `reports/p1-2-protocol-codec.md`；schema 扩展后 contract 21 项仍 PASS | ✅ | SRP 字段扩展已重生成三端 |
| **P1-3** | framing/心跳/重连 + 双薄壳 | loopback 与 `.92` 自环 1000/1000 | ✅ | Linux 推迟 P2 |
| **P1-4** | TLS + SRP-6a + pin + 反重放 | SRP 已接 host/client（A/B/M1/M2 四拍）；RFC5054 KAT；握手单测 + D-018 CSPRNG；nonce 改 CSPRNG | 🟡 | 残留：verifier 持久化、pin ACL、自研原语待 E9 评审 |
| **P1-5** | 采集→编码→发送 / 接收→解码→呈现 | MF 软编 1080p30；60 帧 SSIM 0.9986；`.92` 90 帧 | ✅ | 硬编 P2 |
| **P1-6** | ScanCode/ReleaseAll/相对鼠标 | 本机与 `.92` 15/15；`release_all` 计数对上 | ✅ | 真实注入见 P1-8 |
| **P1-7** | Flutter 桌面壳 | 仅 README | ⛔ | P2 |
| **P1-8** | Android 主控（无视频）→ Win 执行 | WiFi 27/27、TLS 基线；5 条 Input 往返 6 项断言 | ✅（基线） | 真实 `SendInput` 待人工；产品 APK P2 |
| **P1-9** | 结构化日志/指标/脱敏 | 无模块，长稳靠 stdout/summary | ⛔ | 建议 P2 |
| **P1-10** | 契约 fixture / e2e / 真机清单 / 长稳 | ctest 24/24；E2/E3/E4/E6 脚本；「对端不读」未做 | 🟡 | 长稳按 5min 口径达成 |
| **P1-11** | dup 上限 / v2 断言 / required / 脱敏 | 5 门禁 PASS + 反证样例；selftest 10/10 | ✅ | 旧 FAIL 结果为历史基线 |
| **A1** | Windows Schannel / Linux P2 / SRP 应用层 / 禁自研 | D8 文本；1.3 优先 + 1809 回退 1.2（D-026）；SRP 复用 crypto 原语 | ✅ | 自研 bignum/SHA 待 E9 评审 |
| **A2** | E3 以 SSIM 为主判据 | 0.9985/0.9986 | ✅ | |
| **A3** | 捕获先探测后降级 | 本机 WGC/DXGI→GDI；`.92` WGC→dxgi | ✅ | |
| **A4** | loopback + LAN 双机同项各一轮 | loopback 全项 ✅；`.92` 自环 E1–E5 ✅；**跨机轮未跑** | 🟡 | 缺 `.92` 登录凭据（本机无保存凭据、`NYCDESK_LAN_PASSWORD` 未设）；自环不构成 A4（F-24） |
| **A5** | 达上限先 drain 再关，无 RST | `host_runner.cpp` 释放键后一次 Tick 再 Close | 🟡 | 无「不产生 RST」复跑证据 |

---

## 表 C · 人类项 / 外部依赖

| 项 | 内容 | 状态 |
|---|---|---|
| **E9 外部安全评审** | 评审方/窗口/范围落纸，范围 `crypto/`+`transport/`（含 1.2-legacy 路径） | ⛔ 未启动 |
| **E9 IPC 预研文档** | 服务/凭据 IPC 预研过审 | ⛔ 未见落盘 |
| **P1-8 真实注入** | 去 `--echo-only` 真实 `SendInput`，须无人使用且在人在场时执行 | ⛔ 待人工 |
| **A4 `.92` 跨机轮** | `.92` host ↔ 本机 client（media/input/5min）；runner 已就绪 `tools/lan-test/a4-cross-runner.ps1`（默认本机 host 47777 ← `.92` client，避开 `.92` 入站） | ⛔ 缺凭据 |
| **Linux** | **Linux 未验证，推迟 P2** | 不计入 |
| **Win10 1809 下限** | WGC 需 1903+；1809 用 DXGI/GDI 降级；信令 1809 走 1.2-legacy，服务端需显式 `--tls-min 1.2`（D-026） | 已实现，实机未复跑 |
| **Flutter/产品 APK** | P2 | 不计入 |

---

## 不得记绿清单（截至 22:10）

1. **A4 跨机轮**：`.92` 自环 ≠ 跨机；缺凭据，未执行。
2. **1809 实机 E7**：1.2-legacy 代码路径与 e2e 已验，但 `.92` 上的真机信令未复跑（同一凭据阻塞）。
3. **A5**：无「达上限不产生 RST」的复跑证据。
4. **E9 / IPC**：评审未排期。
5. **P1-8 真实注入**：现有一律 `--echo-only`。
6. **P1-4 生产加固**：verifier 持久化、pin 文件 ACL、自研原语评审未完成（CSPRNG 已完成）。
7. **P1-7 / P1-9**：Flutter 壳与结构化观测未做（建议 P2）。
8. **30 分钟长稳**：按 §12 推迟 P2；不得把 5/6min 结果写成 30min。
9. **Linux / WGC@1809 / 硬编**：按裁决不做或不可用。

---

## 本轮变更（D-018 / D-026 落地）

| 区域 | 文件 | 变更 |
|---|---|---|
| CSPRNG 门面 | `native/common/include/nycdesk/crypto/random.hpp`、`src/crypto/random.cpp` | Windows `BCryptGenRandom` / Linux `getrandom`；失败即致命 |
| SRP | `src/crypto/srp6a.cpp` | `a/b/salt` 去掉 `mt19937_64`，改 `RandomBytes`；KAT 固定值保留 |
| 握手 nonce | `src/session/srp_handshake.cpp` | 防重放 nonce 同步改 CSPRNG |
| TLS 客户端 | `native/win_media/tls_schannel.cpp`、`include/nycdesk/transport/tls.hpp` | `DialTls`：1.3 优先，仅 0x80090331/0x8009030E 回退 1.2-legacy；两条路径共用 SPKI pin；返回协商版本 |
| 信令客户端 | `src/signaling/signaling_client.cpp`、头文件 | 透传协商版本，`tls_version()` 供日志 |
| 启动日志 | `native/client/main.cpp`、`native/host/main.cpp` | `tls=1.3` 改为实际版本（可为 `tls=1.2-legacy`） |
| Go 服务端 | `server/signaling/internal/app/launch.go`、`internal/wire/tls.go`、`internal/app/server.go` | `-tls-min` 接受 1.3（默认）/1.2，拒绝 1.0/1.1；日志打实际 `min=` |
| Go 测试 | `internal/app/launch_internal_test.go`、`internal/wire/tls_test.go`、`test/e2e/tls_test.go` | 1.2 可启动且能握手；1.1 拒绝；默认 1.3 拒 1.2 客户端反证保留 |

---

## 历史冲突裁决记录

| 项 | 结论 |
|---|---|
| E8 dup 3400 vs 4846 | 均非当前值。D-013 排除 `tests/hil/**`、`tests/spike/**` 后本轮 **3960/4000**（1.79%），未上调阈值；5/5 PASS |
| contract GBK Traceback | 本轮单跑与 runall 均 exit=0，未能复现；记为「暂消失」，不关闭风险 |
| E2 仅算法层 | 已被 SRP 接线、13/13 e2e 与 D-018 CSPRNG 覆盖 |
| E6 630s 停摆 | 旧故障（组帧上限 64 片）已修；`p1-5min-b` 捕获失败 0、帧连续 |
| 1809 只能 TLS 1.3？ | 否。D-026：1.3 优先；Schannel 无 1.3 时回退 1.2-legacy（强加密 + 仍 pin），日志标 `tls=1.2-legacy` |
| SRP 随机数短板 | 已由 D-018 关闭（平台 CSPRNG + 取证 + 单测） |
