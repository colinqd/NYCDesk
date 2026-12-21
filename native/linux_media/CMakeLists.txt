# native/linux_media —— Linux 平台媒体层，按**外部依赖**分三级构建（W3.1）
#
#   第 1 级 transport：POSIX socket 填表（socket_linux.cpp + common 的 net_socket.cpp）
#                      + evdev 键映射（keymap_evdev.cpp + common 的 keymap.cpp）。
#                      只要 libc/pthread，任何 Linux 容器（含没装 X11 头的最小镜像）都能编能测。
#   第 1.5 级 tls    ：OpenSSL 3.x 的客户端/服务端 provider 与服务端身份（tls_openssl.cpp）
#                      + 设备身份。只依赖 libssl-dev —— 单独一级是为了让它有一条**不拖
#                      X11/libva** 的车道（NYCD-254：它藏在 capture 里时没被任何车道编译过）。
#   第 2 级 capture  ：X11 / VA-API / XTest 那一侧的入口 —— platform_caps 能力探测
#                      + 工具链闸门（证明 libX11/libXext/libXtst/libva 的头部与库真的可用）。
#
# 为什么必须分级：此前 README 用一句 BLOCKED 盖住了整个目录，于是一个**已经能跑通**的
# socket 套件也被挡在 CI 门外，Linux 传输层只能靠人临时开 WSL 验一次。几级的差别只有
# 外部依赖，所以开关也按依赖切：缺 X11 头的机器照样该守住 transport 与 tls 级。
#
# 为什么是独立工程（与 native/win_media 同理）：
#   native/ 顶层工程是「平台无关 + MinGW 单测」口径；这里必须是 Linux 上的 GCC/Clang，
#   两者的告警档位和系统头完全不同（例如 winsock2.h 与 sys/socket.h 互斥）。
#
# 开关默认值的取舍：
#   * NYCDESK_LINUX_MEDIA 默认 OFF —— 顶层 native/ 构建是 MinGW 口径，平台层从不进那条
#     构建；在 Windows 机上打开只会 FATAL。要保持「一条命令建 common」的现状，默认必须 OFF。
#     MEDIA=ON 时第 1.5 级（tls）自动包含：capture 级要用它。
#   * NYCDESK_LINUX_TLS 默认 OFF —— 只想验 TLS 时单独打开（不建 capture，也就不需要 X11）。
#   * NYCDESK_LINUX_CAPTURE 默认 OFF —— capture 级在真实实现落地（W3.8）前只有探测骨架，
#     而它要求 libva-dev 等开发包；默认关掉，`LIBVA 缺失` 就不会打断只想验 transport 的机器。
#     CI 用容器显式打开（依赖由镜像保证），核心 Linux 桌面开发机也同样显式打开。
#
# 用法（Linux，或 WSL2/Docker）：
#   cmake -S native/linux_media -B build/linux_media -G Ninja \
#         -DNYCDESK_LINUX_MEDIA=ON [-DNYCDESK_LINUX_CAPTURE=ON] [DNYCDESK_LINUX_TLS 自动 ON]
#   cmake --build build/linux_media
#   ctest --test-dir build/linux_media --output-on-failure
#   只验 TLS：-DNYCDESK_LINUX_TLS=ON（MEDIA/CAPTURE 都 OFF，只需要 libssl-dev）
# 容器内一条命令见 README「容器」一节（container/run-ci.sh 与 container/run-tls-ci.sh）。

cmake_minimum_required(VERSION 3.20)

# 作为独立工程时自己声明 project()；被别的工程 add_subdirectory 时沿用上层。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(nycdesk_linux_media LANGUAGES CXX)
endif()

option(NYCDESK_LINUX_MEDIA "构建 Linux 平台媒体层（仅 Linux + GCC/Clang）" OFF)
option(NYCDESK_LINUX_CAPTURE "额外构建 X11/VA-API/XTest 级（需要 X11 与 libva 开发包）" OFF)
# 第 1.5 级：TLS（OpenSSL）与设备身份。拆出来的理由只有一个 —— **它必须有自己的车道**：
# 这一级只依赖 libssl-dev，而 capture 级还拖 X11/libva/openh264。放在 capture 里时
# `tls_openssl.cpp` 不在任何车道被编译，NYCD-254 那个「只比 SPKI 不验签发」的 P0 因此活了很久。
# MEDIA=ON 时自动带上本机（capture 需要它），也可以只用 -DNYCDESK_LINUX_TLS=ON 单独建。
option(NYCDESK_LINUX_TLS "构建 OpenSSL TLS 级（只需 libssl-dev，供 tls 车道使用）" OFF)

