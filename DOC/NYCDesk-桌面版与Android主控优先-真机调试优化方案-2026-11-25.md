---
status: active-priority-reordered
as_of: 2026-11-25
priority_reorder: 2026-11-25 用户指令——Android 主控界面+功能优先、被控端仅留图标暂不开发；Win 桌面界面优先、先跑起来再优化内容
owner: project-maintainer
head_commit: b04c36f
source:
  - DOC/STATUS.md
  - DOC/spec/w2-platform/spec.md
  - DOC/plan/NYCDesk-三平台互控-实施方案-2026-11-24.md
  - DOC/plan/agent-task-cards.md
  - reports/g4-a-w.md、reports/g4-w-w.md、reports/evidence/w4/20261125/README.md
  - 2026-11-25 现场核验（adb / 工作树 / 打包产物 / 门禁）
supersedes: 无（重排优先级，不废止 G4 互控终局目标；见 D-056）
---

# NYCDesk 桌面版 + Android 主控端优先 —— 真机调试优化方案

> 回答一个问题：**把范围从「三平台 6 方向互控」收窄到「桌面版可用 + Android 主控端可用 + 真机 A→W 调试」后，哪些结论要推翻、按什么顺序做、多久能上真机。**

---

## 0b. 优先级重排（2026-11-25 用户新指令，覆盖第 0/5 节的排期顺序）

用户在本方案归档后下达两条新指令，**改变了执行顺序，但没有改变技术结论**：

1. **Android 端：优先完成应用界面和功能；被控端仅留图标，暂不进行实际开发。**
2. **Win 桌面版：优先完成界面，先让程序跑起来，再进行内容开发和优化。**

由此产生的重排（本轮以本节为准，第 5 节仍保留作为"内容/真机"后续阶段的参考估算）：

| 优先级 | 工作 | 本轮口径 | 相对原方案的变化 |
|---|---|---|---|
| **P0-now** | Win 桌面界面"跑起来" | `flutter build windows --debug` 已实测成功，产物 `build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe`；连接/配对页 + 会话壳 + 模拟预览界面已完整 | 从"先补纹理上屏/常驻会话"改为"先确认可运行 + 界面可用"，内容（A1/A2/A3）后置 |
| **P0-now** | Android **主控端界面 + 功能** | 在 `apps/android` 现有 Kotlin 骨架上补真实 Activity/界面与交互逻辑；复用 `InputMapper.kt` | 从"W4.2 排在轨 B 第 2 位"提升为**最高优先**；不依赖 D-057 的 Flutter 路线决策即可开工 |
| **P1-now** | Android **被控端** | **仅留图标入口**（设置/首页一个置灰图标 + "暂未开发"提示），不写捕获/注入/Surface 代码 | 从 `DEFERRED` 改为"图标占位"，明确本轮零开发 |
| **P2-later** | 真机 A→W e2e、纹理上屏、常驻会话、解码上屏、发布打包 | 保持 DEFERRED/后置，解锁条件不变 | 全部从第 4 节前置工作包移到后续阶段 |

**技术路线的即时调整**：Android 主控界面本轮先用**纯 Kotlin + Android View**（`apps/android` 骨架已能 `assembleDebug` 产出 APK，见 `packaging/android/build-apk.ps1`），**不走 Flutter Android 壳**——因为 D-057 尚未批准、`flutter create --platforms=android` 会改动桌面端的 `pubspec.yaml`/目录结构并与 Win 轨产生写冲突，而用户要的是"先把界面跑起来"。Flutter 壳复用 Dart 生成物仍作为后续可选演进保留。

**验收口径**（本轮）：能被 `flutter build windows` 启动的桌面界面 + 能 `assembleDebug` 安装并在 Redmi K40 上显示界面、可点击的主控 APK；真机五段 e2e 与真实画面/输入闭环仍按第 4 节 G4A-C 执行，本轮不记绿。

---

## 0. 一页结论

