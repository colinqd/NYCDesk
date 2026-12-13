# native/host —— Linux 侧的薄壳构建入口（被控端 nycdesk_host + 主控端 nycdesk_client）
#
# 为什么单独一个工程、而不并进 native/linux_media：薄壳要链的东西比平台层多得多
# （common 的会话层、信令客户端、crypto 全都要），而 linux_media 自己那套构建刻意保持
# 「只有平台层 + 必需的 common 片段」。把会话层塞进平台层工程会让平台层的编译时间与依赖
# 面一起膨胀，也模糊了「平台层只编 OS API」这条边界。
#
# 与 Windows 侧（native/win_media 里的 nycdesk_host.exe）的关系：源码是同一份
# native/host/main.cpp 与 native/client/main.cpp，差别只在平台实现（TLS / 捕获 / 注入）。
# 这正是「薄壳」的意思 —— 里面没有一行平台代码。
#
# 用法（Linux 或 WSL2）：
#   cmake -S native/host -B build/linux_host -G Ninja \
#         -DNYCDESK_OPENH264_ROOT=<解包后的 /usr 前缀，可选>
#   cmake --build build/linux_host
#   build/linux_host/nycdesk_host --help

cmake_minimum_required(VERSION 3.20)
project(nycdesk_linux_host LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "native/host 的 Linux 构建只能在 Linux 上配置（当前 ${CMAKE_SYSTEM_NAME}）")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 静态库要被 libnycdesk_ffi.so 链接，所以必须整体编成位置无关代码（-fPIC）。
# 只给 .so 目标加 -fPIC 不够：它链接的静态库里的重定位同样进不了共享对象。
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "构建类型（默认 Release）" FORCE)
endif()

# 平台层：两个开关都必须开（薄壳要用捕获/编码/注入/TLS，缺一个就链不上）。
set(NYCDESK_LINUX_MEDIA ON CACHE BOOL "构建 Linux 平台媒体层" FORCE)
set(NYCDESK_LINUX_CAPTURE ON CACHE BOOL "构建 X11/libva/OpenSSL 级" FORCE)

find_package(OpenSSL REQUIRED)

# common 先加：linux_media 看到 nycdesk_common 目标后就不再自己编那批 common 源文件
# （同一符号编两份会在链接期报重复定义，见 linux_media/CMakeLists.txt 的说明）。
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../common ${CMAKE_BINARY_DIR}/common)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../linux_media ${CMAKE_BINARY_DIR}/linux_media)

# common 与 transport 在 Linux 上是**互相引用**的：common 的 net_socket.cpp 调
# transport::PlatformNet()（表在 socket_linux.cpp），而 transport 的 keymap_evdev.cpp 用
# common 的 keymap。两个静态库各只声明一个方向时，链接行上只会出现一次，
# 后处理的那个库就找不到前一个的符号（表现为「符号明明存在却 undefined」）。
# 把反向边也声明出来，CMake 才会在链接行上重复这一组库。
# 两条反向边都要声明：common 的 net_socket 调 PlatformNet（transport），
# session_tls 调 DialTls（capture）。CMake 看到环之后才会在链接行上重复这一组库。
target_link_libraries(nycdesk_common INTERFACE nycdesk_linux_transport nycdesk_linux_capture)

# 与 Windows 侧（native/win_media 的 nycdesk_common）保持同一份「薄壳专用」源文件清单：
# 信令客户端与中继要调平台的 Dial，而 native/common 的 MinGW 单测不链接它，
# 所以这几个文件历来只加进平台工程的 common 目标里。Linux 侧同理。
target_sources(nycdesk_common PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../common/src/input/local_input_stub.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../common/src/signaling/signaling_client.cpp
  # --via-signaling 的两个入口：ResolveViaSignaling（lookup 回落）与 MakeClientPunchSource
  # （直连打洞，NYCD-166/178）。Windows 侧一直在清单里；Linux 侧漏掉这两行时 nycdesk_client
  # 与 libnycdesk_ffi.so 要么链接期 undefined reference，要么「成功」带两个未定义符号出产
  # （dlopen 时才炸）。两边必须同一份清单。NYCD-194 与 NYCD-195 各自撞到一次。
  ${CMAKE_CURRENT_SOURCE_DIR}/../common/src/signaling/punch_source.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../common/src/signaling/session_bootstrap.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../common/src/transport/relay.cpp
)

set(NYCDESK_LINUX_FLAGS -Wall -Wextra -Wpedantic -Werror)

