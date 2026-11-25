# W3 Linux 基础层与 X11 能力 —— 可本地验证部分验收证据（2026-11-25）

## 1. 一句话结论

`native/linux_media` 从 0 行落地为可独立构建的 Linux 平台工程：`socket_linux.cpp` 按
`nycdesk/transport/net.hpp` 契约实现 POSIX 非阻塞 socket + `poll` 的 listener/dial；
`keymap_evdev.cpp` 提供 set-1 扫描码 → evdev `KEY_*` 的纯函数映射（复用
`input::ValidateScanCode`，63 条键位断言）；X11 捕获 / VA-API 编码 / XTest 注入只建能力探测骨架，
如实返回 `Status::NotSupported`（DEFERRED）。在 WSL2 Ubuntu-22.04 下 GCC 11.4 零告警构建，
ctest 4/4 通过；回 Windows 跑边界门禁 `PASS`（`native/linux_media` 675 LOC ≤ 15000）。

## 2. 交付与任务书对照

| 任务书要求 | 交付 | 状态 |
|---|---|---|
| `socket_linux.cpp`：Linux listener/dial（POSIX + poll，错误映射 Status） | `native/linux_media/socket_linux.cpp`；非阻塞 fd + `poll`，`EAGAIN`/`EINTR`→Timeout，`ECONNRESET`/`EPIPE` 等→IoError，`SO_REUSEADDR`、`MSG_NOSIGNAL`、端口 0 取 `getsockname` | 完成，`socket_linux` ctest PASS |
| `CMakeLists.txt`：独立工程、`option(... OFF)`、仅 Linux 允许 ON、`-Wall -Wextra -Wpedantic -Werror` | `native/linux_media/CMakeLists.txt`；非 Linux 显式 `FATAL_ERROR`，非 GCC/Clang 亦 `FATAL_ERROR` | 完成 |
| `keymap_evdev.cpp`：set-1 → evdev，≥30 常用键，接口与 `input/keymap.hpp` 同风格 | `keymap_evdev.hpp` + `keymap_evdev.cpp`；A–Z / 0–9 / Esc/Tab/Enter/Space/BS / 方向键 / Shift·Ctrl·Alt 左右 / F1–F12 / 小键盘 / Home·End·PgUp·PgDn·Insert·Delete 等；返回 `Ok`/`InvalidArgument`/`NotFound`，失败不改 `*out` | 完成 |
| `tests/keymap_evdev_test.cpp`：≥30 条键位断言 + 非法 scan_code + 未覆盖键失败 | 63 条成功映射断言；7 条非法码（`0x0000`/`0x0100`/`0xE04B`/`0xE11C`/`0x1E00`/`0x024B`）+ 4 条未收录键 `NotFound` + 空指针 | 完成，PASS |
| X11 / VA-API / XTest 只建能力探测骨架，返回 `NotSupported`，头部写 DEFERRED | `platform_caps.hpp` + `platform_caps_linux.cpp`：`ProbeX11Capture` / `ProbeVaapiEncoder` / `ProbeXTestInjection` 固定返回 `Status::NotSupported`；文件头写明 DEFERRED 与解锁条件 | 完成（DEFERRED） |
| WSL 内构建 + ctest；回 Windows 跑 boundary | 见第 3 节原始输出 | 完成 |
| 证据目录五段式 README + 原始输出 | 本文件 + `build.out` / `ctest.out` / `boundary_check.out` / `wsl-info.txt` | 完成 |

**契约头文件名说明**：任务卡写的是 `nycdesk/transport/socket.hpp`，未提交工作区（HEAD
`1f1183b`）已将其删除并重构为 `nycdesk/transport/net.hpp`（`git status` 显示
`D native/common/include/nycdesk/transport/socket.hpp`）。实现以现存头文件 `net.hpp` 的签名为准，
未回滚该重构。

## 3. 验收原始输出