1. **范围应收窄为一个端到端竖切**：Windows 桌面版（控制端 UI + 被控端能力）与 Android 主控端，先打通 `A→W`（Android 主控 → Windows 被控）一条方向并在真机上调试。Linux 平台线与 Android 被控端（`W→A`）本轮**显式 DEFERRED**（不是取消）。这需要一条新决策 D-056 记录，避免与 D-047「Android 被控纳入 G4」冲突。
2. **两条旧结论必须推翻**：
   - `DOC/STATUS.md` §1、`reports/g4-a-w.md` 写「`adb devices` 无设备 / 真机 DEFERRED」——**现场核验为假**。Redmi K40（M2012K10C，Android 13 / SDK 33）在线于 `192.168.110.7:5555`，主机 LAN IP `192.168.110.228`。真机调试**没有硬件阻塞**。
   - `reports/evidence/w4/20261125/README.md` 把 W4.3 的阻塞原因写成「D-052 注入方式决策缺失」并外推到 Android 线——**概念混淆**。D-052 的实际语义是「未验证项口径」，`coord/decisions.md` 中**根本不存在 Android 注入方式决策**；但注入只发生在**被控端**。Android **主控端**只做解码/渲染/输入采集，不需要注入路径决策，因此 **W4.2 现在就能开工**。
3. **Windows 被控端已经就绪**：`W↔W` 五段 e2e PASS（画面 10/10、输入 16/16、重连 1 次）。`A→W` 缺的只有 Android 主控端这一半，不是两端都缺。
4. **桌面版还差三件具体的事**：Flutter 纹理真正上屏（`TextureRegistrar` + `OpenSharedResource1`）、常驻会话（现有 `connect_ex` 跑完一轮即结束）、发布包含 `nycdesk_ffi.dll`（当前 portable/MSIX 包内没有 DLL）。这三项都有明确的落点和解锁步骤。
5. **时间估算**：两条轨并行，桌面版 **4–6 个工作日**、Android 主控端 **8–12 个工作日**、真机 e2e 与取证 **3–5 个工作日**；关键路径约 **15–23 个工作日（3–4.5 周）**，叠加评审与人工确认门禁的现实窗口 **4–6 周**。比原 G4 全矩阵（7–10 周）短，但不是「几天就能上真机」。

---

## 1. 复核发现（相对现状文档的新增/推翻结论）

分级：**P0** 会改变排期与开工条件；**P1** 影响交付定义；**P2** 记账。

### 1.1 P0 —— 推翻两条旧结论

| # | 旧结论 | 现场证据 | 修订 |
|---|---|---|---|
| N-01 | 「无 adb 设备，真机 HIL `DEFERRED`」（`DOC/STATUS.md` §1/§2、`reports/g4-a-w.md` §2/§4、`reports/evidence/w4/20261125/README.md` §4） | 单次 adb 会话内 `adb connect 192.168.110.7:5555` → `devices` 显示 `device`；`getprop` 返回 `M2012K10C` / `release=13` / `sdk=33`。历史证据 `reports/evidence/p1-hil/android-apk-install.txt` 已记录该机 TLS 1.3 连信令成功 | 真机**在线**。注意 adb daemon 不跨 Bash 调用存活（项目已知约束，`tools/hil/android_wifi_control_test.sh` 头部已注明）：**每次调用必须在同一条命令内先 connect 再用** |
| N-02 | 「W4.3 被 D-052 注入方式决策阻塞」被泛化为 Android 线整体阻塞（W4 证据 README §4） | `coord/decisions.md` D-052 实为《未验证项口径（W1 期间）》；注入方式三选一决策（AccessibilityService / Shizuku / root）从未登记。`apps/android/README.md:10` 仍写 v1 口径「Android 仅主控」 | 注入只在**被控端**（`MediaProjection` + 把收到的 Input 注入 Android）需要。Android **主控端**只采集本地输入、解码渲染远端画面，**不注入本机**，故不受该决策影响。W4.2 可开工；仅 W4.3 继续 `BLOCKED-DECISION` |

### 1.2 P1 —— 交付定义缺口

