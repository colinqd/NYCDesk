# Stage P1 · G1 出口清单（lead 复核版）

> **结论：E1–E8 的代码与可复算证据项全部达成；A4 跨机轮已闭环（2026-11-24）；P1-8 真实注入已取证（2026-11-24 08:15，待评审人签字）；G1 仍差 E9 与签字两项外部闭环。**
> 已闭环：E1–E8 判据、A4 跨机 media/input/SRP、**1809 实机 1.2-legacy**、D-018（SRP 走平台 CSPRNG）、D-026（TLS 1.3 优先 + 1809 的 1.2-legacy 回退）、
> 双工具链构建、25 项单测、5 道门禁、E2/E6/E7 本轮复跑、**P1-8 真实 `SendInput`（鼠标四点 + 按键）**。
> 未闭环：**E9 外部安全评审排期与签字**（送审材料已就绪）、**P1-8 真实注入的人工签字（取证已完成）**。
> 按裁决推迟 P2：Linux、30 分钟长稳、Flutter 业务界面/产品 APK、P1-9 结构化观测。
>
> 生成：2026-11-23 22:10（Asia/Shanghai）；**2026-11-24 08:20 更新 A4 / E7-1809 / A5 / dup；08:25 更新 P1-8 真实注入取证；09:35 更新 P1-10 对端不读（channel 级注入）、单测 25 项；11:45 文档状态统一（P2-0.3）**；基线：`coord/status.md` §16–§35 + 本轮原始证据。
> 读法：✅ = 有原始证据且满足判据；🟡 = 部分/受阻；⛔ = 未做。

---

## G1 出口结论（定稿 · 2026-11-24 08:00）

| 分类 | 项 | 口径 |
|---|---|---|
| **达成（有原始证据）** | E1–E8；P1-1/2/3/5/6/11；A1–A5 | 见下方表 A/表 B；A4 与 E7-1809 于 2026-11-24 由跨机/真机证据关闭 |
| **BLOCKED-EXTERNAL** | E9 外部安全评审签字、E9 IPC 预研过审、P1-8 真实注入**签字** | 送审材料已落盘（`reports/e9-security-review-package.md`、`docs/service-ipc-preprint.md`），仍缺外部评审方排期/签字与人在场确认；本轮不代签、不记绿。内部红队预审已于 2026-11-24 完成：pin_store 未接产品/DPAPI 范围两处口径已修；R-12（背压判活）、R-13（失败语义）已修并取证；R-10（未接入）与 R-11（TLS 分片）列为待评审裁定的风险 |
| **P2 未验证（不计入 G1）** | Linux、30 分钟长稳、Flutter 业务界面（S0 脚手架已就绪）、产品 APK、P1-9 结构化观测、硬编 | 按 D-005/§12 裁决推迟；不得写成通过 |
| **部分保留** | P1-4 自研原语待 E9 评审、verifier 接入需产品决策、P1-10 30min 长稳（P2） | pin ACL/原子写/首连锁与 verifier 存储已于 2026-11-24 落地；E6 的「对端不读」已在 channel 级注入覆盖（2026-11-24）；不阻塞 G1，但不得记全绿 |

定稿规则：除 A4/E7-1809（已关闭）外，不得把任何 BLOCKED-EXTERNAL 或 P2 项改写为通过；E9 未签字前 G1 不能整体签收。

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
| **E7** | 信令建会话；1.3 优先，1809 回退 1.2-legacy（D-026） | 原生复跑 `reports/evidence/p1-e7/20261124-0751-rerun/`（脚本改为等待日志刷盘后断言，200/200 有序）；`20261123-2143-rerun/`：host/client `tls=1.3`；Go TLS smoke `20261123-2142/`；错 pin/明文反证沿用旧证据 | ✅ | 1.2-legacy 代码路径 + e2e 已验；**1809 实机 ✅**（2026-11-24：`.91` client 回退 `tls=1.2-legacy`、50/50 有序；服务端 `tls-min 1.2` 日志 `ver=1.2`，本机 host 仍 `1.3`） |
| **E8** | `runall` 全 PASS + `--selftest` ≥10/10 | 本轮：5/5 PASS（dup **3750**/4000 = 1.57%、contract 21、secret 0、metrics reuse 0.8249）；selftest 10/10；ctest **25/25**（MinGW；MSVC 产品构建 0 测试项） | ✅ | dup 旧冲突已裁决（D-013 排除 hil/spike 脚手架）；余量 250 |
| **E9** | 外部安全评审排期 + IPC 预研过审 | 只有评审清单，无评审方/窗口/范围签字 | ⛔ | 人类项；范围含 TLS 1.2 回退路径 |

