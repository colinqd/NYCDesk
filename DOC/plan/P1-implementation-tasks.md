# NYCDesk P1 文件级实施任务清单（核心：可联调 Demo）

> 依据：`DOC/NYCDesk-评审结论与最终方案-v1.1.md`（唯一裁决基线，§2 决策冻结 12 条、§3.3 复用矩阵、§3.5 门禁、§4 P1 范围/G1 门）
> 　　+ `DOC/v3-cad-ai/{spec,tasks,checklist}.md`（B/B2/C 节）+ `DOC/plan/P0-implementation-tasks.md`（体例）
> 　　+ `reports/P0-summary.md`、`reports/stage-b-qa.md`、`reports/stage-b-qa-fix.md`、`reports/stage-c-gcad0-local.md`（真实状态）
> 　　+ `docs/contracts.md`、`native/common/include/nycdesk/media/interfaces.hpp`（契约 v1 冻结面）、`protocol/schema/protocol.toml`（22 消息）
> 仓库根 = `D:/MyProg/NYCDesk`（已入 git，基线 `b4465df`）。
> **本文只写 P1 计划，不含 P2/P3**；与旧文档冲突处以本文 §0/§1 的显式裁决为准，并由本文明列差异。
>
> **修订提示（2026-11-23）**：环境与进度结论以 `DOC/NYCDesk-进度复核与计划修订-2026-11-23.md` 为准；本文 §0.1/§0.3 已按该文更新（双机可用、Flutter/Android 可用、Win10 1809 的 WGC 限制）。

---

## 0. 环境前提与先读裁决（影响所有任务）

### 0.1 当前真实状态（不要照抄任何旧文档的 BLOCKED 结论）

| 项 | 真实状态 | 证据 |
|---|---|---|
| MSVC + Windows SDK | **可用**：MSVC 14.44.35207 / SDK 10.0.26100.0；vcvars 不可用，`tools/build/build_win_media.sh` 手工拼 `INCLUDE/LIB/PATH` 已跑通 | `reports/stage-c-gcad0-local.md` §4 |
| `native/win_media` | **已实现（平台 LOC 4085）**，`/W4 /WX` 零告警；WGC 显示器/窗口、DXGI、GDI、`SendInput`（真实注入已取证）、显示器枚举 | `reports/evidence/p1-8-sendinput/`、`reports/stage-c-gcad0-local.md` §5 |
| 整屏真桌面验收 | **已具备**：`.92`（Win10 1809）已解锁、`desktop_is_input=true`，整屏 1920×1080；DXGI 37.71fps、GDI 30.47fps，BMP 经人工确认是真实桌面。**WGC 显示器 `NotSupported`（1809 限制）** | `build/lan-test/logs/summary-20261123-133002.json` |
| Flutter / Dart / Android SDK | **可用**：Flutter 3.29.3 / Dart 3.7.2（`D:\flutter`，已加 PATH）；Android SDK/NDK/cmdline-tools 就绪、许可证已接受；`flutter analyze`/`test`/Windows Debug 构建通过。**业务 UI/APK 仍属 P2** | `reports/evidence/s0-toolchain/20261124-105407/` |
| Go 信令 | NDJSON + RFC6455 双承载可用；**TLS 1.3 已可用**：跨机 `register→lookup→connect→candidate→ping→bye` 全通（配对码 572963） | `reports/p1-1-tls.md`、summary C 组 |
| 双机 LAN 链路 | **可用**：SMB `C$` + `schtasks` 交互任务 + WMI DCOM；跨机回声双向 1000/1000 `ordered`，p95 ≤ 9.8ms | 同上 A/B 组 |
| 门禁 | `runall` **5 PASS**、`ctest` **25/25**、`selftest` **10/10**；dup 3750/4000（绝对 token）、boundary 0、contract 21 项、metrics 0.8249、platform_loc 4085 | lead 复跑 + `reports/evidence/p2-tls-fragmentation/20261124-112000/` |
| 已知遗留 | E9 送审遗留 R-10（TOFU 未接入）、R-11（TLS 记录分片）；R-12/R-13 已修。E9 外部评审与 P1-8 人工签字仍 BLOCKED-EXTERNAL | `reports/e9-security-review-package.md` |

### 0.2 P1 十条裁决（先读，决定每个文件的归属层）

| # | 裁决 | 理由 / 影响 |
|---|---|---|
| **D1** | **联调不依赖 Flutter**：`native/client`（CLI 主控）与 `native/host`（无 UI 被控）是 P1 Demo 的一等公民；Flutter 只是把 CLI 呈现层换成 GUI | 本机无 Flutter SDK；若联调排在 Flutter 之后，P1 关键路径会被一个**不可验证**的依赖锁死。CLI 先跑通 = 传输/编码/输入三条链路当天可证伪 |
| **D2** | **安全是可插拔装饰器，不是骨架的前置**：先通明文 `MessageChannel`（TCP，P1-3），再把 TLS+PAKE 包成同一 `Channel` 接口的 `SecureChannel`（P1-4）；`--insecure` 只允许 `127.0.0.1`/`::1`，生产默认拒绝 | TLS 栈选型（vendored 库 + MSVC 构建）有 2 天不确定性；把它压在关键路径最前面会让整个 P1 变成一个不可分割的大赌注。分层后「能连」与「安全」可分别验收、分别返工 |
| **D3** | **socket 是 OS API**：接口 `transport/socket.hpp` 在 common（纯声明），实现放 `native/win_media/socket_win.cpp` 与 `native/linux_media/socket_linux.cpp`（各 ≤150 行）；framing / 心跳 / 重连 / 发送队列全在 common | 与既有纪律一致（平台层只允许 OS API）。**否决**「common 里用 `#ifdef _WIN32` 包 winsock」：那会让 `native/common` 的「平台无关性 grep」自检失效，且是平台代码下沉的入口 |
| **D4** | **C++ 侧 JSON 只做一次**：`native/common/{include/nycdesk/json,src/json}`（最小 parser/writer）+ `protocol/codegen/emit_cpp.py` 扩展出 `Encode<Msg>/Decode<Msg>`；**禁止**任何模块手写第二份消息结构（沿用 P0 D3） | 三端共用 `protocol.toml` 事实源。手写 = §3.1 明令违规，且 dup 门禁会把它抓成重复块 |
| **D5** | **编码器接口在 common，实现在平台，策略在 common**：`media/encoder.hpp`（additive v2）→ `native/win_media/encoder_mf.cpp`（Media Foundation 软件 MFT）；码率自适应 / 关键帧策略 / 打包 在 `native/common/src/media/` | 平台层禁止 include 逻辑头（`boundary_check` 零容忍），但 `media/interfaces.hpp` 是允许的契约面；`encoder.hpp` 放同目录即天然合规 |
| **D6** | **P1 只做软件编码**：硬件编码（NVENC/AMF/QSV/VAAPI）属 **P2**（v1.1 §4 P2 行明写）；P1 交付 = 软编可用 + **能力探测**（`QueryCaps` 报真值）+ 双路径**选择器**（策略在 common，P2 只需加一个后端） | ⚠ **与本次任务指示的差异**：指示要求 P1 覆盖「硬件/软件双路径」。按 v1.1 §4，硬编是 P2 交付；P1 若真做硬编，会把 3 个厂商 SDK 的构建/许可问题拉进关键路径。本任务书的处理：**接口与降级决策在 P1 做全，硬编实现在 P2**。若 Product Owner 要求提前，需显式改 v1.1 §4 而不是在本文件里偷偷加班 |
| **D7** | **任何帧不得经过 Flutter 图像管线**：视频由平台层创建子窗口/native surface 呈现，Dart 只拿 `HWND/句柄 + 尺寸` 画空容器；控制面走 `dart:ffi`（C ABI，`native/ffi/`） | v1.1 §2 决策 9 的硬约束。走 MethodChannel 传帧会在 Dart 侧多一次拷贝且违反该条 |
| **D8** | ~~TLS 只允许一份 vendored 实现~~ **（2026-11-23 A1 修订）TLS 单平台单份**：Windows 用系统 **Schannel（TLS 1.3）**，Linux P2 用 vendored `mbedtls`；同一平台禁止两套并存。SRP-6a 在应用层；vendored 库只提供 bignum/hash 等原语。禁止自研密码学原语；协议层（SRP-6a）必须有 RFC 5054 测试向量用例 | 原「全仓只能一份 vendored」与已批 **D-002（Schannel + SRP 应用层）** 直接冲突，A1 改为「单平台单份」以消除两套口径；自研原语仍是安全评审必然打回的点 |
| **D9** | **P1 不做 APK 打包**：Android 只交付 Flutter 壳骨架 + 信令 Dart 复用 + Kotlin 插件占位，视频后置；APK/gomobile AAR 属 **P2**（v1.1 C1 裁决） | 防止 P1 变成「三端全做」而稀释焦点（P0 死因复盘） |
| **D10** | **契约 v2 分两档冻结**：`v2-P1` 在 **G1-A**（P1 中期门）冻结；`v2-P2`（`target_window`）延到 **G2** 前。冻结前一律以「proposal」存在，**不进 codegen** | 一旦进 codegen，三端生成物 + 18 项契约断言 + 平台实现全要改；先冻「P1 真要用」的，剩下等交互设计定了再冻（详见 §4） |

### 0.3 硬前置（不满足则对应任务只能出「代码 + 离线验收」，不能出真机证据）

| 前置 | 影响任务 | 现状 | 解锁动作 |
|---|---|---|---|
| 工作站**解锁**（非锁屏、`desktop_is_input=true`） | P1-5、P1-10 | ✅ 已解锁（`.92` 实测 session 5） | 已跑通 DXGI/GDI 整屏采集；WGC 在 1809 不可用，建议按修订文档 A3（先探测后降级，待批）处理 |
| Flutter 3.x + Dart SDK | P1-7、P1-8 | ✅ 有 SDK（`D:\flutter` 3.29.3，已入 PATH） | `pub get`/`analyze`/`test`/Windows Debug 构建均通过（S0）；业务 UI 属 P2-A |
| Android SDK + 真机 | P1-8 | ✅ SDK + Redmi K40 真机 | 产品级 APK 仍属 P2（D9） |
| 外部安全评审方签约（排期，不是签字） | P1-4 出口、G1 | ❌ 未启动 | v1.1 §4 P1 行要求「锁定并启动」；评审方名单与排期是 G1 的一部分 |
| 第二个可运行 Windows 端（或同机双进程 + loopback） | P1-10 | ✅ loopback + **LAN 双机均可用**（`.92`） | — |
| 目标机 OS 下限（若含 Win10 1809） | P1-5、E5 | ⚠ WGC 显示器捕获不可用 | 捕获阶梯先探测后降级，置 `capture_degraded=true`；E5 必须给出该证据 |

---

## 1. 范围界定：P1 到什么程度算「可联调 Demo」

### 1.1 Demo 定义（G1 判定表，逐条可命令化）

> 场景：**同一台 Windows 机器两个进程（loopback）**必须全绿；**两台机器 LAN** 已具备（`192.168.110.92`，Win10 1809），按 A4 **必须同项复跑一轮**，不再允许以「缺第二台机」挂起。