| # | 缺口 | 证据 | 影响 |
|---|---|---|---|
| N-03 | 桌面纹理上屏 `PARTIAL` | `docs/desktop-ffi-v1.md` §8：`TextureRegistrar` 注册 `DEFERRED`；`apps/desktop_ui/windows/runner/flutter_window.cpp` 无纹理注册代码；`nycdesk_ffi.h` 已预留 `nycdesk_texture_set_engine_id` | 桌面 UI 有壳、有 token，但屏幕不会出现远端画面 → 不算「完成桌面版」 |
| N-04 | 常驻会话 `DEFERRED` | `docs/desktop-ffi-v1.md` §8：`connect_ex` 只跑一轮，runner 结束即 `DISCONNECTED`；无 cancel 令牌 | 桌面控制端不能持续使用 → 不算「完成桌面版」 |
| N-05 | 发布包缺 DLL | `packaging/dist/nycdesk-0.1.1-w5-win-x64-portable/MANIFEST.txt` 只有 3 个 exe + 文档；`find packaging/dist -name '*.dll'` 为空；`build/win_media/nycdesk_ffi.dll` 存在但未打包 | 装有 UI 也加载不到 FFI → 发布可用性缺口 |
| N-06 | Android 主控端只有输入映射 | `apps/android/` 只有 `InputMapper.kt` + 单测；无 `SurfaceView`/MediaCodec、无会话、无用生成物的信令客户端；`apps/desktop_ui/android/` 不存在 | `A→W` 的 Android 半边完全缺失，方向与 `W↔W` 不对称 |
| N-07 | 真机可信链路已有原型但未产品化 | `tools/hil/android_input_probe.ps1`（明文 TCP → host `--echo-input`，真实注入需 `-Inject -InjectHumanConfirmed` 双确认）；`reports/evidence/p1-hil/android-wifi-tls.txt`（同机 TLS 1.3 连信令 OK，pin `ef6e32d4…`） | 传输与 pin 路径在真机上**已证**，可复用，不必先解决密码学问题 |

### 1.3 P2 —— 记账项（不阻塞本轮）

- `W↔W` 30 分钟长稳仍判 `FAIL`（`host_rss_drift` 5.64%）；根因已证为工作集裁剪、私有字节平坦（`reports/g4-longrun-rss-rootcause.md`）。判据口径变更需 lead/评审裁定，本方案**不动阈值**，也不把长稳放到 `A→W` 关键路径。
- R-10（`pin_store`/TOFU 生产接线）仍缺卡；本轮真机调试用开发证书 + 显式 pin，不冒充生产安全闭环。
- W5 批次（脚本/报告/证据/打包 + 本轮同步文档）仍未提交；是否先提交建立干净基线，见 D-059。
- `boundary_check` 的 Android platform key 为 `apps/android/android`，源码在 `app/` → 该键 0 行、新 Kotlin 未受平台规则覆盖（W4 证据 README §4 已如实记录）。架构选型时一并解决。

---

## 2. 目标与验收

### 2.1 本轮目标（G4-A 竖切）

**一个真机可演示的 `A→W` 闭环 + 一个可用的 Windows 桌面版。**

| 交付 | 定义（做到什么才算完成） |
|---|---|
| 桌面版 | ① Flutter 窗口内显示远端画面（`TextureRegistrar` 注册成功，不再是 PARTIAL）；② 会话常驻，可连续操作直到主动断开；③ `flutter build windows` 产物 + `nycdesk_ffi.dll` + 3 个 peer exe 进入 portable/MSIX 包，安装后可启动；④ 至少一轮人工交互式桌面 Raw Input 验证（本会话 `SendInput` 不被系统 raw input 投递，见 N-06 相邻约束） |
| Android 主控端 | ① Kotlin/Flutter 插件实现 `MediaCodec` 解码 → `SurfaceView`/`TextureView` 上屏；② `MotionEvent`/`KeyEvent` → Input 消息（复用 `InputMapper.kt`，0..10000 归一化）；③ 信令客户端使用**生成物**（Go/Dart 同源），不手写协议 JSON；④ debug APK 可安装到 Redmi K40，连 Windows 被控端 |
| 真机调试 | `A→W` 五段（连接 → 画面 → 输入 → 断线重连 → 正常结束）在真机上跑通，结果写入 `reports/g4-a-w.md`（从 `DEFERRED` 改为实测结论），留 APK hash、设备信息、日志、截图/录屏；输入真实注入继续走人工双确认门禁 |