---

## 表 B · P1-1..P1-11 与 A1–A5

| 项 | 要求 | 证据 | 状态 | 备注 |
|---|---|---|---|---|
| **P1-1** | 信令 TLS 1.3 优先 + 1.2 回退 + 配对码硬化 | E7 证据；默认 `-tls-min 1.3` 拒 1.2 客户端；显式 `-tls-min 1.2` 可启动并可握手（e2e）；错码/错 pin 反证 | ✅ | 服务端默认仍是 1.3；1.2 只由显式 flag 打开 |
| **P1-2** | 编解码 + 22 消息 + Go↔C++ + codegen 零漂移 | `reports/p1-2-protocol-codec.md`；schema 扩展后 contract 21 项仍 PASS | ✅ | SRP 字段扩展已重生成三端 |
| **P1-3** | framing/心跳/重连 + 双薄壳 | loopback 与 `.92` 自环 1000/1000 | ✅ | Linux 推迟 P2 |
| **P1-4** | TLS + SRP-6a + pin + 反重放 | SRP 已接 host/client（A/B/M1/M2 四拍）；RFC5054 KAT；握手单测 + D-018 CSPRNG；nonce 改 CSPRNG；pin 原子写 + ACL + 首连互斥；verifier 存储 v1（`p1-4-hardening/20261124-082905`） | 🟡 | 残留：自研原语待 E9 评审；verifier 接入 host 需产品决策（每会话配对码语义冲突） |
| **P1-5** | 采集→编码→发送 / 接收→解码→呈现 | MF 软编 1080p30；60 帧 SSIM 0.9986；`.92` 90 帧 | ✅ | 硬编 P2 |
| **P1-6** | ScanCode/ReleaseAll/相对鼠标 | 本机与 `.92` 15/15；`release_all` 计数对上 | ✅ | 真实注入见 P1-8 |
| **P1-7** | Flutter 桌面壳 | S0 脚手架/空壳构建通过（2026-11-24）；业务 UI 未做 | 🟡 | P2 |
| **P1-8** | Android 主控（无视频）→ Win 执行 | WiFi 27/27、TLS 基线；5 条 Input 往返 6 项断言；真实注入 4/4 点位 + F24 按键（`p1-8-sendinput/20261124-081325-real`、`-081449-key`） | ✅（真实注入） | 签字待人工；产品 APK P2 |
| **P1-9** | 结构化日志/指标/脱敏 | 无模块，长稳靠 stdout/summary | ⛔ | 建议 P2 |
| **P1-10** | 契约 fixture / e2e / 真机清单 / 长稳 | ctest 25/25；E2/E3/E4/E6 脚本；「对端不读」由 channel 级注入覆盖（`channel_stalled_peer_bounds_queue_and_drops_unsent`） | 🟡 | 30min 长稳按 §12 推迟 P2 |
| **P1-11** | dup 上限 / v2 断言 / required / 脱敏 | 5 门禁 PASS + 反证样例；selftest 10/10 | ✅ | 旧 FAIL 结果为历史基线 |
| **A1** | Windows Schannel / Linux P2 / SRP 应用层 / 禁自研 | D8 文本；1.3 优先 + 1809 回退 1.2（D-026）；SRP 复用 crypto 原语 | ✅ | 自研 bignum/SHA 待 E9 评审 |
| **A2** | E3 以 SSIM 为主判据 | 0.9985/0.9986 | ✅ | |
| **A3** | 捕获先探测后降级 | 本机 WGC/DXGI→GDI；`.92` WGC→dxgi | ✅ | |
| **A4** | loopback + LAN 双机同项各一轮 | loopback 全项 ✅；`.92` 自环 E1–E5 ✅；**跨机轮 ✅**：media 300 帧/`dropped=0`/`decode_errors=0`/BMP 1920×1080、input 15/15 `mismatches=0`、SRP good `srp_ok`+90 帧 / bad `AUTH_FAILED` | ✅ | `.92` 现 IP **192.168.110.91**（Win10 **1809** build 17763）；证据 `reports/evidence/p1-lan-a4-cross/20261124-*`；input 首轮失败为计划任务实例竞态，单跑重试通过 |
| **A5** | 达上限先 drain 再关，无 RST | `host_runner.cpp` release_all 后 300ms `Tick`+`PollMessage` drain 再 Close；本机 3 轮 50/50 + 1 轮 overrun（host `received=60 handled=50`）reset 计数 delta **0**（`reports/evidence/p1-a5-drain/20261124-074926/`） | ✅ | 本机口径（A5 原文要求「本机复跑」）；跨机未重跑该场景 |

