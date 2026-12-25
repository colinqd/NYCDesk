cmake_minimum_required(VERSION 3.14)
project(runner LANGUAGES CXX)

# Define the application target. To change its name, change BINARY_NAME in the
# top-level CMakeLists.txt, not the value here, or `flutter run` will no longer
# work.
#
# Any new source files that you add to the application should be added here.
add_executable(${BINARY_NAME} WIN32
  "cursor_clip_bridge.cpp"
  "display_topology_probe.cpp"
  "gpu_watchdog.cpp"
  "ime_bridge.cpp"
  "flutter_window.cpp"
  "native_texture_bridge.cpp"
  "render_fallback_panel.cpp"
  "render_health_probe.cpp"
  "main.cpp"
  "method_channel_binding.cpp"
  "utils.cpp"
  "win32_window.cpp"
  "${FLUTTER_MANAGED_DIR}/generated_plugin_registrant.cc"
  "Runner.rc"
  "runner.exe.manifest"
)

# Apply the standard set of build settings. This can be removed for applications
# that need different build settings.
apply_standard_settings(${BINARY_NAME})

# Add preprocessor definitions for the build version.
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION=\"${FLUTTER_VERSION}\"")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_MAJOR=${FLUTTER_VERSION_MAJOR}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_MINOR=${FLUTTER_VERSION_MINOR}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_PATCH=${FLUTTER_VERSION_PATCH}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_BUILD=${FLUTTER_VERSION_BUILD}")

# Disable Windows macros that collide with C++ standard library functions.
target_compile_definitions(${BINARY_NAME} PRIVATE "NOMINMAX")

# Add dependency libraries and include directories. Add any application-specific
# dependencies here.
target_link_libraries(${BINARY_NAME} PRIVATE flutter flutter_wrapper_app)
target_link_libraries(${BINARY_NAME} PRIVATE "dwmapi.lib" "shell32.lib")
# 共享纹理桥：D3D11CreateDevice / OpenSharedResource1 / DXGI 共享句柄。
target_link_libraries(${BINARY_NAME} PRIVATE "d3d11.lib" "dxgi.lib")
target_include_directories(${BINARY_NAME} PRIVATE "${CMAKE_SOURCE_DIR}")
# 显示拓扑判据在 native/common（纯逻辑、有单测）：runner 只负责 QueryDisplayConfig 枚举与提示条。
target_include_directories(${BINARY_NAME} PRIVATE "${CMAKE_SOURCE_DIR}/../../../native/common/include")

# 被控宿主 / FFI DLL / signaling.json 铺到 exe 同目录（Debug 与 Release 都走这一份）。
# 必须在 target 所在的目录里声明 POST_BUILD；放在上层会报
# "TARGET 'nycdesk_desktop_ui' was not created in this directory"。
# 只装到 install 前缀不够：用户常常直接双击 build\windows\x64\runner\Release\ 里的 exe。
add_custom_command(TARGET ${BINARY_NAME} POST_BUILD
  COMMAND ${CMAKE_COMMAND}
    -DTARGET_DIR="$<TARGET_FILE_DIR:${BINARY_NAME}>"
    -DAPP_DIR="${CMAKE_SOURCE_DIR}/.."
    -DNATIVE_BUILD="${CMAKE_SOURCE_DIR}/../../../build/win_media"
    -P "${CMAKE_SOURCE_DIR}/copy_runtime_deps.cmake"
  COMMENT "拷贝被控宿主 / FFI DLL / signaling.json 到可执行文件目录")

# Run the Flutter tool portions of the build. This must not be removed.
add_dependencies(${BINARY_NAME} flutter_assemble)