### 2.2 明确不做（本轮）

- 不做 Android 被控端（`W→A`）、Linux 端到端、其余 4 条跨平台方向 —— 全部显式 `DEFERRED` + 解锁条件，不记绿。
- 不改任何判据阈值（`tools/ci/rules.toml` 的 dup/metrics 不动）；不把 5 分钟长稳写成 30 分钟；不用 loopback 冒充真机。
- 不做生产签名 APK、不上架；不做 TOFU 生产接线；不做 TURN/UDP/音频/剪贴板。
- 不执行 `git commit/push`（D-059 批准前）。

---

## 3. 架构与关键路径

### 3.1 复用优先的选型（核心优化）

现有资产已经把「协议 + 会话 + Windows 被控端 + 真机传输」打通，本轮只补两块拼图：

```text
已就绪（不重做）
  protocol schema v3 / 23 消息 / 17 错误码 / contract 28 项
  会话双向化 PeerSession + InputGrant（W1.3）
  Windows 被控端：capture + encode + inject + tls_schannel（W↔W e2e PASS）
  nycdesk_peer / nycdesk_host / nycdesk_client + FFI 27 导出
  Dart 配对状态机 + 生成物 messages_gen.dart（flutter test 13/13）
  真机 TLS 1.3 + SPKI pin 路径（HIL probe 已证）
  InputMapper.kt（25 条断言）
        │
        ├── 补「桌面版三件事」：纹理注册 / 常驻会话 / 打包 DLL
        │
        └── 补「Android 主控半边」：解码上屏 / 输入采集接线 / 会话客户端 / APK
```

**Android 主控端架构推荐（待 D-057 批准）**：`Flutter Android 壳 + Kotlin platform 插件`。

- 理由：Dart 侧已有完整配对/会话/生成协议代码（`apps/desktop_ui/lib/`，13/13 测试），与桌面端同源；不需要给 codegen 增加第 4 种语言（D-054 只允许改 `[contract]` 与 `schema_rev_max`，新增 Kotlin 语言属门禁扩容，需另立决策 + 反证夹具）；Kotlin 插件只实现 platform 层（`MediaCodec`/`SurfaceView`/输入采集），边界干净，也顺带解决 `boundary_check` 的 `apps/android/android` 路径键问题。
- 备选项 A：纯 Kotlin + 新增 `emit_kotlin.py` —— 长期更干净，但本轮要多做 codegen + 契约门禁 + 夹具 + selftest，且双 UI 栈重复。
- 备选项 B：gomobile AAR 复用 Go 核心 —— `gomobile` 未安装（`$(go env GOPATH)/bin` 无二进制），依赖网络，风险高。
- 关键风险：`flutter doctor` 的 Windows 检查因 `reg.exe` 被安全策略拦截而崩溃；`flutter analyze/test` 正常。需在 Day-0 单独试 `flutter create --platforms=android` / `flutter build apk`，失败则回落备选项 A 并把该卡标 `BLOCKED-EXTERNAL`。

### 3.2 关键路径（依赖图）

```text
Day 0  决策 D-056~D-059 + 真机复核 + Flutter Android 构建可行性
          │
   ┌──────┴──────────────────────────────┐
   │ 轨 A：桌面版（4–6 d）               │ 轨 B：Android 主控（8–12 d）
   │ A1 纹理上屏 (1.5–2 d)               │ B1 Flutter Android 壳 + 插件骨架 (2 d)
   │ A2 常驻会话 + cancel (2 d)          │ B2 MediaCodec→SurfaceView (3 d)
   │ A3 打包 DLL + 生命周期 (1 d)        │ B3 MotionEvent/Key→Input 接线 (2 d)
   │ A4 人工交互 Raw Input (0.5–1 d)     │ B4 会话/信令/生成物 + APK (2–3 d)
   │                                     │ B5 真机安装 + 连通调试 (2 d)
   └──────┬──────────────────────────────┘
          ▼
   轨 C：真机 A→W e2e 与取证（3–5 d，单线程）
   C1 echo-only 验证链路 → C2 五段 e2e → C3 报告/证据/状态同步
```