| # | 判据 | 验收命令（本机可跑） | 通过标准 |
|---|---|---|---|
| E1 | 宿主进程能起、能报状态、能干净退出 | `bash tools/build/build_win_media.sh && ./build/win_media/nycdesk_host.exe --listen 127.0.0.1:0 --print-port` | exit 0，打印 `port=`，Ctrl+C 后退出码 0，无残留端口 |
| E2 | 主控 CLI 能连上并完成 **SRP 配对** | `./build/win_media/nycdesk_client.exe --host 127.0.0.1 --port <p> --code <注册返回的 6 位码>` | 日志含 `srp_ok`，错误码 `AUTH_FAILED` 可用错码复现 |
| E3 | 能看到画面（1080p30 H.264） | `./build/win_media/nycdesk_client.exe ... --save-frame out.bmp --frames 60` | 帧数 ≥ 55/60s，且**注入已知图案后 SSIM ≥ 0.9 或奇偶帧差异达标**；`non_black_ratio` 仅作辅助（黑壁纸桌面会低至 0.06，不能单独判黑，A2） |
| E4 | 键鼠可控，无错位 | `--echo-input`（宿主把收到的 `Input` 打 NDJSON）+ `--input-script` 回放（`--input-selftest` 2026-12-01 已删除） | 绝对坐标 `u∈{0,0.5,1}` 命中 `[0,w-1]`；`scan_code` 与 `contracts.md` §4 例子逐条相符 |
| E5 | 锁屏/无头/降级可展示（不是黑屏） | 宿主 `--report-flags` + 主控 `--print-state` | 状态行含 `peer_locked=true` 或 `capture_degraded=true` 或 `ladder_level=gdi_desktop`，与 `session_state` 标志一致；**Win10 1809 上 WGC 失败必须置 `capture_degraded=true` 且画面仍可见（A3）** |
| E6 | 30 分钟长稳 | `bash tools/test/longrun-loopback.sh --minutes 30` | 无崩溃/无重连风暴；RSS 漂移 < 5%；`fps` p05 ≥ 20；见 §7 长稳口径 |
| E7 | 信令路径可建会话（Win↔Win） | `bash tools/test/smoke-signaling-tls.sh` + 两端 `--via-signaling` | `register → lookup → connect → candidate → session` 全链路 PASS，**TLS 1.3 强制**（明文被拒） |
| E8 | 门禁全绿（含新增 3 项） | `python tools/ci/runall.py && python tools/ci/runall.py --selftest` | 7 项 PASS + 自测 ≥ 10/10 `DETECTED` |
| E9 | 外部安全评审排期锁定 + IPC 预研文档过审 | 文档 + 会议记录 | 评审方、窗口期、评审范围三项齐备 |

**P1 的「可联调」= E1–E6 全绿**（loopback 单机即可证明「捕获→编码→传输→解码→呈现→输入」整条主链路存在且不退化为黑屏）；E7–E9 为 **G1 出口条件**。**A4（2026-11-23 批准）**：G1 证据 = loopback 全项 + LAN 双机同项复跑一轮（判据不扩）。

**G1 范围裁决（2026-11-22 降级，用户签字）**

原 G1 原文是「三端可连；直连+信令（Win/Linux）均可建会话」。该口径在 §0.3 的环境前提下
（无 Flutter/Android SDK、无第二台机、`native/linux_media` 未实现）不可能在一个迭代内
**可验证地**达成；而 P0 的死因正是「范围过大导致整条链路都不可证伪」。经用户签字，
**G1 判据降级如下**，本表取代下方「与 v1.1 §4 G1 原文的对齐说明」中对 Linux 的表述：

| 端组合 | G1 判据（降级后） | 判定方式 | 计入 G1 结论 |
|---|---|---|---|
| **Win ↔ Win（直连）** | **必须全绿**：捕获→编码→传输→解码→呈现→输入 | E1–E6 | ✅ 计入 |
| **Win ↔ Win（信令）** | **必须全绿**：`register→lookup→connect→candidate→session` | E7 | ✅ 计入 |
| **Android → Win（仅控制）** | **必须全绿**：Android 发出 `Input`、Win 宿主执行；**无视频**（视频属 P2，v1.1 C1 窄口径） | P1-8 验收 | ✅ 计入（视频不计） |
| **Linux → Win / Win → Linux** | **P1 不验证**：G1 报告必须写成显式「**未验证**」并注明**推迟到 P2**，不得以「三端可连」的名义掩盖 | 无（`native/linux_media` 只补 socket + README） | ❌ **不计入**（未验证项不等于通过） |

**这条裁决改变了什么**：G1 通过条件从「三端可连」变成「**Win↔Win 全链路 + Android 控制面**」。
Linux 的声明从「P1 不做、但 G1 原文仍要求」变成「**G1 明确不覆盖 / 未验证 / 推迟 P2**」——
差别在于报告不能再写「G1 要求 Linux，我们提前声明不做」这种半承认句式，必须写「**未验证**」
并让它显式缺席。E9（安全评审排期）不随本次降级放宽，仍按下方说明处理。

> **修订记录：用户 2026-11-22 签字**（G1 范围降级为 Win↔Win 全链路 + Android→Win 控制面；Linux 记「未验证」、推迟 P2）。

**与 v1.1 §4 G1 原文的对齐说明（避免"少做了一条却被当成通过"）**（Linux 部分已被上面的降级裁决取代，此段保留以留痕）：
- G1 原文：「三端可连；直连+信令（Win/Linux）均可建会话」。本文映射：**Win↔Win 直连 + Win↔Win 信令 + Android→Win 控制**三组必须通（E1–E3、E7、P1-8 验收）；**Android 无视频**（C1 窄口径，视频属 P2）；**Linux 端 P1 不做**（`native/linux_media` 只补 socket 与 README）⇒ **G1 报告必须把「Linux 未验证」写成显式未验证项，不得用「三端可连」的名义掩盖**。
- E9（安全评审排期）**不是** G1 门槛原文，而属 v1.1 §4 P1 范围栏「外部安全评审方锁定并启动」。本文件把它列为 P1 出口条件，理由是：排期一滑，P3 的「外部评审通过」硬门槛就没有缓冲；**若主理人认为 E9 不应阻断 G1，可降级为「P1 必交付文档 + 排期证据」，但不接受"什么都没做"**。

### 1.2 P1 明确不做（越界即打回，见 §8 详表）

UDP/FEC/NACK 重传、硬件编码、1440p60/4K/HDR、音频、剪贴板/文件传输、多屏选择 UI、Android 视频与 APK、remote unlock 的凭据提供程序实现、Windows 服务化、WebRTC、Linux 平台媒体实现（`native/linux_media` 在 P1 只补 socket 与 README，捕获/注入延 P2）。

---

## 2. 任务总览

| ID | 任务 | 层归属 | 规模（人日） | 依赖 | 优先级 |
|---|---|---|---|---|---|
| P1-1 | 信令侧 TLS 1.3 + 配对码硬化（Go） | `server/signaling` | 6–7 | 无 | P0 |
| P1-2 | C++ 协议编解码 + 最小 JSON（codegen 扩展） | `native/common` + `protocol/codegen` | 9–11 | 无（需 v2 constants 先行） | P0 |
| P1-3 | 端到端传输通道骨架（TCP framing/心跳/重连 + 双薄壳） | common + 两平台 socket | 12–14 | P1-2 | P0 |
| P1-4 | 传输安全层（TLS 1.3 + SRP-6a + 固定 + 反重放） | common/crypto + third_party | 11–14 | P1-3 | P0 |
| P1-5 | 媒体管线（采集→编码→打包→发送 / 接收→解码→呈现） | common/media + win_media | 24–28 | P1-2、P1-3 | P0 |
| P1-6 | 输入通道（ScanCode / 时序 / ReleaseAll / 相对鼠标） | common/input + win_media | 8–10 | P1-2、P1-5 | P0 |
| P1-7 | Flutter 桌面壳（FFI 边界 + 会话状态 + 托盘/密码/重连） | `apps/desktop_ui` + `native/ffi` | 17–21 | P1-3、P1-5 | P1 |
| P1-8 | Android 主控壳（信令 + 最小控制，**无视频**） | `apps/android` | 6–8 | P1-1、P1-7 | P2 |
| P1-9 | 观测（结构化日志 + 指标 + 脱敏） | common + 两壳 | 5–6 | P1-3 | P1 |
| P1-10 | 测试扩项（契约 fixture / loopback e2e / 真机清单 / 长稳） | `tests/`、`tools/test/` | 14–17 | P1-3、P1-5、P1-6 | P0 |
| P1-11 | 门禁演进（绝对 dup 上限 / v2 断言 / required 语义 / 密钥脱敏） | `tools/ci` | 5–6 | P1-2、P1-9 | P1 |

**合计 117–142 人日**。容量核对：v1.1 §4 给的 P1 窗口是第 4–10 周（6 周），按 5 路并行 × 5.5 有效日 ≈ **165 人日容量**，需求占 71%–86%，余量偏薄但可行；**若 Flutter SDK 在 P1 前半段仍未就位，P1-7/P1-8（23–29 人日）必须整体后移，此时关键路径由 P1-2→P1-3→P1-5→P1-10 承担（见 §6）**。

**规模口径与依据**：P0 交付 16,891 行非空手写行（含 47% 测试），按 6 路并行 3 周折算约 100–120 人日，得 **≈150 行/人日（含测试与文档）**。下文每个任务给出预估增量行数，人日 = 行数 ÷ 150 后按「协议/密码学类 ×1.2、UI 类 ×1.3」上调，取区间。

---

## 3. 任务分解

### P1-1 信令侧 TLS 1.3 + 配对码硬化（Go）

- **目标**：信令承载从明文 TCP 升级为 **TLS 1.3 only**（`MinVersion = tls.VersionTLS13`）；服务端证书 + 客户端 SPKI 固定（pinning）；配对码注册/查询路径做反重放与恒定时间比较；明文入口默认拒绝。
- **层归属**：`server/signaling/internal/{wire,secure,app}`；薄壳 `cmd/*` 只加 flag。禁止把 TLS 逻辑写进 `registry`（registry 必须能在无网络下单测）。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `server/signaling/internal/wire/tls.go` | 新增 | `NewTLSListener(net.Listener, TLSConfig) (net.Listener, error)`；`TLSConfig{CertFile,KeyFile,RequireClientCert,MinVersion}`；`StatusFromTLSError` |
  | `server/signaling/internal/secure/spki.go` | 新增 | `FingerprintSPKI(der []byte) ([32]byte, error)`（对 `x509.Certificate.RawSubjectPublicKeyInfo` 做 SHA-256，**不是**对整证书） |
  | `server/signaling/internal/secure/pin.go` | 新增 | `PinSet`（最多 4 条，支持轮换）、`Verify(leaf *x509.Certificate) error`、`ConstantTimeEqualHex` |
  | `server/signaling/internal/secure/replay.go` | 新增 | `ReplayGuard{window 64}`：`Accept(key string, seq uint64) bool`（TTL + 滑动窗口），用于 `connect`/`candidate` 的幂等重放 |
  | `server/signaling/internal/app/server.go` | 修改 | `net.Listen` 后按 `cfg.TLS != nil` 包 `tls.NewListener`；日志行加 `tls=1.3 pin=<hex8>`；明文连接在 `--require-tls` 下**首字节前**关闭 |
  | `server/signaling/internal/app/launch.go` | 修改 | 新增 flag：`--tls-cert --tls-key --require-tls --tls-min`（默认 1.3）；`--insecure-plaintext` 需显式且日志 WARN |
  | `server/signaling/cmd/signtool/main.go` | 修改 | `--ca`、`--pin`、`--insecure`；握手失败打印 `TLS_PIN_MISMATCH`（映射 `AUTH_FAILED`） |
  | `server/signaling/internal/secure/{spki,pin,replay}_test.go` | 新增 | 自签证书夹具、错误 pin 复现、重放窗口边界 |
  | `server/signaling/test/e2e/tls_test.go` | 新增 | 真 TLS 握手 + 明文被拒 + 错 pin 被拒 + 配对码一次性 |
  | `tools/test/smoke-signaling-tls.sh` | 新增 | 一键起 TLS 服务 + 两客户端注册/查询/连接 |
  | `docs/contracts.md` | 修改 | 契约 ④ 增补「TLS 1.3 + SPKI 固定 + 配对码绑定」小节（版本 IPC/协议不变，传输安全属契约 ④ 的实现约束） |
  | `reports/stage-p1-signaling-tls.md` | 新增 | 自签证书生成方式、pin 计算命令、握手指纹证据 |
- **关键签名**（工程师直接照此写，不另造）：
  ```go
  // internal/wire/tls.go
  type TLSConfig struct {
      CertFile, KeyFile string
      MinVersion        uint16 // 默认 tls.VersionTLS13
      RequireClientCert bool   // P1 服务端不校验客户端证书（客户端身份由配对码/SRP 承担）
  }
  func NewTLSListener(inner net.Listener, cfg TLSConfig) (net.Listener, error)

  // internal/secure/spki.go
  func FingerprintSPKI(der []byte) ([32]byte, error)
  func FingerprintHex(f [32]byte) string   // 小写 64 hex，日志与 --pin 用同一格式

  // internal/secure/pin.go
  type PinSet struct{ pins [4][32]byte; n int }
  func ParsePins(csv string) (PinSet, error)     // "--pin=ab12...,cd34..." 轮换支持
  func (p PinSet) Verify(leaf *x509.Certificate) error   // 恒定时比较

  // internal/secure/replay.go
  type ReplayGuard struct{ ttl time.Duration; now func() time.Time }
  func (g *ReplayGuard) Accept(key string, seq uint64) bool
  ```