# 静态库之间是**环形**依赖（common 的 net_socket/session_tls 调平台的 PlatformNet/DialTls，
# 平台层又用 common 的 DisplayMap/keymap/判据）。GNU ld 对静态库只按出现顺序解析一遍，
# 所以这里把三个库按依赖顺序写两遍 —— 这是「重复列库」而不是 `--start-group`：
# 前者在链接日志里一眼能看出意图，后者是个对全局生效的开关。
# （CMake 的 $<LINK_GROUP:RESCAN> 需要 3.24，Ubuntu 22.04 的 3.22 没有。）
add_library(nycdesk_linux_runtime INTERFACE)
target_link_libraries(nycdesk_linux_runtime INTERFACE
  # TLS 级单独成库（NYCD-254 的后续）：它要在只有 libssl-dev 的车道上就能编，所以不能
  # 再藏在 capture 里。链接顺序放在 capture 之前：capture 依赖它，不是反过来。
  nycdesk_linux_tls
  nycdesk_linux_capture nycdesk_linux_transport nycdesk_common
)

add_executable(nycdesk_host
  ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp
  # NYCD-146：端口映射（PCP / NAT-PMP / UPnP-IGD）。与 Windows 侧同一份源码。
  ${CMAKE_CURRENT_SOURCE_DIR}/port_map.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/port_map_net.cpp)
add_executable(nycdesk_client ${CMAKE_CURRENT_SOURCE_DIR}/../client/main.cpp)

foreach(shell nycdesk_host nycdesk_client)
  target_include_directories(${shell} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../common/include
  )
  target_compile_options(${shell} PRIVATE ${NYCDESK_LINUX_FLAGS})
  # 平台层（捕获/编码/解码/注入/TLS/身份）+ 传输层（POSIX socket 表）+ common。
  # transport 显式写一遍：它在 capture 库里是 PRIVATE 链接，不会自动传下来。
  target_link_libraries(${shell} PRIVATE
    nycdesk_linux_runtime
    OpenSSL::SSL
    OpenSSL::Crypto
  )
endforeach()

# ---------------------------------------------------------------------------
# Flutter 的 C 边界：libnycdesk_ffi.so
# ---------------------------------------------------------------------------
# 与 Windows 侧同一个源文件（native/ffi/nycdesk_ffi.cpp），平台差异全在 ffi_platform.hpp。
# 产物名固定为 libnycdesk_ffi.so：Dart 侧按这个文件名加载（见 apps/desktop_ui/lib/native/）。
add_library(nycdesk_ffi SHARED ${CMAKE_CURRENT_SOURCE_DIR}/../ffi/nycdesk_ffi.cpp)
target_include_directories(nycdesk_ffi PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../common/include
  ${CMAKE_CURRENT_SOURCE_DIR}/../linux_media
)
# 头文件里的 __attribute__((visibility("default"))) 由 NYCDESK_FFI_BUILD 决定。
target_compile_definitions(nycdesk_ffi PRIVATE NYCDESK_FFI_BUILD)
target_compile_options(nycdesk_ffi PRIVATE ${NYCDESK_LINUX_FLAGS} -fvisibility=hidden)
target_link_libraries(nycdesk_ffi PRIVATE nycdesk_linux_runtime OpenSSL::SSL OpenSSL::Crypto)
set_target_properties(nycdesk_ffi PROPERTIES OUTPUT_NAME nycdesk_ffi)

# FFI 冒烟：直接链 .so（不是 dlopen），所以「Dart 要的符号没导出」在链接期就红。
enable_testing()
add_executable(ffi_linux_smoke ${CMAKE_CURRENT_SOURCE_DIR}/../ffi/tests/ffi_linux_smoke.cpp)
# 用例骨架复用 tests/native 的 mini_test（与 Windows 侧同一套 CHECK/TEST 口径）。
# common/include：ffi_status.hpp 的映射表以 nycdesk/common/status.hpp 为输入（全覆盖断言
# 需要枚举本体），所以冒烟用例也要能看见它 —— 与 .so 自己那份 include 一致。
target_include_directories(ffi_linux_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../ffi
                                                  ${CMAKE_CURRENT_SOURCE_DIR}/../common/include
                                                  ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/native
                                                  ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/support)
target_compile_options(ffi_linux_smoke PRIVATE ${NYCDESK_LINUX_FLAGS})
target_link_libraries(ffi_linux_smoke PRIVATE nycdesk_ffi)
add_test(NAME ffi_linux_smoke COMMAND ffi_linux_smoke)

message(STATUS "linux host: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} / ${CMAKE_BUILD_TYPE}")
