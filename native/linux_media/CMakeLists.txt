# native/linux_media —— Linux 平台媒体层（socket / evdev 键映射 / X11·VAAPI·XTest 探测骨架）
#
# 为什么是独立工程（与 native/win_media 同理）：
#   native/ 顶层工程是「平台无关 + MinGW 单测」口径；这里必须是 Linux 上的 GCC/Clang，
#   两者的告警档位和系统头完全不同（例如 winsock2.h 与 sys/socket.h 互斥）。
#   混在一个工程里会让任意一方改编译选项时打到另一方。
#
# 默认 OFF，且只允许在 Linux 上打开：Windows/macOS 上 `-DNYCDESK_LINUX_MEDIA=ON`
#   必须显式报错，而不是悄悄构建出一份不可用的产物。
#
# 用法（Linux，或 WSL2）：
#   cmake -S native/linux_media -B /tmp/nycdesk_linux -G Ninja -DNYCDESK_LINUX_MEDIA=ON
#   cmake --build /tmp/nycdesk_linux
#   ctest --test-dir /tmp/nycdesk_linux --output-on-failure

cmake_minimum_required(VERSION 3.20)

# 作为独立工程时自己声明 project()；被别的工程 add_subdirectory 时沿用上层。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(nycdesk_linux_media LANGUAGES CXX)
endif()

option(NYCDESK_LINUX_MEDIA "构建 Linux 平台媒体层（仅 Linux + GCC/Clang）" OFF)
if(NOT NYCDESK_LINUX_MEDIA)
  message(STATUS "NYCDESK_LINUX_MEDIA=OFF → 跳过 native/linux_media（默认不构建）")
  return()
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

# 零告警是硬要求：-Werror 不能关，否则平台层的告警会随构建日志一起被忽略。
set(NYCDESK_LINUX_FLAGS -Wall -Wextra -Wpedantic -Werror)

# ---------------------------------------------------------------------------
# 平台库
# ---------------------------------------------------------------------------
# keymap.cpp 来自 native/common：本文件的合法性校验必须复用
# input::ValidateScanCode（唯一权威），不能在这里复制一份位运算。
add_library(nycdesk_linux_media STATIC
  socket_linux.cpp
  # 传输契约的唯一实现（与 Winsock 侧共用一份）：socket_linux.cpp 只是 net_platform.hpp 的表。
  ${NYCDESK_COMMON_DIR}/src/transport/net_socket.cpp
  keymap_evdev.cpp
  platform_caps_linux.cpp
  ${NYCDESK_COMMON_DIR}/src/input/keymap.cpp
)
target_include_directories(nycdesk_linux_media
  PUBLIC ${NYCDESK_COMMON_INCLUDE}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_options(nycdesk_linux_media PRIVATE ${NYCDESK_LINUX_FLAGS})

# ---------------------------------------------------------------------------
# 单测（复用 tests/native 的自研框架与 main）
# ---------------------------------------------------------------------------
# 期望值来自 Linux input-event-codes.h 与 net.hpp 契约；用例只依赖 127.0.0.1，
# 不需要 X server / VA-API 设备，所以在 WSL2 里可以完整跑。
enable_testing()

add_executable(linux_media_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  tests/keymap_evdev_test.cpp
  tests/socket_linux_test.cpp
  tests/platform_caps_test.cpp
)
target_include_directories(linux_media_tests
  PRIVATE
    ${NYCDESK_TEST_DIR}
    ${NYCDESK_COMMON_INCLUDE}
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_options(linux_media_tests PRIVATE ${NYCDESK_LINUX_FLAGS})
target_link_libraries(linux_media_tests PRIVATE nycdesk_linux_media)

add_test(NAME keymap_evdev COMMAND linux_media_tests --filter=keymap_evdev)
add_test(NAME socket_linux COMMAND linux_media_tests --filter=socket_linux)
add_test(NAME platform_caps COMMAND linux_media_tests --filter=platform_caps)
add_test(NAME linux_media_all_suites COMMAND linux_media_tests)

message(STATUS "linux_media: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} / ${CMAKE_BUILD_TYPE}")