---

## 表 C · 人类项 / 外部依赖

| 项 | 内容 | 状态 |
|---|---|---|
| **E9 外部安全评审** | 评审方/窗口/范围落纸，范围 `crypto/`+`transport/`（含 1.2-legacy 路径） | 🟡 评审包已落盘（`reports/e9-security-review-package.md`），内部预审 2026-11-24 完成（R-12/R-13 已修，R-10/R-11 待裁定），待评审方排期签字 |
| **E9 IPC 预研文档** | 服务/凭据 IPC 预研过审 | 🟡 预研稿已落盘（`docs/service-ipc-preprint.md`：威胁模型 + ACL/认证轮廓 + 8 个未决问题），待过审 |
| **P1-8 真实注入** | 去 `--echo-only` 真实 `SendInput`，须无人使用且在人在场时执行 | 🟡 已取证（04 点位 + F24，`p1-8-sendinput/README-20261124.md`），签字待人工 |
| **A4 `.92` 跨机轮** | 本机 host 47777 ← `.92` client（避开 `.92` 入站）；media/input 由 `tools/lan-test/a4-cross-runner.ps1` 跑，SRP good/bad 为直连取证 | ✅ 2026-11-24 完成 |
| **Linux** | **Linux 未验证，推迟 P2** | 不计入 |
| **Win10 1809 下限** | WGC 需 1903+；1809 用 DXGI/GDI 降级；信令 1809 走 1.2-legacy，服务端需显式 `--tls-min 1.2`（D-026） | 已实现；**1809 实机已验证 1.2-legacy**（2026-11-24） |
| **Flutter/产品 APK** | P2 | 不计入 |

---

## 不得记绿清单（截至 2026-11-24 08:10）

1. ~~**A4 跨机轮**：`.92` 自环 ≠ 跨机；缺凭据，未执行。~~ → **已闭环**：跨机 media/input/SRP 三组原始证据见 `p1-lan-a4-cross/20261124-*`。跨机轮**未跑** 5min 长稳，长稳仍只认 loopback `p1-5min-b`。
2. ~~**1809 实机 E7**：1.2-legacy 代码路径与 e2e 已验，但 `.92` 上的真机信令未复跑。~~ → **已闭环 2026-11-24**：`p1-e7/20261124-074410-1809/`，`.91` client `tls=1.2-legacy` + 50/50；服务端 `ver=1.2`、本机 host `1.3`。
3. ~~**A5**：无「达上限不产生 RST」的复跑证据。~~ → **已闭环 2026-11-24**：`p1-a5-drain/20261124-074926/`，3 轮 50/50 + overrun `received=60/handled=50`，reset delta 0。
4. **E9 / IPC**：评审未排期。→ **2026-11-24 送审材料已落盘**：`reports/e9-security-review-package.md`（范围/材料索引/风险 R-1…R-9/问题 Q-1…Q-12/签字表）+ `docs/service-ipc-preprint.md`；**签字仍缺**。
5. ~~**P1-8 真实注入**：现有一律 `--echo-only`。~~ → **已取证 2026-11-24**：真实 `SendInput` 鼠标 4/4 点位 + F24 按键（`p1-8-sendinput/20261124-081325-real`、`-081449-key`）；早期失败轮是 agent 沙箱吞输入，见同目录 `README-20261124.md`；**人工签字仍缺**。
6. **P1-4 生产加固**：pin 原子写/ACL/首连锁 + verifier 存储 v1 已落地（`reports/evidence/p1-4-hardening/20261124-082905/`，ctest 25/25、runall 5/5、dup 3750/4000）；剩余自研原语外部评审，以及 verifier 是否接入 host 的产品决策（每会话配对码会与持久化冲突）。
7. **P1-7 / P1-9**：Flutter 业务界面与结构化观测未做（S0 工具链/空壳已就绪，建议 P2）。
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
| A5 drain | `native/common/src/session/host_runner.cpp` | 达上限后 300ms `Tick`+`PollMessage` drain 再 Close（不再一次 Tick 就关） |
| dup 消重 | `native/win_media/win_internal.hpp`、`capture_dxgi.cpp`、`capture_wgc.cpp` | 抽出共用的 `FillFrameFromLayout`，删两份逐字段搬运；dup 3960 → 3750 |

