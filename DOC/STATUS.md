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
| Windows 原生 `native/common` + `win_media` | 🟡 可用（有已知缺口） | [ctest 证据](../reports/evidence/w1-3-session/20261124/)、[W1.4](../reports/evidence/w1-4-transport/20261124/README.md)、[W1.5](../reports/evidence/w1-5/20261124/README.md)、[W1.6b](../reports/evidence/w1-6b/20261124/README.md)、[W2.1](../reports/evidence/w2-1/20261125/README.md)、[W2.2](../reports/evidence/w2-2/20261125/README.md)、[W2.3](../reports/evidence/w2-3/20261125/README.md)、[W2.4](../reports/evidence/w2-4/20261125/README.md) | 工作区（P2-B，待提交） | `win_media` 侧 ctest **4 项**（`tls_loopback`/`render_win`/`local_input`/`peer_args`；W2.1/W2.2/W2.3 新增后三者）、MSVC `/W4 /WX` 零告警、MinGW `-Werror` 零告警；TLS 1.3 优先 + 1809 回退 1.2；**R-11 已在 W1.6b 闭环**（`tls_loopback` 11/11，真实 Schannel 记录层）；**本会话 `tls_loopback` 受主机策略限制**（工作区路径下无法建 CNG 密钥容器 `0x80090010`，需按 W1.6b §4 从 `%TEMP%` 构建运行）；R-10 的「握手内 pin 比对」已有独立断言，`pin_store`/TOFU 生产接线仍缺（W1.6b 允许写面不含会话层，待另立卡） |、MSVC `/W4 /WX` 零告警、MinGW `-Werror` 零告警；TLS 1.3 优先 + 1809 回退 1.2；**R-11 已在 W1.6b 闭环**（`tls_loopback` 11/11，真实 Schannel 记录层）；R-10 的「握手内 pin 比对/pin 不符即失败」已有独立断言，但 `pin_store`/TOFU 生产接线仍缺（W1.6b 允许写面不含会话层，待另立卡） |
| TLS 总 deadline 与诊断 | ✅ 已落 | [p2-tls-fragmentation](../reports/evidence/p2-tls-fragmentation/20261124-112000/)、[W1.6b](../reports/evidence/w1-6b/20261124/README.md) | `28692f7` | Timeout/Eof/IoError 可区分；多 record/extra 明文/逐字节头等记录层用例已由 W1.6b `tls_loopback` 覆盖（1.2-legacy 已在 1809 实机 `.91` 通过） |
| 信令服务器 `server/signaling` | 🟡 可用（单实例，信令补齐已落） | [W1.6 证据](../reports/evidence/w1-6/20261124/README.md)、[p1-1-tls.md](../reports/p1-1-tls.md) | 工作区（P2-B，待提交） | register/lookup/connect/candidate/ping + 5 条 reply；**W1.6**：候选(104)转推到同 session 对端、relay(105) 分支可达、connect 请求方 `pub_key` TOFU（不符即 `AUTH_FAILED`）、`--log-level` 真实过滤、`--hook-addr` 真监听 `/healthz`、`Run` 关闭等待在飞连接；`go test ./... -race` 两遍全绿 + 明文冒烟 PASS。**遗留**：`pub_key` 与 relay 方向尚未进 schema（`BLOCKED-SCHEMA`，见 [w1-6-request.md](../reports/w1-6-request.md)）；客户端未携带 `pub_key` 前 F-04 只部分闭环 |
| 会话层双向化 | ✅ 已落（W1.3） | [证据](../reports/evidence/w1-3-session/20261124/README.md)、[spec](specs/w1-3-session/spec.md) | 工作区（P2-B，待提交） | `InputGrant` 租约 + `PeerSession` 双向 pump/媒体按 `stream_id` 分流/每方向释放/版本校验（修 F-05）；runner 暂 `grant_required=false`，三端升级后翻 true |
| viewer / 本地输入（渲染与采集） | 🟡 Windows 渲染器 + 输入采集 + FFI 已落（W2.1/W2.2/W2.4），纹理上屏 PARTIAL | [W1.5 契约](../reports/evidence/w1-5/20261124/README.md)、[W2.1 证据](../reports/evidence/w2-1/20261125/README.md)、[W2.2 证据](../reports/evidence/w2-2/20261125/README.md)、[W2.4 证据](../reports/evidence/w2-4/20261125/README.md)、[FFI v1 契约](../docs/desktop-ffi-v1.md) | 工作区（P2-B，待提交） | `media/viewer.hpp`（`VideoRenderer`/`RenderTarget`）+ `input/local_input.hpp` 冻结；**W2.1**：`CreateVideoRenderer` 落地（D3D11 + NT 共享纹理 + keyed mutex，NV12→BGRA GPU 着色器），`render_win` 通过（句柄非 0 / BGRA 往返逐字节 / NV12 60 帧 SSIM=1.000000 / Resize / 坏帧拒绝）；**W2.2**：`CreateLocalInputSource` 落地（Raw Input `RIDEV_INPUTSINK` + 顶层隐藏窗口，绝对/相对鼠标、五键、滚轮 120、set-1 扫描码 + E0 折叠、`ReleaseAll`），`local_input` 通过（12 条事件录制→回放逐条一致）；**W2.4**：`native/ffi/nycdesk_ffi.{h,cpp}` 导出 27 个 C ABI 函数（`nycdesk_ffi.dll`），Dart 侧 `lib/native/ffi.dart` 可注入绑定 + 配对状态机 + `Texture(textureId:)` 外壳，`flutter test` 13/13。**遗留**：纹理真正上屏 `PARTIAL`（缺 runner 侧 `TextureRegistrar` + `OpenSharedResource1`）；本会话系统 Raw Input 不投递 `SendInput` 注入事件（`REAL_RAW_INPUT=SKIPPED`，交互式桌面可自动执行）；长驻会话/视频流 `DEFERRED`（F-09/F-10 部分闭环） |
| Flutter 桌面 `apps/desktop_ui` | 🟡 P2-B FFI 已接线（纹理上屏 PARTIAL） | [p2-a-ui 证据](../reports/evidence/p2-a-ui/20261124/README.md)、[W2.4 证据](../reports/evidence/w2-4/20261125/README.md) | 工作区（P2-B，待提交） | `dart:ffi` 薄绑定（`lib/native/ffi.dart`，构造可注入、widget 测试不加载 DLL）+ `FfiPairingGateway` + 配对状态机（idle→connecting→connected/failed；超时/取消/迟到成功不跳页）+ 会话页 `Texture(textureId:)` 外壳；`flutter analyze` **No issues**、`flutter test` **13/13**；`nycdesk_ffi.dll` 27 个导出、外部加载冒烟通过（abi=0x00010000）。**纹理真正上屏 PARTIAL**（缺 runner 侧 `TextureRegistrar` + `OpenSharedResource1` 注册）；长驻会话/视频流 DEFERRED（既有 runner 无 cancel） |
| Android | 🟡 骨架 + 输入映射单测（W4） | [W4 证据](../reports/evidence/w4/20261125/README.md)、[apps/android/README.md](../apps/android/README.md) | 工作区（P2-B，待提交） | Gradle 8.10.2 + JDK 21：`./gradlew test` **BUILD SUCCESSFUL**（8 用例 / 25 条断言）；包名 `com.nycdesk.app`，`InputMapper`（0..1→0..10000）纯 Kotlin 可 JVM 单测；`maven.google.com` 不可达，已前置阿里云镜像。**W4.3 `BLOCKED-EXTERNAL`**（缺 D-052 注入方式决策）；**W4.4 真机 HIL `DEFERRED`**（`adb devices` 无设备）；boundary 门禁路径 key 为 `apps/android/android`，当前源码在 `app/` → **未覆盖**（如实记录） |
| Linux `native/linux_media` | 🟡 基础层可编译可单测（W3） | [W3 证据](../reports/evidence/w3/20261125/README.md)、[README](../native/linux_media/README.md) | 工作区（P2-B，待提交） | WSL Ubuntu-22.04（g++ 11.4）ctest **4/4**：`socket_linux`（POSIX 非阻塞 + poll）、`keymap_evdev`（set-1→evdev，63 条键位断言）、`platform_caps`；675 LOC、boundary PASS。**真实 X11 捕获 / VA-API / XTest 注入 `DEFERRED`**（无 X server、无 va 头/设备），能力探测接口如实返回 `NotSupported`；桌面端到端 `BLOCKED-EXTERNAL` |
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
| ctest | `win_media` 4 项（`tls_loopback`/`render_win`/`local_input`/`peer_args`）；本会话 `tls_loopback` 环境受限，其余全绿；MinGW 侧见 W1 证据 |
| 门禁 | 5/5；dup 3786/4000（1.51%）；secret 0；metrics 0.8349；selftest 17/17 |