**为什么这样排**：轨 A 与轨 B 写文件不重叠（A 在 `apps/desktop_ui/windows/runner`、`native/ffi`、`packaging/windows`；B 在 `apps/android/**`、`apps/desktop_ui/android`），可并行；轨 C 必须单线程，因为要独占真机、端口和人工注入确认。

---

## 4. 工作包分解

> 编号 `G4A-x`；每包写明允许写的路径、依赖、出口、证据。沿用五段式证据与「不 commit」纪律。
> 端口沿用既有约定：HIL probe 用 `47777`（防火墙已放行 `NYCDESKHost47777`）；信令联调用 `39000`。

### 轨 A：桌面版

| 包 | 名称 | 允许写 | 依赖 | 出口 | 预估 |
|---|---|---|---|---|---|
| G4A-A1 | 纹理真正上屏 | `apps/desktop_ui/windows/runner/flutter_window.{h,cpp}`、`apps/desktop_ui/windows/runner/CMakeLists.txt`（如需）、`docs/desktop-ffi-v1.md` | — | `FlutterDesktopTextureRegistrarRegisterExternalTexture` 注册外部纹理；`OpenSharedResource1` 打开 NT 共享句柄；引擎 id 经 `nycdesk_texture_set_engine_id` 回填；窗口内可见测试图案；`flutter analyze` 0 问题 | 1.5–2 d |
| G4A-A2 | 常驻会话 + 取消 | `native/ffi/nycdesk_ffi.{h,cpp}`、`native/common/src/session/*runner.cpp`（如需 cancel 令牌） | G4A-A1（避免同时改 FFI） | `connect_ex` 增加常驻模式与显式 stop/cancel；`nycdesk_disconnect` 能在下一个超时窗口内收敛；既有 28 项 ctest 与 `W↔W` 五段不回归 | 2 d |
| G4A-A3 | 发布包含 FFI DLL | `packaging/windows/build-portable.ps1`、`build-msix.ps1`、`docs/release.md` | G4A-A1/A2 | `MANIFEST.txt` 含 `nycdesk_ffi.dll` 及 SHA-256；portable 解压启动可加载 DLL；`verify-portable-lifecycle.ps1` 通过 | 1 d |
| G4A-A4 | 人工交互 Raw Input | 仅证据脚本（不改产品代码） | G4A-A1/A3 + 人在场 | 交互式桌面启动桌面版，实际键鼠产生 Input 并被被控端应用；`REAL_RAW_INPUT` 从 SKIPPED 改为 PASS 或如实记录失败原因 | 0.5–1 d |

### 轨 B：Android 主控端

| 包 | 名称 | 允许写 | 依赖 | 出口 | 预估 |
|---|---|---|---|---|---|
| G4A-B1 | Flutter Android 壳 + Kotlin 插件骨架 | `apps/desktop_ui/android/**`（由 `flutter create --platforms=android` 生成）、`apps/android/app/src/main/kotlin/com/nycdesk/app/**`、`pubspec.yaml` | D-057 + Day-0 构建可行性 | `flutter build apk` 成功；`apps/android/android` 路径键被 `boundary_check` 覆盖；生成物 Dart 被真实引用 | 2 d |
| G4A-B2 | 解码 + 上屏 | Kotlin 插件 `com.nycdesk.app.view/**` | B1 | `MediaCodec` 硬解 H.264 Annex-B → `SurfaceView`/`TextureView`；20 B 媒体头分流按生成物；JVM 单测 ≥ 原 8 用例不回归 | 3 d |
| G4A-B3 | 输入采集接线 | `InputMapper.kt`、Kotlin 插件输入桥 | B1、B2 | `MotionEvent`/`KeyEvent` → 归一化 Input（0..10000）；键位映射单测；`ReleaseAll` 语义（失焦/断线抬起） | 2 d |
| G4A-B4 | 会话/信令/APK | Dart 侧复用 `lib/src/pairing`、`lib/native/ffi.dart` 的替代实现（Android 插件通道）、`packaging/android/build-apk.ps1` | B2、B3 | 用生成物完成 register/lookup/connect；开发证书 + 显式 SPKI pin（复用 HIL pin 流程）；debug APK hash 归档 | 2–3 d |
| G4A-B5 | 真机安装 + 连通调试 | 仅证据脚本与日志（不改产品代码） | B4 + 真机在线 | APK 安装到 `192.168.110.7`；启动后连 `192.168.110.228:47777` 被控端；画面可见、输入 echo 验证 | 2 d |

