# native/linux_media —— Linux 平台媒体层（transport / X11 捕获 / 软件 H.264 编码 / XTest 键鼠注入 + 媒体引擎可编可测）

本目录**不是一个整体状态**。socket/transport 级、X11 屏表/抓帧级、软件 H.264 编码、
XTest 键鼠注入与 `MediaEngine` 装配在本仓库都有测试套件，并且在 Linux 容器里持续跑（契约来源见
`docs/contracts.md` 与 `native/common/src/transport/net.hpp`）；**VA-API 编码本体**仍未落地
（VA-API 的能力探测是真的，见下）。键鼠注入已落地，见下面「XTest 键鼠注入」一节。

| 级 | 内容 | 外部依赖 | 状态 |
|---|---|---|---|
| **transport** | `socket_linux.cpp`（POSIX socket 表）、common 的 `net_socket.cpp`、`keymap_evdev.cpp`（evdev 键映射） | 只有 libc/pthread | **可编可测**：`socket_linux` 5 例、`keymap_evdev` 10 例，Linux 容器内全绿 |
| **tls** | `tls_openssl.cpp`（OpenSSL 3.x 客户端/服务端 provider + 服务端身份）、`device_identity_linux.cpp`（设备身份） | libssl-dev | **可编可测**：`tls_openssl` / `tls_server` 套件（`linux-media-tls` 车道） |
| **capture / input** | `platform_caps_linux.cpp`（X11 + VA-API 真探测）、`capture_toolchain_linux.cpp`（依赖闸门）、`display_enum.cpp`（RandR 屏表）、`x11_capture.cpp`（XShm / XGetImage 抓帧）、`encoder_openh264.cpp`（软件 H.264）、`input_xtest.cpp`（XTest 注入）、`media_engine_linux.cpp`（`CreateMediaEngine` 唯一导出） | libX11 + libXext + libXrandr + libXtst + libva(-drm) + **libopenh264** | **屏表、抓帧、编码、注入、引擎装配可编可测**：`x11_display` 5 / `x11_capture` 6 / `h264_encoder` 5 / `media_engine` 5 / `platform_caps` 3 / `xtest` 10 例，Xvfb 下断到「解码回来的像素」与「注入事件真的到了窗口」 |

三级之间只差外部依赖，所以 CMake 也按依赖切开，而不是按「整个目录能不能编」一刀切。

## 构建

```bash
# transport 级（不需要任何 X11/libva 头）
cmake -S native/linux_media -B build/linux_media -G Ninja \
      -DNYCDESK_LINUX_MEDIA=ON -DNYCDESK_LINUX_CAPTURE=OFF
cmake --build build/linux_media
ctest --test-dir build/linux_media --output-on-failure -V

# 只验 TLS 级（只需要 libssl-dev，不需要 X11/libva）
cmake -S native/linux_media -B build/linux_media_tls -G Ninja -DNYCDESK_LINUX_TLS=ON
cmake --build build/linux_media_tls
ctest --test-dir build/linux_media_tls --output-on-failure -V

# capture 级（需要 libx11-dev libxext-dev libxrandr-dev libxtst-dev libva-dev）
cmake -S native/linux_media -B build/linux_media -G Ninja \
      -DNYCDESK_LINUX_MEDIA=ON -DNYCDESK_LINUX_CAPTURE=ON
cmake --build build/linux_media

# capture 级的 X 相关套件需要一块活的 X server（Xvfb 亦可）：
Xvfb :99 -screen 0 1280x800x24 &
DISPLAY=:99 NYCDESK_REQUIRE_X11=1 ctest --test-dir build/linux_media --output-on-failure -V
```

### 两个开关的默认值与理由

- `NYCDESK_LINUX_MEDIA=OFF`（默认）：`native/` 顶层构建是 MinGW 口径，平台层从不进那条构建；
  在 Windows 机上打开只会在 `if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")` 处 FATAL。
  保持 OFF 才不会改变「一条命令建 common」的现状（W3.1 验收：MinGW ctest 全绿）。
- `NYCDESK_LINUX_CAPTURE=OFF`（默认）：capture 级要求 `libva-dev`、`libopenh264-dev` 等开发包。
  默认关掉，「这台机器没装 libva」就不会打断只想验证 transport 的构建；要用就在容器或装了
  依赖的机器上显式打开（CI 的容器 job 就是这么做的）。