- **要点（容易做错的点，写进 PR 说明）**：
  1. **pin 的对象是 SPKI 而不是证书 DER**：证书续期换签名不换公钥时 pin 仍有效；对整证书做 hash 会导致每次续期全网掉线。
  2. `RequireClientCert=false` 是**有意**的：P1 的客户端身份由配对码 + SRP（P1-4）在应用层建立，信令服务器不是 CA；若开 mTLS，每端都要装客户端证书，等于给每台设备发一个「信令账户」，与「无账号、配对码直连」的产品形态冲突（v1.1 §2 决策 7）。
  3. `retry_after_ms` 语义在本次一并**写死**（见 P1-11），本任务只需保证 `RATE_LIMITED` 回包带非零值。
- **验收**：
  ```bash
  cd server/signaling && go vet ./... && go test ./... -count=1 -race -cover
  # 覆盖率门槛：internal/secure ≥ 90%（纯函数）、app 不回退（≥ 82.0%）
  bash tools/test/smoke-signaling-tls.sh                     # exit 0，日志含 tls=1.3 + srp/stage 标记
  go test ./test/e2e -run 'TLS|Pin|Replay' -count=1 -v       # 4 组用例全 PASS
  # 反证（必须能修红）：把 --tls-min 改成 1.2 → 服务启动即报错退出（不允许"降级放行"）
  ```
- **依赖**：无（可与其他任务并行开工）
- **规模**：**6–7 人日**（预估 ~900 行含测试；Go 侧复用 stdlib `crypto/tls`，无新依赖）

### P1-2 C++ 协议编解码 + 最小 JSON（codegen 扩展）

- **目标**：让 C++ 侧能**唯一一份**地编解码 `protocol.toml` 的 22 条消息（P0 D3 明确把 C++ JSON 编解码推到 P1，且要求「仅在 common 内做一次」）。
- **层归属**：`native/common/json/`（算法）+ `protocol/codegen/emit_cpp.py`（生成 `Encode/Decode`）+ 生成物 `protocol_gen.hpp`。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `native/common/include/nycdesk/json/json.hpp` | 新增 | `JsonValue`/`JsonParser`/`JsonWriter` 的最小实现（不引第三方） |
  | `native/common/src/json/json.cpp` | 新增 | 递归下降 parser：字符串转义、整数、`u32/u64`、bool、null、数组、对象；**深度上限 32**、对象键数上限 256 |
  | `protocol/codegen/emit_cpp.py` | 修改 | 为每条消息生成 `bool DecodeHello(std::string_view, Hello*)` / `std::string EncodeHello(const Hello&)` + `DecodeMessage(MsgID, std::string_view, std::variant<...>*)` |
  | `protocol/schema/protocol.toml` | 修改 | **仅 v2-P1 允许项**：`[constants] scancode_extended_bit = 256`、`tls_min_version = "1.3"`（纯常量，不改消息） |
  | `protocol/codegen/model.py` | 修改 | 常量白名单 + `required=false` 字段的「零值不序列化」开关（见 P1-11 的 `retry_after_ms` 裁决） |
  | `tests/native/json_test.cpp` | 新增 | 转义/嵌套/超深/超长/非法 UTF-8 截断/数字溢出 |
  | `tests/native/protocol_codec_test.cpp` | 新增 | 22 条消息 round-trip；与 `tests/contract/fixtures/*.json` 逐字段等价 |
  | `native/CMakeLists.txt`、`native/common/CMakeLists.txt` | 修改 | 加入 json 源与新测试套件 |
  | `tests/contract/fixtures/` | 新增 | 见 P1-10（同一 fixture 三端共用，本任务先落 5 条） |
- **关键签名**：
  ```cpp
  // native/common/include/nycdesk/json/json.hpp
  namespace nycdesk::json {
  struct Value;                                   // 轻量树（不放堆上的字符串拼接）
  Status Parse(std::string_view text, Value* out); // 失败 → Status::InvalidArgument + 行号
  std::string Write(const Value&);                 // 键顺序按插入序（由生成器固定）
  }
  // 生成物（protocol_gen.hpp，新增）
  bool DecodeInput(std::string_view json, Input* out);      // 未知键忽略；缺 required 键 → false
  std::string EncodeInput(const Input&);                    // required=false 且为零值 → 不出键
  ```
- **必测用例**：`input` 消息 13 个字段全缺/全有/仅 required；`scan_code=0xE04B` 往返不失真（`u16` 不能当 `char`）；`bytes` 字段 base64；未知枚举值 → `InvalidArgument`（不得静默取 0）；深嵌套 33 层 → 拒绝；1 MiB 上限与 Go `wire.DefaultMaxMessageBytes` 一致。
- **验收**：
  ```bash
  python protocol/codegen/gen.py && python protocol/codegen/gen.py --check   # 零漂移
  cmake -S native -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON
  cmake --build build/native && ctest --test-dir build/native -R 'json|protocol_codec' --output-on-failure
  cd server/signaling && go vet ./...            # 生成物改动不得打破 Go 侧
  ```
- **依赖**：无（`scancode_extended_bit` 常量先落，供 P1-6 用）
- **规模**：**9–11 人日**（预估 ~1,400 行：json 600 + codegen 400 + 测试 400）

### P1-3 端到端传输通道骨架（TCP framing / 心跳 / 重连 + 双薄壳）

- **目标**：两个 C++ 进程能在 loopback/LAN 上可靠收发**消息**（长度前缀 framing、1 MiB 上限、心跳 3s×3、指数退避重连、发送队列）；提供 `native/host` / `native/client` 两个薄壳作为联调入口（D1）。
- **层归属**：framing / channel / 重连策略 → `native/common/transport/`；socket 系统调用 → 两平台各一文件（D3）；`main()` → `native/{host,client}/main.cpp`（各 ≤150 行，禁止业务判断）。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `native/common/include/nycdesk/transport/socket.hpp` | 新增 | `Socket`/`Listener`/`Endpoint` + `OpenListener`/`DialTcp`（**纯声明**，平台实现） |
  | `native/common/include/nycdesk/transport/framing.hpp` + `src/transport/framing.cpp` | 新增 | `WriteFrame`/`ReadFrame`（u32 LE 长度 + 载荷，上限 1 MiB，超限 → `InvalidArgument` 并**断开**） |
  | `native/common/include/nycdesk/transport/channel.hpp` + `src/transport/channel.cpp` | 新增 | `Channel` 接口 + `MessageChannel`（心跳、超时、重连退避、线程安全发送队列） |
  | `native/win_media/socket_win.cpp` | 新增 | Winsock2：`WSAStartup` 一次性守卫、非阻塞 + `select` 超时、`TCP_NODELAY`（交互类必开）、`SO_EXCLUSIVEADDRUSE`（防端口劫持） |
  | `native/linux_media/socket_linux.cpp` | 新增 | POSIX：`socket/connect/poll`、`TCP_NODELAY`、`SO_REUSEADDR`（Linux 侧只在 P2 用，但接口今天就位，避免 P2 再动 common） |
  | `native/host/main.cpp` | 新增 | flag（`--listen --print-port --report-flags --echo-input`）→ 组 `HostConfig` → `RunHost()` |
  | `native/client/main.cpp` | 新增 | flag（`--host --port --code --save-frame --frames --print-state`）→ `RunClient()` |
  | `native/common/include/nycdesk/session/host_runner.hpp` + `src/session/host_runner.cpp` | 新增 | `RunHost(const HostConfig&)`：监听 → 握手 → 会话循环（**此阶段先空转**，P1-5 填媒体） |
  | `native/common/include/nycdesk/session/client_runner.hpp` + `src/session/client_runner.cpp` | 新增 | `RunClient(const ClientConfig&)` |
  | `native/host/CMakeLists.txt`、`native/client/CMakeLists.txt` | 新增 | MSVC 口径（复用 `build_win_media.sh` 的 INCLUDE/LIB 拼装） |
  | `tools/build/build_win_media.sh` | 修改 | 同时构建 `nycdesk_host.exe` / `nycdesk_client.exe` 并**统一产出到 `build/win_media/`**（下文验收命令的路径依赖这一点，不要各脚本各自定目录） |
  | `tests/native/fake_socket.hpp` | 新增 | 内存管道 Socket 对（单测不碰网络） |
  | `tests/native/{framing,channel}_test.cpp` | 新增 | 半包/粘包/超长/心跳超时/重连退避序列 |
  | `tools/test/smoke-transport.sh` | 新增 | 起 host + client，收发 1000 条消息，断言零丢失零乱序 |
- **关键签名**：
  ```cpp
  // transport/socket.hpp（纯声明）
  struct Endpoint { char host[64]; std::uint16_t port; };
  class Socket {
   public:
    virtual ~Socket() = default;
    virtual Status Send(ByteSpan) = 0;                                      // 全量或错误
    virtual Status Recv(void* out, std::size_t cap, std::size_t* got) = 0;  // 带超时，Timeout/Ok
    virtual Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) = 0;
    virtual void Close() = 0;
  };
  class Listener {
   public:
    virtual ~Listener() = default;
    virtual Status Accept(Socket** out, std::uint32_t timeout_ms) = 0;
    virtual std::uint16_t bound_port() const = 0;   // 0 端口时给真实端口（测试必需）
    virtual void Close() = 0;
  };
  Status OpenListener(const char* bind_addr, std::uint16_t port, Listener** out);  // 平台实现
  Status DialTcp(const Endpoint&, std::uint32_t timeout_ms, Socket** out);          // 平台实现

  // transport/channel.hpp
  enum class ChannelState : std::uint8_t { Idle, Connecting, Open, Closed };
  struct ChannelConfig {
    std::uint32_t connect_timeout_ms{3000}, io_timeout_ms{5000};
    std::uint32_t heartbeat_ms{3000}; std::uint8_t heartbeat_miss{3};
    std::vector<std::uint32_t> backoff_ms{500, 1000, 2000, 5000};
    std::uint32_t max_message_bytes{1u << 20};
  };
  using DialFn = std::function<Status(Socket**)>;
  class Channel {
   public:
    virtual ~Channel() = default;
    virtual Status SendMessage(ByteSpan) = 0;                        // 线程安全，队列满 → Busy
    virtual Status PollMessage(std::vector<std::uint8_t>* out) = 0;  // 非阻塞；无消息 → NotFound
    virtual Status Tick(std::uint64_t now_ms) = 0;                   // 心跳/超时/重连推进（单线程）
    virtual ChannelState state() const = 0;
    virtual ChannelStats stats() const = 0;
  };
  std::unique_ptr<Channel> MakeMessageChannel(DialFn, ChannelConfig, Clock&);
  ```
- **要点**：
  1. **1 MiB 上限必须与 Go `wire.DefaultMaxMessageBytes` 一致**（同一常量从 `protocol.toml` 生成，`[constants] max_message_bytes`）——两处硬编码不同值时，超长消息在一端被拒、另一端被接受，是个只在大消息上出现的偶发 bug。
  2. `SO_EXCLUSIVEADDRUSE`（Win）而不只是 `SO_REUSEADDR`：否则本机另一个进程能抢绑同一端口，表现为「随机连到别人的宿主」。
  3. 心跳**复用协议常量** `heartbeat_ms=3000 / heartbeat_miss=3`（`protocol.toml` 已有），不要新写 3000。
  4. 重连是 `Channel` 的职责，`Session` 只观察状态变化 ⇒ 避免「会话状态机里塞 socket 重试循环」两处各写一遍。
- **验收**：
  ```bash
  bash tools/build/build_win_media.sh                      # /W4 /WX 零告警
  cmake --build build/native && ctest --test-dir build/native -R 'framing|channel' --output-on-failure
  bash tools/test/smoke-transport.sh                       # 1000 条消息零丢失，打印 rtt 分布
  ./build/win_media/nycdesk_host.exe --listen 127.0.0.1:0 --print-port   # 打印真实端口后等待
  # 反证：把 max_message_bytes 调到 1024 → smoke 必须失败（证明上限真的生效）
  ```