### 轨 C：真机 A→W 验收

| 包 | 名称 | 依赖 | 出口 | 预估 |
|---|---|---|---|---|
| G4A-C1 | echo-only 链路验证 | B5 | `tools/hil/android_input_probe.ps1` 默认 echo-only 跑通，真机输入到达 host；**不注入** | 0.5 d |
| G4A-C2 | 五段 e2e | C1 + 双确认 | 连接 → 画面 → 输入（人工 `-Inject -InjectHumanConfirmed`）→ 断线重连 → 正常结束，逐段原始输出 | 2 d |
| G4A-C3 | 报告与状态同步 | C2 | `reports/g4-a-w.md` 从 DEFERRED 改为实测结论；`DOC/STATUS.md`/`coord/status.md` 同步；真机证据目录（APK hash/设备/日志/录屏） | 0.5–1 d |

---

## 5. 排期与时间估算

| 阶段 | 工作日 | 并行 | 说明 |
|---|---|---|---|
| Day 0 决策与探测 | 0.5–1 | 串行 | D-056~D-059 签字；真机 connect + 构建 APK 可行性；是否提交 W5 基线 |
| 轨 A 桌面版 | 4–6 | 与轨 B 并行 | 人工交互项需要人在场，不可由 agent 自证 |
| 轨 B Android 主控 | 8–12 | 与轨 A 并行 | 关键路径；Flutter Android 构建是最大不确定点 |
| 轨 C 真机 e2e | 3–5 | 单线程 | 独占真机/端口；注入必须人工双确认 |
| **合计（关键路径）** | **15–23 d（3–4.5 周）** | 两轨并行 | 不含评审与人工窗口 |
| 现实窗口 | **4–6 周** | — | 含决策等待、`flutter build apk` 回落、真机掉线重连、门禁复跑 |

**与旧计划对比**：原 G4 全矩阵 27 包、7–10 周；本轮 12 包、只打通 `A→W` 一条方向，省去 Linux 全部与其余 4 方向，但保留桌面版可用性 —— 是「先交付一个能演示的真机竖切」，不是并行铺开。

---

## 6. 需批准的决策（D-056 ~ D-059）

> 按 `coord/decisions.md` 惯例逐条记录；未批准前本方案不改变任何既有范围。

| 编号 | 待批事项 | 建议结论 | 影响 |
|---|---|---|---|
| D-056 | 本轮范围重排 | 批准「桌面版 + Android 主控端 + 真机 A→W」竖切优先；W4.3 被控端、Linux 平台线、其余 4 方向显式 `DEFERRED`（保留 D-047 的 G4 终局目标，仅本轮不排产） | 决定轨 B/C 是否开工；避免与 D-047 的「Android 被控纳入 G4」冲突 |
| D-057 | Android 主控端架构 | Flutter Android 壳 + Kotlin platform 插件（复用 Dart 生成物与配对代码）；若 Day-0 `flutter build apk` 不可行，回落「纯 Kotlin + emit_kotlin.py」并同步扩容契约门禁 | 决定 B1–B4 的文件边界与是否需要新增第 4 语言生成器 |
| D-058 | 真机输入注入门禁 | 保持 HIL probe 既有纪律：默认 `--echo-only`；真实注入必须显式 `-Inject -InjectHumanConfirmed`，人在场 | 真机 e2e 的输入段不能由 agent 自动完成 |
| D-059 | W5 基线提交 | 建议先本地提交 W5 批次（不含 `.workbuddy/`），再开新工作包；是否 push 另行批准 | 决定新证据记录哪个 HEAD；不提交则所有证据继续写「基于未提交工作区」 |

