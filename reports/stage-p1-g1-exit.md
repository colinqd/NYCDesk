# Stage P1 · G1 出口清单

> **一句话结论：G1 未达出口条件。** E1/E3 仅有本机 loopback 级可复算证据；E2、E4、E5、E6、E8 均未满足「可签收」，其中 E6 当前实跑仅 630s 且视频在 ~422s 停摆；E8 存在新旧两套相反的门禁结果，尚不能记绿。
>
> 生成时间：2026-11-23 16:14（Asia/Shanghai）
> 基线引用：`coord/status.md` §8（双机复核）、§9（trae 批次 1–2 证据）、§10（16:20 lead 检查点，覆盖 §1–§7）；增量证据以本表列出的文件与行号为准。
> 读法：✅ = 有原始证据且满足判据；🟡 = 部分完成/运行中/口径冲突；⛔ = 无证据或未做。本文只做只读汇总，未运行构建、测试或长稳。

---

## 表 A · E1–E9 判据

| 判据 | 要求（原文要点） | 最新证据（文件路径/关键行） | 状态 | 备注 |
|---|---|---|---|---|
| **E1** | 宿主能起、打印 `port=`、干净退出 exit 0、无残留端口 | `reports/stage-p1-hil.md` §5:94-98（`host:done handled=1000`、client `1000/1000 ordered`）；`reports/stage-p1-input-e2e.md` §4:125-127（client/host `exit=0`） | ✅ | 本机 loopback；自然退出 exit 0，Ctrl+C 路径与「无残留端口」未见单独原始输出；LAN 同项复跑缺失（见 A4） |
| **E2** | 主控连上并完成 SRP 配对；日志含 `srp_ok`，错码复现 `AUTH_FAILED` | `reports/stage-p1-security-srp.md` §1:21-23、§6:128-145（22 用例、RFC 5054 附录 B 逐位相等）；`native/win_media/tls_schannel.cpp` 存在；同报告 §9:238-244（明确未接 TLS/会话） | 🟡（部分） | 无 `srp_ok` / `AUTH_FAILED` 端到端日志；`coord/status.md` §9:194 记「SRP 尚未接进 host/client 握手」；生产随机数待换 CSPRNG（security-srp §8:221-223） |
| **E3** | 帧数 ≥55/60s；注入已知图案后 SSIM ≥0.9；`non_black_ratio` 仅辅助 | `reports/stage-p1-media-e2e.md` §4:206-233（tx/rx 60、SSIM 0.9986、PSNR 56.11、`rx.bmp` 8.29MB）；§7.2:296-309（本机真实捕获 90 帧/28.2fps/GDI 降级）；`reports/stage-p1-media-decode.md`:104（60 帧、SSIM 0.9987） | ✅ | 证据为 loopback/本机；`.92` 真实捕获未跑；`non_black_ratio` 未作主判据（A2） |
| **E4** | 键鼠可控无错位；绝对坐标 `u∈{0,0.5,1}` 命中；`scan_code` 与契约为准 | `reports/stage-p1-input-e2e.md` §4:124-143（16/16、9 组坐标、scan 30/331/284、`release_all=1`）；`reports/evidence/p1-android-input/android-input-e2e.txt`:92-146（Android→Win 5 条 Input、6 项断言 PASS）；同报告 §7:206-215（真实 `SendInput` 未执行） | 🟡（部分） | 走 `--echo-only` / `NullInputBackend`；真实注入属人工确认项（表 C）；多显示器/DPI 未验 |
| **E5** | 状态行含 `peer_locked` / `capture_degraded` / `ladder_level`；1809 WGC 失败须 `capture_degraded=true` 且画面可见 | `reports/stage-p1-media-e2e.md` §7.2:296-309（本机 WGC/DXGI `NotSupported`→GDI、`capture_degraded=1`、90 帧）；`build/lan-test/logs/summary-20261123-133002.json`:33-46（`.92` WGC `NotSupported`；DXGI 37.71fps / GDI 30.47fps） | 🟡（部分） | `.92` 只有探针采集，未走 host/client 的 E5 路径；`--report-flags/--print-state` 未见原始输出；`coord/status.md` §9:184 记「`.92` 未跑」 |
| **E6** | 30 分钟长稳；无崩溃/重连风暴；RSS 漂移 <5%；fps p05 ≥20 | `tools/test/longrun-video.ps1`（16:08 建成，判据见 :360-371）；`reports/evidence/p1-longrun/loopback-30min/samples.csv`:15-23（host WS 自 390s 起为空、帧停在 11199、fps 0）；同目录 `client.out`:7-10（422s 后 `interval_fps=0`）；`coord/status.md` §10.2:219（实跑 630s、非 30min、host 已不在） | 🟡（运行中） | 当前 `loopback-30min` 结果不可计数；`loopback-30min-b/` 为空目录；无 p05/RSS 判据输出 |
| **E7** | 信令路径建会话；`register→lookup→connect→candidate→session`；TLS 1.3 强制 | `reports/evidence/p1-e7/e2e.txt`:9-37（本机信令 TLS1.3、`--via-signaling` 1000/1000 ordered、错码 exit=1、TLS1.2 拒绝 exit=1）；`reports/stage-p1-hil.md` §7:148-152（跨机 TLS1.3 业务链、pin 错误、明文拒绝）；`build/lan-test/logs/summary-20261123-133002.json`:12-16（跨机信令 6 步 PASS） | ✅ | 本机 loopback 完整；LAN 双机 `host/client --via-signaling` 未跑（见 A4） |
| **E8** | `runall` 判据全 PASS + `--selftest` ≥10/10 | PASS 侧：`reports/evidence/p1-gates/runall-20261123-154731.out.txt`:1-5（5/5 PASS、dup 3400/4000）、`runall-selftest-20261123-154727.out.txt`:11（10/10）、`ctest-20261123-154738.out.txt`:1-20（23/23）；FAIL 侧：`coord/status.md` §10.2:220（dup 4846/4000）、§10.3:227-230（dup FAIL、contract GBK Traceback、metrics reuse 81.9% / platform 4100） | 🟡（冲突） | **`[冲突]`** 15:47 门禁证据全绿 vs 16:20 lead 复跑 dup 红；本文不裁决。§10.2:221 另记 contract 门禁 GBK 崩溃 |
| **E9** | 外部安全评审排期锁定（评审方/窗口期/范围）+ IPC 预研文档过审 | `reports/stage-p1-security-srp.md` §10:246-254（仅为评审清单，非排期）；`DOC/plan/P1-implementation-tasks.md` §0.3:51（外部评审方 ❌ 未启动）；`coord/status.md` §9:195（E9 人类项） | ⛔ | 评审方、窗口期、评审范围三项未落纸；IPC 预研文档未见落盘 |

