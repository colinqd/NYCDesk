# nycdesk_common 静态库：平台无关的纯逻辑（黑帧判定、回退阶梯、坐标映射、帧重组、
# 会话状态机、profile 参数）。平台层只允许依赖它的**头文件接口**，不允许反向依赖。
#
# 平台无关性自检（B4 验收）：在 native/common 下 grep 平台头与图形 API 的三个关键字，
# 必须零命中。注意本文件也不能出现那三个字面量，否则自检会命中自己。

add_library(nycdesk_common STATIC
  src/clock.cpp
  src/black_frame.cpp
  src/capture_ladder.cpp
  src/display_map.cpp
  src/frame_assembler.cpp
  src/session_state.cpp
  src/profile_config.cpp
  src/json/json.cpp
  src/transport/framing.cpp
  src/transport/channel.cpp
  src/session/host_runner.cpp
  src/session/client_runner.cpp
  src/session/srp_handshake.cpp
  src/media/bgra_to_nv12.cpp
  src/media/video_wire.cpp
  src/media/bmp.cpp
  src/media/quality.cpp
  src/input/input_pipeline.cpp
  src/input/keymap.cpp
  src/crypto/bignum_vendor.cpp
  src/crypto/random.cpp
  src/crypto/sha2.cpp
  src/crypto/kdf.cpp
  src/crypto/srp6a.cpp
  src/crypto/replay_window.cpp
  src/crypto/pin_store.cpp
)

target_include_directories(nycdesk_common PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# random.cpp 走 BCryptGenRandom（D-018）；bcrypt.lib 由静态库消费者继承。
if(WIN32)
  target_link_libraries(nycdesk_common PUBLIC bcrypt)
endif()

target_compile_options(nycdesk_common PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(nycdesk_common PRIVATE -Werror)
endif()