打开 `NYCDESK_LINUX_CAPTURE=ON` 时，缺 `libxext-dev`/`libxtst-dev`/`libxrandr-dev`/`libva-dev`/
`libva-drm`/`libopenh264-dev` 中任何一个是**配置期 FATAL**，不退化成「编个骨架但永远 NotSupported」。

OpenH264 装在私有前缀（没有 root 装系统包）时，用 `-DNYCDESK_OPENH264_ROOT=<解包后的 /usr>`
代替 pkg-config；`container/run-ci.sh` 认同名环境变量，并会替你补 `LD_LIBRARY_PATH`
（少了这一步的表现是「编译链接全绿、运行期 `WelsCreateSVCEncoder` 失败」）。
`capture_toolchain` 套件把依赖这件事变成运行期可断言的数值（XlibSpecificationRelease、
libva 版本、libXext/libXtst 符号是否链上）。

## 容器（一条命令）

```bash
docker build -t nycdesk-linux-media native/linux_media/container
docker run --rm -v "$PWD":/src nycdesk-linux-media          # capture 级默认 ON
docker run --rm -v "$PWD":/src -e NYCDESK_LINUX_CAPTURE=OFF nycdesk-linux-media
```

镜像定义：`container/Dockerfile`（ubuntu:22.04 + build-essential/cmake/ninja + X11 dev + libva-dev + xvfb/x11-utils）；
入口脚本 `container/run-ci.sh` 在 WSL/Linux 主机上也能直接跑（`NYCDESK_SRC=$PWD .../run-ci.sh`），
本地与 CI 用的是同一份脚本。选 22.04 是为了与 NYCD-33 取证的 WSL 22.04 / gcc 11.4 对齐。

脚本在 `NYCDESK_LINUX_CAPTURE=ON` 时会**自己起 Xvfb**（:97 → :98 → :99 取第一个可用的，默认 1280x800x24）
并导出 `DISPLAY`，同时设 `NYCDESK_REQUIRE_X11=1`：没有 X server 时 `x11_display`/`x11_capture`
本该跳过，而这个变量把「跳过」变成失败 —— 少跑两个套件不能长得像通过。

## X11 屏表与抓帧（W3.3）

`display_enum.cpp` 产 `DisplayInfo`（id / 物理宽高 / 虚拟桌面原点 / scale），三条路径按 RandR
能力退化：RandR 1.5 的 Monitor 模型 → RandR 1.2 的 CRTC → 无 RandR 时整块 screen。

两条必须说清的语义（细节见 `display_enum.hpp` 头注释）：

1. **主屏原点**：wire 上的 `Display` 没有 `primary` 位，三端靠 `docs/contracts.md §4` 的
   「主屏 = (0,0)」判定主屏。X11 的根坐标恒从 `(0,0)` 起、主屏却可能在 `(1920,0)`，
   所以这一层把整表整体平移到「主屏为原点」；负坐标因此出现在 Linux 的副屏上，与 Windows 同形。
2. **scale 恒为 1.0 / dpi 恒为 96**：X11 没有按显示器生效的缩放（`Xft.dpi` 是字体提示不是坐标变换），
   RandR 的毫米尺寸是面板标称值（Xvfb 报 `0×0`）。用它当 scale 会让相对位移灵敏度整体偏掉。

`x11_capture.cpp` 只抓**一块屏的根窗口矩形**：XShm 优先，`XShmAttach` 失败或服务器不支持 SHM
就退回 `XGetImage` 直读。输出 `PixelFmt::BGRA8`（little-endian 上 X11 的 ZPixmap 就是 B,G,R,X），
`cursor_baked=false`（没接 XFixes，硬件光标不进帧，上层据此不隐藏本地光标）。
失败一律给明确 Status，不出静默黑帧：没 `DISPLAY` → `IoError`；`display_id` 不在表里 →
`NotFound`；像素格式不是 32bpp TrueColor → `NotSupported`。

### 连接的瞬时失败与重试窗口