---

## 表 B · P1-1..P1-11 与 A1–A5 裁决执行情况

| 项 | 要求（原文要点） | 最新证据（文件路径/关键行） | 状态 | 备注 |
|---|---|---|---|---|
| **P1-1** | 信令 TLS 1.3 + 配对码硬化 | `reports/p1-1-tls.md`；`build/lan-test/logs/summary-20261123-133002.json`:12-16（配对码 572963、6 步全通）；`reports/stage-p1-hil.md` §7:148-152 | ✅ | 跨机信令链已通；TLS1.2/明文/pin 反证齐备 |
| **P1-2** | C++ 协议编解码 + JSON；22 消息 round-trip、Go↔C++ 互通、codegen 零漂移 | `reports/p1-2-protocol-codec.md`:9-19（22 消息、6/6 fixpoint、12 文件零漂移、ctest 2/2）；`coord/status.md` §10.1:208 | ✅ | 报告已落盘；`coord/status.md` §3:40 仍写「缺报告」，属旧口径（§10.1:208 已覆盖） |
| **P1-3** | TCP framing/心跳/重连 + 双薄壳；loopback 1000/1000 | `reports/p1-3-transport.md`:12（loopback 1000/1000）；`build/lan-test/logs/summary-20261123-133002.json`:3-11（A/B 双向 1000/1000 ordered） | ✅ | Linux socket 按裁决推迟 P2（`reports/p1-3-transport.md`:6） |
| **P1-4** | TLS + SRP-6a + pin + 反重放 | `reports/stage-p1-security-srp.md`:21-23、§6:128-145（22 用例；KAT 抓过 `u` 误用 `g`）；`native/win_media/tls_schannel.cpp`；同报告 §8:219-236（CSPRNG、未审计原语、无 PFS、非常数时间） | 🟡（部分） | SRP 未接 host/client 握手；verifier 存储、pin ACL、并发文件锁未做（§9:238-244）；`reports/p1-4-spike.md` 仍未正名 |
| **P1-5** | 采集→编码→打包发送 / 接收→解码→呈现 | `reports/stage-p1-media-encoder.md`:31-43（MF 软编 1080p30/8Mbps）；`reports/stage-p1-media-decode.md`:104（60 帧、SSIM 0.9987）；`reports/stage-p1-media-e2e.md` §4:206-233、§7.2:296-309 | ✅ | 真实捕获仅本机 loopback；`.92` 目标机未跑 |
| **P1-6** | ScanCode/时序/ReleaseAll/相对鼠标；会话内注入 | `reports/stage-p1-input-e2e.md` §4:124-143（`--input-selftest` 16/16、15 事件、release_all）；`reports/evidence/p1-android-input/android-input-e2e.txt`:92-146 | ✅ | 闭环为 echo-only；真实 `SendInput` 注入未执行（§7:206-215），不得据此记 E4 全绿 |
| **P1-7** | Flutter 桌面壳（FFI/会话状态/托盘/重连） | `apps/android/README.md`（仅 README，无 Flutter 工程）；`coord/status.md` §3:45（未开始）；任务书 D9:41（P1 不做 APK） | ⛔ | Flutter 未编译；离线 `pub get` 未验证（`coord/status.md` §2:24） |
| **P1-8** | Android 主控壳（无视频）；Android 发 `Input`、Win 宿主执行 | `reports/stage-p1-android-baseline.md`:4（真机 + TLS1.3 基线）；`reports/stage-p1-android-wifi-hil.md`:4、34-46、60-70（WiFi 27/27、TLS1.3）；`reports/evidence/p1-android-input/android-input-e2e.txt`:92-146（5 条 Input 往返、6 项断言 PASS） | ✅（基线） | 产品级 APK 属 P2（D9）；真实注入待人工确认；`coord/status.md` §9:195 仍写「P1-8 会话内控制未验证」，与本轮 evidence 不一致（见冲突说明） |
| **P1-9** | 结构化日志 + 指标 + 脱敏 | `coord/status.md` §3:47（`native/common` 无日志/指标模块）；未有独立报告或证据 | ⛔ | 长稳目前依赖 stdout/summary，无结构化指标出口 |
| **P1-10** | 契约 fixture / loopback e2e / 真机清单 / 长稳 | `reports/evidence/p1-gates/ctest-20261123-154738.out.txt`:1-20（23/23）；`tools/test/longrun-video.ps1`；`reports/stage-p1-hil.md` §4:81、§8:164（「对端不读」未做）；E6 行证据 | 🟡（部分） | 30min 长稳未成立（见 E6）；「对端不读」注入未做 |
| **P1-11** | 绝对 dup 上限 / v2 断言 / required 语义 / 密钥脱敏 | `reports/stage-p1-gates.md` §1:9-23、§5:132-175（5 门禁 PASS、10/10、23/23）；反证 `reports/evidence/p1-gates/counterproof-absmax-20261123-154807.out.txt`、`counterproof-required-20261123-154800.out.txt`；FAIL 侧 `coord/status.md` §10.2:220、§10.3:227-230 | 🟡（冲突） | **`[冲突]`** `reports/evidence/p1-gates/runall-20261123-154731.out.txt` 的 dup 3400/4000 PASS，与 `coord/status.md` §10.2:220 的 4846/4000 FAIL 不一致；未裁决。required/secret 门禁本身已落 |
| **A1** | 修订 D8：Windows Schannel / Linux P2 mbedTLS；SRP 应用层；禁止自研原语 | `DOC/plan/P1-implementation-tasks.md` §0.2 D8:40（已改为「单平台单份」）；`coord/decisions.md`:26、39-41（D-002 条件接受 Schannel + SRP 应用层） | ✅ | 文本冲突已回写；但 SRP 自研 bignum/SHA 仍是安全评审交换条件（security-srp §8:219-220） |
| **A2** | E3 不以 `non_black_ratio > 0.5` 单独判绿；改 SSIM/图案比对 | `DOC/plan/P1-implementation-tasks.md` §1.1 E3:67；`reports/stage-p1-media-e2e.md` §5:248-258（SSIM 主判据、`non_black_ratio` 辅助） | ✅ | 判据与实现一致；黑壁纸 0.0655 的教训已写入报告 |
| **A3** | 捕获阶梯先 `QuerySupported`，失败自动降级并置 `capture_degraded=true`；1809 默认 DXGI | `DOC/plan/P1-implementation-tasks.md` §0.3:53、§1.1 E5:69；`reports/stage-p1-media-e2e.md` §7.1:276-289（WGC→DXGI→WGCWindow→GDI 先探测后降级） | 🟡（部分） | 本机已验证降级链；`.92`（Win10 1809）未用 host/client 复跑，只有探针 `CaptureInit=NotSupported` 证据 |
| **A4** | G1 证据 = loopback 全项 + LAN 双机同项复跑一轮 | 任务书 §1.1:61、:75、§10:841；`build/lan-test/logs/summary-20261123-133002.json`:3-16（传输/信令/采集跨机 PASS）；`coord/status.md` §8.3:164（待办） | 🟡（部分） | 已有跨机传输、信令、采集探针；**E1–E6 同项 LAN 轮未见证据**，G1 出口第 1 条未满足 |
| **A5** | host 达 `--max-messages` 上限后先 drain 再关，禁止直接 close 导致 RST | 任务书 §9 R12:832；`native/common/src/session/host_runner.cpp`:491-497（释放键后一次 `Tick` 再 `Close`，注释称已写数据由内核发完）；`coord/status.md` §8.1:143（跨机 B 向曾用 `--max-messages 0` 规避） | 🟡（部分） | 代码有退出前一次 `Tick` 的实现痕迹；未见「达到上限不产生 RST」的新复跑证据，A5 不能签收 |

