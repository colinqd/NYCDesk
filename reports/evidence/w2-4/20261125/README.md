# W2.4 — Flutter FFI v1 + 产品 UI 壳（证据）

日期：2026-11-25 · 仓库：`d:\MyProg\NYCDesk` · HEAD：`1f1183b3193952d3e079065df049deecfcdd8bb7`

## 1. 一句话结论

`nycdesk_ffi.dll` 已产出（**27 个导出**、`/W4 /WX` 零告警），3 条既有 ctest 全绿；
`flutter analyze` 0 issue、`flutter test` **13/13** 通过；Dart 侧 `Texture(textureId:)` 已挂载
FFI 纹理 token，但 **Flutter 引擎侧 TextureRegistrar 注册为 PARTIAL/DEFERRED**——未声称屏幕上
已出现远端画面。

## 2. 交付与任务书对照

| 任务卡 | 交付 | 状态 |
|---|---|---|
| T4.1 冻结 ABI 文档 | `docs/desktop-ffi-v1.md`：函数表、线程模型、字符串所有权、错误码↔`Status`、版本策略、生命周期 | DONE |
| T4.2 C ABI 实现 | `native/ffi/nycdesk_ffi.h` / `native/ffi/nycdesk_ffi.cpp`，纯 `extern "C"`、无异常穿越、27 导出 | DONE |
| T4.3 DLL 目标 | `native/win_media/CMakeLists.txt` 新增 `nycdesk_ffi SHARED`，链接 `nycdesk_win_media nycdesk_common ws2_32 user32` | DONE |
| T4.4 Dart 薄绑定 | `apps/desktop_ui/lib/native/ffi.dart`（构造注入 `DynamicLibrary`，逐函数 typedef + 方法） | DONE |
| T4.5 UI 接线 | `lib/src/platform/platform_gateway.dart`、`lib/src/pairing/ffi_pairing_gateway.dart`、`pairing_controller.dart`（idle→connecting→connected/failed）、`session_shell_page.dart`（`Texture` dock） | DONE |
| T4.6 widget 测试 | `test/pairing_page_test.dart`、`test/ffi_pairing_gateway_test.dart`（注入假实现，不加载 DLL） | DONE（13 case） |
| T4.7 证据 | 本目录 | DONE |
| 纹理上屏 | 共享 NT 句柄 + token + Dart `Texture` | **PARTIAL**（缺引擎注册，见 §4） |
| 长驻会话/视频流 | 复用 `RunClient` 一轮会话 | **DEFERRED**（见 §4） |

关键改动文件：

- `native/ffi/nycdesk_ffi.h`、`native/ffi/nycdesk_ffi.cpp`、`native/win_media/CMakeLists.txt`
- `apps/desktop_ui/lib/native/{ffi.dart,desktop_native.dart,ffi_error_map.dart}`
- `apps/desktop_ui/lib/src/pairing/{ffi_pairing_gateway.dart,pairing_gateway.dart,pairing_controller.dart,pairing_page.dart,pairing_error_text.dart}`
- `apps/desktop_ui/lib/src/platform/platform_gateway.dart`
- `apps/desktop_ui/lib/src/session/session_shell_page.dart`、`lib/main.dart`
- `apps/desktop_ui/test/{pairing_page_test.dart,ffi_pairing_gateway_test.dart}`
- `apps/desktop_ui/pubspec.yaml`（新增 `ffi: ^2.1.0`）、`apps/desktop_ui/README.md`

## 3. 验收原始输出

完整原文见同目录文件；下面是最小摘录。

### 3.1 构建（`build.log`，`bash tools/build/build_win_media.sh`）

```
[55/55] Linking CXX shared library nycdesk_ffi.dll

== 结果 ==
告警行数        : 0（/WX 生效时非 0 就不可能构建成功）
PASS：win_media 构建成功，零告警
```

DLL：`build/win_media/nycdesk_ffi.dll`（350,720 bytes，2026-11-25 08:06）。

### 3.2 导出符号（`dumpbin-exports.log`）

`dumpbin /exports build\win_media\nycdesk_ffi.dll` 共 27 个 `nycdesk_*`：

```
nycdesk_abi_version            nycdesk_input_capturing        nycdesk_renderer_shared_handle
nycdesk_connect                nycdesk_input_enable           nycdesk_session_running
nycdesk_connect_ex             nycdesk_input_release_all      nycdesk_set_event_callback
nycdesk_create                 nycdesk_last_error             nycdesk_set_input_callback
nycdesk_destroy                nycdesk_last_error_code        nycdesk_texture_create
nycdesk_disconnect             nycdesk_listen                 nycdesk_texture_release
nycdesk_renderer_create        nycdesk_renderer_create_for_texture
nycdesk_renderer_destroy       nycdesk_renderer_destroy_for_texture
nycdesk_renderer_init          nycdesk_texture_resize         nycdesk_texture_set_engine_id
nycdesk_texture_shared_handle  nycdesk_version
```

