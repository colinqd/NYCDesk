# Stage P1 · G1 出口清单（lead 复核版）

> **结论：代码与可复算证据项全部达成；G1 仍差 3 项外部/人工闭环。**
> 已闭环：E1–E8 的判据（含 E2 SRP 端到端、E6 按 16:56 裁决的 5min 口径）、双构建、24 项单测、5 道门禁。
> 未闭环：**A4 跨机轮（缺 `.92` 凭据）**、**E9 外部安全评审排期**、**P1-8 真实注入人工确认**。
> 按裁决推迟 P2：Linux、30 分钟长稳、Flutter 壳/产品 APK、P1-9 结构化观测。
>
> 生成：2026-11-23 17:45（Asia/Shanghai）；基线：`coord/status.md` §11–§13 + 本轮原始证据。
> 读法：✅ = 有原始证据且满足判据；🟡 = 部分/受阻；⛔ = 未做。

---

## 表 A · E1–E9

| 判据 | 要求要点 | 证据 | 状态 | 备注 |
|---|---|---|---|---|
| **E1** | 宿主起、打印 `port=`、干净退出 exit 0、无残留 | 本机 loopback 1000/1000；`.92` 自环 `sent=1000 received=1000 ordered=true reconnects=0`（`reports/evidence/p1-lan-a4/20261123-161500-lan/`） | ✅ | Ctrl+C 路径无单独原始输出 |
| **E2** | SRP 配对；`srp_ok`；错码 `AUTH_FAILED` | `reports/evidence/p1-e2-srp/20261123-172834/`（good/bad 两端日志）；`tools/test/smoke-e2e-srp.ps1` **13/13 PASS**（本轮 lead 复跑） | ✅ | 握手在全部业务消息之前；错码时 host `input_rx`=0 |
| **E3** | 帧数 ≥55/60s；SSIM ≥0.9 | 本机 60 帧 SSIM 0.9986；`.92` `ssim_y=0.9985`、写入 1920×1080 BMP | ✅ | 非跨机（见 A4） |
| **E4** | 键鼠可控无错位 | 本机 `--input-selftest` 15/15；`.92` 同项 15/15；Android 5 条 Input 6 项断言 | ✅ | 真实注入见 P1-8 |
| **E5** | 降级可见；1809 WGC 失败须 `capture_degraded=true` 且画面可见 | `.92` host：WGC `NotSupported` → **dxgi**，`capture_degraded=1`，`frames=90 dropped=0`，BMP 1920×1080；强制 `--capture gdi` 补轮 28.1fps | ✅ | 降级链与状态行同轮可见 |
| **E6** | 5min、无重连风暴、RSS 漂移 <5%、fps p05 ≥20 | `reports/evidence/p1-longrun/p1-6min-a/`：360s / 10795 帧 / p05 29.9 / 捕获失败 0 / host 漂移 0%、client 0.27%；`coord/verify_longrun.ps1` 七项 PASS | ✅ | 30min 按 §12 推迟 P2；`loopback-30min-b` 的 client 5.54% 列 P2 风险 |
| **E7** | 信令建会话；TLS 1.3 强制 | 本机 TLS1.3 全链 1000/1000；TLS1.2/明文/错 pin 反证；`.92`（1809）`TLS 1.3_key_exists=False`，`AcquireCredentialsHandle` 0x80090331 | ✅ | 1809 无 TLS1.3，信令路径不适用（§13）；已加明确提示 |
| **E8** | `runall` 全 PASS + `--selftest` ≥10/10 | 本轮：5/5 PASS（dup **3682**/4000、contract 21、secret 0、metrics reuse 0.8233）；selftest 10/10；ctest **24/24** | ✅ | dup 旧冲突已裁决（D-013 排除 hil/spike 脚手架） |
| **E9** | 外部安全评审排期 + IPC 预研过审 | 只有评审清单，无评审方/窗口/范围签字 | ⛔ | 人类项 |

---

## 表 B · P1-1..P1-11 与 A1–A5

