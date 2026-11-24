# BLOCKED — Linux 平台媒体实现（本机不可构建）

**状态：BLOCKED。本目录在本机不参与任何构建、不进入 CMake、不进入 CI 编译。** 解锁条件：一台带 X11 开发头文件与 VAAPI 的 Linux 机器（或 WSL2 + 真实 X server）。当前开发主机是 Windows，`X11/Xlib.h`、`X11/extensions/XShm.h`、`X11/extensions/XTest.h`、`libva/va.h` **在本机根本不存在**，因此 X11/XShm/XComposite 捕获、VAAPI 编码、XTest 注入**全部无法编译**。

## 这是什么层

platform 层。**只允许出现 OS API 调用**：X11 捕获、VAAPI 编码、XTest 注入、显示器枚举（Xinerama/RandR）、DPI 查询。
出现第二行业务逻辑即违规（`tools/ci/boundary_check.py` 规则 ②③ 拦截）。

## 允许/禁止

| 允许 | 禁止 |
|---|---|
| `#include <X11/Xlib.h>` / `<X11/extensions/XShm.h>` / `<X11/extensions/XTest.h>` / `<va/va.h>` | 引用 `native/win_media/` 或 `apps/android/`（平台互引） |
| 实现 `nycdesk::media::MediaEngine` / `CaptureBackend` / `InputBackend`（每平台唯一实现） | 引用 `black_frame.hpp` / `capture_ladder.hpp` / `session_state.hpp` / `frame_assembler.hpp` / `display_map.hpp` |
| 调用 `nycdesk::protocol::*` 常量与 `MediaHeader` 打包函数 | 手写消息结构体 / 错误码常量 / JSON 编解码 |
| 提供 `DisplayInfo` 原始数据（RandR 输出） | 归一化坐标到物理像素的数学（在 `common/display_map.cpp`） |

## 计划落位（P2 实现，Stage C 验证）

```
native/linux_media/
  CMakeLists.txt            # 仅 Linux 生效：if (CMAKE_SYSTEM_NAME STREQUAL "Linux") ... endif()
  src/x11_capture.cpp       # XShm/XComposite 捕获
  src/vaapi_encoder.cpp     # VAAPI H.264/H.265 编码
  src/xtest_backend.cpp     # InputBackend 实现（XTest）
  src/display_enum.cpp      # Xinerama/RandR 多屏 + DPI 采集
  src/media_engine_linux.cpp# CreateMediaEngine() 唯一导出
```

## 阻塞说明与后置项

- Wayland 会话、pre-login 抓屏在 v1 明确后置；X11 是唯一 P0/P1 目标路径。
- 验收需 Linux 工作站 + X11 交互会话，本机**无法执行**（`BLOCKED`）。