### 3.3 ctest（`ctest.log`）

```
1/3 Test #2: render_win .......................   Passed    0.31 sec
2/3 Test #3: local_input ......................   Passed    2.06 sec
3/3 Test #4: peer_args ........................   Passed    0.01 sec

100% tests passed, 0 tests failed out of 3
```

未运行 `tls_loopback`（本机密钥容器策略限制，按任务卡要求不判红）。

### 3.4 Flutter（`flutter-analyze.log` / `flutter-test.log`）

```
Analyzing desktop_ui...
No issues found! (ran in 1.4s)
```

```
00:00 +13: All tests passed!
```

13 个用例：FFI 错误码映射、4 条 FFI 网关（成功/认证失败/同步失败/取消）、空输入、
错误配对码、超时重试、成功进入会话壳、成功挂载 FFI 纹理、窗口尺寸 1280/600/360 不溢出、
取消后迟到成功不跳页、默认网关冒烟。全部使用注入假实现，未加载 DLL。

### 3.5 boundary（`boundary.log`）

```
PASS boundary files=26 violations=0 platform_loc={'native/win_media': 6472, 'native/linux_media': 675, 'apps/android/android': 0}
```

### 3.6 DLL 运行期冒烟（`dll-smoke.log`）

```
abi=0x00010000
version=1.0.0
instance=1640418991200
destroyed
```

即 DLL 可被外部进程加载，`nycdesk_create/destroy` 可正常配对；不是 Flutter 端实测。

### 3.7 仓库状态

`head.txt` = `1f1183b3193952d3e079065df049deecfcdd8bb7`；`git-status.txt` 为
`git status --porcelain` 原文。本次**无任何 git 写操作**。

## 4. 未覆盖与阻塞

| 项 | 状态 | 缺什么 / 解锁条件 |
|---|---|---|
| 远端画面真正上屏 | **PARTIAL** | 已完成：DLL 创建 D3D11 共享纹理渲染器、返回 token 与 NT 共享句柄；Dart 会话页挂 `Texture(textureId: token)`。缺：`apps/desktop_ui/windows/runner` 用 `FlutterDesktopTextureRegistrarRegisterExternalTexture` + `OpenSharedResource1` 打开句柄，并用 `nycdesk_texture_set_engine_id` 回填引擎 id。当前 token 未注册，Flutter 不会画出内容（页面显示 `sessionTexturePending` 提示，不伪造画面）。 |
| 长驻会话 / 双向视频流 | **DEFERRED** | 既有 `RunClient/RunHost` 无 cancel/常驻参数；FFI v1 只跑一轮现有会话（拨号 + 可选 SRP + 消息闭环），成功即 `CONNECTED`，runner 返回即 `DISCONNECTED`。需 W3/W4 给 runner 加取消令牌与常驻循环。 |
| `listen` 被控端输入注入 | **DEFERRED** | `nycdesk_listen(..., allow_control != 0)` 明确返回 `NYCDESK_ERR_UNSUPPORTED`；平台注入后端未接进 `HostConfig.input`。 |
| 本地输入采集自动开启 | **未开启（有意）** | 会话页不自动 `input_enable(1)`：v1 还没有把事件送进会话的通道，开启会抢走本机键鼠且无效果。C ABI 与 Dart 方法已具备。 |
| 真实超时后立即重试 | **受限** | 既有 runner 无 cancel，旧会话线程未退出时 `nycdesk_connect_ex` 返回 `NYCDESK_ERR_ALREADY_RUNNING`（UI 显示 `BUSY`）；等旧 runner 自身超时收敛后可重试。解锁条件同「常驻会话」（取消令牌）。 |
| `tls_loopback` | 未运行 | 按任务卡要求，本机密钥容器策略限制，不纳入判红。 |
| Flutter 外部阻塞 | 无 | `flutter --version` 可用，`pub get --offline` 从本机缓存解析 `ffi 2.2.0`；`analyze`/`test` 均为真实执行。 |

## 5. 三条复现命令

在 Git Bash 中（PowerShell 调用见任务卡说明）：

```bash
# 1) 构建 DLL（零告警）并确认产物
cd /d/MyProg/NYCDesk
bash tools/build/build_win_media.sh && ls -l build/win_media/nycdesk_ffi.dll

# 2) 回归既有 3 条 ctest + 边界检查
ctest --test-dir build/win_media -R "render_win|local_input|peer_args" --output-on-failure
python tools/ci/boundary_check.py

# 3) Flutter 静态检查 + 全部测试（不加载 DLL）
cd apps/desktop_ui
flutter pub get --offline
flutter analyze
flutter test
```