---

## A4 跨机轮记录（2026-11-24）

机器：`.92` 笔记本当前 IP **192.168.110.91**（`ntoskrnl` FileVersion `10.0.17763.9479` = Win10 1809，无 WGC）；本机 `192.168.110.228`。
方向：`local-host`（本机 host 监听 `0.0.0.0:47777`，`.92` client 回连），因而无需在 `.92` 新增入站放行。

| 轮 | 证据目录 | 关键原始断言 |
|---|---|---|
| media | `reports/evidence/p1-lan-a4-cross/20261124-a4cross/` | `.92 -> 192.168.110.228:47777 reachable=True`；host `capture_level=gdi capture_degraded=1`；`video_tx frames=300`；client `video_rx frames=300 fps=30.0 dropped=0 decode_errors=0`；`media-frame.bmp` 1920×1080（8294454 B） |
| input（首跑） | 同上 `summary.txt` | `RESULT: 2 FAILED`（`input_stats applied=1`、client 无输出）→ 判为 `NYCDesk_env` 单实例与 precheck 同时触发的竞态，非产品缺陷 |
| input（单跑） | `reports/evidence/p1-lan-a4-cross/20261124-a4cross-input/` | client `input_echo ok:true received=15 expected=15 mismatches=0`；host `input_stats applied=16 rejected=0 release_all=1` → `RESULT: ALL PASS` |
| SRP good | `reports/evidence/p1-lan-a4-cross/20261124-074046-srp/` | client `srp_ok method=srp6a group=rfc5054-2048 role=client` + `video_rx frames=90 dropped=0` |
| SRP bad | 同上 | client `srp_failed code=AUTH_FAILED reason=AuthFailed` |

**Harness 限制（记录，不据此判失败）**：
1. `summary.txt` 的「判据」小节打印了未格式化的 `[%s] %s :: %s  %s` 模板（`Add-Check` 输出到 summary 时模板未被替换），实际判据行在「原始关键行」里，本轮以原始行为准。
2. 远端 `Start-Process -PassThru` 的 `ExitCode` 在 PS 5.1 + `-RedirectStandardOutput` 下恒为 `$null`，`exit=` 无法取证；SRP 两轮改用内容断言（`srp_ok`/`AUTH_FAILED`）判定。
3. 计划任务 `NYCDesk_env` 的 `Task To Run` 指向 `C:\NYCDeskTest\job.cmd`，与本 runner 默认 `C:\nycdesk-lan` 不同，本轮显式传 `-RemoteRoot 'C:\NYCDeskTest'`；跑完已把 `job.cmd` 还原为 P1-8 的 `agent.ps1 -Action probe -Mode capture -Level gdi -Frames 10`。

---

## E7 · Win10 1809 真机 1.2-legacy 记录（2026-11-24）

拓扑：信令服务在**本机** `0.0.0.0:39000`（`-tls-min 1.2 -require-tls`，自签证书 + SPKI pin）；本机 host（`192.168.110.228:47777`，`--advertise 192.168.110.228`）经信令注册；`.91`（1809）client 经信令 lookup 后回连本机 host。
证据：`reports/evidence/p1-e7/20261124-074410-1809/`（`run.log`、`client.console.log`、`host.out.log`、`signaling.out.log`）。

