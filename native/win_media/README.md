# Windows 平台媒体层（WGC / DXGI / GDI 捕获 + SendInput 注入）

**状态：已实现，MSVC 构建通过（`/W4 /WX` 零告警）；真机三路径验收见
`reports/stage-c-gcad0-local.md`。**

> 本文件此前是 "BLOCKED — 本机不可构建"（当时只有 MinGW、没有 MSVC/Windows SDK）。
> 现在本机已有 MSVC 14.44 + Windows SDK 10.0.26100，本目录已真实编译并跑通，故重写。

构建设置与 `native/` 顶层工程**刻意分离**：

```bash
bash tools/build/build_win_media.sh          # 等价于 cmake -S native/win_media -B build/win_media -G Ninja -DNYCDESK_WIN_MEDIA=ON
```

为什么分离：`native/` 顶层工程是 MinGW 口径（`-Wall -Wextra -Wpedantic [-Werror]`），
本目录必须 MSVC（WGC 要 Windows SDK 的 ABI 头 + `windowsapp.lib`）。混在一起时
cl 会把 `-Wall` 当成 `/Wall`（全量告警），谁改一次选项就会把对方的构建打红。
所以本目录的 `CMakeLists.txt` 是一个独立工程，默认 `NYCDESK_WIN_MEDIA=OFF`，
`native/CMakeLists.txt` **不** add_subdirectory 它（否则 `nycdesk_common` 目标名冲突）。

## 文件

| 文件 | 职责 |
|---|---|
| `media_engine.cpp` | 唯一导出符号 `CreateMediaEngine`；`MediaEngine` 实现；可切级门面；D3D11 设备束与 GPU→CPU 读回（`StagingReader`） |
| `capture_wgc.cpp` | WGC 显示器 / 窗口捕获（同一套帧池+会话代码）；ABI 调用（无 C++/WinRT 依赖） |
| `capture_dxgi.cpp` | DXGI Desktop Duplication |
| `capture_gdi.cpp` | GDI `BitBlt` 兜底（32bpp top-down DIB） |
| `input_win.cpp` | `SendInput` 注入（绝对坐标走虚拟桌面归一化、扫描码键盘、只抬自己按下的键） |
| `display_win.cpp` | 显示器枚举 + DPI 采集（只产数据，不做坐标数学） |
| `win_internal.hpp` | 平台层内部声明（`StatusFromHr` / 设备 / `StagingReader` / 后端类） |
| `win_probe_hooks.hpp` | **只给探针用**的钩子与诊断读数（窗口目标、边框状态、最近失败阶段+HRESULT） |

## 边界纪律（`tools/ci/boundary_check.py` 零容忍）

- **只允许 OS API**：WGC/DXGI/GDI/`SendInput`/显示器枚举/DPI。黑帧判定、阶梯决策、
  坐标数学全在 `native/common`（那里有单测），本目录只执行。
- **不 include** `black_frame.hpp` / `capture_ladder.hpp` / `session_state.hpp` /
  `frame_assembler.hpp` / `display_map.hpp`（`media/interfaces.hpp` 会间接带进类型，这是
  契约本身的结构，规则只查**直接 include**）。
- **不感知 profile**：`MediaConfig.profile` 在本层**一个字都不读**，参数只来自注入的数值字段；
  也没有 `Yuv444` / `1440` / `12000` 这类 profile 派生字面量。
- 无 JSON 编解码、无协议结构体（协议只有 `protocol_gen.hpp` 一份）。
- 当前 LOC：1728（上限 15000）。

## 实现里踩过的坑（都是真实编译/运行撞出来的，不是抄文档）

| 坑 | 现象 | 处理 |
|---|---|---|
| UTF-8 无 BOM 源码 + GBK 代码页 | `C4819` → `/WX` 直接失败 | 全部目标加 `/utf-8` |
| `WindowsCreateString` 长度写错 | `RoGetActivationFactory` 返回 `REGDB_E_CLASSNOTREG`，像「系统没装 WGC」 | 统一 `HStringRef` 用 `wcslen` |
| `IGraphicsCaptureItemInterop` 在全局命名空间、`IDirect3DDxgiInterfaceAccess` 在 `Windows::Graphics::DirectX::Direct3D11` | 「未声明的标识符」 | 前者不加前缀，后者加别名 |
| 成员函数名与类型名同名（`MouseButton`） | 类作用域名字遮蔽外层类型 → `C2061` | 参数写 `protocol::MouseButton` |
| WRL `ComPtr` 的 `operator&` 返回 `ComPtrRef` | 模板实参推导失败 | 辅助函数收 `ComPtr<T>&` |
| `D3D11CreateDevice` 指定 adapter 却传 `HARDWARE` | `E_INVALIDARG`（错误信息不提原因） | 指定 adapter 时必须 `DRIVER_TYPE_UNKNOWN` |
| GPU 行 pitch > 宽×4 | 整块 memcpy 会把行尾 padding 当像素（画面「斜切」） | 逐行按 `RowPitch`/`stride` 拷 |
| WGC 帧不 Close | 帧池 3 个槽位用满后永久收不到新帧 | 每帧 `IClosable::Close()` |
| `fopen` 在 `C4996` 下 `/WX` 失败 | 探针编译不过 | 探针改用 `CreateFileW/WriteFile`（不关告警） |

## 与冻结契约的两个缺口（已登记，未静默绕过）

1. `CaptureRequest` **没有窗口句柄** → `CaptureLevel::WgcWindow` 无法通过公共接口指定目标窗口。
   当前用 `win_probe_hooks.hpp` 的 `SetWgcWindowTarget*` 注入（探针用），
   产品化时应把目标提升为 `CaptureRequest.target_window`。
2. `CaptureBackend` **没有失败详情** → 探针拿不到原始 HRESULT，只能读
   `win::LastCaptureStage()/LastCaptureHresult()` 这个旁路。建议 v2 加
   `CaptureBackend::last_status_detail()`。

## 本层的诚实边界（不要当成已解决）

- **没有编码器**：`QueryCaps()` 全报 `false`，`RequestKeyframe()` 返回 `NotSupported`。
  NVENC/AMF/QSV/Media Foundation 属于下一阶段；猜 `true` 会让上层的 profile 选择落在一个不存在的编码器上。
- **捕获不做缩放**：`CaptureRequest.max_width/max_height` 在本层不生效（WGC 帧池必须与 item 同尺寸）。
- **DXGI 不含光标**（`cursor_baked` 恒 `false`）；只支持 `B8G8R8A8`，HDR 桌面格式返回
  `NotSupported` 而不是按 8 位截断通道。
- **WGC 的帧是内容变化驱动的**：静止画面下 `Acquire` 会一直 `Timeout`（NoFrame），
  这不是故障；要测吞吐得有一个会变的画面（探针的 `--stimulus` 就是干这个的）。
- **GDI 每次 BitBlt 都产帧**，所以 GDI 的 fps 不代表「画面在变」。
- **UIPI**：前台窗口完整性级别更高时 `SendInput` 会被静默丢弃，本层翻成 `IoError`，不重试不伪装成功。
