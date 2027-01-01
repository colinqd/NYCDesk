# native/win_media —— Windows 平台媒体层（WGC / DXGI / GDI 捕获 + SendInput 注入）
#
# 为什么是一个**独立工程**，而不是 native/CMakeLists.txt 的子目录：
#   native/ 顶层工程用 GCC/MinGW 口径（-Wall -Wextra -Wpedantic [-Werror]）构建 common 与单测，
#   而这里必须是 MSVC（WGC 要 Windows SDK 的 ABI 头 + windowsapp.lib）。两者混在一个工程里，
#   任何一方改编译选项都会打到另一方 —— 典型事故：cl 把 `-Wall` 解释成 `/Wall`（全量告警），
#   一旦再叠 `/WX`，common 里 GCC 认为完全正常的代码会全变成错误。
#   所以本工程独立，由 tools/build/build_win_media.sh 构建，且**默认 OFF**：
#   谁都不会因为敲了一次 `cmake -S native` 就把 MSVC 依赖拖进 MinGW 构建。
#
# 用法（仓库根执行）：
#   bash tools/build/build_win_media.sh
# 或手动：
#   cmake -S native/win_media -B build/win_media -G Ninja \
#         -DNYCDESK_WIN_MEDIA=ON -DCMAKE_BUILD_TYPE=Release
#   cmake --build build/win_media

cmake_minimum_required(VERSION 3.20)

# 作为独立工程时自己声明 project()；被别的工程 add_subdirectory 时沿用上层。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(nycdesk_win_media LANGUAGES CXX)
endif()

option(NYCDESK_WIN_MEDIA "构建 Windows 平台媒体层（仅 MSVC + Windows SDK 10）" OFF)
if(NOT NYCDESK_WIN_MEDIA)
  message(STATUS "NYCDESK_WIN_MEDIA=OFF → 跳过 native/win_media（默认不构建，避免污染 MinGW 工程）")
  return()
endif()

if(NOT MSVC)
  message(FATAL_ERROR
    "native/win_media 只能用 MSVC 构建：WGC 需要 Windows SDK 10 的 ABI 头"
    "（windows.graphics.capture.h / *.interop.h）与 windowsapp.lib。"
    "MinGW 没有这些头，也不该有 —— 平台层的捕获实现按平台选编译器是正常做法。")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "native/win_media 只支持 x64（WGC 的帧池与 DXGI 复制在 32 位下行为不同，本交付不覆盖）")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "构建类型（默认 Release）" FORCE)
endif()

