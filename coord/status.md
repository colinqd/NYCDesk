# P1 状态板（workbuddy × trae）

> 快照：**2026-11-23 13:28 (+08:00)**｜编制：lead（独立观测，不采信单一报告）
> 观测方式：文件 mtime + 进程会话日志（workbuddy `~/.workbuddy/logs/2026-11-23/NYCDesk__*.log`；trae `%APPDATA%/Trae CN/ModularData/ai-agent/command-execution/**`）+ 本机复跑。
> 上一快照：无（本板为第一版）。

---

## 1. 两条流此刻在做什么

| 流 | 最近动作（实测） | 正在收口 | 状态 |
|---|---|---|---|
| **workbuddy** | 13:23:36 `tools/ci/rules.toml`（`abs_max_tokens=4000`）；13:23:44 `ctest` 全量 14/14 绿；13:21:23 落 `reports/p1-3-transport.md`；**13:21:57 新增 QA teammate `qa-delta`**，13:25:34 产出 `reports/qa-p1-delta.md`（总体 **FAIL**，5 项发现） | P1-2 收口 + 处置 qa-delta 的 P1 缺陷 | 🟢 活跃 |
| **trae** | 13:24:25 `reports/evidence/p1-hil/android-apk-install.txt`；13:24:04 `tools/hil/build_android_probe.ps1`；13:19:02 记录 K40 装 probe APK（5.3KB）→ `TLSv1.3 TLS_AES_128_GCM_SHA256` 到 `192.168.110.228:39000` | Android→Win 控制面基线 / LAN 链路 | 🟢 活跃 |

---

## 2. 环境实测（lead 亲自跑，覆盖计划 §0.3 的过时结论）

| 项 | 实测 | 依据 |
|---|---|---|
| MSVC 14.44 + Win SDK 10.0.26100 | ✅ | p1-hil 构建日志；本机 `ctest` 复跑通过 |
| Go 1.26.3 / Python 3.13 / CMake 4.3.1 / Ninja 1.13.2 | ✅ | `go version` 等 |
| **Flutter 3.29.3 + Dart 3.7.2** | ✅ 存在于 `D:\flutter`（未加 PATH；`flutter --version` 首次运行 >120s 未返回，疑联网检查） | `D:\flutter\version`、`bin/cache/dart-sdk/version` |
| **Android SDK + NDK + adb + 真机** | ✅ `C:\Users\DHL\AppData\Local\Android\Sdk`；`D:\Program Files\Android\SDK\platform-tools\adb.exe`；Redmi K40（M2012K10C, Android 13）已授权 | 目录 + trae 装包日志 |
| 出网（github/pypi） | ⛔ 不可达（TLS 连接被关闭） | `Invoke-WebRequest` 失败 |
| git 仓库 | ⛔ 无（`git status` → fatal） | 本机 |

> 结论：计划 §0.3 的「Flutter/Android 全无」「P1-7/P1-8 不可做」已失效；但**范围是否扩张要用户签字**，见 D-005。

---

## 3. P1 任务矩阵

| ID | 任务 | 状态 | 主证据 | 缺口 / 备注 |
|---|---|---|---|---|
| P1-1 | 信令 TLS 1.3 + 配对码硬化 | ✅ 完成 | `reports/p1-1-tls.md`；`stage-p1-hil.md` §7 | — |
| P1-2 | C++ 协议编解码 + JSON | 🟡 收口 | `protocol_codec_gen.hpp`(75KB)、`tests/native/protocol_codec_test.cpp`、`server/signaling/cmd/protocol-interop`；`gen --check` 12 文件一致（lead 13:20）；`ctest -R 'json\|protocol_codec'` **PASS**（lead 13:25） | 缺 `reports/p1-2-*.md`；Go↔C++ 互操作脚本未在报告里给原始输出 |
| P1-3 | 传输通道骨架（framing/心跳/重连 + 双薄壳） | ✅ 可收口 | `reports/p1-3-transport.md`；1000/1000 ordered、p50 903–983µs；超限反证 | Linux socket 按裁决推迟 P2（报告已声明） |
| P1-4 | TLS + SRP-6a + pin + 反重放 | 🟡 **spike 完 / 选型违规 / SRP 未开始** | `reports/p1-4-spike.md`（13:17） | 选 Schannel 与计划 §P1-4「不允许退回 SChannel」冲突 → D-002；报告文件名不符（要求 `stage-p1-tls-spike.md`）→ D-006 |
| P1-5 | 媒体管线（编码/解码/呈现） | ⛔ 未开始 | — | 无 H.264 编码器；`client --save-frame` 在源码里仍是「尚未实现」 |
| P1-6 | 输入通道 | 🟡 平台层完成 | `tests/native/scancode_test.cpp`；`p1-hil` §6 输入自检 3 点误差 0 | 会话内注入未接（host/client 无 `--input-selftest` 入口） |
| P1-7 | Flutter 桌面壳 | ⛔ 未开始 | — | Flutter 本地有 SDK，但未验证 `pub get`（出网受限） |
| P1-8 | Android 主控壳（无视频） | 🟡 基线完成 | `reports/stage-p1-android-baseline.md`；真机 TLS 1.3 双路径；probe APK 已装 | `apps/android` 仍只有 README；产品级 APK 属 P2 |
| P1-9 | 观测（日志/指标/脱敏） | ⛔ 未开始 | — | `native/common` 无日志/指标模块 |
| P1-10 | 测试扩项（契约 fixture / loopback / 长稳） | 🟡 部分 | p1-hil loopback/capture/input/TLS；`tests/contract/fixtures/*` | **30min 长稳未跑**；「对端不读」注入未做；E6 缺口 |
| P1-11 | 门禁演进 | 🟡 进行中 | `rules.toml` `abs_max_tokens=4000`；`dupcheck.py` 13:16 | `contract_check.py` 的 `required` **仍只解析不断言**；`secret_leak_check.py` 未建；需复跑 `runall + --selftest` |