## 3. 下一批（按依赖，不并行抢写）

1. **W1.1 + W1.2 + W1.3**（已提交 `7373cad`/`b00ade4`）：schema v3 + codegen + 契约门禁 28 项 + 会话双向化。
2. **W1.4–W1.6**：transport 抽象（W1.4 完成）、viewer 契约 + offscreen 参考实现（W1.5 完成，真实平台实现待 W2/W3）、信令补齐（W1.6 完成，`BLOCKED-SCHEMA` 部分见请求文件）；安全闭包 W1.6b 完成（R-10/R-11 闭环）。
3. **P2-A 静态页已落**（连接/配对 + 会话壳，`b4078bd`）；完整业务 UI 待 W1.5 + W2.1/W2.2。
4. **P2-B**：B1 CI/Presets、B2 结构化日志、B3 指标事件化已完成；B4 按「不另建测试二进制」收口（4 已覆盖/1 自动可测/2 部分/3 `DEFERRED`）；**B5 30 分钟门 PASS（6/6），8 小时门 `DEFERRED`**；四项证据 README 就位，提交见 [v2 执行方案](../DOC/NYCDesk-状态漂移清单与W1并行排期-2026-11-24.md) P0.7（待批准）。
5. 之后才并行 Windows / Linux / Android 三条平台线（W2/W3/W4）。
