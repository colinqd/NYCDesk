# NYCDesk

远程桌面产品 NYCDesk（信令服务 NYCDesk Signaling）。本仓库当前处于 **P1 收口（G1 待外部评审签字）** 阶段。当前口径以
`DOC/NYCDesk-全面复核与优化方案-2026-11-24.md` 为准，P2 任务见 `DOC/plan/P2-implementation-tasks.md`；
`DOC/NYCDesk-评审结论与最终方案-v1.1.md` 与 `DOC/NYCDesk-进度复核与计划修订-2026-11-23.md` 为历史基线。

## 不可协商的四条工程纪律

> **一条主链路、一份协议、一个媒体核心、一个信令核心。写第三遍之前，先问 common 能不能放。**

1. **一条主链路**：直连与信令是同一 `Transport` 接口的两种「发现方式」，媒体/认证/输入消息完全一致，不为直连另写一套。
2. **一份协议**：会话消息、信令消息、媒体包头、错误码、profile 参数表只有一个可机读定义（`protocol/schema/*.toml`、`protocol/profiles.toml`），
   Go / C++ / Dart 三语言代码**全部由 `protocol/codegen` 生成**。任何手写消息结构体或错误码常量都算违规（`tools/ci/contract_check.py` 拦截）。
3. **一个媒体核心**：捕获/编码/解码/注入之外的逻辑（协议、加解密、传输、抖动缓冲、帧组装、码控、黑帧判定、坐标映射、会话状态机）
   全部落在 `native/common`（C++17，平台无关）或 Dart 共享层，禁止在平台目录复制第二份。
4. **一个信令核心**：Linux/Windows 二进制与 Android gomobile 共用 `server/signaling/internal/*` 同一份 Go 包，薄壳 `main` 只做 flag 解析与 `app.Run`。

## 四层归属表（新增代码前必须先定位到这里）

| 层 | 目录 | 允许放什么 | 禁止放什么 | 一条判据 |
|---|---|---|---|---|
| **platform** | `native/win_media/`、`native/linux_media/`、`apps/android/android/` | **只允许 OS API 调用**（WGC/DXGI/NVENC/SendInput；X11/VAAPI/XTest；MediaCodec/SurfaceView）与 `MediaEngine`/`CaptureBackend`/`InputBackend` 的唯一实现 | 业务逻辑、协议结构体、坐标数学、黑帧判决、`if (cad)` 分支、JSON 编解码、引用其它平台目录 | 出现第二行业务逻辑即违规 |
| **common** | `native/common/`（C++17 静态库 `nycdesk_common`） | 协议常量使用、帧组装/FEC/NACK/抖动缓冲、码控、黑帧检测与回退决策、多屏/DPI 坐标映射、会话状态机、加解密原语 | 任何 `Windows.h`/`X11`/`d3d11`/`objc` 等平台头；网络 I/O；UI | `grep -r "Windows.h\|X11\|d3d11" native/common` 必须为空 |
| **Dart-shared** | `apps/desktop_ui/lib/` | Flutter UI、`Session` 状态机（UI 侧）、协议绑定使用、托盘/权限等少量 `Platform.isXxx` | 帧处理（任何帧不得经过 Flutter 图像管线）、手写协议结构体、平台媒体实现 | 条件编译超过 ~10 处必须评审是否下沉 |
| **Go-core** | `server/signaling/internal/` | 注册表、配对码、心跳清理、限流、候选交换、`wire`（NDJSON/WebSocket）、`app.Run` 编排 | 平台特有 API、媒体帧处理、UI 文案拼接 | 薄壳 `cmd/*/main.go` ≤40 行且无业务判断 |

补充规则：

- **平台目录之间禁止互相引用**，只能引用 `native/common`（`tools/ci/boundary_check.py` 规则 ①）。
- **profile 差异是配置数据**，不是代码分支：CAD/Office 只在 Session 启动时读一次参数表注入 `MediaConfig`，禁止 `if (cadMode)` 散落。
- **生成物不得手改**：`server/signaling/internal/protocol/*_gen.go`、`native/common/include/nycdesk/*_gen.hpp`、
  `apps/desktop_ui/lib/protocol/gen/*_gen.dart`、`protocol/gen/manifest.json` 全部由 `python protocol/codegen/gen.py` 产出，
  手改会被 `gen.py --check` 与 `tools/ci/contract_check.py` 判红。