- **依赖**：P1-2（消息编解码）
- **规模**：**12–14 人日**（预估 ~1,800 行：socket 250 + framing/channel 600 + runners 400 + 测试 550）

### P1-4 传输安全层（TLS 1.3 + SRP-6a + 证书固定 + 反重放）

- **目标**：把 P1-3 的明文 `Channel` 包成 `SecureChannel`：TLS 1.3 提供机密性/完整性，**SRP-6a**（配对码即口令）提供双向身份认证，握手成功后固定对端 SPKI；重连必须重新 SRP（不复用密钥）；消息层用 `session_id + seq` 单调计数抵御跨连接重放。
- **层归属**：SRP/KDF/replay 在 `native/common/{include/nycdesk/crypto,src/crypto}`；TLS 传输实现在平台层（Windows `native/win_media/tls_schannel.cpp`，只调 OS API）；**平台目录不出现任何手写 crypto 逻辑**。
- **TLS 选型（2026-11-23 A1 修订，替换旧「vendored 单份」口径）**：Windows 端用系统 **Schannel（TLS 1.3）**；Linux 端 P2 用 vendored mbedTLS；同一平台只允许一份。SRP-6a 走应用层认证，**不使用 TLS external PSK**。
  - 前置 spike 已完成：`reports/p1-4-spike.md`（待正名为 `stage-p1-tls-spike.md`）；Schannel TLS 1.3 双机信令实测通过，pin 前缀 `25f145a4`。
  - D-002 四条必须落地：SRP 在应用层、不做 external PSK、产品侧双校验（pin + SRP）、Linux 记未验证。
  - 仍禁止自研密码学原语；SRP 必须有 RFC 5054 测试向量。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `native/win_media/tls_schannel.cpp` | 新增 | Windows TLS 1.3 传输实现（只调 SChannel API，不做认证决策） |
  | `native/common/include/nycdesk/crypto/bignum.hpp` + `src/crypto/bignum_vendor.cpp` | 新增 | **唯一**包含 vendor 头的文件（只 vendor bignum/SHA-256 原语，不含 TLS 栈；换库只改这一处） |
  | `native/common/include/nycdesk/crypto/srp6a.hpp` + `src/crypto/srp6a.cpp` | 新增 | SRP-6a（RFC 5054，2048 位组）：`ClientStart/ClientFinish/ServerStart/ServerFinish` |
  | `native/common/include/nycdesk/crypto/kdf.hpp` + `src/crypto/kdf.cpp` | 新增 | `HkdfSha256`（RFC 5869）+ `ConstantTimeEqual` |
  | `native/common/include/nycdesk/crypto/replay_window.hpp` + `src/crypto/replay_window.cpp` | 新增 | 64 位滑动窗口（P1 用于控制消息，P2 直接给 UDP 媒体复用） |
  | `native/common/include/nycdesk/transport/secure_channel.hpp` + `src/transport/secure_channel.cpp` | 新增 | `SecureChannel`：组合 `Socket` + TLS session + SRP 状态机，实现同一 `Channel` 接口 |
  | `native/common/include/nycdesk/crypto/pin_store.hpp` + `src/crypto/pin_store.cpp` | 新增 | TOFU：首连成功后写 `spki` 到本地配置；后续不匹配 → `AuthFailed` |
  | `tests/native/srp6a_test.cpp` | 新增 | **RFC 5054 附录 B 测试向量**（必须逐位相等），及错口令/篡改 B/重放 A |
  | `tests/native/{kdf,replay_window,secure_channel}_test.cpp` | 新增 | HKDF 官方向量、窗口边界、握手失败路径 |
  | `tests/hil/gcad0/...`（不改） | — | 复用现有探针做「捕获 + 安全传输」联调 |
  | `reports/stage-p1-tls-spike.md`、`reports/stage-p1-security.md` | 新增 | spike 结论 + 安全设计（威胁模型、密钥生命周期、不做事项） |
- **关键签名**：
  ```cpp
  // crypto/srp6a.hpp —— 只做协议，密码学原语全部走 bignum/hash 门面
  enum class SrpRole : std::uint8_t { Client, Server };
  struct SrpConfig { std::string_view username;  // = device_id
                     std::string_view password;  // = 6 位配对码（不落盘、不进日志）
                     bool use_rfc5054_2048{true}; };
  struct SrpClient { std::uint8_t A[256]; std::uint8_t salt[16]; };     // 待发送
  struct SrpServer { std::uint8_t B[256]; std::uint8_t salt[16]; };
  Status SrpClientStart(const SrpConfig&, SrpClient* out, void** state);
  Status SrpClientFinish(void* state, ByteSpan server_B, ByteSpan salt,
                         std::uint8_t session_key[32], std::uint8_t proof[32]);
  Status SrpServerStart(const SrpConfig&, SrpServer* out, void** state);      // 服务端存 verifier
  Status SrpServerFinish(void* state, ByteSpan client_A, ByteSpan client_proof,
                         std::uint8_t session_key[32], bool* ok);

  // transport/secure_channel.hpp
  struct SecureConfig {
    bool require_tls{true};                 // false 仅在 loopback 允许（由 host_runner 强制校验）
    char peer_pin_sha256_hex[65];           // 对端证书 SPKI/指纹（TOFU 固定）
    PinStore* pins;                         // 首连 TOFU 写入；之后必须匹配
    std::uint32_t handshake_timeout_ms{5000};
  };
  std::unique_ptr<Channel> MakeSecureChannel(std::unique_ptr<Socket>, SecureConfig, Clock&);
  ```
- **设计决策（为什么是 SRP 而不是 SPAKE2/OPAQUE）**：
  - SPAKE2 需要**预先固定的 M/N 群元素**，库普遍不提供，自己生成等于自研参数（评审必然打回）。
  - OPAQUE 需要 OPRF（RFC 9497），依赖更多、实现更重。
  - **SRP-6a 有 RFC 5054 附录 B 的公开测试向量** ⇒ 可写「逐位相等」的单测，这是三者在 P1 唯一可验证性差异。SRP 属「augmented PAKE」，对 6 位配对码这类低熵口令的离线字典攻击防护是它的设计目标，正合本场景。
  - 局限如实写进 `reports/stage-p1-security.md`：SRP 不提供前向保密（会话密钥由口令派生 + 随机数保护，但长期 verifier 泄漏可离线爆破口令）；因此**每次会话都用新随机数**且**配对码一次性 + 10 分钟 TTL**（P0 已实现），并依赖 TLS 1.3 的 PFS 保护会话流量。
- **反重放三层（写清哪层防什么，别重复做）**：
  | 层 | 机制 | 防什么 | 不防什么 |
  |---|---|---|---|
  | TLS 1.3 | 记录层序列号 + AEAD | 线上篡改、重排、截断 | 会话内合法重放（应用层重放） |
  | 应用层 `seq` | 每连接单调递增 + `ReplayWindow` | 同连接内的重复 `connect/candidate/input` | 跨连接重放（已由「重连必须重新 SRP」+ 新密钥覆盖） |
  | 身份层 | SRP + TOFU pin | 中间人、错配对码 | 设备被物理接管（P3 服务/凭据范畴） |
- **验收**：
  ```bash
  # 1) SRP 向量（无网络，纯算法）
  ctest --test-dir build/native -R srp6a --output-on-failure
  # 2) 握手正/反例：错码 → AuthFailed；错 pin → AuthFailed；明文 → 拒绝
  bash tools/test/smoke-secure-channel.sh        # 3 正 3 反，6/6 PASS
  # 3) 平台层零 crypto 自检
  grep -rn 'mbedtls\|BN_\|EVP_' native/win_media native/linux_media | grep -v README   # 必须为空
  # 4) 密钥材料不进日志
  python tools/ci/secret_leak_check.py --selftest   # 见 P1-11
  ```
- **依赖**：P1-3
- **规模**：**11–14 人日**（预估 ~1,600 行：srp 450 + kdf/replay/pin 350 + secure_channel 400 + third_party 胶水 100 + 测试 450），另有 spike 2 天含在内

### P1-5 媒体管线（采集→编码→打包→发送 / 接收→解码→呈现）

- **目标**：把 P0 的「能抓帧」变成「能看能控」：H.264 软编（MF 软件 MFT）→ 打包分片（复用 16B `MediaHeader` + `FrameAssembler`）→ 通道发送；对端解包 → 解码 → 呈现（native surface）。码率自适应与 `capture_ladder` 换级联动。
- **层归属**：
  - 接口：`native/common/include/nycdesk/media/{encoder.hpp,decoder.hpp}`（additive v2，见 §4）
  - 策略：`native/common/include/nycdesk/media/{packetizer,rate_control,pipeline}.hpp` + `native/common/src/media/*.cpp`（**码控/关键帧/分片全在 common**）
  - 实现：`native/win_media/{encoder_mf.cpp,decoder_mf.cpp,encoder_caps_win.cpp,surface_win.cpp}`（**只调 OS API**）
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `native/common/include/nycdesk/media/encoder.hpp` | 新增 | `VideoEncoder` 冻结接口（签名见下） |
  | `native/common/include/nycdesk/media/decoder.hpp` | 新增 | `VideoDecoder` 冻结接口 |
  | `native/common/include/nycdesk/media/packetizer.hpp` + `src/media/packetizer.cpp` | 新增 | 编码帧 → N×`max_fragment_payload` 分片；`Keyframe/EndOfFrame` 标志；`timestamp_ms` |
  | `native/common/include/nycdesk/media/rate_control.hpp` + `src/media/rate_control.cpp` | 新增 | 输入 RTT/丢片率/编码队列深度 → 目标码率（PI 控制 + 上下限夹紧） |
  | `native/common/include/nycdesk/media/pipeline.hpp` + `src/media/pipeline.cpp` | 新增 | `MediaPipeline`：被控端捕获→编码→打包→`Channel::SendMessage`；主控端 `PollMessage`→`FrameAssembler`→解码→回调；`OnLadderSwitch` 重配编码器 + 请求关键帧 |
  | `native/win_media/encoder_mf.cpp` | 新增 | Media Foundation `H264 Encoder MFT`（软编）：`IMFTransform` + `MFT_OUTPUT_STREAM_PROVIDES_SAMPLES` 处理；输入 NV12/BGRA→NV12 转换（`MFVideoFormat_NV12`） |
  | `native/win_media/decoder_mf.cpp` | 新增 | MF `H264 Decoder MFT` → NV12 → BGRA（`StagingReader` 复用或 `MFCopyImage`） |
  | `native/win_media/encoder_caps_win.cpp` | 新增 | 枚举 `MFT_CATEGORY_VIDEO_ENCODER` 报「有硬件 MFT 但 P1 不启用」；`QueryCaps()` 返回真值（含 `hardware=false` 的诚实说明） |
  | `native/win_media/surface_win.cpp` | 新增 | 主控端呈现：`CreateWindowEx` 子窗口 + `StretchDIBits`/D3D11 swapchain（P1 用 D3D11 更省 CPU） |
  | `native/win_media/media_engine.cpp` | 修改 | `QueryCaps()` 接真值；`RequestKeyframe()` 转发到 encoder；`Stats()` 补 `bitrate_kbps` |
  | `native/win_media/win_internal.hpp`、`native/win_media/CMakeLists.txt` | 修改 | 新增后端声明与源文件 |
  | `tests/native/{packetizer,rate_control,pipeline}_test.cpp` | 新增 | 分片边界、关键帧标志、码控单调性、阶梯换级触发重配 |
  | `tests/native/fake_encoder.hpp` | 新增 | 假编码器（产出可控字节流），让 pipeline 可在无 GPU 下单测 |
  | `reports/stage-p1-media.md` | 新增 | 编码参数、实测码率/帧率/延迟、阶梯联动证据 |