---

## 7. 风险与回退

| 风险 | 概率 | 影响 | 缓解 |
|---|---|---|---|
| `flutter build apk` 在本机不可用（doctor Windows 检查崩溃、Android 平台文件缺失） | 中 | 轨 B 整体卡住 | Day-0 先探测；失败即按 D-057 回落纯 Kotlin + codegen 扩容，或标 `BLOCKED-EXTERNAL` 并写解锁条件 |
| WiFi ADB 掉线（息屏/空闲） | 高 | 真机调试中断 | 每次调用同一命令内先 `adb connect`；脚本内 `ensure()`；保持 `svc power stayon true` |
| 主机 IP 变化（当前 `192.168.110.228`） | 中 | probe 连不上 | 脚本自动探测 LAN IP；证书 SAN 需含当前 LAN IP，变化则重生成 devcert 并更新 pin |
| 桌面纹理 NT 句柄与 Flutter 引擎不兼容 | 中 | A1 返工 | `docs/desktop-ffi-v1.md` §2 风险已预留切换点：改 `D3D11_RESOURCE_MISC_SHARED` + legacy `GetSharedHandle`，仅 render_win.cpp 一处 |
| 人工 Raw Input 在本会话无法自证 | 高 | A4 只能记 constrained | 不伪造：记 `SKIPPED` + 交互式桌面复现步骤，等人在场执行 |
| 范围收窄被误读为取消 G4 | 中 | 互控终局目标丢失 | D-056 明确「本轮 DEFERRED，非取消」；`DOC/STATUS.md` 支持矩阵保留 5 方向缺口说明 |
| W5 批次未提交导致证据 HEAD 混乱 | 中 | 追溯困难 | D-059 决定基线；所有证据 README 写明 HEAD 与 `git status` 摘要 |

---

## 8. Day-0 立即执行清单（批准后）

1. 记录 D-056 ~ D-059 到 `coord/decisions.md`（ReadOnly 先解锁、写完恢复）。
2. 真机复核（单条命令内完成 connect + 查询）：
   `adb connect 192.168.110.7:5555 && adb -s 192.168.110.7:5555 shell getprop ro.product.model && adb devices`
3. 构建可行性：`cd apps/desktop_ui && flutter create --platforms=android .`（或 `--org=com.nycdesk`），随后 `flutter build apk --debug`。
4. 若 D-059 批准：提交 W5 批次（不含 `.workbuddy/`），记录新 HEAD。
5. 建立 `reports/evidence/g4a/20261125/` 目录，写入首份 README 五段（Day-0 探测结论 + 决策状态 + 原始输出 + 阻塞 + 复现命令）。
6. 轨 A、轨 B 按第 4 节分派；每个 agent 只拿一张卡，完成四件套（代码 + 测试 + 证据 + 五段报告）。

---

## 9. 证据索引

| 结论 | 证据 |
|---|---|
| 协议/门禁基线 | `DOC/STATUS.md` §1/§2；`reports/stage-b-metrics.md` |
| Windows 被控端就绪 | `reports/g4-w-w.md`（W↔W e2e PASS） |
| 真机在线 | 本次 adb 现场输出（Day-0 归档到 `reports/evidence/g4a/20261125/`）；`reports/evidence/p1-hil/android-apk-install.txt` |
| 真机 TLS 路径 | `reports/evidence/p1-hil/android-wifi-tls.txt` |
| 桌面三缺口 | `docs/desktop-ffi-v1.md` §8；`packaging/dist/nycdesk-0.1.1-w5-win-x64-portable/MANIFEST.txt` |
| Android 缺口与 D-052 混淆 | `reports/evidence/w4/20261125/README.md` §4；`coord/decisions.md` D-052 |
| 长稳根因（非本轮阻塞） | `reports/g4-longrun-rss-rootcause.md` |