X server 会在连接的那一瞬间偶发拒绝：同一台机器上纯 `XOpenDisplay`+`XCloseDisplay` 走 300 次
出现过 2 次失败，且**立刻重试必成功**。也有更长的窗口——实测到连续约 1s 全失败。所以产品侧
`X11CaptureBackend::Init` 用 `OpenDisplayWithRetry` 有上限地重试，默认 **6 次 × 250ms ≈ 1.5s**：
窗口短于故障时长，重试就只是装饰（3×40ms 对 1s 的故障完全无效）。

两个旋钮给测试和慢机器用，非法值退回默认并打一行日志说清楚：

| 变量 | 默认 | 范围 | 用途 |
|---|---|---|---|
| `NYCDESK_X11_OPEN_ATTEMPTS` | 6 | 1..20 | 尝试次数 |
| `NYCDESK_X11_OPEN_DELAY_MS` | 250 | 0..2000 | 两次尝试之间的间隔 |

日志形态：每次失败一行（`第 k/N 次失败，稍后重试`），放弃时一行写明「共 N 次尝试、累计等待 M ms」——
运维看到 `IoError` 时要能分清「X 真没了」和「等得不够久」。

**夹具也重试，断言绝不重试。** `tests/x11_test_env.cpp` 的 `RequireDisplay` / `QueryScreenSize` /
`PatternWindow` 是搭环境，用同一函数重试 3×200ms；不这样做，量到的是 WSLg 的稳定性而不是产品行为。
断言层（产品 `Init` 的返回值、像素值、几何）一次调用一次结论，一条重试都没有。负向用例仍用
`unsetenv("DISPLAY")` 制造「真的不可用」，并把间隔压到 1ms 免得白等。

重试的**成功分支**不能靠真 flake 撞上（实测 12 轮 CI 里一次都没出现），所以 `x11_display_opener.hpp`
把「连 X server」做成可替换入口，单测用假 opener 确定性地走一遍：
`x11_capture_retries_transient_connect_failure`（第一次失败、第二次成功）与
`x11_capture_gives_up_after_retry_window`（每次都失败，停在 N 次并返回空）。

### 支持矩阵：X11 结果在哪算判据

| 环境 | X server | 能否当 CI 判据 |
|---|---|---|
| Docker 容器（`container/Dockerfile`，ubuntu:22.04 + Xvfb） | 容器内 Xvfb | **设计上应是可信判据；本轮未执行，未验证** |
| WSL 22.04（开发机） | WSLg 下的 Xvfb | **已实测不可信**：见下 |
| 真实 Linux 桌面 | 系统 X server | 未验证 |

WSL 那条的证据与限定条件必须一起写：**在 WSL 上、6 轮完整 `run-ci` 中 1 轮红**，红的那轮 X 在套件
跑到一半整个消失（`RequireDisplay` 报不可用），同轮 `dmesg` 尾是原文
`misc dxg: dxgk: dxgkio_query_adapter_info: Ioctl failed: -22` —— 指向 GPU 栈（WSLg 的 dxg），
**不是某个库名**；栈未取到，未定位到具体模块。

WSL 不能当判据的原因不是「偶发」而是**会真崩**：加 `XSync` + RandR + `XGetWindowAttributes` 的负载下
300 轮失败 91 次、重试 0 成功，崩溃栈全落在 `/usr/lib/wsl/lib/libd3d12core.so` 与 `libd3d12.so`，
Xvfb 日志尾是 `Fatal server error: Caught signal 6 (Aborted)`。同一台机器上还有个改不掉的环境缺陷：
`/tmp/.X11-unix` 权限是 `777` 而不是 `1777`（Xvfb 警告 `should be set to 1777`），`sudo` 要密码。

### 口径：Linux host 已可构建运行（`native/host` + `tls_openssl.cpp`）

`native/host/CMakeLists.txt` 用同一份 `native/host/main.cpp` / `native/client/main.cpp` 构建
`nycdesk_host`、`nycdesk_client` 与 `libnycdesk_ffi.so`；平台差异由 `native/linux_media` 提供：
`tls_openssl.cpp`（OpenSSL 3.x 的 `TlsProvider` 客户端/服务端 + 服务端身份）、
`device_identity_linux.cpp`（设备身份）、X11 捕获 / OpenH264 编解码 / XTest 注入。
`docs/linux-host.md` 记录当前状态（WSL2 Ubuntu 22.04 + Xvfb 实测；真机桌面、Wayland、硬件编码等
未验项见该文档 §9）。本 README 的「什么能证明、什么不能证明」只列本目录测试套件能断言的边界。