| 项 | 要求 | 证据 | 状态 | 备注 |
|---|---|---|---|---|
| **P1-1** | 信令 TLS1.3 + 配对码硬化 | E7 证据；错码/TLS1.2/pin 反证 | ✅ | |
| **P1-2** | 编解码 + 22 消息 + Go↔C++ + codegen 零漂移 | `reports/p1-2-protocol-codec.md`；本轮 schema 扩展后 contract 仍 PASS | ✅ | SRP 字段扩展已重生成三端 |
| **P1-3** | framing/心跳/重连 + 双薄壳 | loopback 与 `.92` 自环 1000/1000 | ✅ | Linux 推迟 P2 |
| **P1-4** | TLS + SRP-6a + pin + 反重放 | SRP 已接 host/client（A/B/M1/M2 四拍）；RFC5054 KAT；6 个握手单测；反重放单测 | 🟡 | 残留：verifier 持久化/pin ACL 未做；nonce 窗口为进程内（跨连接重放实际由每次新 B/salt 拦下）；自研原语待 E9 评审 |
| **P1-5** | 采集→编码→发送 / 接收→解码→呈现 | MF 软编 1080p30；60 帧 SSIM 0.9986；`.92` 90 帧 | ✅ | 硬编 P2 |
| **P1-6** | ScanCode/ReleaseAll/相对鼠标 | 本机与 `.92` 15/15；`release_all` 计数对上 | ✅ | 真实注入见 P1-8 |
| **P1-7** | Flutter 桌面壳 | 仅 README | ⛔ | P2 |
| **P1-8** | Android 主控（无视频）→ Win 执行 | WiFi 27/27、TLS1.3 基线；5 条 Input 往返 6 项断言 | ✅（基线） | 真实 `SendInput` 待人工；产品 APK P2 |
| **P1-9** | 结构化日志/指标/脱敏 | 无模块，长稳靠 stdout/summary | ⛔ | 建议 P2 |
| **P1-10** | 契约 fixture / e2e / 真机清单 / 长稳 | ctest 24/24；E2/E3/E4/E6 脚本；「对端不读」未做 | 🟡 | 长稳按 5min 口径达成 |
| **P1-11** | dup 上限 / v2 断言 / required / 脱敏 | 5 门禁 PASS + 反证样例；selftest 10/10 | ✅ | 旧 FAIL 结果为历史基线 |
| **A1** | Windows Schannel / Linux P2 / SRP 应用层 / 禁自研 | D8 文本；TLS1.3 强制；SRP 复用 crypto 原语 | ✅ | 1809 不满足 TLS1.3，属 OS 能力 |
| **A2** | E3 以 SSIM 为主判据 | 0.9985/0.9986 | ✅ | |
| **A3** | 捕获先探测后降级 | 本机 WGC/DXGI→GDI；`.92` WGC→dxgi | ✅ | |
| **A4** | loopback + LAN 双机同项各一轮 | loopback 全项 ✅；`.92` 自环 E1–E5 ✅；**跨机轮未跑** | 🟡 | 缺 `.92` 登录凭据（本机无保存凭据、环境变量未设）；自环不构成 A4（F-24） |
| **A5** | 达上限先 drain 再关，无 RST | `host_runner.cpp` 释放键后一次 Tick 再 Close | 🟡 | 无「不产生 RST」复跑证据 |

---

## 表 C · 人类项 / 外部依赖

| 项 | 内容 | 状态 |
|---|---|---|
| **E9 外部安全评审** | 评审方/窗口/范围落纸，范围先 `crypto/`+`transport/` | ⛔ 未启动 |
| **E9 IPC 预研文档** | 服务/凭据 IPC 预研过审 | ⛔ 未见落盘 |
| **P1-8 真实注入** | 去 `--echo-only` 真实 `SendInput`，须无人使用且在人在场时执行 | ⛔ 待人工 |
| **A4 `.92` 跨机轮** | `.92` host ↔ 本机 client（media/input/5min）；runner 已就绪 `tools/lan-test/a4-cross-runner.ps1`（默认本机 host 47777 ← `.92` client，避开 `.92` 入站） | ⛔ 缺凭据 |
| **Linux** | **Linux 未验证，推迟 P2** | 不计入 |
| **Win10 1809 下限** | WGC 需 1903+；1809 用 DXGI/GDI 降级；信令需 TLS1.3（1903+） | 已记录 |
| **Flutter/产品 APK** | P2 | 不计入 |

---

## 不得记绿清单（截至 17:45）

1. **A4 跨机轮**：`.92` 自环 ≠ 跨机；缺凭据，未执行。
2. **A5**：无「达上限不产生 RST」的复跑证据。
3. **E9 / IPC**：评审未排期。
4. **P1-8 真实注入**：现有一律 `--echo-only`。
5. **P1-4 生产加固**：verifier 持久化、pin 文件 ACL、自研原语评审未完成。
6. **P1-7 / P1-9**：Flutter 壳与结构化观测未做（建议 P2）。
7. **30 分钟长稳**：按 §12 推迟 P2；不得把 6min 结果写成 30min。
8. **Linux / WGC@1809 / 硬编**：按裁决不做或不可用。

---

## 历史冲突裁决记录

| 项 | 结论 |
|---|---|
| E8 dup 3400 vs 4846 | 均非当前值。D-013 排除 `tests/hil/**`、`tests/spike/**` 后 **3682/4000**，未上调阈值；5/5 PASS |
| contract GBK Traceback | 本轮单跑与 runall 均 exit=0，未能复现；记为「暂消失」，不关闭风险 |
| E2 仅算法层 | 已被本轮 SRP 接线与 13/13 e2e 覆盖 |
| E6 630s 停摆 | 旧故障（组帧上限 64 片）已修；本轮 6min 捕获失败 0、帧连续 |