set(NYCDESK_COMMON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common")
set(NYCDESK_PROBE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/hil/gcad0/probe")
set(NYCDESK_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/native")
set(NYCDESK_COMMON_INCLUDE "${NYCDESK_COMMON_DIR}/include")

# 平台代码与探针统一的口径：
#   /W4        四级告警（MSVC 的「认真」档）
#   /WX        告警即错误（零告警是硬要求，不能靠人肉看日志）
#   /permissive- 严格标准一致性（避免 MSVC 私有扩展悄悄通过）
#   /utf-8     源文件是 UTF-8 无 BOM；中文注释在 GBK 代码页(936)下会报 C4819 并直接 /WX 失败
#   /EHsc      WRL 的 ComPtr 与 std::vector 需要标准异常模型
set(NYCDESK_MSVC_FLAGS /W4 /WX /permissive- /utf-8 /EHsc)

# ---------------------------------------------------------------------------
# 公共逻辑库（只编 black_frame.cpp + json/json.cpp）
# ---------------------------------------------------------------------------
# 探针需要「非黑像素比 / 平均 luma」，这是 native/common 的既有实现
# （native/common/src/black_frame.cpp，带单测）。黑帧判定**绝不能**在平台层或探针里重写：
# 两份阈值口径必然漂移，而「远程画面是不是黑的」正是 G0 的判据本身。
# json.cpp 也要编进来：它是**产品代码**（P1-2 的协议编解码依赖它），而发布构建走 MSVC，
# 只在 MinGW 上验过等于没验——/W4 /WX 下的告警口径和 g++ 不是一套。
# 其余 common 文件（阶梯/会话/装配）与平台层无关，平台层只用头文件里的类型，故不编进来。
add_library(nycdesk_common STATIC
  ${NYCDESK_COMMON_DIR}/src/black_frame.cpp
  ${NYCDESK_COMMON_DIR}/src/json/json.cpp
  # 崩溃取证的命令行传参（UTF-16 ↔ 十六进制）：同一份实现要进发布构建，理由见头文件。
  ${NYCDESK_COMMON_DIR}/src/platform/utf16_hex.cpp
  ${NYCDESK_COMMON_DIR}/src/log/event.cpp
  # P1-3 起加入：传输层与两个 runner 是**产品代码**，发布构建走 MSVC，
  # 只在 MinGW 上验过等于没验（/W4 与 -Wall 不是一套告警）。
  ${NYCDESK_COMMON_DIR}/src/clock.cpp
  # 显式清零：peer_session 处理 unlock 口令后要抹掉 wire 缓冲里的明文。
  ${NYCDESK_COMMON_DIR}/src/zeroize.cpp
  # 多屏：坐标映射与屏表拼装都是纯逻辑，但注入后端（input_win.cpp）要用它们，
  # 所以 MSVC 这份清单也必须编进来 —— 之前漏编 display_map.cpp，映射在发布构建里根本不存在。
  ${NYCDESK_COMMON_DIR}/src/display_map.cpp
  ${NYCDESK_COMMON_DIR}/src/display_wire.cpp
  ${NYCDESK_COMMON_DIR}/src/transport/framing.cpp
  ${NYCDESK_COMMON_DIR}/src/transport/channel.cpp
  # 分级发送队列：host/client 两个薄壳的发送路径都经过它，少这一行就是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/transport/send_queue.cpp
  ${NYCDESK_COMMON_DIR}/src/transport/session_tls.cpp
  # 持久身份文件的路径/落盘/删除（NYCD-171）：宿主两个平台共用，少这行就是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/transport/stored_identity_file.cpp
  # 传输契约的唯一实现：OpenListener/Dial/Socket/Listener 的契约逻辑（与 Linux 共用一份），
  # 平台侧只填 net_platform.hpp 的那张表（socket_win.cpp）。
  ${NYCDESK_COMMON_DIR}/src/transport/net_socket.cpp
  # getaddrinfo 骨架（与 POSIX 侧同一份实现）：socket_win.cpp 的 ListenTcp/ConnectTcp 调它。
  # 少这一行就是 LNK2019 —— MinGW 那套 CMake 收进 nycdesk_common 了，这份清单是手写的。
  ${NYCDESK_COMMON_DIR}/src/transport/net_bsd.cpp
  # UDP 打洞（schema_rev 23）：端点契约 / STUN 编解码 / 可靠流 / 打洞状态机。
  # 宿主与主控端都要用，且 MinGW 的 common 清单与 MSVC 这份手写清单必须同步，
  # 否则表现是 MSVC 全量构建才炸 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/transport/udp_socket.cpp
  ${NYCDESK_COMMON_DIR}/src/transport/stun.cpp
  ${NYCDESK_COMMON_DIR}/src/transport/udp_stream.cpp
  ${NYCDESK_COMMON_DIR}/src/transport/udp_punch.cpp
  # 会话路径（UDP 这一级）：打洞结果 → 可读原因 → 回退标志 → 会话 TLS 入口。
  ${NYCDESK_COMMON_DIR}/src/session/p2p_path.cpp
  # 打洞接线（NYCD-158）：信令交换 → STUN → 打洞 → 交出通道。两端共用的那一份。
  ${NYCDESK_COMMON_DIR}/src/session/p2p_wiring.cpp
  ${NYCDESK_COMMON_DIR}/src/fault_backoff.cpp
  # 捕获重探策略：锁屏→解锁后同一级重建永远不成立，宿主据此从头再探阶梯（NYCD-322）。
  ${NYCDESK_COMMON_DIR}/src/capture_reselect.cpp
  # host_settings：被控端自设配对码的本地存储。host 的主壳直接调它，
  # 少这一行就是 LNK2019（MinGW 那套收在 native/common 的清单里，这份是手写的）。
  ${NYCDESK_COMMON_DIR}/src/host_settings.cpp
  ${NYCDESK_COMMON_DIR}/src/session/host_runner.cpp
  # 宿主「等一条会话」与启动闸门（NYCD-372）：从 host_runner.cpp 拆出的第一个 TU。
  ${NYCDESK_COMMON_DIR}/src/session/host_session_acquire.cpp
  # 长驻会话循环（--serve）与看门狗（NYCD-372）：从 host_runner.cpp 拆出的两个 TU。
  ${NYCDESK_COMMON_DIR}/src/session/host_serve.cpp
  ${NYCDESK_COMMON_DIR}/src/session/host_watchdog.cpp
  # 宿主视频泵（NYCD-372）：从 host_runner.cpp 拆出的最大一块。
  ${NYCDESK_COMMON_DIR}/src/session/host_video_pipeline.cpp
  # 宿主媒体流（NYCD-372）：摄像头/麦克风，从 host_runner.cpp 拆出。
  ${NYCDESK_COMMON_DIR}/src/session/host_media_streams.cpp
  # 宿主文件互传与剪贴板（NYCD-372）：从 host_runner.cpp 拆出。
  ${NYCDESK_COMMON_DIR}/src/session/host_file_session.cpp
  # R-17 起：背压/丢帧的纯计算在 session/backpressure.cpp（两端各自的判定同源）。
  ${NYCDESK_COMMON_DIR}/src/session/backpressure.cpp
  ${NYCDESK_COMMON_DIR}/src/session/relay_grant.cpp
  ${NYCDESK_COMMON_DIR}/src/session/client_runner.cpp
  ${NYCDESK_COMMON_DIR}/src/session/receive_budget.cpp
  ${NYCDESK_COMMON_DIR}/src/session/peer_session.cpp
  # schema_rev 12：锁屏/隐私遮罩的会话级状态机（平台后端由 host 壳注入）。
  ${NYCDESK_COMMON_DIR}/src/session/session_control.cpp
  # 功能 2（自动解锁）的触发策略：host 壳直接调它，少这行就是 MSVC 上的 LNK2019
  # （common_sync 门禁盯的正是「MinGW 绿、发布构建炸」）。
  ${NYCDESK_COMMON_DIR}/src/session/auto_unlock.cpp
  # schema_rev 29（COL-255）：被控端外放静音的协议翻译。host 壳直接调它，少这行就是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/session/host_mute.cpp
  # schema_rev 29（COL-255）：主控端播放的抖动缓冲与状态机（FFI 与用例都链它们）。
  ${NYCDESK_COMMON_DIR}/src/media/audio_jitter.cpp
  ${NYCDESK_COMMON_DIR}/src/session/audio_client.cpp
  ${NYCDESK_COMMON_DIR}/src/session/srp_handshake.cpp
  # 双向文件互传（schema_rev 21）：两个薄壳的 --send-file/--recv-dir 直接链它。
  ${NYCDESK_COMMON_DIR}/src/session/file_transfer.cpp
  ${NYCDESK_COMMON_DIR}/src/session/file_transfer_client.cpp
  # 文件管理器（schema_rev 30）：远端浏览的路径边界与分页。host 壳的 file_list/file_get
  # 直接链它，少这行就是 MSVC 上的 LNK2019（MinGW 那套编的是 nycdesk_common，发现不了）。
  ${NYCDESK_COMMON_DIR}/src/session/file_browse.cpp
  ${NYCDESK_COMMON_DIR}/src/session/file_manager.cpp
  ${NYCDESK_COMMON_DIR}/src/session/file_manager_bridge.cpp
  # 独立文件通道（schema_rev 33，NYCD-328）：宿主壳与 FFI 都直接链它（令牌/任务表/
  # 多任务并行）。少这一行就是 MSVC 上的 LNK2019 —— MinGW 那套编的是 nycdesk_common，
  # 发现不了（common_sync 门禁盯的正是这件事）。
  ${NYCDESK_COMMON_DIR}/src/session/file_channel.cpp
  # 剪贴板延迟渲染（schema_rev 34，NYCD-328）：宿主壳与 FFI 都直接链它（通知/分块/
  # 拼装）。少这一行就是 MSVC 上的 LNK2019 —— MinGW 那套编的是 nycdesk_common，发现不了。
  ${NYCDESK_COMMON_DIR}/src/session/clipboard_channel.cpp
  ${NYCDESK_COMMON_DIR}/src/session/clipboard_bridge.cpp
  ${NYCDESK_COMMON_DIR}/src/crc32c.cpp
  # schema_rev 21：摄像头会话状态机 + 合成后端。host 壳直接调它们，少一行就是 LNK2019
  # （common_sync 门禁盯的正是「MinGW 绿、发布构建炸」）。
  ${NYCDESK_COMMON_DIR}/src/session/camera_session.cpp
  ${NYCDESK_COMMON_DIR}/src/media/camera_synthetic.cpp
  # schema_rev 37（NYCD-446）：摄像头遮挡检测（像素判据 + 硬件信号状态机）。host 壳直接调它，
  # 少这行就是 MSVC 上的 LNK2019（common_sync 门禁盯的正是「MinGW 绿、发布构建炸」）。
  ${NYCDESK_COMMON_DIR}/src/media/camera_occlusion.cpp
  # 桌面端录像（NYCD-499）：MP4 封装器 + 录制器。FFI 直接链它们，少一行就是 MSVC 上的 LNK2019
  # （common_sync 门禁盯的正是「MinGW 绿、发布构建炸」）。
  ${NYCDESK_COMMON_DIR}/src/media/mp4_muxer.cpp
  ${NYCDESK_COMMON_DIR}/src/media/h264_recorder.cpp
  # schema_rev 24：麦克风（NYCD-154）的会话状态机与合成后端。
  ${NYCDESK_COMMON_DIR}/src/session/audio_session.cpp
  ${NYCDESK_COMMON_DIR}/src/media/audio_synthetic.cpp
  ${NYCDESK_COMMON_DIR}/src/media/audio_pcm_ring.cpp
  ${NYCDESK_COMMON_DIR}/src/media/async_encoder.cpp
  ${NYCDESK_COMMON_DIR}/src/media/audio_encoder.cpp
  # P1-4/P1-5/P1-6 起加入：密码学原语、媒体转换、输入策略都是**产品代码**，
  # 同样必须在 MSVC /W4 /WX 下编过（MinGW 绿不等于发布构建绿）。
  ${NYCDESK_COMMON_DIR}/src/media/bgra_to_nv12.cpp
  # 光标合成（GDI/DXGI 共用）：纯像素运算，但必须在 MSVC /W4 /WX 下编过一份。
  ${NYCDESK_COMMON_DIR}/src/media/cursor_bake.cpp
  # 光标通道（schema_rev 26，NYCD-201）：发送侧 + 接收侧 + 合成源。host/client 两个壳与
  # FFI 都直接链它们，MinGW 那套收在 native/common 的清单里，这份手写清单少一行就是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/session/cursor_channel.cpp
  ${NYCDESK_COMMON_DIR}/src/session/cursor_client.cpp
  ${NYCDESK_COMMON_DIR}/src/session/synthetic_cursor.cpp
  # 捕获计划（选适配器 / 单帧等待预算）：WGC 与 DXGI 两条路径都问它，
  # 因此发布构建也必须编同一份 —— 只编到 MinGW 单测里等于没在这一侧验过。
  # 降规格：host 壳按 --max-width/--scale 调用它，缺这一行就是 LNK2019（common_sync 门禁
  # 盯的正是这类「MinGW 绿、发布构建炸」）。
  ${NYCDESK_COMMON_DIR}/src/media/frame_scale.cpp
  # 可视区裁剪（schema_rev 22）：先 crop 后 scale 的几何判定。host_runner 依赖它，
  # 而 host_runner 在这里编 —— 漏这一行的表现是 MSVC 上的 LNK2019（不是 MinGW 能发现的）。
  ${NYCDESK_COMMON_DIR}/src/media/viewport_crop.cpp
  ${NYCDESK_COMMON_DIR}/src/media/feedback_gate.cpp
  ${NYCDESK_COMMON_DIR}/src/media/config_trace.cpp
  ${NYCDESK_COMMON_DIR}/src/session/inject_gate.cpp
  ${NYCDESK_COMMON_DIR}/src/media/adaptive_rate.cpp
  # 发送侧硬码率上限（NYCD-128）：host_runner 在发布构建里调用它，少这行就是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/media/bitrate_budget.cpp
  ${NYCDESK_COMMON_DIR}/src/media/capture_plan.cpp
  # 「对端到底有没有画面」的判据（NYCD-148）：被控端宿主（会话层）用它决定要不要强行发帧，
  # 所以它必须在产品的目标文件里，不能只活在小整数单测里。
  ${NYCDESK_COMMON_DIR}/src/media/peer_picture.cpp
  # 单拍时长的分布与判据（NYCD-134）：host_runner 在发布构建里直接调用它，
  # 少这行就是 LNK2019（common_sync 门禁盯的正是「MinGW 绿、发布构建炸」—— 这次正是它先炸的）。
  ${NYCDESK_COMMON_DIR}/src/media/tick_span.cpp
  # 静止检测 / 文字区检测 / 区域处理：host_runner 在发布构建里直接调用它们，
  # 少一行就是 LNK2019（common_sync 门禁盯的正是「MinGW 绿、发布构建炸」）。
  ${NYCDESK_COMMON_DIR}/src/media/frame_change.cpp
  ${NYCDESK_COMMON_DIR}/src/media/text_mask.cpp
  ${NYCDESK_COMMON_DIR}/src/media/region_filter.cpp
  ${NYCDESK_COMMON_DIR}/src/input/input_pipeline.cpp
  ${NYCDESK_COMMON_DIR}/src/input/locked_input_router.cpp
  ${NYCDESK_COMMON_DIR}/src/input/keymap.cpp
  ${NYCDESK_COMMON_DIR}/src/crypto/bignum_vendor.cpp
  ${NYCDESK_COMMON_DIR}/src/crypto/random.cpp
  ${NYCDESK_COMMON_DIR}/src/crypto/sha2.cpp
  ${NYCDESK_COMMON_DIR}/src/crypto/srp6a.cpp
  ${NYCDESK_COMMON_DIR}/src/crypto/pin_store.cpp
  ${NYCDESK_COMMON_DIR}/src/crypto/session_pin.cpp
  # P1-4 加固：原子写/ACL（secure_file）也在产品构建里编。
  ${NYCDESK_COMMON_DIR}/src/crypto/secure_file.cpp
  # 设备标识派生（device_id / 日志用短指纹）：纯字符串，两端同一份；
  # host/client 的 main 直接调它，缺这一行同样是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/platform/device_identity_common.cpp
  # 打开/改名的错误分类（NYCD-86）：file_transfer 与 bmp 都走它，缺这一行是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/platform/file_ops.cpp
  # 宿主单实例的命名与元数据格式：host main 直接调它，少这一行就是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/platform/host_instance_meta.cpp
  # P1-5 会话端到端：媒体线上格式/BMP/画质指标；VideoReceiver 复用 FrameAssembler，
  # 因此这里必须一并编入 frame_assembler.cpp（否则 host/client 链接缺符号）。
  ${NYCDESK_COMMON_DIR}/src/frame_assembler.cpp
  # W2.2：脚本回放版 LocalInputSource（CreateScriptLocalInputSource）是产品代码，
  # 采集链路的重放证据靠它，必须与平台实现同一条 /W4 /WX 口径编过。
  ${NYCDESK_COMMON_DIR}/src/input/local_input_stub.cpp
  ${NYCDESK_COMMON_DIR}/src/media/video_wire.cpp
  ${NYCDESK_COMMON_DIR}/src/media/bmp.cpp
  ${NYCDESK_COMMON_DIR}/src/media/quality.cpp
  # E7：信令客户端只被 host/client 两个薄壳使用（平台中立，但依赖 tls.hpp 的
  # DialTls），因此只进 win_media 这份列表，不进 native/common（MinGW 测试不链接它）。
  # 客户端打洞回调的构造点（NYCD-166）：依赖 signaling_client + p2p_wiring，与
  # signaling_client.cpp 同一条理由只进平台工程（MinGW 单测不链接它）。
  ${NYCDESK_COMMON_DIR}/src/signaling/punch_source.cpp
  ${NYCDESK_COMMON_DIR}/src/signaling/signaling_client.cpp
  # 「经信令解析被控端」的唯一实现（NYCD-178）：CLI 与桌面 FFI 共用这一份，
  # 依赖 DialSignaling（平台 TLS），所以与 signaling_client.cpp 同一条理由只进平台工程。
  ${NYCDESK_COMMON_DIR}/src/signaling/session_bootstrap.cpp
  # 信令存活监护（P0）：纯策略、无平台依赖，native/common 的 CMakeLists 里也有同一行
  # （MinGW 单测要编它）。这份是 MSVC 发布构建的口径，两处都要有 —— 缺这边就是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/signaling/link_supervisor.cpp
  # 信令解析的失败口径（NYCD-178）：纯判据，MinGW 单测与两份发布构建编的是同一份。
  ${NYCDESK_COMMON_DIR}/src/signaling/bootstrap_outcome.cpp
  # 多候选竞速（NYCD-146）：client 薄壳按它选入口，纯策略无平台依赖。
  # native/common 的 CMakeLists 里也有同一行（MinGW 单测要编）；这份是 MSVC 发布口径，
  # 缺这边就是 LNK2019。
  ${NYCDESK_COMMON_DIR}/src/net/candidate_race.cpp
  # W2.4：中继拨号用平台的 transport::Dial，因此只进 MSVC 这份清单
  # （与 signaling_client.cpp 同一条理由：MinGW 测试不链接平台 Dial）。
  ${NYCDESK_COMMON_DIR}/src/transport/relay_prelude.cpp
  ${NYCDESK_COMMON_DIR}/src/transport/relay.cpp
)
target_include_directories(nycdesk_common PUBLIC ${NYCDESK_COMMON_INCLUDE})
# iphlpapi：net_bsd.cpp 的本机网卡枚举（GetAdaptersAddresses）。PUBLIC 是因为它编进
# 这个静态库、所有链 nycdesk_common 的目标都要能解到这个符号（否则只在链接期报 LNK2019）。
target_link_libraries(nycdesk_common PUBLIC iphlpapi)
target_compile_options(nycdesk_common PRIVATE ${NYCDESK_MSVC_FLAGS})

# ---------------------------------------------------------------------------
# 平台层（唯一导出符号 CreateMediaEngine）
# ---------------------------------------------------------------------------
add_library(nycdesk_win_media STATIC
  socket_win.cpp
  display_win.cpp
  media_engine.cpp
  # 会话电源请求（RAII）：采集在的时候压住显示器省电与整机休眠，见 session_wakelock.hpp。
  session_wakelock.cpp
  # schema_rev 12：锁屏（LockWorkStation）+ 隐私遮罩（置顶黑窗 + WDA_EXCLUDEFROMCAPTURE）。
  # 状态机在 common，这里只有 OS 调用，理由见两个文件的头注释。
  session_control_win.cpp
  # schema_rev 38（NYCD-463）：隐私屏禁用本地键鼠（WH_KEYBOARD_LL / WH_MOUSE_LL 低级钩子）。
  # 过滤判定在 common/session/input_block.hpp，这里只有 OS 调用。
  input_block_win.cpp
  # schema_rev 29（COL-255）：外放静音（IAudioEndpointVolume::SetMute/GetMute）。
  host_mute_win.cpp
  # schema_rev 29（COL-255）：主控端播放（MF AAC 解码 + WASAPI 共享模式）。
  audio_player_win.cpp
  # schema_rev 34（NYCD-328）：剪贴板（OpenClipboard / CF_UNICODETEXT / PNG / CF_DIB /
  # CF_HDROP）。延迟渲染状态机与分块在 common/session/clipboard_channel.cpp，
  # 这里只有 OS 调用。
  clipboard_win.cpp
  # 宿主单实例：命名互斥 + 元数据记录 + 进程核对（OS API，判定在 common/桌面壳）。
  host_instance_win.cpp
  # 生命周期归属：桌面壳退出后宿主自己收工（等父进程句柄，判定在 native/host/main.cpp）。
  parent_watch_win.cpp
  # 顶层异常取证（NYCD-136）：进程死前打出「故障地址 + 模块 + 每一帧落点」并写 minidump。
  # 只有一个 OS API 实现的文件，判定与文案都在这里、不散到会话层。
  crash_handler_win.cpp
  capture_wgc.cpp
  capture_dxgi.cpp
  # 源还在 GPU 上时的裁剪+缩放（ID3D11VideoProcessor）：读回目标尺寸而不是整屏，
  # 理由与实测见 d3d_scale.hpp 头注释（NYCD-113：CPU 的 HALFTONE 缩放 9.6–19ms）。
  d3d_scale.cpp
  # 降规格的 Windows 实现（GDI StretchDIBits）：平台层只做光栅化，尺寸决策在 common/
  # media/frame_scale.cpp。分离的理由见 interfaces.hpp 的 FrameScaler 头注释。
  frame_scaler_gdi.cpp
  capture_gdi.cpp
  precise_sleep.cpp
  # 系统光标读取：GDI/DXGI 两条路径共用的「把光标读成 CursorShape」（合成在 common）。
  capture_cursor.cpp
  input_win.cpp
  encoder_mf.cpp
  encoder_probe.cpp
  decoder_mf.cpp
  # schema_rev 21：摄像头采集（MF SourceReader，独立采集线程 + 最新帧槽）。
  camera_mf.cpp
  # schema_rev 24（NYCD-154）：麦克风采集（WASAPI 共享模式 + AUTOCONVERTPCM）与
  # AAC-LC 编码（MF AAC Encoder MFT）。两者分开是因为一个是音频引擎、一个是 MFT，
  # 失败原因与处置完全不同（无设备 vs 没有编码器）。
  audio_wasapi.cpp
  audio_encoder_mf.cpp
  tls_schannel.cpp
  # TLS 版本策略（NYCD-427）：RtlGetVersion 取 OS build，Win10 走 1.2-legacy、Win11 走 1.3。
  windows_version.cpp
  # 会话通道的服务端 TLS（Schannel INBOUND + 服务端身份）：被控端不再接受明文对端。
  tls_schannel_server.cpp
  # 服务端 TLS 机械层（自签身份/服务端凭据/握手循环）：产品与 W1.6b 回环用例共用一份。
  tls_schannel_server_core.cpp
  # W2.1：控制端渲染器（D3D11 共享纹理 + NV12 shader）。
  render_win.cpp
  # W2.2：控制端本地输入采集（Raw Input）。
  local_input_win.cpp
  # W1.3：manifest 签名的验签原语（CNG ECDSA P-256，只做数学与编码规则）。
  # 放平台层是因为它全是 OS API（CNG/crypt32），而策略（选哪把公钥、作废、时间窗）在
  # Go 参考实现与 Dart 侧；这里只交出三态结论。
  ecdsa_verify.cpp
  # P2.1：设备身份密钥对（CNG ECDSA P-256 + DPAPI 当前用户作用域）。
  # 放平台层是因为它全是 OS API（CNG/DPAPI/文件 ACL），common 的第一条纪律是零平台头；
  # 这里只交出公钥 SPKI 与指纹，身份策略（回退/device_id 拼装）留在两个薄壳里。
  device_identity.cpp
  # 本用户标准目录（下载目录/主目录）：文件互传的默认落盘位置与远端浏览的默认根。
  user_dirs.cpp
  # 规范路径（符号链接解析）：MinGW 的 libstdc++ 只做词法归一，越界判定必须问 OS。
  file_canonical_win.cpp
)
target_include_directories(nycdesk_win_media
  PUBLIC ${NYCDESK_COMMON_INCLUDE}
  # unlock_service/include：session_control_win.cpp 要连本机助手服务的管道
  # （远程解锁的 session.unlock 一族）。它只有 Windows 实现，所以不进 common。
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../unlock_service/include
)
target_compile_options(nycdesk_win_media PRIVATE ${NYCDESK_MSVC_FLAGS})

# 链接的系统库逐个对应一个能力，缺一个就是链接期未解析符号：
#   d3d11 / dxgi      —— 设备、纹理、桌面复制
#   windowsapp        —— WinRT 激活工厂与 WindowsCreateString（WGC 走 ABI 调用）
#   user32 / gdi32    —— 显示器枚举、BitBlt、SendInput
#   shcore            —— GetDpiForMonitor
#   ole32             —— RoInitialize 相关的 COM 基础设施
target_link_libraries(nycdesk_win_media
  PUBLIC
    nycdesk_common
    # nycdesk_unlock_platform：本机助手服务的管道客户端（远程解锁）。它是 STATIC 且只被
    # 这个库用到，PUBLIC 是为了让两个薄壳与回环用例都拿到同一份定义。
    nycdesk_unlock_platform
    # imm32：ImmIsIME —— 前台挂着输入法时，注入的扫描码先进 IME 组合缓冲、此刻不出
    # WM_CHAR；判断「这条键产不产字符」必须把这个事实算进去（见 input_win.cpp）。
    # windowscodecs：隐私屏自定义图片的 WIC 解码（schema_rev 38，NYCD-463）。
    d3d11 dxgi windowsapp user32 gdi32 shcore ole32 ws2_32 imm32 windowscodecs
    # dbghelp：MiniDumpWriteDump 是系统自带 DLL，随系统走（不需要分发）。只被
    # crash_handler_win.cpp 用到，PUBLIC 是为了宿主壳拿同一份定义、不必各写一遍。
    dbghelp
    # wtsapi32：会话锁状态观察（WTSRegisterSessionNotification / WTSQuerySessionInformation）。
    # 只有系统能回答「此刻这台机器的会话是不是锁着」——事件日志、LockApp 是否在跑都不算
    # （LockApp 可以常驻），所以这条依赖不能换成 user32 里的近似。
    wtsapi32
    # winmm：timeBeginPeriod —— WGC 帧池轮询的睡眠粒度（默认 Sleep(1) 实际睡 15.67ms，
    # 1ms 精度下 2.00ms；见 capture_wgc.cpp 里 kSessionTimerPeriodMs 的实测说明）。
    winmm
    # Media Foundation（P1-5 软编）：mfplat 提供 MFStartup/MFTEnumEx，mfuuid 是 CLSID/GUID，
    # oleaut32 供 ICodecAPI 的 VARIANT 使用。
    # mf（schema_rev 21）：MFEnumDeviceSources 与 MFCreateSourceReaderFromMediaSource 都在
    # mf.lib 里，不在 mfplat —— 摄像头的设备枚举与 SourceReader 就是这条依赖的唯一用户。
    # mmdevapi：WASAPI 的 IAudioClient/IMMDeviceEnumerator（麦克风采集，NYCD-154）。
    mfplat mfuuid oleaut32 mf mmdevapi
    # E7 TLS 1.3：secur32 是 SSPI/Schannel 的入口（AcquireCredentialsHandleW 等），
    # crypt32 提供 X509_PUBLIC_KEY_INFO 的 DER 编码（SPKI pin 计算）。
    secur32 crypt32
    # bcrypt：SRP 的 a/b/salt 走 BCryptGenRandom（D-018，common/src/crypto/random.cpp）。
    bcrypt
    # ncrypt：设备身份要的是**持久密钥容器**（私钥留在每用户密钥库里、导出策略 0），
    # BCrypt 的非持久句柄做不到这一点。
    ncrypt
    # advapi32：pin 文件的显式 DACL（P1-4，common/src/crypto/secure_file.cpp）。
    advapi32
    # d3dcompiler：W2.1 的 NV12 → BGRA 着色器在运行期编译（common 没有 NV12→BGRA 的
    # CPU 实现，也不应该为平台层加一份私有的色彩公式）。
    d3dcompiler
)

# ---------------------------------------------------------------------------
# 生成物 / JSON 的 MSVC 编译门禁（只编不链，源码在 tests/ 下）
# ---------------------------------------------------------------------------
# P1-2 的生成物（protocol_codec_gen.hpp）在 MinGW 下验过，但发布构建是 MSVC，
# /W4 与 -Wall 的判定不是一套。这个 target 只为了让它们在 /W4 /WX 下真正编一遍
# （只 include 不调用，编译器不会编 inline 函数体，所以那个 TU 里取了函数地址）。
add_library(nycdesk_codec_compile_check OBJECT ${NYCDESK_TEST_DIR}/codec_compile_check.cpp)
target_include_directories(nycdesk_codec_compile_check PRIVATE ${NYCDESK_COMMON_INCLUDE})
target_compile_options(nycdesk_codec_compile_check PRIVATE ${NYCDESK_MSVC_FLAGS})

# ---------------------------------------------------------------------------
# 捕获探针（源码在 tests/ 下，不在平台目录里）
# ---------------------------------------------------------------------------
# 为什么探针不进平台目录：它是**测量工具**，会打印 JSON、写 BMP、造激励窗口，
# 这些都是测试代码，放进平台目录会直接违反「平台层只允许 OS API」的边界规则。
add_executable(win_capture_probe ${NYCDESK_PROBE_DIR}/win_capture_probe.cpp)
target_include_directories(win_capture_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(win_capture_probe PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(win_capture_probe PRIVATE nycdesk_win_media)

# 同一块屏幕矩形在 WGC / GDI / DXGI 三路下的像素统计（COL-275 取证）。
# 只统计调用方给的那块矩形，不落图；与 win_capture_probe 共用媒体层。
add_executable(window_region_compare ${NYCDESK_PROBE_DIR}/window_region_compare.cpp)
target_include_directories(window_region_compare PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(window_region_compare PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(window_region_compare PRIVATE nycdesk_win_media)

# P1-5 离线编码验收探针：BMP 图案 → 60 帧 → Annex-B 落盘 + JSON 统计。
# 与 win_capture_probe 同一目录、同一 /W4 /WX 口径；不复用捕获探针的 main。
add_executable(mf_encode_probe ${NYCDESK_PROBE_DIR}/mf_encode_probe.cpp)
target_include_directories(mf_encode_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(mf_encode_probe PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(mf_encode_probe PRIVATE nycdesk_win_media)

# P1-5 解码回环验收探针：Annex-B → MF 解码 → PSNR/SSIM 对参考图案。
add_executable(mf_decode_probe ${NYCDESK_PROBE_DIR}/mf_decode_probe.cpp)
target_include_directories(mf_decode_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(mf_decode_probe PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(mf_decode_probe PRIVATE nycdesk_win_media)

# 码率—画质回环探针（NYCD-128）：一屏真实桌面（含文字/边框）的 BMP 序列 →
# 产品编码器 → 产品解码器 → 逐帧对**同一帧的源图**算 PSNR/SSIM 与每秒峰值码率。
# 地板值与码率硬上限都是它量出来的，见 reports/NYCD-128.md。
add_executable(seq_roundtrip_probe ${NYCDESK_PROBE_DIR}/seq_roundtrip_probe.cpp)
target_include_directories(seq_roundtrip_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(seq_roundtrip_probe PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(seq_roundtrip_probe PRIVATE nycdesk_win_media)

# 四段管线探针：一帧拆成 抓屏 / 缩放 / 编码 / 发送 四段各给 p50/p95（NYCD-113）。
# 需要 ws2_32：发送这一跳是本机回环 TCP，不用产品的 SendQueue（那一层有自己的单测）。
add_executable(frame_pipeline_probe ${NYCDESK_PROBE_DIR}/frame_pipeline_probe.cpp)
target_include_directories(frame_pipeline_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(frame_pipeline_probe PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(frame_pipeline_probe PRIVATE nycdesk_win_media ws2_32)

# P2-0.1 TLS 总超时探针：本机假服务器验证 Timeout/EOF 诊断与慢分片不越过 deadline。
add_executable(tls_deadline_probe ${NYCDESK_TEST_DIR}/tls_deadline_probe.cpp)
target_compile_options(tls_deadline_probe PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(tls_deadline_probe PRIVATE nycdesk_win_media ws2_32)

# 不打印 SDK 版本：CMAKE_SYSTEM_VERSION 是生成器给的默认值（本机 10.0.26200），
# 而真正被用的是 INCLUDE 里的那个（10.0.26100）—— 打印错的那个比不打印更糟。
# 真实 SDK 由 tools/build/build_win_media.sh 扫目录得到并打印。
message(STATUS "win_media: MSVC toolset ${MSVC_TOOLSET_VERSION} / ${CMAKE_BUILD_TYPE} / x64")
# ---------------------------------------------------------------------------
# 双薄壳（P1-3）：nycdesk_host / nycdesk_client
# ---------------------------------------------------------------------------
# 为什么编在这一个工程里、而不是 native/host、native/client 各建一个 CMake 工程：
#   三个工程就要各抄一遍 /W4 /WX /permissive- /utf-8 /EHsc 与 INCLUDE/LIB 拼装，
#   而这三份一定会漂移（典型症状：某个 shell 报了告警但没人看，因为它的工程没人跑）。
#   源码仍然分目录（native/host/main.cpp、native/client/main.cpp），main() 各自 ≤150 行。
#   产物统一落在 build/win_media/ —— 验收命令与联调脚本都依赖这个路径。
set(NYCDESK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
# 独立 ctest 可执行文件共用的夹具（tests/support/check.hpp、gdi_fixture.hpp）。按裸名引用
# （与 tests/native 里 recording_channel.hpp 同一口径）—— 各用例不再各自抄一份 CHECK/失败计数。
include_directories(${NYCDESK_ROOT}/tests/support)
# NYCD-146：端口映射（PCP/NAT-PMP/UPnP）是宿主侧的启动动作，源码与 MinGW 单测同一份。
add_executable(nycdesk_host
  ${NYCDESK_ROOT}/native/host/main.cpp
  ${NYCDESK_ROOT}/native/host/port_map.cpp
  ${NYCDESK_ROOT}/native/host/port_map_net.cpp
  # 桌面看门狗：解锁助手把输入桌面切到 Winlogon 之后，会话解锁了桌面却没被切回来
  # （2026-12-22 P0 黑屏）。恢复动作不能只挂在助手退出路径上 —— 那一刻会话还锁着。
  ${NYCDESK_ROOT}/native/host/desktop_watch.cpp)
add_executable(nycdesk_client ${NYCDESK_ROOT}/native/client/main.cpp)
foreach(shell nycdesk_host nycdesk_client)
  # 平台目录本身也要进 include：两个薄壳要用 device_identity.hpp 拿设备身份公钥。
  # nycdesk_win_media 把它声明成 PRIVATE，所以这里显式加，而不是靠链接传递。
  target_include_directories(${shell} PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR})
  target_compile_options(${shell} PRIVATE ${NYCDESK_MSVC_FLAGS})
  # socket_win.cpp 在 nycdesk_win_media 里，ws2_32 由它的 PUBLIC 链接带下来；
  # 这里显式写一遍，避免以后有人把 platform lib 拆开时静默失去链接依赖。
  # nycdesk_unlock_platform：宿主侧要连本机 SYSTEM 助手服务的命名管道（远程解锁的
  # session.unlock 一族）。放在这里而不是 win_media 库里，是因为客户端壳不接这条能力，
  # 但它与宿主共用同一个循环，多链一份是零成本的；缺链接的症状是 host 链接期缺符号。
  # iphlpapi：宿主用来探默认网关（GetBestRoute），主控端用来枚举本机 IPv4 与前缀
  # （GetAdaptersAddresses，候选竞速判"同一网段"）。两者都是系统库。
  target_link_libraries(${shell} PRIVATE nycdesk_win_media nycdesk_common nycdesk_unlock_platform
    ws2_32 iphlpapi)
endforeach()

# ---------------------------------------------------------------------------
# Windows 侧的传输层一致性检查（编译期）
# ---------------------------------------------------------------------------
# tests/native/transport_smoke_check.cpp 只做 static_assert 与取函数地址，
# 目的是让「common 的声明」与「平台的实现」在 /W4 /WX 下必须**同时**成立
# （比如 OpenListener 的签名一旦改了，这个 TU 立刻编不过，而不是等到链接期）。
add_library(nycdesk_transport_compile_check OBJECT ${NYCDESK_TEST_DIR}/transport_smoke_check.cpp)
target_include_directories(nycdesk_transport_compile_check PRIVATE ${NYCDESK_COMMON_INCLUDE})
target_compile_options(nycdesk_transport_compile_check PRIVATE ${NYCDESK_MSVC_FLAGS})

# ---------------------------------------------------------------------------
# W1.6b TLS 记录层回环测试（R-10 pin / R-11 七类用例）
# ---------------------------------------------------------------------------
# 为什么放在平台工程：测试里起的是真实 Schannel 服务端（自签证书现场生成），
# MinGW 侧没有 Schannel，这份用例只能在 MSVC 下编。
# 之所以要进 ctest 而不是只留脚本：记录层分片是 TLS 客户端最容易回归的地方，
# 必须和产品代码同一条构建/告警口径（/W4 /WX）一起被跑到。
enable_testing()

# ---------------------------------------------------------------------------
# SYSTEM 助手服务（远程解锁阶段 1）：在 MSVC /W4 /WX 下再编一遍
# ---------------------------------------------------------------------------
# 服务本身是 Windows-only 产品代码，发布构建走 MSVC；MinGW 绿不等于发布构建绿，
# 所以同一份源码在这里再编一次，并用一台 ctest 把纯逻辑用例跑在 /W4 /WX 的产物上。
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../unlock_service ${CMAKE_BINARY_DIR}/unlock_service)
add_test(NAME unlock_service COMMAND unlock_service_tests)

# ---------------------------------------------------------------------------
# 帧分片重组（common 的纯逻辑）：在 MSVC /W4 /WX 下再编一遍并进 ctest
# ---------------------------------------------------------------------------
# 组帧器决定「这一帧要不要交给解码器」，是视频路径上唯一会静默丢画面的一层；
# 它此前只在 MinGW 的 nycdesk_tests 里被 ctest 跑到。发布构建走 MSVC（/W4 与 -Wall
# 不是一套告警口径），而 frame_assembler.cpp 又被 host/client 两个 exe 链接 ——
# 用一台 ctest 把它跑在 /W4 /WX 的产物上，比「MinGW 绿」多一层证据。
add_executable(frame_assembler_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/frame_assembler_test.cpp)
target_include_directories(frame_assembler_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(frame_assembler_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(frame_assembler_tests PRIVATE nycdesk_common)
add_test(NAME frame_assembler COMMAND frame_assembler_tests)

# ---------------------------------------------------------------------------
# 按需 IDR 的闸门（NYCD-150）：静止桌面上「30 帧内又出问题」恒成立，旧判据因此把对端的
# 恢复请求永久压掉（现场：对端每秒 keyframe_request，宿主每秒 keyframe_suppressed
# reason=backoff，对端永久黑屏而三层指标全绿）。判据被提成纯函数正是为了能在假时钟下
# 把「每秒要一次、要 9 秒」摆成数据 —— 发布构建走 MSVC，所以这里也编一遍。
# ---------------------------------------------------------------------------
add_executable(idr_gate_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/idr_gate_test.cpp)
target_include_directories(idr_gate_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(idr_gate_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(idr_gate_tests PRIVATE nycdesk_common)
add_test(NAME idr_gate COMMAND idr_gate_tests)

# ---------------------------------------------------------------------------
# 双向文件互传（schema_rev 21）：分块/CRC/sha256/取消/续传/重名/磁盘满 + 分级发送队列
# ---------------------------------------------------------------------------
# 这两份用例在 MinGW 的 nycdesk_tests 里已经跑着，但发布构建走 MSVC（/W4 /WX 与 -Wall
# 不是一套告警口径），而 file_transfer.cpp / send_queue.cpp 恰好是两个薄壳的发送路径 ——
# 只靠 MinGW 绿等于没验发布构建。注册成两条独立 ctest，筛选用例名前缀（--filter 是子串匹配，
# 前缀保证不会把同名前缀的别的套件一起吃进来）。
add_executable(file_transfer_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/file_transfer_test.cpp
  ${NYCDESK_TEST_DIR}/send_queue_test.cpp)
target_include_directories(file_transfer_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(file_transfer_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(file_transfer_tests PRIVATE nycdesk_common ws2_32 bcrypt)
add_test(NAME file_transfer COMMAND file_transfer_tests --filter=file_transfer_)
add_test(NAME send_queue COMMAND file_transfer_tests --filter=send_queue_)

# ---------------------------------------------------------------------------
# TOFU pin 存储（并发首连 + 「替换期间读者只看到旧的或新的完整内容」）
# ---------------------------------------------------------------------------
# 同一份测试源码、同一个 mini_test 入口，两侧各编一遍。加这条的直接原因（NYCD-82）：
# 那条 flake 只在 MinGW 的 ctest 里暴露，而发布构建走 MSVC —— 一份用例只在一侧跑，
# 另一侧的同一条竞态就永远是「没人看见」而不是「没有」。
# secure_file.cpp / pin_store.cpp 都在上面 nycdesk_common 的手写清单里，这里只补 ctest。
add_executable(pin_store_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/pin_store_test.cpp)
target_include_directories(pin_store_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(pin_store_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
# bcrypt：secure_file 的临时文件后缀走 random.cpp 的 BCryptGenRandom（同 file_transfer_tests）。
target_link_libraries(pin_store_tests PRIVATE nycdesk_common bcrypt)
add_test(NAME pin_store COMMAND pin_store_tests --filter=pin_store)

# ---------------------------------------------------------------------------
# OS 级文件原语与 BMP 的失败分类（NYCD-86）
# ---------------------------------------------------------------------------
# 这两份用例也只在 MinGW 侧跑过的话，「平台分类」这件事就又一次只有一半证据 ——
# 而 file_ops.cpp 恰恰是 #if 分派的两份实现，MSVC 编的是另一条分支。
add_executable(common_fs_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/file_open_test.cpp
  ${NYCDESK_TEST_DIR}/media_bmp_test.cpp)
target_include_directories(common_fs_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(common_fs_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(common_fs_tests PRIVATE nycdesk_common)
add_test(NAME file_ops COMMAND common_fs_tests --filter=file_ops)
add_test(NAME media_bmp COMMAND common_fs_tests --filter=media_bmp)

# ---------------------------------------------------------------------------
# 会话层（PeerSession）：BYE / session.error 分类 / 租约 / 消息分派
# ---------------------------------------------------------------------------
# 同一份用例在 MinGW 的 nycdesk_tests 里已经跑着，但发布构建走 MSVC（/W4 与 -Wall 不是
# 一套告警口径）。NYCD-87 修的正是「session.error 被当成 bye」这条分派判据，而分派链
# 上没有一行是平台代码 —— 恰恰最需要两侧都跑：只在一侧绿，另一侧的行为就没人看见。
add_executable(peer_session_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/peer_session_test.cpp)
target_include_directories(peer_session_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(peer_session_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(peer_session_tests PRIVATE nycdesk_common)
add_test(NAME peer_session COMMAND peer_session_tests --filter=peer_session)

# ---------------------------------------------------------------------------
# 信令存活监护（P0，2026-12-02）
# ---------------------------------------------------------------------------
# 同一份用例在 MinGW 侧也跑（native/CMakeLists.txt）。两侧都编的理由与 peer_session 相同：
# 这一层没有一行平台代码，而发布构建走 MSVC，只在一侧绿就等于另一侧的行为没人看见。
add_executable(signaling_link_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/signaling_link_supervisor_test.cpp)
target_include_directories(signaling_link_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(signaling_link_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(signaling_link_tests PRIVATE nycdesk_common)
add_test(NAME signaling_link COMMAND signaling_link_tests --filter=signaling_link)

# ---------------------------------------------------------------------------
# 会话建立的单一预算（NYCD-250）
# ---------------------------------------------------------------------------
# 同一份用例在 MinGW 侧也跑（native/CMakeLists.txt）。这里的理由多一条：四个窗口里有两个
# 直接喂给 Schannel（宿主 accept 的握手预算、打洞腿的握手预算），而发布构建走 MSVC——
# 派生公式与"零窗口=永不超时"这条判据必须在 /W4 /WX 的产物上也成立。
add_executable(session_budget_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/session_budget_test.cpp)
target_include_directories(session_budget_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(session_budget_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(session_budget_tests PRIVATE nycdesk_common)
add_test(NAME session_budget COMMAND session_budget_tests --filter=session_budget)

# ---------------------------------------------------------------------------
# 视频积压预算与在途关键帧折算（NYCD-414）
# ---------------------------------------------------------------------------
# 同一份用例在 MinGW 侧也跑（native/CMakeLists.txt）。积压判据的单位错会让 250ms 判据
# 静默失效（限值放大 1000 倍），发布构建走 MSVC，这条契约必须在 /W4 /WX 上也成立。
add_executable(backpressure_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/backpressure_test.cpp)
target_include_directories(backpressure_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(backpressure_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(backpressure_tests PRIVATE nycdesk_common)
add_test(NAME backpressure COMMAND backpressure_tests --filter=backpressure)

# 传文件期间输入/视频的劣化验收：与恢复用例共用 session_recovery_test 二进制
# （同一套假采集后端 + StartHost），用 --only=interference 单独出一条 ctest 证据 ——
# 这样既能在汇总里看见它自己的数字，又不必为它复制一份夹具（dup 门禁按文件比对）。
add_test(NAME file_transfer_interference
         COMMAND session_recovery_test --only=interference)

# 真限速链路上的让路验收（用户那条 24 KB/s）：进程内 TCP 中继按令牌桶双向限速，
# 与回环用例是同一份夹具、不同的链路条件。跑一轮约 35 s，所以单独一条用例。
add_test(NAME file_transfer_limited
         COMMAND session_recovery_test --only=limited-link)

add_executable(tls_loopback_test tests/tls_loopback_test.cpp)
# 平台私有头（tls_schannel_server_core.hpp）：用例与产品服务端跑同一套握手序列。
target_include_directories(tls_loopback_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_TEST_DIR})
target_compile_options(tls_loopback_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(tls_loopback_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME tls_loopback COMMAND tls_loopback_test)

# 服务端证书上下文的生命周期（2026-12-21 P0）：`CertCloseStore` 会带走枚举出来的上下文，
# 以前直接把它交出去 → 悬垂指针 → 启动后若干分钟 SEC_E_NO_CREDENTIALS。用例做堆扰动后
# 再换凭据，并验自愈入口换出的上下文 pin 不变。
# 用例放在 tests/native/ 而不是本目录：它验的是平台层行为，但**代码行不该记进平台 LOC 预算**
# （native/win_media 的余量只剩几十行，留给产品代码）。它仍然包含本目录的平台私有头。
add_executable(tls_identity_lifetime_test ${NYCDESK_TEST_DIR}/tls_identity_lifetime_test.cpp)
target_include_directories(tls_identity_lifetime_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_TEST_DIR})
target_compile_options(tls_identity_lifetime_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(tls_identity_lifetime_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME tls_identity_lifetime COMMAND tls_identity_lifetime_test)

# TLS 版本策略（NYCD-427）：Win10 22H2 上 SCH_CREDENTIALS(v5) 的 AcquireCredentialsHandle
# 会成功但 Schannel 只能谈 1.2 —— 凭据路径必须按 OS build 选。决策函数是纯函数，这里在
# /W4 /WX 下钉住 Win10/Win11 边界值。用例放 tests/native/：不占平台 LOC 预算。
add_executable(tls_policy_test ${NYCDESK_TEST_DIR}/tls_policy_test.cpp)
target_include_directories(tls_policy_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests ${NYCDESK_TEST_DIR})
target_compile_options(tls_policy_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(tls_policy_test PRIVATE nycdesk_win_media)
add_test(NAME tls_policy COMMAND tls_policy_test)

# 1809 降级取链（NYCD-431）的可测核心：FindIssuerInStore 按「名字匹配 + 验签」找签发者。
# 用例放 tests/native/：不占平台 LOC 预算。触发点（0x5F/0x75 不可用）只在 1809 真机
# 出现，内存库注入是唯一可自动复现的验收。
add_executable(tls_issuer_fallback_test ${NYCDESK_TEST_DIR}/tls_issuer_fallback_test.cpp)
target_include_directories(tls_issuer_fallback_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests ${NYCDESK_TEST_DIR})
target_compile_options(tls_issuer_fallback_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(tls_issuer_fallback_test PRIVATE nycdesk_win_media crypt32 advapi32)
add_test(NAME tls_issuer_fallback COMMAND tls_issuer_fallback_test)

# 测试专用：在 Win11 上强制走 1.2-legacy（链接期覆盖 CurrentWindowsBuildNumber 返回 19045），
# 对本地信令服务做真实握手 + register + lookup。产品代码里没有开关；不进 ctest（需要先起
# signaling-windows.exe 与 devcert），由 tools/test/e2e/tls-legacy-e2e.sh 驱动。
add_executable(tls_legacy_e2e_test ${NYCDESK_TEST_DIR}/tls_legacy_e2e_test.cpp)
target_include_directories(tls_legacy_e2e_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests ${NYCDESK_TEST_DIR})
target_compile_options(tls_legacy_e2e_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(tls_legacy_e2e_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)

# 测试专用：不覆盖 OS build，走产品真实决策（Win11 先 1.3，握手失败再换新 TCP 用
# 1.2-legacy 重试）。对只支持 1.2 的对端（如 Win10 宿主）应得到 1.2-legacy；对支持 1.3
# 的对端仍应得到 1.3。不进 ctest（需要先起对端），由 tools/test/e2e/tls-legacy-e2e.sh 驱动。
add_executable(tls_fallback_e2e_test ${NYCDESK_TEST_DIR}/tls_fallback_e2e_test.cpp)
target_include_directories(tls_fallback_e2e_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests ${NYCDESK_TEST_DIR})
target_compile_options(tls_fallback_e2e_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(tls_fallback_e2e_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)

# 默认身份的**签名**能不能被独立实现验过（openssl 真验，不是"我们自己说它自签"）。
# 为什么单独一条用例：这个缺陷只在"独立实现验一次"时可见 —— Schannel 客户端与带 pin 的
# Android 都不校验自签名，Android 的"空 pin + 只输配对码"路径却是靠它判定自签的。
add_executable(selfsigned_cert_test tests/selfsigned_cert_test.cpp)
target_include_directories(selfsigned_cert_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(selfsigned_cert_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(selfsigned_cert_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME selfsigned_cert COMMAND selfsigned_cert_test)

# 持久会话身份（NYCD-171）：同一份文件 → 同一个 SPKI；损坏/半套文件 → 明确失败且不重建；
# 只有显式重置之后才允许生成新身份。跨进程那半边由 reports/NYCD-171.md 的宿主两次启动钉住，
# 这里钉的是同进程下的加载/拒绝/清理语义（MSVC /W4 /WX 与产品身份代码同一条构建）。
# 源文件放在 tests/native/（与其它跨平台用例同一处）：用例只用公共契约
# （CreateTlsServerIdentity + stored_identity_path），不碰平台私有头；放进平台目录会让
# boundary 的平台 LOC 预算替"身份存储"这件事买单。
add_executable(stored_identity_test ${NYCDESK_TEST_DIR}/stored_identity_test.cpp)
target_include_directories(stored_identity_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR}
  ${NYCDESK_TEST_DIR})
target_compile_options(stored_identity_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(stored_identity_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME stored_identity COMMAND stored_identity_test)

# ---------------------------------------------------------------------------
# 会话通道 TLS（P2P 加密）：host_runner + client_runner + 真 Schannel 的进程内回环
# ---------------------------------------------------------------------------
# 与 tls_loopback 的分工：那边测**记录层**（分片/粘连/EXTRA/deadline），这边测**会话层**
# （错 pin 拒绝、握手失败后宿主继续服务、两格兼容矩阵、协商版本）。两者都必须真实现，
# 因为要证的正是"pin 校验在握手内部"这类只存在于真握手里的性质。
add_executable(session_tls_test tests/session_tls_test.cpp)
target_include_directories(session_tls_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_compile_options(session_tls_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(session_tls_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME session_tls COMMAND session_tls_test)

# 打洞腿上的会话 TLS（COL-38/COL-40）：MinGW 侧没有 Schannel，只能在 MSVC 这里验。
# p2p_tls 是 MSVC 专用（Schannel 真握手），但源码放在 tests/native：平台层 LOC
# 预算不该被测试文件吃掉（boundary 的 platform_loc 只量产品平台目录）。
add_executable(p2p_tls_test ${NYCDESK_TEST_DIR}/p2p_tls_test.cpp)
target_include_directories(p2p_tls_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(p2p_tls_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(p2p_tls_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME p2p_tls COMMAND p2p_tls_test)

# 会话中途捕获/编码故障的恢复验收（假采集后端 + 真 Runner + 真 MF 编码器 + 真回环）。
# 归在这里而不是 MinGW 侧：RunHost 要真的开监听、真的编码，两者都只在平台工程里存在。
# 为什么必须进 ctest：「捕获掉了之后会话会不会自愈」是用户报的「画面丢失」的判据本身，
# 只写在文档里就再没人验它。
add_executable(session_recovery_test tests/session_recovery_test.cpp)
target_include_directories(session_recovery_test PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_compile_options(session_recovery_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(session_recovery_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME session_recovery COMMAND session_recovery_test)

# 认证闸门（2026-12-01，NYCD-82）：空配对码不再等于"跳过 SRP"。
# 归在平台工程的理由同上：拒绝发生在 RunHost 里，而 RunHost 要真的 OpenListener。
add_executable(host_auth_test tests/host_auth_test.cpp)
target_include_directories(host_auth_test PRIVATE ${NYCDESK_COMMON_INCLUDE})
target_compile_options(host_auth_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(host_auth_test PRIVATE nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME host_auth COMMAND host_auth_test)

# ---------------------------------------------------------------------------
# 会话进行中父进程消失 → 端到端（NYCD-95）
# ---------------------------------------------------------------------------
# 与 MinGW 侧（native/CMakeLists.txt）编的是同一份用例与同一个子进程源码，理由同 peer_session：
# 分派链上没有一行平台代码，而 /W4 与 -Wall 不是一套告警。两侧都绿才算这条路径有守。
add_executable(host_parent_gone_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/host_parent_gone_test.cpp)
target_include_directories(host_parent_gone_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(host_parent_gone_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(host_parent_gone_tests PRIVATE
  nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
target_compile_definitions(host_parent_gone_tests PRIVATE
  NYCDESK_HOST_GONE_CHILD="$<TARGET_FILE:nycdesk_host_gone_child_msvc>")
add_test(NAME host_parent_gone COMMAND host_parent_gone_tests --filter=host_parent_gone)

# ---------------------------------------------------------------------------
# 回声探针发什么（NYCD-139）：真 RunClient 跑 count 模式，假被控端在线上抓每一条载荷。
# ---------------------------------------------------------------------------
# 同一份用例在 MinGW 的 nycdesk_tests 里也跑着，理由同 peer_session：回声循环里没有一行
# 平台代码，而发布构建走 MSVC，/W4 与 -Wall 不是一套告警。这里不链替身 —— 本工程有真
# TLS 与真解码器，用例仍然走明文（它问的是"发了什么"，与加密无关）。
add_executable(echo_probe_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/echo_probe_test.cpp)
target_include_directories(echo_probe_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(echo_probe_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(echo_probe_tests PRIVATE
  nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)
add_test(NAME echo_probe_guard COMMAND echo_probe_tests --filter=echo_probe_guard)

# 验收用的宿主子进程。这里**不**编 tests/native/host_parent_gone_child_stubs.cpp：
# 本工程链接 nycdesk_win_media，TLS/编码器都是真实现（MinGW 侧没有平台层，才需要替身）。
add_executable(nycdesk_host_gone_child_msvc ${NYCDESK_TEST_DIR}/host_parent_gone_child.cpp)
target_include_directories(nycdesk_host_gone_child_msvc PRIVATE ${NYCDESK_COMMON_INCLUDE})
target_compile_options(nycdesk_host_gone_child_msvc PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(nycdesk_host_gone_child_msvc PRIVATE
  nycdesk_win_media ws2_32 secur32 crypt32 advapi32 bcrypt ncrypt)

# ---------------------------------------------------------------------------
# 改分辨率必须新建编码器（2026-12-12，宿主僵死/崩溃）
# ---------------------------------------------------------------------------
# 同一份用例在 MinGW 侧也注册着（native/CMakeLists.txt）。这里**不链** nycdesk_win_media：
# 编码器/TLS 出口换成本文件里的记录型替身，才能断言"新建了几颗、有没有人改活动编码器"。
# 被测的是会话层纪律，发布构建（MSVC）必须用同一套 /W4 /WX 再跑一遍。
add_executable(viewport_rebuild_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/viewport_ack_truth_test.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/support/tls_stub.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../common/src/transport/relay.cpp
  socket_win.cpp
  file_canonical_win.cpp)
target_include_directories(viewport_rebuild_tests PRIVATE ${NYCDESK_COMMON_INCLUDE}
  ${NYCDESK_TEST_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/support)
target_compile_options(viewport_rebuild_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
# tests/support/stdout_capture.hpp 用 _open/_dup2 转发 stdout；MinGW 侧没有 _sopen_s，
# 这个 MSVC-only 目标只需关掉对应那条弃用告警，别为一处夹具改公共头。
target_compile_definitions(viewport_rebuild_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(viewport_rebuild_tests PRIVATE nycdesk_common ws2_32 bcrypt)
add_test(NAME viewport_resize_rebuild
  COMMAND viewport_rebuild_tests --filter=viewport_resize_rebuild)
add_test(NAME camera_encoder_failure
  COMMAND viewport_rebuild_tests --filter=camera_encoder_failure)
# 持续异步编码失败 2 帧内必须重建编码器（NYCD-511 M1）：发布构建同样跑一遍。
add_test(NAME async_encoder_rebuild
  COMMAND viewport_rebuild_tests
          --filter=viewport_ack_truth_async_encoder_failure_rebuilds_within_two_frames)

# ---------------------------------------------------------------------------
# W2.1 渲染器回环测试（共享纹理句柄 / BGRA 往返 / NV12 60 帧 SSIM / Resize / 坏帧）
# ---------------------------------------------------------------------------
# 必须在 MSVC 工程里跑：用例直接创建 D3D11 设备与共享纹理，
# MinGW 没有 d3d11/d3dcompiler 的完整 SDK 头，这份用例只能在 MSVC 下编。
add_executable(render_win_test tests/render_win_test.cpp)
target_include_directories(render_win_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_COMMON_INCLUDE})
target_compile_options(render_win_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(render_win_test PRIVATE nycdesk_win_media d3d11 d3dcompiler)
add_test(NAME render_win COMMAND render_win_test)

# ---------------------------------------------------------------------------
# W2.2 本地输入采集测试（绝对轴归一化 / Raw Input 映射 / 录制回放 / 状态机）
# ---------------------------------------------------------------------------
# 这条用例**只走假后端**：RAWMOUSE/RAWKEYBOARD 直接喂进映射逻辑，不需要交互桌面，也不往
# 系统里注入任何事件，所以在无头 runner 与开发者机器上行为一致。
#
# 这里原先还有一层「真注入 → Raw Input 回收」的尽力而为测试，并用 SKIP_RETURN_CODE 77 在无头
# 会话里记 Skipped。2026-11-30 整段删除：它的能力探测本身就会真往用户桌面打字（滚轮 + Shift），
# 两次把 `a` / `Shift+A` 打进用户正在打字的窗口。测试不该有能力打扰用户桌面，所以是删掉而不是
# 加闸门——`SKIP_RETURN_CODE` 也随之删掉，这条用例正常 Passed。
# 真实投递链路只能在用户同意的窗口里手工验，见 docs/test-injection-gate.md。
add_executable(local_input_test tests/local_input_test.cpp)
target_include_directories(local_input_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_COMMON_INCLUDE})
target_compile_options(local_input_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(local_input_test PRIVATE nycdesk_win_media user32)
add_test(NAME local_input COMMAND local_input_test)

# 设备身份：生成/持久化/重载同一公钥、DPAPI 密文、损坏文件隔离、文件 DACL。
# 必须链接 nycdesk_win_media（device_identity.cpp 在里面）而不是只编源码：
# 这样「DACL 是 secure_file 设的」这条被测性质与产品代码是同一份实现。
add_executable(device_identity_test tests/device_identity_test.cpp)
target_include_directories(device_identity_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_COMMON_INCLUDE})
target_compile_options(device_identity_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(device_identity_test PRIVATE nycdesk_win_media)
add_test(NAME device_identity COMMAND device_identity_test)

# manifest 验签原语：夹具取 Go 侧签发的跨语言向量（testdata/vector-v1.json），
# 验的是「两个实现（Go 签 / Windows 验）对同一段字节得到同一结论」，
# 以及「CNG 自己接不接受高 S」这条必须实测的行为。
add_executable(ecdsa_verify_test tests/ecdsa_verify_test.cpp)
target_include_directories(ecdsa_verify_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_COMMON_INCLUDE})
target_compile_options(ecdsa_verify_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(ecdsa_verify_test PRIVATE nycdesk_win_media)
add_test(NAME ecdsa_verify COMMAND ecdsa_verify_test)

# ---------------------------------------------------------------------------
# 系统光标读取（GetIconInfo / GetDIBits 两条来源：32bpp alpha 与 1bpp AND/XOR 掩码）
# ---------------------------------------------------------------------------
# 必须在 MSVC 下跑：GetDIBits 的 1bpp→32bpp 转换与双高掩码（单色光标的 AND 在上、XOR 在下）
# 是 Win32 行为，MinGW 侧没有对应实现可测。合成数学本身在 MinGW 的 cursor_bake 套件里。
add_executable(cursor_capture_test tests/cursor_capture_test.cpp)
target_include_directories(cursor_capture_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_COMMON_INCLUDE})
target_compile_options(cursor_capture_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(cursor_capture_test PRIVATE nycdesk_win_media)
add_test(NAME cursor_capture COMMAND cursor_capture_test)

# ---------------------------------------------------------------------------
# 会话电源请求（构造置起 / 析构恢复 / 嵌套只降一层）
# ---------------------------------------------------------------------------
# 必须在 MSVC 下跑：SetThreadExecutionState 是线程级请求，探针就是它自己的返回值
# （调用前状态），MinGW 侧没有这条语义可测。这条用例守的是「析构忘记还原」——
# 它不会报错，只会让这台机器从此不再自动省电，几个月后才在功耗数据里显形。
add_executable(session_wakelock_test tests/session_wakelock_test.cpp)
target_include_directories(session_wakelock_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(session_wakelock_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(session_wakelock_test PRIVATE nycdesk_win_media)
add_test(NAME session_wakelock COMMAND session_wakelock_test)

# ---------------------------------------------------------------------------
# 剪贴板后端（schema_rev 34，NYCD-328 阶段二）：真机读写一次用户的剪贴板。
#
# 为什么必须在 MSVC 下跑：OpenClipboard / GetClipboardData / SetClipboardData 是
# Win32 独有调用，MinGW 侧的假后端证明不了 HGLOBAL 归属与 CF_UNICODETEXT 的结尾 NUL。
# 为什么它自己会跳过：CI 的 Windows runner 与 Session 0 服务里没有交互式剪贴板，
# OpenClipboard 直接失败 —— 那时用例打印 skip 行并通过（不是假绿，是这台机器上没有
# 可测的对象）。用例结束会把用户原来的文本放回去。
add_executable(clipboard_win_test tests/clipboard_win_test.cpp)
target_include_directories(clipboard_win_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
  ${NYCDESK_TEST_DIR}/../support
  ${NYCDESK_COMMON_INCLUDE})
target_compile_options(clipboard_win_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(clipboard_win_test PRIVATE nycdesk_win_media)
add_test(NAME clipboard_win COMMAND clipboard_win_test)

# 剪贴板「先量后拷」上限（NYCD-351 N-05）：超限文本/PNG 必须拒，Describe 只读头。
add_executable(clipboard_win_limit_test ${NYCDESK_TEST_DIR}/clipboard_win_limit_test.cpp)
target_include_directories(clipboard_win_limit_test PRIVATE
  ${NYCDESK_COMMON_INCLUDE}
  ${NYCDESK_TEST_DIR}/../support)
target_compile_options(clipboard_win_limit_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(clipboard_win_limit_test PRIVATE nycdesk_win_media)
add_test(NAME clipboard_win_limit COMMAND clipboard_win_limit_test)

# ---------------------------------------------------------------------------
# 隐私遮罩（schema_rev 12）：真窗口的显示/置顶/点击穿透/捕获排除位
# ---------------------------------------------------------------------------
# 必须在有交互桌面的 MSVC 会话里跑：用例要的是真窗口（FindWindow / GetWindowLongPtr /
# GetWindowDisplayAffinity），MinGW 侧没有这些实现。锁屏**动作**不在这里做（会锁掉跑用例
# 的机器）；锁状态观察在 `tests/native/session_control_win_test.cpp` 里靠「与独立观测对账」来验，
# 所以锁屏与解锁两种机器上都必须过。用例放 tests/native/：不占平台 LOC 预算。
add_executable(session_control_win_test ${NYCDESK_TEST_DIR}/session_control_win_test.cpp)
target_include_directories(session_control_win_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_compile_options(session_control_win_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(session_control_win_test PRIVATE nycdesk_win_media user32 shell32)
add_test(NAME session_control_win COMMAND session_control_win_test)
# 用例里用 77 表示「本机无法独立观测锁状态」。没有这一行，ctest 会把 77 当失败；
# 而退出 0 会让「没判」显示成 Passed —— 两种都是假结论，所以这里显式登记退出码
# （与 local_input 同一套约定）。
set_tests_properties(session_control_win PROPERTIES SKIP_RETURN_CODE 77)
# 滚轮两轴的符号换算（纯 constexpr，不碰设备）
# ---------------------------------------------------------------------------
# 单独一条用例的理由：这两条换算（纵向恒等、横向取反）是「内容跟手」在宿主侧的唯一定义，
# 而 SendInput 没法在 ctest 里断言。`input_win.cpp` 与 `local_input_win.cpp` 都只从这里取值，
# 所以这条用例失败 = 两条轴里有一条会反向，且症状会出现在用户手上而不是日志里。
add_executable(wheel_axis_test tests/wheel_axis_test.cpp)
target_include_directories(wheel_axis_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(wheel_axis_test PRIVATE ${NYCDESK_MSVC_FLAGS})
add_test(NAME wheel_axis COMMAND wheel_axis_test)

# MF 错误码映射与 DIB 头约定（NYCD-351 N-17）：纯机械判据，不碰设备。
# FromHr 把 MF 错误码合流到公共 8 个状态（上层据此决定重试还是换档）；TopDownBgraInfo
# 的负高度是「行 0 是屏幕最上面」的唯一约定 —— 两处都没有别的用例盯着。
add_executable(camera_occlusion_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/camera_occlusion_test.cpp)
target_include_directories(camera_occlusion_tests PRIVATE ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(camera_occlusion_tests PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(camera_occlusion_tests PRIVATE nycdesk_common)
add_test(NAME camera_occlusion COMMAND camera_occlusion_tests)

add_executable(mf_common_test ${NYCDESK_ROOT}/tests/native/mf_common_test.cpp)
target_include_directories(mf_common_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_COMMON_INCLUDE})
target_compile_options(mf_common_test PRIVATE ${NYCDESK_MSVC_FLAGS})
add_test(NAME mf_common COMMAND mf_common_test)

# 顶层异常取证（NYCD-136）：必须真的崩一次才能证明「崩了会自己说话」。
# 与 wheel_axis 放在一起的理由相同：它验的是**只有跑起来才成立**的一类契约
# （崩溃行 + 原始退出码 + 转储），进程内怎么写都证明不了。
add_executable(crash_handler_test tests/crash_handler_test.cpp)
target_include_directories(crash_handler_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_ROOT}/tests/support)
target_compile_options(crash_handler_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(crash_handler_test PRIVATE nycdesk_win_media)
add_test(NAME crash_handler COMMAND crash_handler_test)

# GPU 缩放快路的**所有权**契约（NYCD-136，就是这次真机崩溃的根因）：
# 只碰 D3D11，不需要 WGC/桌面，所以锁屏/无人值守的机器上也能跑 —— 现场那种
# 「拖一分钟才炸」的两帧窗口，靠真机碰运气抓不住。
add_executable(d3d_scale_test tests/d3d_scale_test.cpp)
target_include_directories(d3d_scale_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NYCDESK_ROOT}/tests/support)
target_compile_options(d3d_scale_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(d3d_scale_test PRIVATE nycdesk_win_media d3d11 dxgi)
add_test(NAME d3d_scale COMMAND d3d_scale_test)
# 用例在「拿不到 D3D11 设备」时以 77 退出（探测见 d3d_scale_test.cpp 的 BuildScene）。
# 没有这一行，ctest 把 77 当失败 —— CI 的 windows runner 没有显卡，2026-12-10 实测
# 这条就这么判红过一次（31 - d3d_scale Failed）。与 local_input / session_control_win 同一套约定。
set_tests_properties(d3d_scale PROPERTIES SKIP_RETURN_CODE 77)

# ---------------------------------------------------------------------------
# W2.3 peer 单二进制（host + client 合一，`--both` 同进程自连）
# ---------------------------------------------------------------------------
# 产物落在 build/win_media/nycdesk_peer.exe，与 nycdesk_host / nycdesk_client 同目录，
# tools/test/matrix/loopback.sh 直接按这个路径调用。
# 参数解析单独成 TU（native/peer/args.cpp），因此单测只编它，不需要链平台库。
set(NYCDESK_PEER_DIR "${NYCDESK_ROOT}/native/peer")
add_executable(nycdesk_peer ${NYCDESK_PEER_DIR}/main.cpp ${NYCDESK_PEER_DIR}/args.cpp)
target_include_directories(nycdesk_peer PRIVATE ${NYCDESK_PEER_DIR} ${NYCDESK_COMMON_INCLUDE}
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nycdesk_peer PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(nycdesk_peer PRIVATE nycdesk_win_media nycdesk_common ws2_32)

add_executable(peer_args_test ${NYCDESK_PEER_DIR}/tests/args_test.cpp ${NYCDESK_PEER_DIR}/args.cpp)
target_include_directories(peer_args_test PRIVATE ${NYCDESK_PEER_DIR})
target_compile_options(peer_args_test PRIVATE ${NYCDESK_MSVC_FLAGS})
add_test(NAME peer_args COMMAND peer_args_test)

# ---------------------------------------------------------------------------
# W2.4 Flutter FFI v1（纯 C ABI 的 DLL）
# ---------------------------------------------------------------------------
# 为什么是 SHARED 而不是把 nycdesk_win_media 改成 SHARED：
#   win_media 是平台实现库，4 个既有 ctest 直接静态链接它（render_win / local_input /
#   peer_args / tls_loopback）。改成 SHARED 会让它们全部变成运行期加载，还要处理导出符号
#   与 .dll 搜索路径；而 Flutter 只需要一个稳定的 C 边界。所以另建一层薄 DLL。
# 产物固定落在 build/win_media/nycdesk_ffi.dll（与其它验收产物同目录，脚本不猜路径）。
set(NYCDESK_FFI_DIR "${NYCDESK_ROOT}/native/ffi")
add_library(nycdesk_ffi SHARED ${NYCDESK_FFI_DIR}/nycdesk_ffi.cpp)
target_include_directories(nycdesk_ffi PRIVATE ${NYCDESK_COMMON_INCLUDE} ${CMAKE_CURRENT_SOURCE_DIR})
# NYCDESK_FFI_BUILD 决定头文件里的 __declspec(dllexport)；Dart 侧不定义即为 import 语义。
target_compile_definitions(nycdesk_ffi PRIVATE NYCDESK_FFI_BUILD)
target_compile_options(nycdesk_ffi PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(nycdesk_ffi PRIVATE nycdesk_win_media nycdesk_common ws2_32 user32)
set_target_properties(nycdesk_ffi PROPERTIES OUTPUT_NAME nycdesk_ffi)

# ---------------------------------------------------------------------------
# FFI v1.4 边界冒烟（帧尺寸贯通 / 帧级失败 / 实例销毁竞态）
# ---------------------------------------------------------------------------
# 链接导入库而不是 LoadLibrary：这样「Dart 绑定的符号是否真的导出」在链接期就被检查到。
# 依赖 nycdesk_ffi 保证 DLL 与 exe 同目录（ctest 的 cwd 是 build/win_media）。
add_executable(ffi_smoke_test ${NYCDESK_TEST_DIR}/ffi_smoke_test.cpp)
# COMMON_INCLUDE：ffi_status.hpp 的全覆盖断言要看见 Status 枚举本体（与 .so 同一份头）。
# TEST_DIR：ffi_host_proc.hpp 放在 tests/native（用例夹具不该记进平台 LOC 预算）。
target_include_directories(ffi_smoke_test PRIVATE ${NYCDESK_FFI_DIR} ${NYCDESK_COMMON_INCLUDE} ${NYCDESK_TEST_DIR})
target_compile_options(ffi_smoke_test PRIVATE ${NYCDESK_MSVC_FLAGS})
# ws2_32：1d) 段自己起一个只听不 accept 的 socket 当「沉默对端」（重复拨号用例）。
# 它不会经 nycdesk_ffi 传递过来（PRIVATE 链接不给导入方）。
target_link_libraries(ffi_smoke_test PRIVATE nycdesk_ffi ncrypt ws2_32)
# ncrypt：第 0 段要枚举并清掉上次被强杀留下的自签身份容器（CNG 持久容器是每用户持久的，
# 不清理就会在用户的 KSP 里越积越多）。
add_dependencies(ffi_smoke_test nycdesk_ffi)
add_test(NAME ffi_smoke COMMAND ffi_smoke_test)

# FFI 生命周期 / struct_size 前缀 / 文件入口会话守卫（NYCD-351 N-06/N-12/N-14/N-18）。
add_executable(ffi_lifecycle_test ${NYCDESK_TEST_DIR}/ffi_lifecycle_test.cpp)
target_include_directories(ffi_lifecycle_test PRIVATE
  ${NYCDESK_FFI_DIR}
  ${NYCDESK_COMMON_INCLUDE}
  ${NYCDESK_TEST_DIR}/../support)
target_compile_options(ffi_lifecycle_test PRIVATE ${NYCDESK_MSVC_FLAGS})
target_link_libraries(ffi_lifecycle_test PRIVATE nycdesk_ffi ws2_32)
add_dependencies(ffi_lifecycle_test nycdesk_ffi)
add_test(NAME ffi_lifecycle COMMAND ffi_lifecycle_test)

# 跨机复制双向补齐（v1.28）：真 host + 真 DLL + 真磁盘，1KB/10MB 双向 sha 相等。
# 用例与 host 拉起器放 tests/native：验的是平台层行为，但代码行不该记进平台 LOC 预算。
add_executable(ffi_cross_copy_test ${NYCDESK_TEST_DIR}/ffi_cross_copy_test.cpp)
target_include_directories(ffi_cross_copy_test PRIVATE
  ${NYCDESK_FFI_DIR}
  ${NYCDESK_COMMON_INCLUDE}
  ${NYCDESK_TEST_DIR}
  ${NYCDESK_TEST_DIR}/../support)
target_compile_options(ffi_cross_copy_test PRIVATE ${NYCDESK_MSVC_FLAGS})
# nycdesk_common：文件哈希复用产品侧的 Sha256Hasher（不另写一份哈希）。
target_link_libraries(ffi_cross_copy_test PRIVATE nycdesk_ffi nycdesk_common ncrypt ws2_32)
add_dependencies(ffi_cross_copy_test nycdesk_ffi)
add_test(NAME ffi_cross_copy COMMAND ffi_cross_copy_test)