if(NOT NYCDESK_LINUX_MEDIA AND NOT NYCDESK_LINUX_TLS)
  message(STATUS "NYCDESK_LINUX_MEDIA=OFF 且 NYCDESK_LINUX_TLS=OFF → 跳过 native/linux_media（默认不构建）")
  return()
endif()

if(NYCDESK_LINUX_CAPTURE AND NOT NYCDESK_LINUX_MEDIA)
  message(FATAL_ERROR
    "NYCDESK_LINUX_CAPTURE=ON 需要 NYCDESK_LINUX_MEDIA=ON：capture 级用的是 transport 级的 socket 实现。"
    "只想验 TLS 请用 -DNYCDESK_LINUX_TLS=ON（capture 保持 OFF）。")
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR
    "native/linux_media 只能在 Linux 上构建：当前 CMAKE_SYSTEM_NAME=${CMAKE_SYSTEM_NAME}，"
    "但 -DNYCDESK_LINUX_MEDIA=ON 要求 POSIX socket 与本机 Linux 工具链。"
    "请在 Linux 主机或 WSL2 内配置，Windows 侧请保持默认 OFF。")
endif()

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  message(FATAL_ERROR "native/linux_media 只支持 GCC/Clang（当前 ${CMAKE_CXX_COMPILER_ID}）")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "构建类型（默认 Release）" FORCE)
endif()