---

## 表 C · 人类项 / 外部依赖

| 项 | 内容 | 当前证据/状态 | 影响 |
|---|---|---|---|
| **E9 外部安全评审排期** | 评审方、窗口期、评审范围三项落纸；评审范围先 `crypto/` + `transport/` | `DOC/plan/P1-implementation-tasks.md` §0.3:51 记 ❌ 未启动；`reports/stage-p1-security-srp.md` §10:246-254 只有评审清单 | G1 出口第 6 条无法签收 |
| **E9 IPC 预研文档** | 服务/凭据 IPC 预研文档过审 | 任务书 R5:825 要求该文档；仓库内未找到对应文件 | E9 不能以「只有 SRP 评审清单」替代 |
| **P1-8 真实注入人工确认** | 去掉 `--echo-only`，用真实 `SendInput` 注入；必须在无人使用的机器、确认前台窗口后执行 | `reports/evidence/p1-android-input/android-input-e2e.txt`:95-97（host 以 `--echo-only` 运行；`-Inject -InjectHumanConfirmed` 标注「待人工执行，必须由人在场」） | E4/P1-8 的真实可控性未验 |
| **`.92` LAN 轮（A4）** | 在 `192.168.110.92` 复跑 E1–E6 同项 | `build/lan-test/logs/summary-20261123-133002.json`:3-46 只有传输/信令/采集探针；未见 E1–E6 同项复跑产物；`coord/status.md` §8.3:164 列为待办 | G1 出口第 1 条未满足 |
| **Linux** | **Linux 未验证，推迟 P2** | 任务书 §1.1:89-94 明确「P1 不验证 / 显式未验证 / 推迟 P2」；`reports/p1-3-transport.md`:6（Linux socket 按裁决推迟 P2）；`coord/status.md` §9:195 | 不得用「三端可连」名义掩盖；G1 不计入 |
| **Win10 1809 目标 OS 下限** | 若客户含 1809，需确认 WGC 显示器捕获仅 1903+，并决定是否接受 DXGI/GDI 降级 | `build/lan-test/logs/summary-20261123-133002.json`:33-46（`.92` WGC `NotSupported`）；任务书 §0.3:53、R11:831 | 目标机默认捕获策略与 E3/E5 口径未定稿 |
| **出网 / Flutter SDK** | Flutter 3.29.3 在 `D:\flutter`，但离线 `pub get` 未验证；出网不可达 | `coord/status.md` §2:24；任务书 §0.3:49 | P1-7/P1-8 产品壳不具备可编译证据（P2 范围） |
| **产品级 Android APK** | 产品 APK 与客户端全链路属 P2 | `coord/status.md` §3:46；`reports/stage-p1-android-baseline.md`:4；`apps/android/README.md` | P1 只交付 probe/基线，不得把 probe 当产品 |