- **关键签名**：
  ```cpp
  // media/encoder.hpp（契约 v2-P1，additive）
  enum class EncoderKind : std::uint8_t { None, MfSoftware, Nvenc, Amf, Qsv, Vaapi };
  struct EncoderConfig {
    std::uint16_t width{1920}, height{1080}, fps{30};
    std::uint32_t target_bitrate_kbps{8000}, max_bitrate_kbps{12000};
    std::uint8_t keyframe_interval{60};
    protocol::Chroma chroma{protocol::Chroma::Yuv420};
    protocol::Codec codec{protocol::Codec::H264};
    bool prefer_hardware{false};        // P1 恒 false（D6）；P2 打开
  };
  struct EncodedPacket {
    const std::uint8_t* data{nullptr}; std::size_t size{0};
    bool keyframe{false}; std::uint64_t pts_us{0}; std::uint32_t frame_id{0};
  };
  class VideoEncoder {
   public:
    virtual ~VideoEncoder() = default;
    virtual Status Configure(const EncoderConfig&) = 0;          // 幂等，可重入
    virtual Status Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) = 0;
    virtual Status TakePacket(EncodedPacket* out) = 0;           // 非阻塞；缓冲归实现
    virtual Status SetTargetBitrate(std::uint32_t kbps) = 0;
    virtual Status RequestKeyframe() = 0;
    virtual EncoderCaps caps() const = 0;
    virtual void Shutdown() = 0;
  };
  Status CreateVideoEncoder(const EncoderConfig&, VideoEncoder** out);   // 平台实现
  ```
- **码控与阶梯联动（这是本任务最容易做错的地方）**：
  | 事件 | 谁处理 | 动作 | 禁止 |
  |---|---|---|---|
  | `capture_ladder` 换级（分辨率可能变） | `MediaPipeline::OnLadderSwitch` | `encoder.Configure(新尺寸)` → `RequestKeyframe(Recovery)` → 清空 `FrameAssembler` 未完成帧 | 平台层自己重配编码器（它会看不到阶梯状态） |
  | 丢片率上升 / `PollKeyframeRequest` | `MediaPipeline::Tick` | `RequestKeyframe(Nack/Gap)`；`RateController` 降码率（步长 ≤15%/次，间隔 ≥500ms） | 每帧都请求关键帧（会打爆码率） |
  | 编码器 `Busy` / 输出队列满 | `MediaPipeline` | 丢**最新**帧而非最旧（保实时），`dropped_frames++` | 阻塞捕获线程 |
  | 首次出帧 | `MediaPipeline::Start` | 第一帧强制 `Keyframe(Start)` | — |
- **诚实边界（照抄进 README，避免下一阶段误读）**：捕获层不缩放（`CaptureRequest.max_width/max_height` 无效，`win_media/README.md` 已声明）⇒ 若要 720p 需在 pipeline 用编码器 `Configure` 的缩放能力（MF MFT 支持 `MF_MT_FRAME_SIZE` 与输出尺寸不同? 不支持则 P1 只做 1080p 原尺寸编码 + 由客户端缩放呈现）。**P1 明确只做「同尺寸编码」**，缩放留 P2。
- **验收**：
  ```bash
  bash tools/build/build_win_media.sh                       # /W4 /WX 零告警
  ctest --test-dir build/native -R 'packetizer|rate_control|pipeline' --output-on-failure
  # 真机（需解锁桌面）
  ./build/win_media/nycdesk_host.exe --listen 127.0.0.1:0 --print-port
  ./build/win_media/nycdesk_client.exe --host 127.0.0.1 --port <p> --save-frame out.bmp --frames 60 --stats
  # 通过标准：frames≥55、fps≥25、non_black_ratio>0.5、keyframe 占比 1/60±、平均码率 ≤ 目标×1.1
  # 交叉核对（工具已存在，参数以现有 CLI 为准）：--ref 本机截屏 / --shot 远端画面
  python tests/hil/gcad0/ssim_compare.py --ref local.bmp --shot out.bmp --min-non-black 0.5 --json
  ```
- **依赖**：P1-2（`MediaHeader` 编解码）、P1-3（通道）
- **规模**：**24–28 人日**（预估 ~3,600 行：common 策略 1,200 + MF 编解码 900 + surface 300 + 引擎改造 300 + 测试 900）
- **风险**：MF 软件 H.264 MFT 在 Win11 企业版的可用性与许可需实测确认；若不可用，退「vendor `openh264`（BSD，Cisco 二进制许可）」，代价 +3 人日且必须进 SBOM。**决策点在 P1-5 第 1 天，不由工程师临场换库。**

### P1-6 输入通道（ScanCode / 时序 / ReleaseAll / 相对鼠标）

- **目标**：`Input` 消息到真实注入的完整链路可信：扫描码编码约定落地（`docs/contracts.md` §4 已定稿，P1 让它进门禁）、`seq` 乱序丢弃、鼠标移动合并、失焦/断线 `ReleaseAll`。
- **层归属**：`native/common/include/nycdesk/input/` + `src/input/`（时序与合并策略）+ `native/win_media/input_win.cpp`（已有，补漏）。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `native/common/include/nycdesk/input/input_pipeline.hpp` + `src/input/input_pipeline.cpp` | 新增 | `Apply(const protocol::Input&, InputBackend&, uint64_t now_us)`；`seq` 窗口 256 去重/丢旧；同 tick 内鼠标移动取最后一条（**只合并 MouseMove，绝不合并 Button/Wheel/Key**） |
  | `native/common/include/nycdesk/input/keymap.hpp` + `src/input/keymap.cpp` | 新增 | `ScanCode` 校验（低字节 0 非法、保留位非 0 非法 → `InvalidArgument`）；常用 VK→set-1 表（**只用于 `--legacy-vk` 兼容输入**，正常路径不用） |
  | `native/win_media/input_win.cpp` | 修改 | `ReleaseAll` 覆盖「自己按下的全部键 + 修饰键 + 鼠标键」；补 `GetAsyncKeyState` 只读校验（不自作主张清理用户按住的键） |
  | `native/common/src/session/host_runner.cpp` | 修改 | 通道断开/会话 `Closed` 时 3 秒内 `ReleaseAll`（防卡键）；`Bye` 立即 `ReleaseAll` |
  | `native/client/main.cpp` | 修改 | `--input-script file.ndjson`（回放时序；`--input-selftest` 的绝对三点点位 2026-12-01 已删除）、**窗口失焦 → `ReleaseAll`** |
  | `tests/native/{input_pipeline,keymap}_test.cpp` | 新增 | 乱序/重复/合并/ScanCode 非法/修饰键归属 |
  | `tests/hil/gcad0/input_replay.ndjson` | 新增 | 回放脚本夹具（100 事件，含 shift+字母、方向键、小键盘回车） |
  | `reports/stage-p1-input.md` | 新增 | 每条约定 → 实测证据（`GetCursorPos`、目标窗口文本断言） |
- **关键签名**：
  ```cpp
  // input/input_pipeline.hpp
  struct InputStats { std::uint64_t applied{}, dropped_stale{}, merged_moves{}, rejected{}; };
  class InputPipeline {
   public:
    explicit InputPipeline(InputBackend&, Clock&);
    Status Apply(const protocol::Input& in);       // 内部 seq 过滤 + 合并
    void Flush();                                  // 把被合并的移动立即下发
    Status ReleaseAll(ReleaseReason why);          // SessionClosed / ChannelLost / FocusLost / UserRequest
    const InputStats& stats() const;
  };
  ```
- **必测用例**：
  - `A=0x001E` / 左方向键 `0xE04B` / 小键盘回车 `0xE01C` 三条与 `docs/contracts.md` §4 表格逐字一致（**这三条已实现于 `input_win.cpp`，本次是补「契约化断言」**）；
  - `scan_code = 0x1E00`（把扩展位放到高字节）必须 `InvalidArgument`，不得静默当 `0x00`；
  - `seq` 回退 3 个事件 → 丢弃且 `dropped_stale++`；
  - 同一 tick 3 条 `MouseMove` → 只下发 1 条（`merged_moves=2`）；
  - `MouseButton` 连点 3 次不合并且顺序不变；
  - 断线后 `ReleaseAll` 使 `GetAsyncKeyState` 全部复位（真机）。
- **验收**：
  ```bash
  ctest --test-dir build/native -R 'input_pipeline|keymap' --output-on-failure
  # 原 `--input-selftest`（输出 ok:true 三条）2026-12-01 已删除；自检改走下一行 --input-script
  ./build/win_media/nycdesk_client.exe ... --input-script tests/hil/gcad0/input_replay.ndjson \
      --target-title 记事本                                        # 记事本内容逐字符相等
  ```
- **依赖**：P1-2、P1-5（需真实会话）
- **规模**：**8–10 人日**（预估 ~1,200 行含测试；`input_win.cpp` 已有 303 行基线，本任务主要是 common 侧策略与契约化断言）

### P1-7 Flutter 桌面壳（FFI 边界 + 会话状态 + 托盘/密码/重连）

- **目标**：Dart 侧 UI 骨架 + `dart:ffi` 绑定；**视频不进 Flutter**（D7）；会话状态（Idle/Connecting/Authenticating/Active/Closed + 正交标志）与状态栏展示；密码输入、重连按钮、托盘。
- **前置**：`flutter doctor` 全绿（§0.3）。**未就位时本任务只能交付 Dart 源码 + `native/ffi` C 头，`flutter analyze` 与运行验收挂起 BLOCKED。**
  *（2026-11-24 更新：`flutter doctor` 已全绿，S0 空壳构建/启动通过；业务 UI 顺延为 P2-A，本任务不再阻塞 G1。）*
- **层归属**：UI 与状态映射在 `apps/desktop_ui/lib/`；C ABI 薄壳在 `native/ffi/`（共享层，加入 `metrics.shared_dirs`）。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `native/ffi/include/nycdesk_ffi.h` | 新增 | C ABI（见下），**只用 POD 与 `const char*`** |
  | `native/ffi/nycdesk_ffi.cpp` | 新增 | 实现：`CreateMediaEngine` + `HostRunner/ClientRunner` 的薄包装；**无业务判断**（≤300 行） |
  | `apps/desktop_ui/pubspec.yaml`、`analysis_options.yaml`、`lib/main.dart` | 新增 | 工程骨架；`flutter_lints`；无第三方 UI 库（P1 不引 MUI 类依赖，控制包体） |
  | `apps/desktop_ui/lib/native/ffi_bindings.dart` | 新增 | `DynamicLibrary.open('nycdesk_ffi.dll')`；`nycdesk_api_version()` 断言 = 1 |
  | `apps/desktop_ui/lib/core/session.dart` | 新增 | 5 态状态机 + `SessionFlags{peerLocked,peerHeadless,captureDegraded,reconnecting}`（与 C++ `SessionFlags` 字段一一对应） |
  | `apps/desktop_ui/lib/core/signaling_client.dart` | 新增 | 信令客户端：`SecureSocket`（TLS 1.3）+ SPKI pin + `register/lookup/connect/candidate/ping` |
  | `apps/desktop_ui/lib/ui/{home_page.dart,session_page.dart,status_bar.dart,connect_dialog.dart}` | 新增 | 连接页（直连 IP+配对码 / 信令配对码）、会话页（视频容器 = 空 `SizedBox`，实际画面在原生 surface）、状态栏（锁屏/无头/降级/重连/码率/延迟） |
  | `apps/desktop_ui/lib/ui/tray.dart` | 新增 | 托盘（最小化到托盘、退出） |
  | `apps/desktop_ui/lib/protocol/gen/*.dart` | 复用 | 已有生成物，**不得手改** |
  | `apps/desktop_ui/README.md` | 修改 | 从「只有 README」改为构建/运行说明 + FFI 边界说明 |
  | `tools/build/build_desktop_ui.sh` | 新增 | `flutter pub get && flutter analyze && flutter build windows`（SDK 缺失时打印明确错误码 3，不静默成功） |
  | `reports/stage-p1-desktop-ui.md` | 新增 | `flutter analyze` 零 issue、构建产物、状态展示截图（BLOCKED 时如实写） |
