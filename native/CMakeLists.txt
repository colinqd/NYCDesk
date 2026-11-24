cmake_minimum_required(VERSION 3.16)
project(nycdesk_native LANGUAGES CXX)

# ---------------------------------------------------------------------------
# NYCDesk native 顶层构建（Stage B：native/common 纯逻辑 + 单测）
#
# 约定：
#   * 只用 C++17 标准库，无第三方依赖（禁止 gtest/catch2）；
#   * 三道告警 -Wall -Wextra -Wpedantic 恒定开启，NYCDESK_WERROR=ON 时追加 -Werror，
#     Debug 构建也必须零告警（本机自验用过 -DNYCDESK_WERROR=ON 重建）；
#   * 平台层（native/win_media、native/linux_media）本机不可编译，不进入本构建。
#
# 用法：
#   cmake -S native -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Debug
#   cmake --build build/native
#   ctest --test-dir build/native --output-on-failure
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "构建类型（默认 Debug）" FORCE)
endif()

option(NYCDESK_WERROR "把编译告警当错误（自验用 -DNYCDESK_WERROR=ON）" OFF)

# 单测源码在仓库根的 tests/native/ 下（不属于 native/ 子树），这里显式列文件，
# 不额外增加 tests/native/CMakeLists.txt —— 保持文件清单与任务书一致。
set(NYCDESK_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../tests/native")

add_subdirectory(common)

enable_testing()

set(NYCDESK_TEST_SOURCES
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/types_test.cpp
  ${NYCDESK_TEST_DIR}/black_frame_test.cpp
  ${NYCDESK_TEST_DIR}/capture_ladder_test.cpp
  ${NYCDESK_TEST_DIR}/display_map_test.cpp
  ${NYCDESK_TEST_DIR}/frame_assembler_test.cpp
  ${NYCDESK_TEST_DIR}/session_state_test.cpp
  ${NYCDESK_TEST_DIR}/profile_config_test.cpp
  ${NYCDESK_TEST_DIR}/protocol_header_test.cpp
  ${NYCDESK_TEST_DIR}/json_test.cpp
  ${NYCDESK_TEST_DIR}/protocol_codec_test.cpp
  ${NYCDESK_TEST_DIR}/scancode_test.cpp
  ${NYCDESK_TEST_DIR}/framing_test.cpp
  ${NYCDESK_TEST_DIR}/channel_test.cpp
  ${NYCDESK_TEST_DIR}/color_convert_test.cpp
  ${NYCDESK_TEST_DIR}/srp6a_test.cpp
  ${NYCDESK_TEST_DIR}/srp_handshake_test.cpp
  ${NYCDESK_TEST_DIR}/crypto_kdf_test.cpp
  ${NYCDESK_TEST_DIR}/replay_window_test.cpp
  ${NYCDESK_TEST_DIR}/pin_store_test.cpp
  ${NYCDESK_TEST_DIR}/verifier_store_test.cpp
  ${NYCDESK_TEST_DIR}/input_pipeline_test.cpp
  ${NYCDESK_TEST_DIR}/keymap_test.cpp
  ${NYCDESK_TEST_DIR}/video_wire_test.cpp
  ${NYCDESK_TEST_DIR}/quality_test.cpp
  ${NYCDESK_TEST_DIR}/input_grant_test.cpp
  ${NYCDESK_TEST_DIR}/peer_session_test.cpp
  ${NYCDESK_TEST_DIR}/log_event_test.cpp
  # 只含 static_assert + 取函数地址的编译门禁 TU（MSVC 侧由 win_media 的 CMake 编同一份文件）
  ${NYCDESK_TEST_DIR}/codec_compile_check.cpp
)

add_executable(nycdesk_tests ${NYCDESK_TEST_SOURCES})
target_include_directories(nycdesk_tests PRIVATE ${NYCDESK_TEST_DIR})
# pin_store 的并发首连用例用 std::thread 制造竞争；POSIX 线程模型下需要 -pthread。
find_package(Threads REQUIRED)
target_link_libraries(nycdesk_tests PRIVATE nycdesk_common Threads::Threads)
# 三端共用的协议样本目录（P1-10 会拿同一批文件喂 Go / Dart）；
# 传绝对路径是为了让 ctest 在任何工作目录下都能跑。
target_compile_definitions(nycdesk_tests PRIVATE
  NYCDESK_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/contract/fixtures"
)
target_compile_options(nycdesk_tests PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(nycdesk_tests PRIVATE -Werror)
endif()

# 一个二进制跑全部用例（不引入 gtest）；每个套件另注册一条 CTest，
# 这样 `ctest -R "black_frame|capture_ladder"` 也能按套件跑。
foreach(suite
    types
    black_frame
    capture_ladder
    display_map
    frame_assembler
    session_state
    profile_config
    protocol_header
    json
    protocol_codec
    scancode
    framing
    channel
    color_convert
    srp6a
    srp_handshake
    crypto_kdf
    replay_window
    pin_store
    verifier_store
    input_pipeline
    keymap
    video_wire
    quality
    input_grant
    peer_session
    peer_media
    log_event
  )
  add_test(NAME ${suite} COMMAND nycdesk_tests --filter=${suite})
endforeach()
add_test(NAME all_suites COMMAND nycdesk_tests)

# ---------------------------------------------------------------------------
# 跨语言互通工具（Go 编码 → C++ 解码/重编码 → Go 验，驱动脚本 tools/test/interop-codec.sh）
# ---------------------------------------------------------------------------
# 它不是单测：单测进程里跑不了 Go 的编码器，跨语言只有跨进程才测得了。
# 不进 CTest —— 那条链需要 Go 工具链，CMake 侧不该假定它存在（脚本自己会检查并给结论）。
add_executable(nycdesk_interop ${CMAKE_CURRENT_SOURCE_DIR}/../tools/test/interop/cpp_interop.cpp)
target_link_libraries(nycdesk_interop PRIVATE nycdesk_common)
target_compile_options(nycdesk_interop PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(nycdesk_interop PRIVATE -Werror)
endif()