set(NYCDESK_COMMON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common")
set(NYCDESK_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/native")
set(NYCDESK_COMMON_INCLUDE "${NYCDESK_COMMON_DIR}/include")

# 作为子工程被 native/host 构建时，父工程会先 add_subdirectory(native/common)，
# 于是这里可以直接链接 nycdesk_common；独立构建（本工程自己的 CI 容器）时没有那个目标，
# 就把需要的那几个 common 源文件编进本工程的库。
# 为什么不能两边都编：同一个符号出现在两个静态库里，链接器会在「另一个符号也被需要」时
# 报重复定义 —— 那种错误只在特定链接顺序下出现，比直接约定清楚要贵得多。
if(TARGET nycdesk_common)
  set(NYCDESK_LINUX_COMMON_LIB nycdesk_common)
else()
  set(NYCDESK_LINUX_COMMON_LIB "")
endif()

# 零告警是硬要求：-Werror 不能关，否则平台层的告警会随构建日志一起被忽略。
set(NYCDESK_LINUX_FLAGS -Wall -Wextra -Wpedantic -Werror)

enable_testing()

# ---------------------------------------------------------------------------
# 第 1 级：transport（无外部依赖）
# ---------------------------------------------------------------------------
# keymap.cpp 来自 native/common：本文件的合法性校验必须复用
# input::ValidateScanCode（唯一权威），不能在这里复制一份位运算。
set(NYCDESK_LINUX_TRANSPORT_COMMON
  # 传输契约的唯一实现（与 Winsock 侧共用一份）：socket_linux.cpp 只是 net_platform.hpp 的表。
  ${NYCDESK_COMMON_DIR}/src/transport/net_socket.cpp
  # getaddrinfo 骨架（与 Winsock 侧同一份）：socket_linux.cpp 只填 socket/bind/connect。
  ${NYCDESK_COMMON_DIR}/src/transport/net_bsd.cpp
  ${NYCDESK_COMMON_DIR}/src/input/keymap.cpp
)
if(NYCDESK_LINUX_COMMON_LIB)
  set(NYCDESK_LINUX_TRANSPORT_COMMON "")
endif()
add_library(nycdesk_linux_transport STATIC
  socket_linux.cpp
  ${NYCDESK_LINUX_TRANSPORT_COMMON}
  keymap_evdev.cpp
)
target_include_directories(nycdesk_linux_transport
  PUBLIC ${NYCDESK_COMMON_INCLUDE}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_options(nycdesk_linux_transport PRIVATE ${NYCDESK_LINUX_FLAGS})

# 期望值来自 Linux input-event-codes.h 与 net.hpp 契约；用例只依赖 127.0.0.1，
# 不需要 X server / VA-API 设备，所以在最小容器里也能完整跑。
add_executable(linux_media_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  tests/keymap_evdev_test.cpp
  tests/socket_linux_test.cpp
)
target_include_directories(linux_media_tests
  PRIVATE
    ${NYCDESK_TEST_DIR}
    ${NYCDESK_COMMON_INCLUDE}
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_options(linux_media_tests PRIVATE ${NYCDESK_LINUX_FLAGS})
target_link_libraries(linux_media_tests PRIVATE nycdesk_linux_transport)
if(NYCDESK_LINUX_COMMON_LIB)
  # net_socket.cpp / keymap.cpp 在 nycdesk_common 里（作为子工程构建时）：
  # 传输级用例要的是这两个实现，不是整层 common。
  target_link_libraries(linux_media_tests PRIVATE ${NYCDESK_LINUX_COMMON_LIB})
endif()

add_test(NAME keymap_evdev COMMAND linux_media_tests --filter=keymap_evdev)
add_test(NAME socket_linux COMMAND linux_media_tests --filter=socket_linux)
add_test(NAME linux_media_transport_all_suites COMMAND linux_media_tests)

# ---------------------------------------------------------------------------
# 第 1.5 级：tls（OpenSSL；MEDIA=ON 时也自动包含，capture 级要用它）
# ---------------------------------------------------------------------------
# 为什么单独一级而不是塞进 capture：TLS 代码只依赖 libssl-dev，capture 还要 X11/libva/openh264。
# 两级混在一起时「缺 X11 头」会连带让 TLS 一行都编不到 —— 2026-12 之前就是这样，
# `tls_openssl.cpp` 不在任何 CI 车道里被编译，NYCD-254 的 P0 因此没人看见（见车道 linux-media-tls）。
if(NYCDESK_LINUX_TLS OR NYCDESK_LINUX_MEDIA)
  find_package(OpenSSL REQUIRED)

  # 独立构建时把需要的 common 源文件编进本库（与 transport/capture 同一条规则，理由见上）。
  set(NYCDESK_LINUX_TLS_COMMON
    # 持久身份文件（NYCD-171）：路径/原子写/删除 + 它依赖的原子写与系统 CSPRNG。
    ${NYCDESK_COMMON_DIR}/src/transport/stored_identity_file.cpp
    ${NYCDESK_COMMON_DIR}/src/crypto/secure_file.cpp
    ${NYCDESK_COMMON_DIR}/src/crypto/random.cpp
  )
  if(NYCDESK_LINUX_COMMON_LIB)
    set(NYCDESK_LINUX_TLS_COMMON "")
  endif()

  add_library(nycdesk_linux_tls STATIC
    tls_openssl.cpp
    device_identity_linux.cpp
    ${NYCDESK_LINUX_TLS_COMMON}
  )
  target_include_directories(nycdesk_linux_tls
    PUBLIC ${NYCDESK_COMMON_INCLUDE}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
  )
  target_compile_options(nycdesk_linux_tls PRIVATE ${NYCDESK_LINUX_FLAGS})
  # transport 是 PUBLIC：TLS 的 Socket 抽象就是它填的表。
  target_link_libraries(nycdesk_linux_tls PUBLIC nycdesk_linux_transport OpenSSL::SSL OpenSSL::Crypto)
  if(NYCDESK_LINUX_COMMON_LIB)
    target_link_libraries(nycdesk_linux_tls PUBLIC ${NYCDESK_LINUX_COMMON_LIB})
  endif()

  add_executable(linux_media_tls_tests
    ${NYCDESK_TEST_DIR}/run_tests.cpp
    tests/tls_openssl_test.cpp
  )
  target_include_directories(linux_media_tls_tests
    PRIVATE
      ${NYCDESK_TEST_DIR}
      ${NYCDESK_COMMON_INCLUDE}
      ${CMAKE_CURRENT_SOURCE_DIR}
  )
  target_compile_options(linux_media_tls_tests PRIVATE ${NYCDESK_LINUX_FLAGS})
  target_link_libraries(linux_media_tls_tests PRIVATE nycdesk_linux_tls)

  # 三个粒度：按套件名过滤（便于抓单条红）、整条 TLS 过滤（tls_ 前缀，含票据用例）、全跑。
  # 用例名逐条核对由 `python tools/ci/tls_cases.py` 做 —— 只报 ctest 的 "N passed" 不够：
  # 用例被摘掉时数字会变小但仍然"全绿"（「绿但没跑」，见 CREW）。
  add_test(NAME tls_openssl COMMAND linux_media_tls_tests --filter=tls_openssl)
  add_test(NAME tls_server COMMAND linux_media_tls_tests --filter=tls_server)
  add_test(NAME tls_all COMMAND linux_media_tls_tests --filter=tls_)
  add_test(NAME linux_media_tls_all_suites COMMAND linux_media_tls_tests)
endif()

# ---------------------------------------------------------------------------
# 第 2 级：capture（X11 + libva，仅 NYCDESK_LINUX_CAPTURE=ON）
# ---------------------------------------------------------------------------
# 关掉这一级时 transport 级仍完整可编可测 —— 这正是「拆开 BLOCKED」要的效果：
# 「X11 头缺失」不再是「Linux 传输层不可验证」的同义词。
if(NYCDESK_LINUX_CAPTURE)
  # Xext 给 XShm，Xtst 给 XTest：两个都是 P2 捕获/注入的必备扩展，缺一个就 FATAL，
  # 不降级成「编个探测骨架但永远 NotSupported」——那正是旧 BLOCKED 状态的问题。
  # 刻意不用 COMPONENTS：FindX11 在 3.22 里对组件不填 *_FOUND 变量，
  # 而 X11_Xext_LIB / X11_Xtst_LIB / X11_XShm_INCLUDE_PATH 是稳的，直接查它们。
  find_package(X11 REQUIRED)
  if(NOT X11_Xext_LIB OR NOT X11_Xtst_LIB OR NOT X11_XShm_INCLUDE_PATH)
    message(FATAL_ERROR
      "capture 级缺 X11 扩展开发包：XShm 在 libxext-dev，XTest 在 libxtst-dev。"
      "只验 transport 级请把 -DNYCDESK_LINUX_CAPTURE 置 OFF。")
  endif()
  # RandR 是屏表的唯一数据源（display_enum.cpp），捕获得知「抓哪一块」也靠它。
  # 缺 libxrandr-dev 时同样是配置期 FATAL，理由与上面一致：不降级成「只有一块屏」的假能力。
  if(NOT X11_Xrandr_LIB)
    message(FATAL_ERROR
      "capture 级缺 libxrandr-dev：display_enum.cpp 用 RandR 枚举屏表，没有它只能报一块屏。"
      "只验 transport 级请把 -DNYCDESK_LINUX_CAPTURE 置 OFF。")
  endif()

  # CMake 没有 FindVA 模块，libva 只发 pkg-config。libva>=1.0 是 VA-API 的稳定 ABI 基线。
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(NYCDESK_LIBVA REQUIRED IMPORTED_TARGET libva>=1.0)
  # vaGetDisplayDRM 在 libva-drm 里（libva 本体只有 vaGetDisplay(X11/Wayland)）。
  # 编码能力探测必须走渲染节点：它不该依赖「有没有 DISPLAY」，容器里的 CI 没有 X 也要能判。
  pkg_check_modules(NYCDESK_LIBVA_DRM REQUIRED IMPORTED_TARGET libva-drm>=1.0)

  # TLS（宿主的会话通道与信令客户端都走 transport::CreateTlsProvider /
  # CreateTlsServerIdentity）由第 1.5 级提供：`OpenSSL::*` 在那里 find_package，
  # 这里只链接 `nycdesk_linux_tls`（见下面 target_link_libraries）。

  # 软件 H.264：OpenH264（BSD）。为什么不是 x264（GPL）见 encoder_openh264.hpp。
  #
  # 常规路径走 pkg-config（容器/系统包）。NYCDESK_OPENH264_ROOT 给「库装在私有前缀里」的
  # 开发机用：本机没有 root、`dpkg -x` 解出来的树就是这个形态，没有这条就没有任何办法
  # 在没有 Docker CLI 的机器上验证编码器。
  if(NYCDESK_OPENH264_ROOT)
    find_path(NYCDESK_OPENH264_INCLUDE_DIR wels/codec_api.h
      PATHS "${NYCDESK_OPENH264_ROOT}/include" NO_DEFAULT_PATH)
    find_library(NYCDESK_OPENH264_LIBRARY openh264
      PATHS "${NYCDESK_OPENH264_ROOT}/lib" "${NYCDESK_OPENH264_ROOT}/lib/x86_64-linux-gnu"
      NO_DEFAULT_PATH)
    if(NOT NYCDESK_OPENH264_INCLUDE_DIR OR NOT NYCDESK_OPENH264_LIBRARY)
      message(FATAL_ERROR
        "NYCDESK_OPENH264_ROOT=${NYCDESK_OPENH264_ROOT} 下找不到 wels/codec_api.h 或 libopenh264。"
        "要么装 libopenh264-dev，要么把该变量指到解包后的 /usr 前缀。")
    endif()
    add_library(nycdesk_openh264 INTERFACE)
    target_include_directories(nycdesk_openh264 INTERFACE "${NYCDESK_OPENH264_INCLUDE_DIR}")
    target_link_libraries(nycdesk_openh264 INTERFACE "${NYCDESK_OPENH264_LIBRARY}")
    message(STATUS "linux_media/openh264: prefix ${NYCDESK_OPENH264_ROOT}")
  else()
    pkg_check_modules(NYCDESK_OPENH264 REQUIRED IMPORTED_TARGET openh264>=1.6)
    add_library(nycdesk_openh264 INTERFACE)
    target_link_libraries(nycdesk_openh264 INTERFACE PkgConfig::NYCDESK_OPENH264)
    message(STATUS "linux_media/openh264: ${NYCDESK_OPENH264_VERSION}")
  endif()

  # 需要编进来的 common 源文件（独立构建时）。这些与 nycdesk_common 里的是同一批文件：
  # 有 nycdesk_common 目标时链接它、这里清空，避免同一符号被两个静态库各编一份。
  set(NYCDESK_LINUX_CAPTURE_COMMON
    ${NYCDESK_COMMON_DIR}/src/clock.cpp
    ${NYCDESK_COMMON_DIR}/src/media/bgra_to_nv12.cpp
    # NV12 → RGBA8：Linux 的 CPU 渲染路径用（Flutter 的图像管线只吃 RGBA8888）。
    ${NYCDESK_COMMON_DIR}/src/media/nv12_to_rgba.cpp
    ${NYCDESK_COMMON_DIR}/src/media/quality.cpp
    # 判黑（BlackFrameDetector）与「黑到什么程度算故障」的阈值（LadderPolicy）都在 common；
    # 这里只链它们，不复制判据。annexb 是纯头文件，不需要源文件。
    ${NYCDESK_COMMON_DIR}/src/black_frame.cpp
    # CaptureLevelName（"x11_shm" 这类级别名）的唯一实现在这里 —— 日志与指标要读它，
    # 平台层不许再写一份名字表（两份名字表迟早有一个是旧的）。
    ${NYCDESK_COMMON_DIR}/src/capture_ladder.cpp
    # 注入要按「目标屏」把归一坐标落到物理像素：那是 common 的 DisplayMap（与 Windows 同一份）。
    ${NYCDESK_COMMON_DIR}/src/display_map.cpp
    # 持久身份文件（NYCD-171）：路径/原子写/删除 + 它依赖的原子写与系统 CSPRNG。
    # 只给**独立构建**（没有 nycdesk_common 目标时）；作为子工程构建时链接 common，同一符号
    # 不能再编一份（见本文件开头的说明）。
    ${NYCDESK_COMMON_DIR}/src/transport/stored_identity_file.cpp
    ${NYCDESK_COMMON_DIR}/src/crypto/secure_file.cpp
    ${NYCDESK_COMMON_DIR}/src/crypto/random.cpp
    # 文件管理器（schema_rev 30）：远端浏览的路径边界与分页（与 Windows 同一份实现）。
    ${NYCDESK_COMMON_DIR}/src/session/file_browse.cpp
  )
  if(NYCDESK_LINUX_COMMON_LIB)
    set(NYCDESK_LINUX_CAPTURE_COMMON "")
  endif()

  add_library(nycdesk_linux_capture STATIC
    platform_caps_linux.cpp
    capture_toolchain_linux.cpp
    # W3.3：RandR 屏表 + X11 捕获。两者的坐标语义只有一个出口 —— common 的 DisplayMap；
    # 这里只产「根窗口里的矩形」和「主屏原点为基准的像素矩形」。
    display_enum.cpp
    # X 连接死掉时不让 Xlib 把整个进程带走（X server 重启/消失，见 x11_io_guard.hpp）。
    x11_io_guard.cpp
    x11_capture.cpp
    # W3.8：XTest 注入后端（被控端把键鼠真正打进 X server）。
    input_xtest.cpp
    # W3.4：软件 H.264 编码器 + 引擎装配。编码器放这一级是因为它和捕获一样属于
    # 「需要第三方开发包」的那一半；transport 级必须保持零依赖。
    encoder_openh264.cpp
    media_engine_linux.cpp
    # 降规格 / 可视区裁剪：X11 没有 GDI StretchDIBits 的等价调用，缩放在本层用 CPU 做。
    frame_scaler_cpu.cpp
    # 帧时间戳、色彩转换、判黑与级别名都来自 common（见上面 NYCDESK_LINUX_CAPTURE_COMMON）。
    ${NYCDESK_LINUX_CAPTURE_COMMON}
    # 主控端一侧：软件 H.264 解码、CPU 渲染器、本地输入采集（后者如实 NotSupported）。
    decoder_openh264.cpp
    render_cpu.cpp
    local_input_linux.cpp
    # 被控端摄像头：v4l2 未接，如实 NotSupported（同 local_input_linux.cpp 的处理口径）。
    # 这一份不是可选件：host/main.cpp 无条件调 CreateCameraBackend，缺了它 Linux 宿主链接不过。
    camera_backend_linux.cpp
    # schema_rev 24（NYCD-154）：麦克风。PulseAudio/PipeWire 未接 —— 如实 NotSupported。
    audio_backend_linux.cpp
    # schema_rev 29（COL-255）：主控端播放 + 被控端外放静音。都未接 —— 如实 NotSupported；
    # 两份实现合在一个文件里（同一份语义只能写一次）。
    av_playback_stubs_linux.cpp
    # schema_rev 34（NYCD-328）：剪贴板。X11/Wayland 都未接 —— 如实 NotSupported。
    # 单独一个文件：X11 的 XConvertSelection 是异步的，将来接的时候要自带事件循环，
    # 与音频桩没有任何共同点。
    clipboard_stub_linux.cpp
    # TLS（客户端 provider + 服务端 provider + 服务端身份）与设备身份不在本目标里：
    # 它们是第 1.5 级的 `nycdesk_linux_tls`，宿主链接它（见下面的 target_link_libraries）。
    # 宿主单实例（flock + 记录 + 进程核对）：与 Windows 版同一套语义。
    host_instance_linux.cpp
    # 生命周期归属（父进程消失 → 宿主收工）：Windows 是等句柄，这里是轮询 /proc 的创建时刻。
    parent_watch_linux.cpp
    # 本用户标准目录（下载目录/主目录）：文件互传的默认落盘位置与远端浏览的默认根。
    user_dirs_linux.cpp
    # 规范路径（realpath）：与 Windows 版同一份契约，越界判定必须问 OS。
    file_canonical_linux.cpp
  )
  target_include_directories(nycdesk_linux_capture
    PUBLIC ${NYCDESK_COMMON_INCLUDE}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
  )
  # transport 级提供 keymap_evdev（set-1 扫描码 → evdev 键码）：注入必须复用它，
  # 不能在这里再抄一张表（两张表迟早有一张是旧的）。
  target_link_libraries(nycdesk_linux_capture
    PRIVATE X11::X11 X11::Xext X11::Xtst X11::Xrandr PkgConfig::NYCDESK_LIBVA
            PkgConfig::NYCDESK_LIBVA_DRM nycdesk_openh264 nycdesk_linux_transport
            nycdesk_linux_tls
  )
  if(NYCDESK_LINUX_COMMON_LIB)
    target_link_libraries(nycdesk_linux_capture PRIVATE ${NYCDESK_LINUX_COMMON_LIB})
  endif()
  if(NYCDESK_LINUX_COMMON_LIB)
    # 传输层与 common 是**互相引用**的（net_socket.cpp 调 PlatformNet，平台表在
    # socket_linux.cpp；keymap.cpp 在 common、keymap_evdev.cpp 在这里）。PUBLIC 声明
    # 让 CMake 在链接行上按依赖重复排列，否则纯静态链接会出现「符号明明存在却 undefined」。
    target_link_libraries(nycdesk_linux_transport PUBLIC ${NYCDESK_LINUX_COMMON_LIB})
  endif()
  target_compile_options(nycdesk_linux_capture PRIVATE ${NYCDESK_LINUX_FLAGS})

  add_executable(linux_media_capture_tests
    ${NYCDESK_TEST_DIR}/run_tests.cpp
    tests/platform_caps_test.cpp
    tests/capture_toolchain_test.cpp
    tests/x11_display_test.cpp
    tests/x11_capture_test.cpp
    tests/xtest_backend_test.cpp
    tests/viewer_cpu_test.cpp
    tests/h264_encoder_test.cpp
    tests/media_engine_test.cpp
    tests/frame_scaler_cpu_test.cpp
    ${NYCDESK_TEST_DIR}/socket_loopback_test.cpp
    tests/x11_test_env.cpp
  )
  target_include_directories(linux_media_capture_tests
    PRIVATE
      ${NYCDESK_TEST_DIR}
      ${NYCDESK_COMMON_INCLUDE}
      ${CMAKE_CURRENT_SOURCE_DIR}
  )
  target_compile_options(linux_media_capture_tests PRIVATE ${NYCDESK_LINUX_FLAGS})
  # 用例自己开 X 连接、用 RandR SetMonitor 搭双屏，所以测试可执行文件也要链 X11/RandR/Xext。
  target_link_libraries(linux_media_capture_tests
    PRIVATE nycdesk_linux_capture X11::X11 X11::Xext X11::Xrandr nycdesk_openh264
  )

  add_test(NAME platform_caps COMMAND linux_media_capture_tests --filter=platform_caps)
  add_test(NAME capture_toolchain COMMAND linux_media_capture_tests --filter=capture_toolchain)
  # x11_display / x11_capture 需要活的 X server（Xvfb 亦可）。没有 DISPLAY 时用例自己跳过并打印原因；
  # run-ci.sh 会设 NYCDESK_REQUIRE_X11=1，把「跳过」当失败 —— CI 里不许出现「绿但没跑」。
  add_test(NAME x11_display COMMAND linux_media_capture_tests --filter=x11_display)
  add_test(NAME x11_capture COMMAND linux_media_capture_tests --filter=x11_capture)
  # 注入同样需要活的 X server（XTest 是 X 扩展），跳过口径与 x11_capture 一致。
  add_test(NAME xtest COMMAND linux_media_capture_tests --filter=xtest)
  # TLS 用例在第 1.5 级（`linux_media_tls_tests`）：它不需要 X server，也就不该挂在
  # 「要 Xvfb 才有意义」的车道里（挂在这里时，缺 X11 头的机器连编都编不到）。
  # 解码 + CPU 渲染：不需要 X server，合成输入。
  add_test(NAME viewer_cpu COMMAND linux_media_capture_tests --filter=viewer_cpu)
  # W3.4：h264_encoder 不需要 X（合成输入），media_engine 需要活的 X server。
  add_test(NAME h264_encoder COMMAND linux_media_capture_tests --filter=h264_encoder)
  add_test(NAME media_engine COMMAND linux_media_capture_tests --filter=media_engine)
  # frame_scaler_cpu：纯 CPU 合成输入，不需要 X server（1:1 直出的逐字节正确性在这里守）。
  add_test(NAME frame_scaler_cpu COMMAND linux_media_capture_tests --filter=frame_scaler_cpu)
  add_test(NAME linux_media_capture_all_suites COMMAND linux_media_capture_tests)

  message(STATUS "linux_media/capture: X11 ${X11_INCLUDE_DIR} / libva ${NYCDESK_LIBVA_VERSION}")
else()
  message(STATUS "NYCDESK_LINUX_CAPTURE=OFF → 只构建 transport 级（X11/VAAPI/XTest 级不参与）")
endif()

message(STATUS "linux_media: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} / ${CMAKE_BUILD_TYPE}")