---

## 不得记绿清单

以下项目证据不足或未验证，**不得**在 G1 结论、阶段报告或对外汇报中写成「通过/全绿」：

1. **E2 端到端 SRP 配对**：只有算法层 22 用例与 RFC 5054 KAT，没有 `srp_ok`、没有错码 `AUTH_FAILED` 的 host/client 日志。
2. **E4 真实键鼠注入**：现有证据是 `--echo-only` / `NullInputBackend`；真实 `SendInput` 未执行，多显示器/DPI/焦点切换未验。
3. **E5 在 Win10 1809 的降级展示**：`.92` 只有探针采集 `NotSupported`，没有 host/client 的 `capture_degraded=true` 状态行与「画面仍可见」同轮证据。
4. **E6 30 分钟长稳**：`reports/evidence/p1-longrun/loopback-30min/` 实跑仅 630s，视频在 ~422s 后 fps=0，host 进程约 390s 后消失；没有 fps p05、RSS 漂移、重连风暴的最终判据。
5. **E8 门禁全绿**：`reports/evidence/p1-gates/runall-20261123-154731.out.txt` 的 5/5 PASS 与 `coord/status.md` §10.2:220/§10.3:227 的 dup 4846/4000 FAIL 冲突，未裁决前不得记绿；contract 门禁 GBK 崩溃也未见修复证据。
6. **A4 LAN 同项复跑**：跨机传输/信令/采集探针 PASS ≠ E1–E6 在 `.92` 复跑通过。
7. **A5 drain 后关**：`host_runner.cpp`:491-497 只有一次 `Tick` 后 `Close` 的实现痕迹，未见「达到 `--max-messages` 上限不产生 RST」的复跑证据。
8. **E9 外部评审排期 / IPC 预研**：评审方、窗口期、范围未落纸；IPC 预研文档未见落盘。
9. **P1-8 真实注入**：Android→Win 目前是 probe 发 5 条 Input、`--echo-only` 回声；真实注入需人工执行并留证。
10. **P1-4 生产安全加固**：CSPRNG（`BCryptGenRandom`）、verifier 存储、pin 文件 ACL/文件锁、常数时间/侧信道加固均未做（`reports/stage-p1-security-srp.md` §8:219-236、§9:238-244）。
11. **P1-7 Flutter 壳 / 产品 Android APK**：Flutter 未编译，`apps/android` 只有 README；均属 P2，不得计入 P1。
12. **P1-9 观测**：无结构化日志/指标/脱敏模块证据。
13. **P1-10「对端不读」注入**：未做（`reports/stage-p1-hil.md` §4:81、§8:164）。
14. **E3 `.92` 真实捕获**：本机 loopback/本机真实捕获已过，但目标机 `.92` 的捕获→编码→传输→解码未跑。
15. **Linux / WGC 1809 / 硬编**：Linux 未验证（推迟 P2）；WGC 显示器在 1809 不可用；硬编未做（P2）。

