# native/linux_media —— Linux 平台媒体层（transport 级可编可测，capture 级仅骨架）

本目录**不是一个整体状态**。「BLOCKED」只成立于捕获/编码/注入这一级；socket/transport 级
在本仓库已经有测试套件，并且在 Linux 容器里持续跑（契约来源见 `docs/contracts.md` 与 `native/common/src/transport/net.hpp`）。

| 级 | 内容 | 外部依赖 | 状态 |
|---|---|---|---|
| **transport** | `socket_linux.cpp`（POSIX socket 表）、common 的 `net_socket.cpp`、`keymap_evdev.cpp`（evdev 键映射） | 只有 libc/pthread | **可编可测**：`socket_linux` 5 例、`keymap_evdev` 10 例，Linux 容器内全绿 |
| **capture** | `platform_caps_linux.cpp`（X11 / VA-API / XTest 能力探测）、`capture_toolchain_linux.cpp`（依赖闸门） | libX11 + libXext + libXtst + libva | **仅骨架**：三个 Probe\* 固定返回 `NotSupported`；真实捕获/编码/注入属 W3.8 |

两级之间只差外部依赖，所以 CMake 也按依赖切开，而不是按「整个目录能不能编」一刀切。

## 构建

```bash
# transport 级（不需要任何 X11/libva 头）
cmake -S native/linux_media -B build/linux_media -G Ninja \
      -DNYCDESK_LINUX_MEDIA=ON -DNYCDESK_LINUX_CAPTURE=OFF
cmake --build build/linux_media
ctest --test-dir build/linux_media --output-on-failure -V

# capture 级（需要 libx11-dev libxext-dev libxtst-dev libva-dev）
cmake -S native/linux_media -B build/linux_media -G Ninja \
      -DNYCDESK_LINUX_MEDIA=ON -DNYCDESK_LINUX_CAPTURE=ON
```

### 两个开关的默认值与理由

- `NYCDESK_LINUX_MEDIA=OFF`（默认）：`native/` 顶层构建是 MinGW 口径，平台层从不进那条构建；
  在 Windows 机上打开只会在 `if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")` 处 FATAL。
  保持 OFF 才不会改变「一条命令建 common」的现状（W3.1 验收：MinGW ctest 仍 36/36）。
- `NYCDESK_LINUX_CAPTURE=OFF`（默认）：capture 级要求 `libva-dev` 等开发包，而它目前只有探测骨架。
  默认关掉，「这台机器没装 libva」就不会打断只想验证 transport 的构建；要用就在容器或装了
  依赖的机器上显式打开（CI 的容器 job 就是这么做的）。

打开 `NYCDESK_LINUX_CAPTURE=ON` 时，缺 `libxext-dev`/`libxtst-dev`/`libva-dev` 中任何一个是
**配置期 FATAL**，不退化成「编个骨架但永远 NotSupported」。`capture_toolchain` 套件把这件事
变成运行期可断言的数值（XlibSpecificationRelease、libva 版本、libXext/libXtst 符号是否链上）。

## 容器（一条命令）

```bash
docker build -t nycdesk-linux-media native/linux_media/container
docker run --rm -v "$PWD":/src nycdesk-linux-media          # capture 级默认 ON
docker run --rm -v "$PWD":/src -e NYCDESK_LINUX_CAPTURE=OFF nycdesk-linux-media
```

镜像定义：`container/Dockerfile`（ubuntu:22.04 + build-essential/cmake/ninja + X11 dev + libva-dev + xvfb/x11-utils）；
入口脚本 `container/run-ci.sh` 在 WSL/Linux 主机上也能直接跑（`NYCDESK_SRC=$PWD .../run-ci.sh`），
本地与 CI 用的是同一份脚本。选 22.04 是为了与 NYCD-33 取证的 WSL 22.04 / gcc 11.4 对齐。

## 什么能证明、什么不能

- **能证明**：transport 级在一台干净的 Linux 容器里从零编出来并跑过 socket 往返/超时/关闭语义；
  capture 级的依赖闸门（头在、库链得上、版本号）在镜像里成立。
- **不能证明**：X11 捕获、VA-API 编码、XTest 注入的正确性。容器里没有真实 X 会话、没有 `/dev/dri`
  渲染节点；Xvfb 只说明「这台容器能起 X server」，不说明「代码在真实 X11/GPU 上对」。W3.8 端到端
  仍是 `BLOCKED-EXTERNAL`，解锁条件见下文。

## 层归属与允许/禁止

platform 层。**只允许出现 OS API 调用**：X11 捕获、VAAPI 编码、XTest 注入、显示器枚举（Xinerama/RandR）、DPI 查询。
出现第二行业务逻辑即违规（`tools/ci/boundary_check.py` 规则 ②③ 拦截）。

| 允许 | 禁止 |
|---|---|
| `#include <X11/Xlib.h>` / `<X11/extensions/XShm.h>` / `<X11/extensions/XTest.h>` / `<va/va.h>` | 引用 `native/win_media/` 或 `apps/android/`（平台互引） |
| 实现 `nycdesk::media::MediaEngine` / `CaptureBackend` / `InputBackend`（每平台唯一实现） | 引用 `black_frame.hpp` / `capture_ladder.hpp` / `session_state.hpp` / `frame_assembler.hpp` / `display_map.hpp` |
| 调用 `nycdesk::protocol::*` 常量与 `MediaHeader` 打包函数 | 手写消息结构体 / 错误码常量 / JSON 编解码 |
| 提供 `DisplayInfo` 原始数据（RandR 输出） | 归一化坐标到物理像素的数学（在 `common/display_map.cpp`） |

## 计划落位（W3.8 起，Stage C 验证）

```
native/linux_media/
  CMakeLists.txt            # 两级：transport 无条件构建；capture 由 NYCDESK_LINUX_CAPTURE 控制
  socket_linux.cpp          # ✅ POSIX socket 表（transport 级）
  keymap_evdev.cpp          # ✅ 扫描码 → evdev（transport 级）
  platform_caps_linux.cpp   # ⏳ 能力探测骨架（capture 级）
  capture_toolchain_*.cpp   # ✅ 依赖闸门（capture 级）；真实捕获落地后可删
  x11_capture.cpp           # ⏳ XShm/XComposite 捕获
  vaapi_encoder.cpp         # ⏳ VAAPI H.264/H.265 编码
  xtest_backend.cpp         # ⏳ InputBackend 实现（XTest）
  display_enum.cpp          # ⏳ Xinerama/RandR 多屏 + DPI 采集
  media_engine_linux.cpp    # ⏳ CreateMediaEngine() 唯一导出
```

## 剩余阻塞（BLOCKED-EXTERNAL，属 W3.8）

- 真实捕获/编码/注入需要一台带 X11 交互会话与 `/dev/dri` 渲染节点的 Linux 机器；容器只能证明
  「代码跑得起来」，不能替代真机结论。
- Wayland 会话、pre-login 抓屏在 v1 明确后置；X11 是唯一 P0/P1 目标路径。
- 验收需 Linux 工作站 + X11 交互会话，本机（Windows）**无法执行**。