## 什么能证明、什么不能证明

- **Xvfb 下已证明**（`x11_display` + `x11_capture`）：
  - RandR 枚举出的屏表字段与 X server 的根窗口尺寸一致（1280x800 → `id=1 1280x800 at (0,0)`）；
  - 用 RandR `SetMonitor` 造两块 640x800 的屏后，屏表是两块、主屏在前、坐标按布局平移
    （主屏在右边时副屏报 `-640,0`）；
  - 抓帧的像素值**逐通道命中**已知图案（四象限红/绿/蓝/黄），SHM 与直读两条路径结果相同；
  - 抓第二块屏时帧的宽度与内容都来自那块屏（`display_id=2` → 640 宽、颜色来自右半区）。
  这些是**枚举与读回的正确性**，与 GPU、窗口管理器无关。
- **只有真机才能证明**：
  - 真实桌面上 `XGetImage(root)` 拿到的是合成器之后的最终画面（Xvfb 没有合成器，也没有 DRI）；
  - 混合 DPI / 实际多显示器（DP-MST、旋转屏）下的 RandR monitor 几何与真实面板尺寸；
  - 捕获帧率与拷贝开销（XShm 在真 GPU 上的收益、8MB/帧的内存带宽占用）；
  - 光标是否存在、以及后续 XFixes 合成光标的正确性。
- **Xvfb 下已证明（W3.4，`h264_encoder` + `media_engine`）**：
  - 引擎抓到的帧，喂进软件 H.264 编码器后输出的 Annex-B 码流，能被一个**独立的解码实现**
    解回 1280×800，逐象限 Y 与参考图一致、整帧 `psnr_y_db≈71`（门槛 35，与 Windows 口径一致）；
  - 关键帧确实自带 SPS/PPS（扫描码流得出，不是猜的），`RequestKeyframe()` 之后下一包必是 IDR；
  - `MediaStats.level` 报 `x11_shm`（不是 `GdiDesktop`），`frames_captured/frames_encoded/bitrate_kbps`
    都是实测计数；
  - 全黑画面被 common 的 `BlackFrameDetector` 判黑、按 common 的 `LadderPolicy` 阈值给出
    「无更低级别可退」，且不会偷偷改级别。
- **Xvfb 下已证明（键鼠注入，`xtest` 10 例）**：
  - 绝对位移落在请求的那一个像素上（`(0.25,0.25)/(0.75,0.75)/(1,1)` 的读回误差 0）；
  - 相对位移按增量移动、按下/抬起真的到了目标窗口、滚轮拍按映射到 X 的 4/5/6/7；
  - 扫描码 → evdev → X keycode 之后目标窗口收到的是那个**字符**（不是「注入计数正常」）；
    非法/未收录的扫描码被拒，不静默注入成别的键；
  - `ReleaseAll` 抬起本后端按下的全部键与按钮；文本通道借空 keycode 打完全部字符后**还原映射**
    （结束后该 keycode 仍是 NoSymbol，用户的键盘布局没被改）。
  - 仍未验证：真桌面（非 Xvfb）上的输入法切换、修饰键与合成器组合行为。
- **不能证明的还有**：VA-API **编码**（本机与容器都没有 `/dev/dri`，编码本体尚未实现，
  `ProbeVaapiEncoder()` 是**真探测**：开渲染节点 + `vaInitialize` + 查 `VAEntrypointEncSlice`，
  失败原因写进 `ProbeDetail()`）；XTest 注入的真桌面行为（Xvfb 之外的输入法/合成器）。

### XTest 键鼠注入（已落地，2026-12-01 起与文档一致）

被控端的键鼠注入走 XTest（`input_xtest.cpp`），不是 uinput：uinput 要 `/dev/uinput` 写权限
（root 或 udev 规则），而「被控端以普通用户身份长期驻留」是硬前提；XTest 是 X 扩展，
权限边界就是「能不能连上这个 X server」，与用户身份一致。