- `build.out`（WSL，全新 `/tmp/nycdesk_linux`）：
  ```
  -- linux_media: GNU 11.4.0 / Release
  [1/10] Building CXX object .../platform_caps_linux.cpp.o
  [2/10] Building CXX object .../socket_linux.cpp.o
  [3/10] Building CXX object .../keymap_evdev.cpp.o
  [4/10] Building CXX object .../native/common/src/input/keymap.cpp.o
  [10/10] Linking CXX executable linux_media_tests
  ```
  无 warning / error（`-Werror` 已开启）。
- `ctest.out`：
  ```
  1/4 Test #1: keymap_evdev .....................   Passed    0.00 sec
  2/4 Test #2: socket_linux .....................   Passed    0.05 sec
  3/4 Test #3: platform_caps ....................   Passed    0.00 sec
  4/4 Test #4: linux_media_all_suites ...........   Passed    0.05 sec
  100% tests passed, 0 tests failed out of 4
  ```
- `boundary_check.out`（Windows）：
  ```
  PASS boundary files=26 violations=0 platform_loc={'native/win_media': 6472, 'native/linux_media': 675, 'apps/android/android': 0}
  ```
- `wsl-info.txt`：
  ```
  Linux DHL 6.18.58.1-microsoft-standard-WSL2 ... x86_64 GNU/Linux
  g++ (Ubuntu 11.4.0-1ubuntu1~22.04.3) 11.4.0
  cmake version 3.22.1
  X11_headers=present
  dri_render_node=present
  vaapi_headers=absent
  X_server=not_running
  ```

## 4. 未覆盖与阻塞

| 项 | 状态 | 说明 / 解锁条件 |
|---|---|---|
| WSL2 可用性 | **可用** | Ubuntu-22.04，GCC 11.4 / CMake 3.22.1 / Ninja 1.10.1；Linux 侧代码真实编译并跑通 ctest |
| X11 捕获（XShm/XComposite） | **DEFERRED** | WSL 内虽有 `X11/Xlib.h`，但 `X_server=not_running`（无交互桌面），无法验证抓屏；任务卡亦要求只建骨架。解锁：Linux 桌面会话 + 真实 X server，补 `x11_capture.cpp` 并把 `ProbeX11Capture` 换成 `XOpenDisplay`/`XShmQueryExtension` 探测 |
| VA-API 编码 | **DEFERRED / BLOCKED-EXTERNAL** | WSL 内 `vaapi_headers=absent`，无可用编码设备；解锁：带 libva 开发包与 VA-API 驱动的 Linux 机器，补 `vaapi_encoder.cpp` + `vaInitialize` 探测 |
| XTest 注入 | **DEFERRED** | 依赖 X server 与 `XTest` 扩展；解锁：同上，补 `xtest_backend.cpp` + `XTestQueryExtension` |
| 真实 Linux 桌面端到端（捕获→编码→注入→回显） | **BLOCKED-EXTERNAL** | 本机是 Windows 开发机 + 无桌面 WSL2。以上三项骨架必须在真实 Linux 桌面上替换并验证，本证据**不声明**其可用 |
| 能力探测骨架的「可用」路径 | 未覆盖（设计如此） | `platform_caps_test.cpp` 只断言三者均为 `NotSupported`；将来谁改成 `Ok` 而未接真实实现，ctest 会立即失败 |

## 5. 三条复现命令

```powershell
# 1) WSL2 内配置并构建（零告警，-Werror）
wsl -- bash -c "cd /mnt/d/MyProg/NYCDesk && cmake -S native/linux_media -B /tmp/nycdesk_linux -G Ninja -DNYCDESK_LINUX_MEDIA=ON -DCMAKE_BUILD_TYPE=Release && cmake --build /tmp/nycdesk_linux"

# 2) 运行 keymap_evdev / socket_linux / platform_caps 三套用例
wsl -- bash -c "ctest --test-dir /tmp/nycdesk_linux --output-on-failure"

# 3) 回 Windows 复核边界门禁（平台目录互引 / 业务下沉 / profile / LOC）
python tools/ci/boundary_check.py
```