## 目录结构

```
apps/
  desktop_ui/        Flutter 桌面（Win/Linux 主控+被控共用一套 Dart；lib/protocol/gen 为生成物）
  android/           Flutter 主控 + Kotlin 插件（P1 仅基线，产品级 APK 属 P2）
native/
  common/            ★ C++17 平台无关核心（Stage B 起落地）
  win_media/         仅 OS API：WGC/DXGI/NVENC/SendInput（已实现，MSVC + Windows SDK 可用）
  linux_media/       仅 OS API：X11/XShm/XComposite/VAAPI/XTest（socket 级已进 Linux CI；捕获/注入延 P2）
server/
  signaling/         Go 核心包 + 薄壳 main（internal/protocol 为生成物）
protocol/            schema(TOML) + profiles + codegen + gen/manifest.json
tools/               ci 门禁、test 脚本、hil 采集脚本
tests/               fixtures（门禁违规夹具）、native 单测、hil 清单
reports/             阶段门禁与指标报告
docs/                五份接口契约索引（contracts.md）
```

## 快速开始（本机可全离线执行）

```bash
# 1) 生成三语言协议代码 + manifest（幂等，无时间戳）
python protocol/codegen/gen.py

# 2) 校验无漂移（CI 第一道）
python protocol/codegen/gen.py --check

# 3) 九道门禁（复制检测 / 模块边界 / common 同步 / 契约一致 / 扫描码三端一致 / 日志泄漏 /
#    硬编码信任值 / 认证模式 / 规模复用率）
python tools/ci/runall.py

# 4) 门禁自测（EXPECTED_FIXTURES 里的违规夹具必须全部 DETECTED）
python tools/ci/runall.py --selftest

# 5) 本机等价 CI（与 .github/workflows/ci.yml 同口径；Windows MinGW 示例）
cd native && cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug && ctest --preset common-mingw-debug
```

MinGW 构建出来的可执行文件**不依赖外部 libstdc++ / libgcc / libwinpthread**（`-static`
一族开关见 `native/CMakeLists.txt` 的 `nycdesk_mingw_static_runtime`）。所以
`build/ci/common-mingw-debug/nycdesk_tests.exe` 可以直接双击运行，不受 PATH 里
是否排着 Git for Windows / Qt 那些旧 `libstdc++-6.dll` 影响；反过来也别把这份 exe
当成需要随附运行库的程序去拷 DLL。

## 环境与阶段状态

| 项 | 本机状态 |
|---|---|
| Python 3.13（仅 stdlib） | ✅ 可用（`tomllib` 读 TOML，零第三方依赖） |
| Go 1.26.3（仅 stdlib） | ✅ 可用（`go.mod` 声明 `go 1.22`，工具链更高版本兼容） |
| Ninja 1.13.2 / g++ 16.1 (MinGW-w64) / CMake 4.3.1 | ✅ 可用（`native/common` 与单测） |
| MSVC 14.44 + Windows SDK 10.0.26100 | ✅ 可用（`native/win_media` 已构建，`/W4 /WX` 零告警） |
| Flutter 3.29.3 / Dart 3.7.2 | ✅ 已安装于 `D:\flutter` 并加入用户 PATH；`flutter analyze`/`test`/Windows Debug 构建通过（S0） |
| Android SDK + 真机（Redmi K40） | ✅ SDK/NDK/cmdline-tools 可用、许可证已接受（S0）；**无 APK**，Android 工程属 P2-C |
| 第二台 Windows 端（`192.168.110.92`，Win10 1809） | ✅ 可用（LAN 回声、信令 TLS1.3、捕获探针均 PASS） |
| Linux + X11 头文件 | ⚠️ 本机无、容器内有（W3.1）→ `native/linux_media` 的 socket 级已持续构建 + 测试；捕获/注入实现推 P2 |

阶段：**P1 收口** —— E1–E8 已验（ctest 25/25、runall 5/5、真实 SendInput 已取证）；**E9 材料就绪、待外部评审签字**，因此 G1 不整体签收。
P2 前置 P2-0.1（TLS 总超时/诊断）与 P2-0.2（门禁编码）已收口；Flutter 为 S0 工具链 + P2-A 静态页（连接/配对、会话壳），FFI/纹理/输入与 Android APK 仍属 P2。