- **C ABI（冻结面，Dart 侧只认这个）**：
  ```c
  /* native/ffi/include/nycdesk_ffi.h */
  #define NYCDESK_FFI_API_VERSION 1u
  typedef struct NycdeskHandle NycdeskHandle;

  typedef struct {                 /* 固定 64 字节（32B 有效 + 32B reserved），跨语言 POD，禁止字符串 */
    int32_t  state;                /* SessionState 0..4 */
    uint32_t flags;                /* bit0 peer_locked, bit1 headless, bit2 degraded, bit3 reconnecting */
    uint32_t fps, bitrate_kbps, rtt_ms, dropped_frames;
    int32_t  ladder_level;         /* CaptureLevel 0..3 */
    int32_t  last_error_code;      /* ErrorCode 数值，0 = 无 */
    uint32_t reserved[8];          /* 必须全 0；P1-7 用 static_assert 锁死 sizeof==64，P2 加字段不破 Dart 布局 */
  } NycdeskStatus;

  uint32_t nycdesk_api_version(void);
  int32_t  nycdesk_host_start(const char* config_json, NycdeskHandle** out);
  int32_t  nycdesk_client_start(const char* config_json, NycdeskHandle** out);
  int32_t  nycdesk_poll_status(NycdeskHandle*, NycdeskStatus* out);   /* 1Hz 调用 */
  int32_t  nycdesk_send_input(NycdeskHandle*, int32_t kind, int32_t a, int32_t b,
                              int32_t c, uint32_t mods);
  int32_t  nycdesk_video_surface(NycdeskHandle*, uint64_t* out_hwnd,
                                 uint32_t* w, uint32_t* h);         /* D7：只给句柄 */
  void     nycdesk_stop(NycdeskHandle*);
  const char* nycdesk_last_error(NycdeskHandle*);                     /* 只读，生命周期到下个调用 */
  ```
- **要点**：
  1. **Dart 不解析协议二进制**：`NycdeskStatus` 是 POD，`poll_status` 1Hz；塞 JSON 会让 Dart 每帧解析并引入 GC 抖动。
  2. **FFI 加载失败必须显示可诊断信息**（`DynamicLibrary.open` 抛）—— 不要让 UI 静默进「未连接」，否则「DLL 架构不对」会被误判成「网络不通」。
  3. 信令用 `SecureSocket.connect(..., onBadCertificate: ...)` 在回调里做 SPKI 比对并**只在该回调返回 true**（默认拒绝一切未知证书；不要为了"先跑通"无条件返回 true）。
  4. 状态栏文案必须来自 `SessionFlags`，不得在 Dart 里推断（例：不要用「fps==0 就显示无头」）。
- **验收**：
  ```bash
  bash tools/build/build_desktop_ui.sh              # exit 0；analyze 零 issue；产出 .exe
  # 与 CLI 同一宿主联调
  ./build/win_media/nycdesk_host.exe --listen 127.0.0.1:0 --print-port
  ./build/desktop_ui/nycdesk_ui.exe --host 127.0.0.1 --port <p>
  # 通过标准：画面出现（原生 surface 区域）、状态栏显示 State=Active/fps/码率、失焦后按键不残留
  ```
- **依赖**：P1-3、P1-5（媒体 FFI）
- **规模**：**17–21 人日**（预估 ~2,900 行：FFI 300 + Dart UI/状态 2,300 + 脚本 300）

### P1-8 Android 主控壳（信令 + 最小控制，**无视频**）

- **目标**：Android 端能注册信令、用配对码查到设备、建立到被控端的安全通道、下发鼠标/键盘事件；**不接收视频**（符合 D9 / v1.1 C1）。
- **前置**：Android SDK + 真机（§0.3）。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `apps/android/pubspec.yaml`、`lib/main.dart` | 新增 | Flutter 壳；`path: ../desktop_ui` 复用 `lib/core/`（**不复制**信令/会话代码） |
  | `apps/android/lib/pages/{connect_page.dart,control_page.dart}` | 新增 | 配对码输入、设备列表、方向键/滚轮/文本输入（无视频区，只有 `SessionFlags` 与服务端画面占位） |
  | `apps/android/android/app/src/main/kotlin/.../MainActivity.kt` | 新增 | 最小前台服务占位（P1 不实现 gomobile AAR；只留 `SignalingService` 空壳与注释） |
  | `apps/android/android/app/build.gradle`、`AndroidManifest.xml` | 新增 | `INTERNET`、`FOREGROUND_SERVICE`（占位）、`minSdk 26` |
  | `apps/android/README.md` | 修改 | 写明「P1 仅信令 + 最小控制；视频/APK 分发属 P2」 |
  | `reports/stage-p1-android.md` | 新增 | 真机截图（信令注册/配对成功/输入到达）+ 明确写出「未验证视频」 |
- **要点**：**唯一允许的平台分支**是 `Platform.isAndroid` 的少量 UI 差异（v1.1 §3.4 允许 ≤10 处）；Dart 侧信令/会话代码必须与桌面端同一份（`path` 依赖，`dupcheck` 会抓复制）。
- **验收**：
  ```bash
  cd apps/android && flutter pub get && flutter analyze     # 零 issue
  flutter build apk --debug && adb install -r build/app/outputs/flutter-apk/app-debug.apk
  # 真机：注册 → 桌面端 signtool lookup → Android 侧建立通道 → 宿主 --echo-input 收到 Key 事件
  ```
- **依赖**：P1-1（TLS 信令）、P1-7（共用 Dart core）
- **规模**：**6–8 人日**（预估 ~900 行）

### P1-9 观测（结构化日志 + 指标 + 脱敏）

- **目标**：三端同一套事件字段（沿用 `tests/hil/longrun/log_schema.md` 的 `sample/ladder_switch/reconnect/flags/error`），1Hz 采样，`session_id`/`conn_id` 贯穿；日志默认脱敏。
- **层归属**：`native/common/include/nycdesk/obs/` + `src/obs/`（事件构造与字段名唯一来源）+ 三个薄壳注入 sink（stdout NDJSON / 文件）。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `native/common/include/nycdesk/obs/log.hpp` + `src/obs/log.cpp` | 新增 | `LogEvent(Level, Event, const KVs&)`；字段名常量化（与 `log_schema.md` 逐字一致）；`clock` 注入便于单测 |
  | `native/common/include/nycdesk/obs/metrics.hpp` + `src/obs/metrics.cpp` | 新增 | 1Hz 采样聚合（fps 滑动窗口、`frame_gap_p95`、`misses`、码率）→ 产出 `sample` 事件 |
  | `native/common/src/obs/redact.cpp` | 新增 | 键名命中 `pairing_code|proof|psk|password|token|pub_key` → 值替换为 `<redacted>`；**白名单外的 bytes 字段不进日志** |
  | `native/common/src/session/{host_runner,client_runner}.cpp` | 修改 | 生命周期事件落点（`session_start/session_end/reconnect/flags/error`） |
  | `server/signaling/internal/app/server.go` | 修改 | 日志改为 NDJSON，字段与 `log_schema.md` 对齐（`event=...`,`code=...`） |
  | `tools/hil/longrun_summary.py` | 复用 | **不改**解析器（归 P1-10 扩 `--min-p05-fps`）；本任务只保证输出字段与 `log_schema.md` 兼容（未知字段解析器会忽略） |
  | `tests/native/{log,metrics,redact}_test.cpp` | 新增 | 字段名/1Hz 节流/脱敏三条 |
  | `docs/observability.md` | 新增 | 指标口径表（测点在哪一层、单位、采样率），与 `log_schema.md` 互为引用 |
- **指标口径（写死，避免两端算法不同）**：
  | 指标 | 测点 | 口径 |
  |---|---|---|
  | `fps` | 被控端 `frames_encoded - frames_dropped` / 窗口秒数 | 1s 窗口，滑动 3 窗口取中位 |
  | `frame_gap_p95` | 被控端相邻编码帧 `pts_us` 差 | 窗口 1s，≥20 样本才出值，否则省略 |
  | `rtt_ms` | 主控端 `ping`（信令）或控制通道 echo | 四次采样取中位，不混用两种测点 |
  | `misses` | `FrameAssembler` 丢弃分片数 | 每秒增量 |
  | `bitrate_kbps` | encoder 输出字节累计 | 1s 增量 |
- **验收**：
  ```bash
  ctest --test-dir build/native -R 'log|metrics|redact' --output-on-failure
  bash tools/test/longrun-loopback.sh --minutes 1 --out /tmp/p1.log
  python tools/hil/longrun_summary.py /tmp/p1.log            # 生成完整表，无"未识别事件"告警
  grep -c 'pairing_code=' /tmp/p1.log                         # 必须为 0
  ```
- **依赖**：P1-3
- **规模**：**5–6 人日**（预估 ~700 行含测试）

### P1-10 测试扩项（契约 fixture / loopback e2e / 真机清单 / 长稳）

- **目标**：把「三端同一份协议」从口头变成可执行：同一 JSON fixture 由 Go/C++/Dart 三方解码并断言字段值；loopback 双进程 e2e；真机清单（明确哪层必须真机）；30 分钟长稳。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `tests/contract/fixtures/*.json` | 新增 | 每条消息 2 个夹具（最小 required / 全字段），共 ~40 个；**fixture 是契约的第三个消费方** |
  | `tests/contract/README.md` | 新增 | 夹具规范：字段值必须含「边界值」（负坐标、`scan_code=0xE04B`、超长字符串） |
  | `server/signaling/test/contract/fixture_test.go` | 新增 | Go 侧解码全部夹具，逐字段断言（含 `msg_id`） |
  | `tests/native/contract_fixture_test.cpp` | 新增 | C++ 侧同断言（用 P1-2 的 `Decode*`） |
  | `apps/desktop_ui/test/contract_fixture_test.dart` | 新增 | Dart 侧同断言（`dart test`，**无 SDK 时 BLOCKED**） |
  | `tests/e2e/loopback/run_loopback.sh` | 新增 | 起 host + client，跑 E1–E6 的自动化子集，产出判定表 |
  | `tools/test/longrun-loopback.sh` | 新增 | 30 分钟长稳驱动 + 指标采集 + 判据（fps p05 ≥ 20、RSS 漂移 < 5%） |
  | `tools/hil/longrun_summary.py` | 修改 | **补 `fps` p05 判据**：现有实现只算 `avg_fps`/`p95_gap`/`reconnects`，没有 p05（均值会被启动峰值拉高，见 §7）；新增 `--min-p05-fps`，其余解析逻辑不动 |
  | `tests/hil/gcad0/capture_matrix.md` | 修改 | 补「P1 新增：H.264 编码后可见性」行（编码前后都要判黑帧） |
  | `tests/hil/gscreen0/lock_matrix.md` | 修改 | 补 `peer_locked` 展示项（P0 已列场景，P1 补判据） |
  | `server/signaling/test/e2e/relay_test.go` | 新增 | **补 P0 遗留**：`relay(105)` 正面用例（只验 schema 往返 + registry 授权语义，**不实现转发**） |
  | `reports/stage-p1-test-matrix.md` | 新增 | 「哪层用真机 / 哪层用仿真」判定表 + 实际执行记录 |
- **测试分层（明确哪层必须真机，这是本任务的核心产出）**：
  | 层 | 手段 | 需要 | 覆盖 | 可否无 GPU/无 Flutter |
  |---|---|---|---|---|
  | L1 单测 | `ctest`（MinGW）+ `go test` | 无 | common 全部纯逻辑、Go 全部 | ✅ |
  | L2 契约 | 三方解码同一 fixture | Go 可跑；Dart 需 SDK | 22 消息 × 字段级 | Go/C++ ✅，Dart ❌ |
  | L3 仿真 e2e | loopback 双进程 + `FakeEncoder` / 合成帧源（`--stimulus`） | 无 GPU | framing/通道/会话/打包/输入时序 | ✅ |
  | L4 真机 | Win host + Win client（真捕获真编码） | **需解锁桌面** | 捕获→编码→解码→呈现→注入 | ❌（锁屏时只验 wgc-window 路径） |
  | L5 长稳 | 30min 真机 / 8h 属 P2 | L4 | 泄漏、重连风暴、码率漂移 | ❌ |
- **验收**：
  ```bash
  bash tests/e2e/loopback/run_loopback.sh          # 判定表全 PASS
  ctest --test-dir build/native -R contract_fixture --output-on-failure
  cd server/signaling && go test ./test/contract ./test/e2e -count=1 -race
  bash tools/test/longrun-loopback.sh --minutes 30 # 判据见 §7
  ```
- **依赖**：P1-3、P1-5、P1-6
- **规模**：**14–17 人日**（预估 ~2,200 行，夹具 + 三方断言 + 编排脚本）

