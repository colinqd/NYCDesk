# 构建后把运行时依赖铺到 exe 同目录（Debug / Release 都走这一份）。
#
# 为什么要 POST_BUILD 而不是只靠 install：`flutter run` / 直接双击
# `build\windows\x64\runner\Release\nycdesk_desktop_ui.exe` 走的是构建输出目录，
# 不经过 `cmake --install`。只装到 install 前缀的话，用户从构建目录启动就报
# "找不到被控宿主程序"——产品上不能要求用户知道"要去另一个目录跑"。
#
# 参数：
#   TARGET_DIR      $<TARGET_FILE_DIR:nycdesk_desktop_ui>
#   APP_DIR         apps/desktop_ui
#   NATIVE_BUILD    native/win_media 的构建输出目录（宿主 exe / ffi dll 的来源）

set(_host_candidates
  "$ENV{NYCDESK_HOST_EXE}"
  "${NATIVE_BUILD}/nycdesk_host.exe"
  "${NATIVE_BUILD}/Release/nycdesk_host.exe"
  "${NATIVE_BUILD}/Debug/nycdesk_host.exe"
)

set(_host_found "")
foreach(_candidate IN LISTS _host_candidates)
  if(_candidate AND EXISTS "${_candidate}")
    set(_host_found "${_candidate}")
    break()
  endif()
endforeach()

if(NOT _host_found)
  # 构建期就失败：留到运行期才报"找不到被控宿主程序"的话，用户看到的是一句
  # 无从下手的错误，而修法（先构建 native/win_media）只有构建者知道。
  message(FATAL_ERROR
    "找不到 nycdesk_host.exe（找过：${_host_candidates}）。\n"
    "被控端是这个应用的第二个角色，宿主 exe 必须和 GUI 同目录。\n"
    "先构建：cd native && cmake --preset common-msvc-release && cmake --build --preset common-msvc-release\n"
    "（或用 NYCDESK_HOST_EXE 指向已有产物）")
endif()

message(STATUS "被控宿主：${_host_found} → ${TARGET_DIR}")
file(COPY "${_host_found}" DESTINATION "${TARGET_DIR}")

# 信令自检用的客户端 CLI：只做一次 lookup（不会注册、不会建会话），
# 让"换服务器后配得对不对"在界面上一键可验。
set(_client_candidates
  "$ENV{NYCDESK_CLIENT_EXE}"
  "${NATIVE_BUILD}/nycdesk_client.exe"
  "${NATIVE_BUILD}/Release/nycdesk_client.exe"
  "${NATIVE_BUILD}/Debug/nycdesk_client.exe"
)
foreach(_candidate IN LISTS _client_candidates)
  if(_candidate AND EXISTS "${_candidate}")
    message(STATUS "信令自检客户端：${_candidate} → ${TARGET_DIR}")
    file(COPY "${_candidate}" DESTINATION "${TARGET_DIR}")
    break()
  endif()
endforeach()

set(_ffi_candidates
  "$ENV{NYCDESK_FFI_DLL}"
  "${NATIVE_BUILD}/nycdesk_ffi.dll"
  "${NATIVE_BUILD}/Release/nycdesk_ffi.dll"
  "${NATIVE_BUILD}/Debug/nycdesk_ffi.dll"
)
foreach(_candidate IN LISTS _ffi_candidates)
  if(_candidate AND EXISTS "${_candidate}")
    message(STATUS "FFI DLL：${_candidate} → ${TARGET_DIR}")
    file(COPY "${_candidate}" DESTINATION "${TARGET_DIR}")
    break()
  endif()
endforeach()

# 信令端点：发布时生成的 signaling.json 跟着 exe 走（exe 同目录优先，运行时只读这一份）。
if(EXISTS "${APP_DIR}/signaling.json")
  message(STATUS "信令端点：${APP_DIR}/signaling.json → ${TARGET_DIR}")
  file(COPY "${APP_DIR}/signaling.json" DESTINATION "${TARGET_DIR}")
endif()

# 随包签发 CA（NYCD-431 增量）：1809 降级取链按「模块旁 signaling-ca.pem」找它，
# 桌面壳目录里必须有（ffi.dll 与 host.exe 都在本目录）。缺失直接构建失败：
# 漏拷的包在全新 1809 上仍会 ChainIncomplete（NYCD-428 已证本机库为空），静默缺口。
set(_bundled_ca "${CMAKE_CURRENT_LIST_DIR}/../../../pki/deploy/signaling-ca.pem")
if(NOT EXISTS "${_bundled_ca}")
  message(FATAL_ERROR
    "缺 ${_bundled_ca}（随包签发 CA 是交付必需物料，见 pki/deploy/README.md）")
endif()
file(COPY "${_bundled_ca}" DESTINATION "${TARGET_DIR}")
message(STATUS "随包签发 CA：${_bundled_ca} → ${TARGET_DIR}")