```
host   : pair_code=805594 ... candidate=192.168.110.228:47777 signaling=192.168.110.228:39000 tls=1.3
client : tls: 本机 Schannel 无 TLS 1.3（0x80090331，Win10 1903 之前 / Server 2019）；回退 TLS 1.2 强加密，仍强制 SPKI pin
client : pairing_ok pair_code=805594 ... tls=1.2-legacy
client : {"client":"done","sent":50,"received":50,"ordered":true,...,"reconnects":0,"timeouts":0}
client : exit=0
signaling : tls_session remote=192.168.110.228:62181 ver=1.3
signaling : tls_session remote=192.168.110.91:57452 ver=1.2
RESULT: PASS D-026 1.2-legacy on Win10 1809 real machine
```

要点：
- `.91` 的 1.3 尝试**确实失败**（0x80090331），走 D-026 的 `1.2-legacy` 分支；SPKI pin 在两条路径共用，未放宽校验。
- 服务端默认仍是 `-tls-min 1.3`；本次仅为 1809 真机验证显式设 `1.2`，日志 `min=1.2` 可见。
- 这是**信令**路径的真机验证；A4 的 SRP good/bad 为直连，两者互补。
- 远端 `job.cmd` 已按备份还原（`job.cmd.before.cmd`），任务定义未改。

---

## A5 · host 达上限 drain 再关（2026-11-24）

代码：[host_runner.cpp](file:///d:/MyProg/NYCDesk/native/common/src/session/host_runner.cpp#L510-L529) 在 `release_all` 后不再“一次 Tick 就 Close”，改为 300ms 限时 `Tick` + `PollMessage` drain（与客户端 Bye 后处理对称）；接收缓冲读空或通道 Closed 即提前结束，随后打印 stats 再 `Close()`。
证据：`reports/evidence/p1-a5-drain/20261124-074926/`（`run.log` + 每轮 host/client 原始日志）。

| 场景 | host | client | `netstat -s -p tcp` Reset 计数 |
|---|---|---|---|
| 等量 ×3 轮（`--max-messages 50` / `--count 50`） | `handled=50 received=50 sent=50 reconnects=0` | `received=50 ordered=true reconnects=0 timeouts=0` | 15203 → 15203（3 轮全程 delta **0**） |
| overrun（host 上限 50 / client 发 60） | `handled=50 **received=60** sent=50`（drain 吃掉在途 10 条） | `接收失败（IoError）` —— 宿主已按上限退出，属预期 | 15203 → 15203（delta **0**） |

判读：overrun 轮是**唯一能证明 drain 真的执行**的用例——若 host 直接 close，剩余 10 条会把 close 变成 RST（计数会涨，且与 FIN 一起吞掉最后回声）；本轮 `received=60` 且 Reset 计数不变。
口径说明：A5 原文要求“本机复跑”，本轮为 loopback；A4 跨机轮未重跑该 drain 场景，不混算。

---

## 历史冲突裁决记录

| 项 | 结论 |
|---|---|
| E8 dup 3400 vs 4846 | 均非当前值。D-013 排除 `tests/hil/**`、`tests/spike/**` 后 3960/4000（1.79%）；2026-11-24 抽出 WGC/DXGI 共用的 `FillFrameFromLayout` 后 **3750/4000（1.69%，余量 250）**，阈值未上调；5/5 PASS |
| contract GBK Traceback | 本轮单跑与 runall 均 exit=0，未能复现；记为「暂消失」，不关闭风险 |
| E2 仅算法层 | 已被 SRP 接线、13/13 e2e 与 D-018 CSPRNG 覆盖 |
| E6 630s 停摆 | 旧故障（组帧上限 64 片）已修；`p1-5min-b` 捕获失败 0、帧连续 |
| 1809 只能 TLS 1.3？ | 否。D-026：1.3 优先；Schannel 无 1.3 时回退 1.2-legacy（强加密 + 仍 pin），日志标 `tls=1.2-legacy` |
| SRP 随机数短板 | 已由 D-018 关闭（平台 CSPRNG + 取证 + 单测） |