### P1-11 门禁演进（绝对 dup 上限 / v2 断言 / required 语义 / 密钥脱敏）

- **目标**：修掉 P0 遗留的四个「慢漏」：dup 比值型被分母稀释、契约只比条目数、结构体 `required` 无语义门禁、`retry_after_ms:0` 语义悬空；并让门禁覆盖契约 v2。
- **涉及文件**：
  | 文件 | 动作 | 内容 |
  |---|---|---|
  | `tools/ci/rules.toml` | 修改 | `[dup] abs_max_tokens = 3000`（当前重复 token 2,041）；`[boundary] platform_file_max_loc = 1200`（warn）；`[metrics] shared_dirs += native/ffi`；`[contract] schema_rev_max = 2` |
  | `tools/ci/dupcheck.py` | 修改 | 双判据：`ratio ≤ 3%` **且** `duplicated_tokens ≤ abs_max_tokens`；报告两者与分母，明确"分母增长不得成为通过理由" |
  | `tools/ci/contract_check.py` | 修改 | ① 字段级断言扩到 v2 字段（`scancode_extended_bit`、`target_window` 未进 schema 时断言**不存在**，防偷跑）；② struct 字段 `required=true` 必须在 e2e/fixture 中出现；③ `--schema-rev` 上限校验 |
  | `tools/ci/secret_leak_check.py` | 新增 | 扫 `.cpp/.hpp/.go/.dart` 中含 `log|Printf|print(` 的行，若同现 `pairing|proof|psk|password|token` 变量 → FAIL；`--selftest` 带违规夹具 |
  | `tools/ci/runall.py` | 修改 | 编排新增 2 道门禁；`--json` 输出加 `abs_dup_tokens`、`secret_leaks` |
  | `tests/fixtures/violations/{secret_in_log.cpp,v2_field_early.hpp,required_missing.json}` | 新增 | 三道新门禁的反向夹具 |
  | `protocol/schema/errors.toml`、`protocol/schema/protocol.toml` | 修改 | `retry_after_ms` 语义写死为「`0` = 不要重试」（文档 + doc 字段），**不改生成器**（否决 optional 化：三端生成器 + 18→24 项断言改动 ≈3 人日，收益仅是少一个键） |
  | `docs/contracts.md` | 修改 | 增补 §6「门禁判据（含绝对值）」与 §7「v2 状态」 |
  | `reports/stage-p1-gates.md` | 新增 | 5→7 道门禁的前后数字对比 |
- **验收**：
  ```bash
  python tools/ci/runall.py                       # 7 项全 PASS，打印 abs_dup_tokens
  python tools/ci/runall.py --selftest            # ≥10/10 DETECTED（3 个新夹具必命中）
  python tools/ci/dupcheck.py --json | python -c "import json,sys;d=json.load(sys.stdin);assert d['duplicated_tokens']<=3000"
  python tools/ci/secret_leak_check.py --selftest # 违规夹具必须 FAIL
  ```
- **依赖**：P1-2（生成物）、P1-9（日志形态）
- **规模**：**5–6 人日**（预估 ~700 行含夹具）

---

## 4. 契约 v2 变更提案

> 冻结由 §0 D10 决定：**v2-P1 在 G1-A 冻结**（P1 中期，等 P1-7 的 FFI 结构定形后），**v2-P2 在 G2 前冻结**。冻结前的「proposal」**不得进 `protocol.toml`**——`contract_check.py` 会断言其不存在。

### 4.1 v2-P1-a `VideoEncoder` / `VideoDecoder` 接口（`native/common/include/nycdesk/media/encoder.hpp`、`decoder.hpp`）

| 项 | 内容 |
|---|---|
| 字段/方法 | 见 P1-5 签名块。`Configure/Encode/TakePacket/SetTargetBitrate/RequestKeyframe/caps/Shutdown`；`CreateVideoEncoder/CreateVideoDecoder` 为平台唯一导出 |
| 语义 | `TakePacket` 非阻塞、缓冲归实现、下个 `Encode` 前有效；`Configure` 幂等可重入（阶梯换级会重配）；`caps()` 必须报真值（`hardware=false` 表示 P1 未启用硬编，**不得**为了"看起来全绿"报 true） |
| 兼容策略 | **纯 additive**：不改 `MediaEngine` 既有方法；`MediaEngine::QueryCaps` 语义对位（已有 `EncoderCaps` 结构复用，不新增平行结构） |
| 联动成本 | Dart FFI：`NycdeskStatus` 增 `bitrate_kbps`（已含在 P1-7 的 64B POD 里，**本轮一次到位**）；Linux 实现：P2 写 `encoder_vaapi.cpp` 即可，接口不变；`win_media`：P1 即实现 |
| 为什么 P1 必须冻 | 没有它 P1-5 无法开工；P2 加硬编时若接口变，三端一起返工 |

### 4.2 v2-P1-b `CaptureBackend::last_status_detail()`

| 项 | 内容 |
|---|---|
| 签名 | `struct StatusDetail { std::uint32_t native_code{0}; const char* stage{nullptr}; }; virtual StatusDetail last_status_detail() const noexcept { return {}; }` |
| 语义 | `native_code` = 平台原始码（Win: `HRESULT`；Linux: `errno`/`VAStatus`）；`stage` 指向**静态字面量**（平台层不分配字符串，热路径零分配）；0/nullptr = 无详情 |
| 兼容策略 | **带默认实现的虚函数** ⇒ 源码兼容、行为兼容、不破坏现有实现；`win_media` 覆盖它并删掉 `win_probe_hooks.hpp` 的 `LastCaptureStage/LastCaptureHresult` 旁路（探针改调契约方法） |
| 联动成本 | Dart：`NycdeskStatus` 增 `last_error_code`（已有）+ 可选 `detail` 走 `nycdesk_last_error()` 字符串通道（不膨胀 POD）；Linux/Android：P2 实现时填即可；`win_media`：把已有进程级单槽搬进 `SwitchableCapture` 成员（去全局状态，顺带修一个多会话隐患） |
| 为什么 P1 冻 | P1 的「锁屏/DXGI 失败可诊断」直接依赖它；不冻就只能继续用探针钩子，而产品路径不许调探针钩子（`win_probe_hooks.hpp` 自己写了这句） |

### 4.3 v2-P1-c `ScanCode` 编码约定（从文档升为**可机读常量**）

| 项 | 内容 |
|---|---|
| 变更 | `protocol.toml` 增 `[constants] scancode_extended_bit = 256`、`scancode_mask = 255`；三语言生成同名常量；`docs/contracts.md` §4 仍是唯一权威文字 |
| 语义 | 低 8 位 = set-1 扫描码（`0x00` 非法）；bit8（`0x0100`）= E0 扩展位；其余位保留必须为 0。修饰键走 `Modifiers`，不进 `code` |
| 兼容策略 | 不改 `session.input.scan_code`（仍是 `u16`）；只是把「隐式约定」变成「生成常量 + 门禁断言」⇒ 线上字节完全相同，**零协议不兼容** |
| 联动成本 | 三端各 1 行常量引用；`input_pipeline` 校验逻辑（P1-6）用它替代字面量 `0x0100`；`boundary_check` 增加「平台目录出现字面量 `0x0100` 而非常量」的观察项 |
| 为什么 P1 冻 | 现在是**最大的一颗隐雷**（`reports/stage-c-gcad0-local.md` §11 明写「必须写进契约 v2，否则两端会各理解一套」），且成本最低（1 天） |

### 4.4 v2-P2 `CaptureRequest.target_window`（**延到 G2 前冻结**）

| 项 | 内容 |
|---|---|
| 提案字段 | `struct CaptureTarget { CaptureTargetKind kind{Native}; std::uint64_t id{0}; };` + `CaptureRequest.target`（`kind ∈ {Display, Native}`；`Native` = HWND/XID，opaque 无符号整数） |
| 语义 | 仅 `preferred == CaptureLevel::WgcWindow` 时生效；`id == 0` → `InvalidArgument`（不得"猜一个窗口"）；`kind == Display` 时沿用 `display_id` |
| 为什么不现在冻 | P1 的窗口选择交互**还没设计**（v1.1 §4 P1 不含窗口选择）；此时定「HWND 还是跨平台 id」就是猜；且 P1 全桌面捕获已够 Demo |
| 兼容策略 | 纯 additive 结构体字段；C++ 两侧同仓同构建，无 ABI 包袱；Dart FFI 需在 `NycdeskClientConfig` 加可选 `target_window`（枚举 + u64），FFI 版本号 1 → 2 |
| 联动成本 | Dart FFI 1 处、Win 1 处（把 `win_probe_hooks` 的注入改成读 `request.target`）、Linux 1 处（XID）、契约断言 +2；估 **3–4 人日** |
| 冻结时点 | **G2 前（P2 窗口选择原型出图后）**。在此之前产品路径一律 `kind=Display` |

### 4.5 v2 登记但 P1 不做的候选（明确不做，防止被顺手加进来）

| 候选 | 为什么延后 |
|---|---|
| `MediaEngine::SetCapturePaused(bool)` | 锁屏/无头期间暂停捕获可省 CPU，但 P0 已有「锁屏豁免黑帧计数」；暂停会与阶梯状态耦合，P2 一并设计 |
| 音频接口 `AudioCapture/AudioRender` | 音频属 P2（v1.1 §4） |
| 多显示器「跨屏拼接帧」 | 需 `display_map` 扩展 + 客户端渲染改造，P2 |
| `Channel::SendPriority()`（控制 vs 媒体分道） | P1 只有 TCP 单通道；P2 上 UDP 媒体才有意义 |

---

## 5. 门禁演进（P1 版）

| # | 门禁 | P0 现状 | P1 目标 | 判据 | 反证夹具 |
|---|---|---|---|---|---|
| 1 | 复制（比值） | 2.24% / 阈值 3% | 不变 | `ratio ≤ 0.03` | 已有 |
| 2 | **复制（绝对值）** | 无 | 新增 | `duplicated_tokens ≤ 3000`（现值 2,041，留 47% 余量） | 新增 `dup_big_block_*.cpp` |
| 3 | 模块边界 | 0 违规 | 不变 + 新增观察项 | 平台目录互引/逻辑头/profile 字面量 = 0；平台**单文件** >1200 行 → WARN | 已有 |
| 4 | 契约一致 | 18 项 | ≥ 24 项（v2 字段 + `required` 语义） | `gen --check` 零漂移 + fixture 三方解码 + v2 字段存在/不存在断言 | 新增 `v2_field_early.hpp`、`required_missing.json` |
| 5 | 规模预算 | win_media 1687 / 15000 | 预计 ~3,200 / 15000；`native/ffi` 计入共享 | `platform_loc ≤ 15000` | 已有 |
| 6 | 复用率 | 0.8232 | 预期 0.72–0.79（平台 +1,500…3,000、共享 +4,000） | `reuse ≥ 0.60`，**掉到 0.60 附近触发架构评审而不是改阈值** | 已有 |
| 7 | **密钥脱敏** | 无 | 新增 | 日志调用点不得出现密钥类变量 | 新增 `secret_in_log.cpp` |
| 8 | 契约自测 | 7/7 DETECTED | ≥10/10 | 新增 3 个夹具必须命中 | `tools/test/ci_selftest.sh` |

**门禁铁律（沿用 P0 并加严）**：任一门禁红 → 不得进入 G1-A；**新增门禁必须先有反证夹具**（P0 教训：`selftest` 恒真过一次）。

---

## 6. 关键路径、并行度与派工建议

```mermaid
graph LR
  P1_2[P1-2 协议编解码] --> P1_3[P1-3 传输骨架]
  P1_3 --> P1_4[P1-4 安全层]
  P1_3 --> P1_5[P1-5 媒体管线]
  P1_2 --> P1_5
  P1_5 --> P1_6[P1-6 输入通道]
  P1_5 --> P1_7[P1-7 Flutter 壳]
  P1_3 --> P1_7
  P1_1[P1-1 信令 TLS] --> P1_8[P1-8 Android 壳]
  P1_7 --> P1_8
  P1_3 --> P1_9[P1-9 观测]
  P1_3 --> P1_10[P1-10 测试扩项]
  P1_5 --> P1_10
  P1_6 --> P1_10
  P1_2 --> P1_11[P1-11 门禁演进]
  P1_9 --> P1_11
```