---

## 3.5 独立 QA 发现（`reports/qa-p1-delta.md`，13:25，总体 FAIL）

lead 已亲自复核其中两项（F-5、F-3），其余按其报告采信但标注「lead 未复跑」。

| ID | 级别 | 位置 | 内容 | lead 复核 | 处置 |
|---|---|---|---|---|---|
| **F-5** | **P1** | `tests/native/black_frame_test.cpp:535` | D-6 只改了逐案地板：循环内 `:525` 已用 `grid_floor=0.03-0.01=0.02`，但汇总处仍 `CHECK(lowest >= 0.025f)`；且 `:501-502` 注释声称「逐案与汇总复用同一个界」，代码却重新声明了一个 `grid_floor`。补入 910p（读数 0.0213）必红 | ✅ **确认**（`read` 原文；且 `:502` 外层 `grid_floor` 被 `:525` 遮蔽，属半成品改动） | workbuddy 立即修；修后必须把 910p 加入 `cases[]` 让契约真正生效，**不得改成更低阈值** |
| F-3 | P2 | `reports/evidence/gcad0-local/README.md:8-9,33-35,43` | 证据 README 仍写「采集时锁屏 / 两张 BMP 是锁屏界面 / `pattern_mismatch=0/43200`」；实际 BMP 是 13:09 解锁后重抓、`accept.log` 为 `236/43200`；文件清单缺 chrome/stimulus 两张 | ✅ **确认**（README 与 `accept.log` 直接矛盾） | workbuddy 改 README 文件清单与状态；解释 236 由光标合成造成 |
| F-2 | P2 | `reports/stage-c-gcad0-realtime.md:88-100` | 判定表无「Linux 未验证」行；G1 报告口径要求显式缺席 | 未复跑（采信） | 在 G1/阶段报告补「Linux 未验证，推迟 P2」显式行 |
| F-4 | P3 | `stage-c-gcad0-realtime.md:56-57,67-69` | §2.1/§2.2 的 Chrome 14/30、1.73fps、关光标 30.32/27.35 只在报告代码块，证据目录无对应落盘日志 | 未复跑 | 补存 probe 原始输出到 `reports/evidence/gcad0-local/` |
| F-1 | P2 | `tools/test/interop-codec.sh:39` | 裸 `mktemp -d` 在本机 Git Bash 产出 `%TEMP%` 路径，原生 C++ 写入 `Permission denied`，默认调用 exit 1 | 未复跑 | 工作目录固定到 `build/interop/`，避免 CI 假红 |

> 判断：qa-delta 的结论**可信**（它自己只读、变异测试后还原并校验 SHA-256；其 D1 组与 lead 的 BMP 复算结论一致）。F-5 是当前唯一 P1，必须在 P1-2 报告前修掉，否则「D-6 已关闭」是假关闭。

---

## 4. G1 判定（E1–E9，当前）