---

## 冲突与口径差异（只登记，不裁决）

| 项 | 双方路径 | 差异 |
|---|---|---|
| **E8 / P1-11 门禁结果** | `reports/evidence/p1-gates/runall-20261123-154731.out.txt`:1-5（5/5 PASS、dup 3400/4000） vs `coord/status.md` §10.2:220、§10.3:227-230（dup 4846/4000 FAIL、contract GBK Traceback） | 同一门禁两套相反结果；可能是 15:47 之后代码/扫描面变化，本文不自行裁决，建议 lead 以同一工作树复跑并贴原始输出 |
| **E7 / P1-8 旧口径** | `coord/status.md` §9:194-195（E7 `--via-signaling`、P1-8 会话内控制「仍未验证」） vs `reports/evidence/p1-e7/e2e.txt`:9-37、`reports/evidence/p1-android-input/android-input-e2e.txt`:92-146 | §10.1:212 已把 E7 改为 ✅；P1-8 的 §9 表述未同步。属口径滞后/文档漂移，不是数值冲突 |
| **P1-2 报告存在性** | `coord/status.md` §3:40（「缺 `reports/p1-2-*.md`」） vs `reports/p1-2-protocol-codec.md`:9-19 | §10.1:208 已覆盖为 ✅；旧 §3 未回写 |