- **关键路径（2026-11-23 复核修订）**：`P1-2 收口 → P1-5 媒体管线`（E3）与 `P1-4 SRP`（E2）并行；其后 `P1-6 会话注入`（E4）→ `P1-10 30min 长稳`（E6）→ G1。P1-2/P1-3 代码已收口，只剩报告与证据，不再占关键路径。
- **可全并行起手**：P1-1（Go，独立栈）、P1-2（纯算法/生成器）、P1-9（可先落日志骨架，用假源）。
- **P1-4 与 P1-5 必须两个人**：安全层在 `crypto/transport`，媒体在 `media/win_media`，文件不重叠；若同一人串行，E2（配对）会把 E3（看画面）一起拖住。
- **P1-7/P1-8 是唯一受 SDK 制约的**：建议在 P1 前半段并行做「Dart 源码 + `native/ffi` 头」的**离线部分**（可 `dart format` 与人工评审，`analyze` 挂起），SDK 到位后第 1 天即跑 `flutter analyze` 收口，避免最后一周围攻。

---

## 7. 测试与报告标准（可命令化）

| 层 | 命令 | 通过标准 | 报告 |
|---|---|---|---|
| 门禁 | `python tools/ci/runall.py`；`python tools/ci/runall.py --selftest` | 7 项 PASS + ≥10 夹具 DETECTED | `reports/stage-p1-gates.md` |
| 契约 | `python protocol/codegen/gen.py --check`；三方 fixture 测试 | 零漂移；Go/C++（Dart 待 SDK）逐字段相等 | `reports/stage-p1-test-matrix.md` |
| 单测 | `ctest --test-dir build/native --output-on-failure` | 套件全绿，用例数 ≥ 210（P0 105 + 新增 ≥105） | 附 ctest 摘要 |
| Go | `go vet ./... && go test ./... -race -cover` | 全绿；`internal/secure` ≥90%，`app` 不回退 | `reports/stage-p1-signaling-tls.md` |
| 仿真 e2e | `bash tests/e2e/loopback/run_loopback.sh` | 判定表全 PASS（无 GPU 也能跑） | `reports/stage-p1-test-matrix.md` |
| 真机 | `./build/win_media/nycdesk_{host,client}.exe ...`（E1–E5） | 见 §1.1 判据 | `reports/stage-p1-media.md`、`stage-p1-input.md` |
| 长稳 | `bash tools/test/longrun-loopback.sh --minutes 30` | 30min：无崩溃；连接不断（重连 ≤1 次且自愈）；`fps` p05 ≥ 20；RSS 漂移 < 5%；`misses` 无单调增长 | `reports/stage-p1-longrun.md` |

**长稳判据的来源与口径（防止"看起来绿"）**：`fps` 取 `tools/hil/longrun_summary.py` 的 p05 而不是均值（均值会被启动峰值拉高）；RSS 用进程工作集每 30s 采样，比较 5min 后基线 vs 结束前基线；`misses` 单调增长说明有未修复的丢片（TCP 下不应出现）。

---

## 8. P1 明确不做（范围蔓延黑名单）

| 项 | 归属阶段 | 依据 | 若有人提"顺手做"会怎样 |
|---|---|---|---|
| UDP 媒体 + FEC + NACK 重传 | **P2** | v1.1 §2 决策 5、§4 P2 | 传输从"可靠有序"变"不可靠乱序"，`FrameAssembler`/`ReplayWindow` 的边界会全部重验 ⇒ 吃掉 P1 半数预算 |
| 硬件编码（NVENC/AMF/QSV/VAAPI） | **P2** | v1.1 §4 P2 | 3 个厂商 SDK + 许可 + 驱动矩阵，与 G1 无关 |
| 1440p60 / 4K / HDR tone mapping / 4:4:4 | **P2/P3** | v1.1 §4 | P1 的目标是"能看能控"，不是画质 |
| 音频（采集/渲染/同步） | **P2** | v1.1 §4 P2 | 新增时钟域与抖动缓冲，独立子系统 |
| 剪贴板 / 文件传输 | **P2** | v1.1 §4 P2 | 含编码/去重/防回环，工作量 ≫ 一个 P1 任务 |
| 多屏选择 UI / 跨屏拼接 | **P2** | v1.1 §4 P2 | 依赖 `target_window`/拼接帧（v2-P2） |
| Android 视频接收、APK 打包、gomobile AAR | **P2** | v1.1 C1 | 会把 Android 变成第二条媒体栈 |
| Windows 服务 / 凭据提供程序 / 远程解锁实现 | **P2 最小链路 + P3 硬化** | v1.1 C2 | 安全评审是发布硬门槛，不能在 P1 偷偷开工（**P1 只锁定评审方 + 出 IPC 预研**） |
| Linux 捕获/注入（X11/VAAPI/XTest） | **P2** | v1.1 §4 | P1 只给 `native/linux_media` 补 `socket_linux.cpp` 与 README |
| WebRTC 任何形态 | **回退预案，不排期** | v1.1 C3 | 双媒体栈正是旧版死因 |
| TURN / 自建中继计费 / 账号体系 | **不在 v1** | v1.1 §2 决策 7 | — |
| 实时安全桌面（UAC/登录界面）抓取与操作 | **不做（永久排除）** | v1.1 C2 | 技术上与安全策略冲突 |

---

## 9. 风险与依赖（按"被低估程度"排序）

| # | 风险 | 触发条件 | 影响 | 缓解 | 责任 |
|---|---|---|---|---|---|
| R1 | **C++ 侧从零到 TLS+PAKE 的栈是全新子系统**（P0 的 `native/common` 里一行网络代码都没有） | P1-3/P1-4 起步 | 若按"接个 TLS 库"估工，实际会撞：vendored 库的 MSVC 构建、`/W4 /WX` 下的第三方头告警、SRP 的 bignum 大数运算、握手失败的可诊断性 | 2 天 spike 先行 + 明文/安全两层分离（D2）+ 第三方头用 `/external:I`（`/external:W0`）隔离；**不要把 vendored 库的告警当自己的代码改** | 架构 + 工程师 |
| R2 | **Flutter 侧从未编译过一次**（Dart 生成物只有结构级断言） | P1-7 首次 `flutter analyze` | 类型名冲突、`dart:ffi` Struct 布局错、`path` 依赖解析失败会一次性爆发；更糟的是"看起来能跑但状态不同步" | Dart 代码先写离线部分并人工评审；FFI 结构体用 C 头 + Dart `Struct` 双向 `sizeOf` 断言（C 侧 `static_assert(sizeof(NycdeskStatus)==64)`、Dart 侧 `assert(sizeOf<NycdeskStatus>()==64)`）；状态映射用生成常量而非字面量 | 工程师 |
| R3 | Optimus + Todesk 虚拟显示对 DXGI 的影响未定性 | 解锁后重跑 `--level dxgi` | 若 `0x887A0004` 仍失败，DXGI 作为第二级阶梯在本机长期不可用 ⇒ 只剩 WGC + GDI 两级 | 捕获默认 WGC 显示器（`profiles.toml capture_default=wgc_display` 已是）；DXGI 失败被如实降级而非伪装；把结论写进 G0 风险并评估"验收机禁用虚拟显示" | QA + 架构 |
| R4 | 锁屏/安全桌面下的输入注入边界 | P1-6 真机验收在锁屏环境 | `SendInput` 在安全桌面被静默丢弃（`input_win.cpp` 已翻 `IoError`）；容易误判为"输入实现错" | P1 只做"锁屏状态展示"（E5），**不做解锁**；注入验收必须在解锁桌面做；边界写进 `reports/stage-p1-security.md` 交外部评审 | 架构（外部评审签收） |
| R5 | Windows 服务/凭据提供程序的签名与权限 | P2 开始 | 需 EV 代码签名证书 + 服务 ACL 设计；采购与签名周期常被低估（2–4 周） | P1 只做：锁定外部评审方 + IPC 预研文档（`docs/service-ipc-preprint.md`）+ 签名证书采购发起 | 主理人 + 架构 |
| R6 | MF 软件 H.264 MFT 可用性/许可 | P1-5 第 1 天 | 不可用则需 vendor `openh264`（+3 人日 + SBOM + 许可声明） | 第 1 天用 30 行探针验证 `MFTEnumEx` 能出 `H264 Encoder MFT` 并成功编码一帧；结论当天落报告 | 工程师 |
| R7 | 复用率随平台代码增长下滑 | P1-5 完成后 | 若跌破 0.60 会触发"改阈值"的诱惑 | 阈值不降；把编码**策略**留在 common（只把 OS 调用放平台）;必要时把 MF 胶水抽成 `media/mf_common.hpp` 给 P2 的 Linux 类似物参考（同构而非复制） | 架构 |
| R8 | 双端时钟/序号漂移导致输入抖动 | 长稳 30min | 表现为"偶发连点/漏键"，难复现 | 输入用 `seq` 单调 + 合并窗口（≤8ms）；时间戳只在被控端取本机 `MonotonicUs`，不信任对端时钟；长稳日志记录 `input_gap_p95` | 工程师 |
| R9 | 外部安全评审排期 | G1 | 评审排队 2–4 周是 v1.1 已含的缓冲，但**排期没锁 = 缓冲不存在** | P1 第 1 周就把评审方/范围/窗口期三项落纸（E9）；评审范围先给 `crypto/` + `transport/`，服务/凭据 P2 再评 | 主理人 |
| R10 | 单一 vendored TLS 库的 CVE 响应 | 全周期 | 无运维流程时，库版本会长期滞留 | `native/third_party/mbedtls/README.md` 写死"升级流程 + 谁负责 + 如何验证"；SBOM 纳入 CI（P1-11 顺带）；Windows 走 Schannel 时由其随 OS 更新承担 |
| R11 | **目标机 Win10 1809 的 WGC 显示器捕获不可用** | P1-5/E5 在 `.92` 首次跑 | 默认捕获首级失败会让 E3/E5 误判为全红 | A3：阶梯入口先探测后降级，置 `capture_degraded=true`；评估目标 OS 下限（WGC 显示器需 1903+）；报告显式写「1809 未验证 WGC」 |
| R12 | **host 达 `--max-messages` 上限后直接关连接，对端在途回包被 RST** | 跨机 B 向首次失败（`IoError`） | 长稳/联调偶发假红，易误判为传输层缺陷 | A5：host 达上限后先 drain 再关；测试侧 `--max-messages 0` 仅临时规避，不作为验收手段 |
| R13 | 文档漂移（README/§0.1/§0.3 曾写 BLOCKED/锁屏） | 每次环境变化 | 新执行体按旧结论派错方向 | 2026-11-23 已回写；此后环境变化由 lead 在同一检查点更新 README + §0.1/§0.3 | 架构 |

---

## 10. G1 出口判定（P1 收口清单）

| # | 条件 | 判据 | 谁签 |
|---|---|---|---|
| 1 | E1–E6 全绿（loopback + LAN 各一轮） | §1.1 命令退出码 + 报告附件（A4） | QA |
| 2 | E7 信令路径 TLS 1.3 可建会话 | `smoke-signaling-tls.sh` + e2e | QA |
| 3 | 门禁 7 道 + 自测 ≥10/10 | `runall.py` / `--selftest` | QA |
| 4 | 契约 v2-P1 已冻结、三端生成物一致 | `gen --check` + fixture 三方 | 架构 |
| 5 | 30 分钟长稳达判据 | `longrun_summary.py` 表 | QA |
| 6 | 安全设计文档过外部评审（**排期已锁**） | 评审纪要 | 人类 / 外部评审 |
| 7 | 平台层 LOC 与复用率在预算内 | `metrics.py` | 架构 |
| 8 | 明确写出「P1 未验证项」（Flutter 未跑 / WGC 在 Win10 1809 不可用 / Linux 未验证 / Android 无视频 / 硬编未做） | 报告 §未验证 | 架构 + QA |

> **G1 不等于 v1.0 可用**：P1 只证明「主链路存在且可诊断」。P2 才补 UDP/FEC、硬编、画质、Android 信令 APK、G-Service 最小链路；P3 才硬化解锁并过外部安全评审（v1.1 §4）。