| # | 判据 | 状态 | 依据 / 缺口 |
|---|---|---|---|
| E1 | 宿主起停 | ✅ | p1-hil §5：host 打印 port、自然退出 exit 0 |
| E2 | SRP 配对 | ⛔ | 无 SRP 代码（`grep srp native` 仅注释） |
| E3 | 1080p30 H.264 落帧 | ⛔ | 无编码器；`--save-frame` 未实现 |
| E4 | 键鼠可控无错位 | 🟡 | 平台 `SendInput` 自检通过；会话内注入链路未验 |
| E5 | 锁屏/降级可展示 | 🟡 | 阶梯与状态标志有；`--report-flags/--print-state` 未验 |
| E6 | 30 分钟长稳 | ⛔ | 未跑 |
| E7 | 信令建会话（TLS 1.3） | 🟡 | `signtool` 全链 12 项通过；`host/client --via-signaling` 未验 |
| E8 | 门禁全绿 + 自测 | 🟡 | 需复跑 `runall`（P1-11 后口径变了） |
| E9 | 外部安全评审排期 + IPC 预研 | ⛔ | 未启动 |

**P1 可联调（E1–E6）当前达成 1/6 全绿；关键路径：P1-2（收口中）→ P1-4 SRP / P1-5 编码器 → E2/E3/E6。**

---

## 5. 风险（按影响排序）

| # | 风险 | 证据 | 处置 |
|---|---|---|---|
| R1 | **P1-4 选型越权**：spike 自定 Schannel，计划 §P1-4 明文禁止 | 计划 :310；`p1-4-spike.md` :16 | D-002 待批；批前不得开工主体 |
| R2 | **无 git + 双写者**：覆盖不可恢复 | `git status` fatal；13:10 起两流交叉写 `reports/`、`build/`、`tools/hil/` | D-001 建议 `git init` 基线 |
| R3 | **重复验收/两套结论**：G-CAD-0 有两份报告，数字不同（50.06/71.00/28.20 vs 48.44/70.71/39.32，属不同轮次但未标注） | `stage-p1-hil.md` §6 vs `stage-c-gcad0-realtime.md` §1 | D-004 指定唯一结论报告 |
| R4 | 共享资源冲突：`build/p1-hil`、端口 39000、真机 | 两流都在用 | 已按 `README.md` §4 分配 3100–3199 / 39000–39099 |
| R5 | workbuddy 429 后单点串行（13:21 恢复 1 个 QA teammate，部分缓解） | `stage-c-gcad0-realtime.md` :5；13:21:57 日志 | 并行只读验证转 trae；qa-delta 优先做证伪，不再派开发 |
| R6 | 证据体积 39.7MB（占仓库 92.7%） | 实测 | git 化时决定是否忽略重复 BMP |
| R7 | 计划环境表过时，范围可能被乐观扩张 | §0.3 vs 实测 | D-005 由用户签字 |
| R8 | **契约假关闭**：F-5 使「D-6 已修」只对 5 个用例成立，910p 档一进用例即红 | `black_frame_test.cpp:535` vs `:501-502` 注释 | workbuddy 修 + 补 910p（D-010） |
| R9 | 证据 README 与当前证据矛盾，审阅者会被误导为「锁屏截图」 | `gcad0-local/README.md:8-9` vs `accept.log:1,3,7` | workbuddy 改 README（D-010） |

---

## 6. 待决（详见 `decisions.md`）

- **D-001** 是否 `git init` 并建基线（推荐：是）
- **D-002** P1-4 TLS 选型（推荐：条件接受 Schannel + SRP 走应用层，修订 D8）
- **D-005** 是否把 Flutter/Android 纳入 P1 增量（按 v1.1 应仍为 P2）
- **D-009** 监督节奏
- D-003 写者边界、D-004 唯一结论报告、D-006 报告命名、D-010 缺陷处置 —— lead 已定，等用户否决

---

## 7. 下一检查点

1. **F-5 修复**（workbuddy）：`black_frame_test.cpp:535` 改为可推导地板；`cases[]` 补 910p；修后贴 `ctest -R '^black_frame$'` 原始输出。
2. **F-3 修复**（workbuddy）：`reports/evidence/gcad0-local/README.md` 文件清单与锁屏表述改为 13:09 解锁轮，解释 `pattern_mismatch=236`。
3. `reports/p1-2-*.md` 落盘 → lead 复核三件事：22 条消息 round-trip、Go↔C++ 互操作原始输出、`gen --check` 零漂移。
4. 复跑 `python tools/ci/runall.py && python tools/ci/runall.py --selftest`（E8 口径）。
5. 复核 `stage-c-gcad0-realtime.md` §1 与 `accept.log` 的 `selftest switch` 第 4/5 步 `init=Ok` 但 `fail_stage=DuplicateOutput` 的口径（见 `audit/2026-11-23.md` F-04）。
6. P1-4/P1-5 排期随 D-002 结论重排。