开关**只有一个**：宿主必须显式带 `--allow-input`（默认拒绝，日志里没有
`input_authorization=granted` 就是没开）。2026-12-01 之前还需要 `NYCDESK_ALLOW_INJECT=1`，
那道环境变量闸门已经从宿主输入路径删掉——需要两个开关才能开的功能等于没开。
反方向的 `--no-input` 与假后端 `--echo-only` 保留：它们是「不注入」的那一侧。

在 Xvfb 上自证一遍（不碰任何真实桌面）：

```bash
Xvfb :99 -screen 0 1920x1080x24 &
export DISPLAY=:99
./build/linux_host/nycdesk_host --listen 127.0.0.1:7812 --serve --video --allow-input
# 主控端（Windows 客户端或同机构建的 nycdesk_client）连上后发输入，另一边读回：
xdotool getmouselocation          # 期望落在 x_norm/y_norm 对应的像素上
xdotool getactivewindow getwindowname
```

宿主每秒打印 `input_stats applied=… text_applied=… rejected=… release_all=…`：
`release_all` 是 `ReleaseAll`（断线/失焦兜底）的次数，客户端退出捕获时应当 +1。

### 软件编码器为什么是 OpenH264

x264 是 GPL，动态链接也改变不了「分发即传染」，而本仓库没有许可证声明；OpenH264 是 BSD，
且本来就是为实时视频会议写的（无 B 帧、低延迟、CAVLC baseline）。输入只吃 I420（实测它的
编码端不接受 NV12，`wrong iColorFormat 26`），所以 BGRA→NV12 走 common 的 `BgraToNv12`，
本层只做 UV 去交错。码控必须开 `bEnableFrameSkip`（关掉它库会打
`bitrate can't be controlled ... without enabling skip frame` 并按固定 QP 出流），
代价是被跳掉的帧不出包 —— 所以**对账口径是「出包序号」而不是「喂入帧数」**。

## 层归属与允许/禁止

platform 层。**只允许出现 OS API 调用**：X11 捕获、VAAPI 编码、XTest 注入、显示器枚举（Xinerama/RandR）、DPI 查询。
出现第二行业务逻辑即违规（`tools/ci/boundary_check.py` 规则 ②③ 拦截）。

| 允许 | 禁止 |
|---|---|
| `#include <X11/Xlib.h>` / `<X11/extensions/XShm.h>` / `<X11/extensions/XTest.h>` / `<va/va.h>` / `<wels/codec_api.h>`（只在 .cpp 里，X 头经 `x11_internal.hpp`） | 引用 `native/win_media/` 或 `apps/android/`（平台互引） |
| 实现 `nycdesk::media::MediaEngine` / `CaptureBackend` / `InputBackend`（每平台唯一实现） | 引用 `black_frame.hpp` / `capture_ladder.hpp` / `session_state.hpp` / `frame_assembler.hpp` / `display_map.hpp` |
| 调用 `nycdesk::protocol::*` 常量与 `MediaHeader` 打包函数 | 手写消息结构体 / 错误码常量 / JSON 编解码 |
| 提供 `DisplayInfo` 原始数据（RandR 输出） | 归一化坐标到物理像素的数学（在 `common/display_map.cpp`） |
| `x11_internal.hpp` 里 `#undef Status/None`（Xlib 的 `#define Status int` 会改写 `nycdesk::Status`） | 在头文件里 include X 头（宏会污染上层翻译单元） |

## 现状落位

```
native/linux_media/
  CMakeLists.txt            # 三级：transport 无条件；tls 由 NYCDESK_LINUX_TLS 控制；capture 由 NYCDESK_LINUX_CAPTURE 控制
  socket_linux.cpp          # ✅ POSIX socket 表（transport 级）
  keymap_evdev.cpp          # ✅ 扫描码 → evdev（transport 级）
  tls_openssl.cpp           # ✅ OpenSSL 3.x 客户端/服务端 provider + 服务端身份（tls 级）
  openssl_internal.hpp      # ✅ OpenSSL 内部共用声明
  device_identity_linux.cpp # ✅ 设备身份（EC P-256，0600 落盘）
  platform_caps_linux.cpp   # ✅ X11 抓屏 / VA-API 编码入口点 / XTest 扩展的真探测（探到才算有）
  capture_toolchain_*.cpp   # ✅ 依赖闸门（capture 级）
  x11_internal.hpp          # ✅ X 头的唯一入口 + 宏污染隔离
  x11_io_guard.*            # ✅ X IO 错误守卫（X server 重启不退出进程）
  display_enum.cpp          # ✅ RandR 屏表（Monitor → CRTC → 单屏三级退化）
  x11_capture.cpp           # ✅ XShm / XGetImage 抓帧（单屏指定区域），level 报 X11Shm
  encoder_openh264.cpp      # ✅ 软件 H.264（OpenH264）+ CreateVideoEncoder
  decoder_openh264.cpp      # ✅ 软件 H.264 解码（主控端回放/测试）
  frame_scaler_cpu.cpp      # ✅ CPU 缩放
  render_cpu.cpp            # ✅ CPU 渲染（NV12 → RGBA8）
  media_engine_linux.cpp    # ✅ CreateMediaEngine() 唯一导出：捕获 + 编码 + 码控 + 黑帧判据
  input_xtest.cpp           # ✅ InputBackend 实现（XTest：绝对/相对位移、按键、滚轮、文本、ReleaseAll）
  local_input_linux.cpp     # ✅ 主控端本地输入采集（本版如实返回 NotSupported）
  clipboard_stub_linux.cpp  # ✅ 剪贴板平台桩（本版如实返回 NotSupported）
  audio_backend_linux.cpp   # ✅ 麦克风/AAC 后端（本版如实返回 NotSupported）
  camera_backend_linux.cpp  # ✅ 摄像头后端（本版如实返回 NotSupported）
  av_playback_stubs_linux.cpp # ✅ 播放/外放静音桩（本版如实返回 NotSupported）
  host_instance_linux.cpp   # ✅ 宿主单实例（flock + /proc 核对）
  file_canonical_linux.cpp  # ✅ 规范路径（realpath）
  parent_watch_linux.cpp    # ✅ 宿主父进程看门狗
  user_dirs_linux.cpp       # ✅ 用户目录解析
  test 侧：
  tests/h264_encoder_test.cpp   # ✅ 编码器契约 + 解码往返画质
  tests/media_engine_test.cpp   # ✅ 档位、WGC 请求拒绝、抓帧→编码→解码 PSNR、黑帧计数、VAAPI 探测
  tests/tls_openssl_test.cpp    # ✅ TLS 客户端/服务端/身份
  tests/frame_scaler_cpu_test.cpp / viewer_cpu_test.cpp # ✅ 缩放与 CPU 渲染
  vaapi_encoder.cpp         # ⏳ 未实现（探测已就绪；无 GPU 无法验证，故意不写假实现）
```

## 剩余阻塞

- 真实捕获的结论仍要一台带 X11 交互会话与 `/dev/dri` 渲染节点的 Linux 机器（Xvfb 只证明枚举与读回）。
- Wayland 会话、pre-login 抓屏在 v1 明确后置；X11 是唯一 P0/P1 目标路径。
- `CaptureLevel` 已加 `X11Shm`（W3.4 唯一一处被允许的 `native/common` 改动）：Linux 的引擎与
  `x11_capture.cpp` 都报这一档，不再借用 `GdiDesktop`。`CaptureLadder` 的 Windows 四档语义一字未改
  （`kLastLevel` 仍是 `GdiDesktop`），所以 Linux 的引擎**不实例化** `CaptureLadder`：
  它在只有一档的平台上会尝试「切到 DxgiDuplication」这种不存在的目标，事件日志里会出现从未发生的切换。
  引擎改为调用 common 的 `BlackFrameDetector` 判黑 + `LadderPolicy.black_frames_to_fallback` 判「无级可退」。
- VA-API 编码本体：探测已能回答「这台机器有没有 H.264 编码入口点」，但**没有**实现编码；
  在有 `/dev/dri` 的机器上跑 `CreateVideoEncoder` 仍只会得到软件编码器（`QueryCaps().hardware` 恒 false，
  不谎报）。实现它需要一个能真跑 GPU 编码的环境来验证 —— 否则就是把未验证的比特打包当真能力交付。
