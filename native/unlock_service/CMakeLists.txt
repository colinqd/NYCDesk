# native/unlock_service —— SYSTEM 助手服务（Windows 服务 + 命名管道 IPC + 活动桌面注入）
#
# 为什么这里同时有纯逻辑库和平台库：
#   * nycdesk_unlock_core 只有 C++17 标准库与 native/common（无 windows.h），所以 MinGW 与 MSVC
#     都能编，全部协议/编码/HMAC/控制命令用例都跑在这一层；
#   * nycdesk_unlock_platform 才碰 windows.h（管道 ACL / SCM / SendInput）。它不进纯逻辑单测，
#     所以「没有管理员权限、没有交互会话」的机器也能把逻辑验完。
#
# 目标名前缀统一 nycdesk_unlock_：父工程里还有 nycdesk_common / nycdesk_win_media，重名会让
# add_subdirectory 在第二个父工程里直接报错。
#
# 被两个父工程 add_subdirectory：
#   * native/CMakeLists.txt（MinGW，编纯逻辑 + 服务 exe + 单测）
#   * native/win_media/CMakeLists.txt（MSVC，同一份源码在 /W4 /WX 下再编一遍）
# 父工程负责 add_test（见各自的 CMakeLists），本文件只负责目标。

add_library(nycdesk_unlock_core STATIC
  src/protocol.cpp
  src/control.cpp
  src/client.cpp
  src/keyfile.cpp
  # 服务状态名与 ctl 的 --json 输出（纯逻辑：单测钉住 service/running 一致性）。
  src/service_state.cpp
  # 注入前的前置条件（锁态 / 安全桌面名 / 活动会话 / 单机注入者互斥）：纯逻辑，
  # 所以四条拒绝路径能在 MinGW 单测里跑，不需要在用户桌面上做真注入去"验证"闸门。
  src/inject_guard.cpp
  src/service_json.cpp
  # 锁屏画面共享的布局/尺寸/坐标映射：纯逻辑，助手与宿主同一份，MinGW 单测直接钉住。
  src/lock_share.cpp
  # 凭据面停在口令框还是「密码不正确」错误态：纯逻辑（只吃像素缓冲），
  # 所以「错误态必须先点掉」这条判据能在 MinGW 单测里钉住，不用真机锁屏。
  src/credential_stage.cpp
  # 自动解锁（功能 2）的凭据文件格式：纯逻辑（DPAPI 与落盘在平台层）。
  src/auto_unlock.cpp
  # 安全桌面取画面的路径选择与亮度判据：纯逻辑，平台层只负责真正调用
  # PrintWindow/BitBlt（见头文件里 2026-12-21 窗口 4 的判别数据）。
  src/secure_capture.cpp
  # 桌面看门狗的判据：纯逻辑，三种「不该动手」都来自真实现场（UAC 的安全桌面也叫
  # Winlogon、锁屏态切不动、枚举不完整时「没找到 LogonUI」不算数）。
  src/desktop_restore.cpp
  # 管道监听实例的会话归属：会话号变了必须全部释放重建（NYCD-352 F-03）。
  src/pipe_session.cpp
)
target_include_directories(nycdesk_unlock_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nycdesk_unlock_core PUBLIC nycdesk_common)

# 告警口径跟随父工程：MSVC 侧用 /W4 /WX（与 win_media 同一套），MinGW 侧用三道 -W。
# 两边都要求零告警，但不共用同一个开关列表——cl 会把 -Wall 当 /Wall，混用必然出事。
if(MSVC)
  set(NYCDESK_UNLOCK_WARNINGS /W4 /WX /permissive- /utf-8 /EHsc)
else()
  set(NYCDESK_UNLOCK_WARNINGS -Wall -Wextra -Wpedantic)
  if(NYCDESK_WERROR)
    list(APPEND NYCDESK_UNLOCK_WARNINGS -Werror)
  endif()
endif()
target_compile_options(nycdesk_unlock_core PRIVATE ${NYCDESK_UNLOCK_WARNINGS})

if(WIN32)
  add_library(nycdesk_unlock_platform STATIC
    # UTF-8 ⇄ UTF-16 转换单独一个 TU：安装落地的单测要链它（见下），而不该为此把
    # 整条命名管道链路链进单测。
    src/utf8_win.cpp
    src/pipe_win.cpp
    src/inject_win.cpp
    # 单机注入互斥：服务的注入与锁屏画面助手共用同一把跨进程互斥（见头文件的理由）。
    src/inject_slot_win.cpp
    src/service_win.cpp
    # 服务的 SCM 真状态与启停：客户端设置里的「远程解锁」开关就是它，不是进程内标志。
    src/service_state_win.cpp
  # 安装落地：复制进 Program Files + 收窄目录 DACL（SCM 以 SYSTEM 启动那里的文件）。
  src/install_win.cpp
    # 会话锁状态的现场判据（LogonUI 存活 / 输入桌面名）：助手、宿主、服务三方共用一份。
    src/session_lock_win.cpp
    # 会话内助手：唯一在锁屏安全桌面上输入口令的地方（CreateProcessAsUser 投放 + 匿名管道送口令）。
    src/helper_win.cpp
    # 助手的输入注入与凭据面动作（NYCD-372）：从 helper_win.cpp 拆出的第二个 TU。
    src/helper_input_win.cpp
    # 锁屏画面共享：服务端建共享段/事件并投放助手；助手在 Winlogon 桌面上采集与注入。
    src/lock_share_win.cpp
    src/lock_helper_win.cpp
    # 锁屏共享助手的共享段读写与输入/桌面动作（NYCD-372）：从 lock_helper_win.cpp 拆出的两个 TU。
    src/lock_helper_share_win.cpp
    src/lock_helper_input_win.cpp
    # 解锁助手读共享帧：安全桌面上 DDA 独占、PrintWindow/BitBlt 全黑，所以「这一屏
    # 长什么样」只能问共享助手已经写进共享内存的那一帧。
    src/lock_share_reader_win.cpp
    # 宿主侧通道：把共享段包成 CaptureBackend + InputBackend（SessionControlBackend 直接返回它）。
    src/lock_screen_host_win.cpp
    # 自动解锁凭据的 DPAPI（机器域）+ 原子落盘：ctl（写）与宿主（读）共用这一份。
    src/auto_unlock_win.cpp
    # 安全桌面的取画面：DXGI Desktop Duplication（GDI 在安全桌面上拿不到合成内容）。
    src/desktop_dup_win.cpp
    # 「停止」事件的复位：手动复位的命名事件置位后会永远保持置位，新助手第一拍就自杀
    # （2026-12-21 根因）。单独一个 TU 是为了让单测能直接验它。
    src/lock_stop_event_win.cpp
    # 安全桌面的窗口定位（LogonUI 窗口 / 子窗口树 / 整屏窗口）：共享助手与注入助手共用
    # 一份 —— 7f 的教训就是同一件事写了两份、只改了一份。
    src/secure_window_win.cpp
    # 口令的「字符 → 击键」规划：密码框只认按键，不认 WM_CHAR（见头文件里的现场对照）。
    src/type_keys_win.cpp
  )
  target_link_libraries(nycdesk_unlock_platform PUBLIC nycdesk_unlock_core
    # advapi32：SCM 与安全描述符；user32：SendInput/桌面；wtsapi32：会话令牌与活动会话查询；
    # bcrypt：crypto/random 的 BCryptGenRandom（win_media 那份 nycdesk_common 不公开它）；
    # crypt32：自动解锁凭据的 DPAPI（机器域）；
    # uiautomationcore + ole32 + oleaut32：回读口令框字符数（现代登录界面是 XAML，
    # 口令框不是 HWND 编辑框，只有 UIA 的 ValuePattern 读得到）。
    # d3d11 + dxgi：安全桌面的 Desktop Duplication（见 desktop_dup_win.cpp 的理由）。
    advapi32 user32 wtsapi32 bcrypt gdi32 crypt32 uiautomationcore ole32 oleaut32 d3d11 dxgi
  )
  target_compile_definitions(nycdesk_unlock_platform PRIVATE
    # PIPE_REJECT_REMOTE_CLIENTS / GetNamedPipeClientSessionId 都是 Vista+ 的接口，
    # 而 MinGW 的默认 _WIN32_WINNT 比那更老；不显式抬高就是编译期看不见这些名字。
    _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX
  )
  target_compile_options(nycdesk_unlock_platform PRIVATE ${NYCDESK_UNLOCK_WARNINGS})

  add_executable(nycdesk_unlock_service src/service_main.cpp)
  target_link_libraries(nycdesk_unlock_service PRIVATE nycdesk_unlock_platform)
  add_executable(nycdesk_unlock_ctl src/ctl_main.cpp)
  target_link_libraries(nycdesk_unlock_ctl PRIVATE nycdesk_unlock_platform)
  foreach(executable nycdesk_unlock_service nycdesk_unlock_ctl)
    target_compile_options(${executable} PRIVATE ${NYCDESK_UNLOCK_WARNINGS})
    target_compile_definitions(${executable} PRIVATE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
    # MinGW 侧静态链 C++ 运行时（与其它 exe 同一条理由：不能依赖 PATH 里谁的 libstdc++）。
    if(TARGET nycdesk_mingw_static_runtime)
      target_link_libraries(${executable} PRIVATE nycdesk_mingw_static_runtime)
    endif()
  endforeach()
endif()

# 纯逻辑单测：一个二进制跑全部 unlock_ 用例，CTest 按 --filter 拆成多个套件。
# run_tests.cpp 是仓库既有的单测入口（不重复实现 main）。
set(NYCDESK_UNLOCK_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/native")
add_executable(unlock_service_tests
  ${NYCDESK_UNLOCK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_protocol_test.cpp
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_control_test.cpp
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_client_test.cpp
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_keyfile_test.cpp
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_service_json_test.cpp
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_inject_guard_test.cpp
  # 锁屏共享布局/几何/令牌：跨进程结构体尺寸与输入映射的纯逻辑判据。
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_lock_share_test.cpp
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_credential_stage_test.cpp
  # 自动解锁凭据文件（功能 2）：开关/已学习/密文三者的同源判据。
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_auto_unlock_test.cpp
  # 安全桌面取画面的路径选择（PrintWindow vs BitBlt）与亮度判据。
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_secure_capture_test.cpp
  # 桌面看门狗的判据：三种「长得像该动手、其实不该」的现场（UAC 安全桌面、锁屏态、
  # 枚举不完整）各一条断言。
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_desktop_restore_test.cpp
  # 管道监听实例的会话归属：快速用户切换后旧实例必须释放重建。
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_pipe_session_test.cpp
  # 「可能永不返回」的调用：超时后状态由工作线程续命（PrintWindowBounded 的所有权）。
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_bounded_call_test.cpp
  # 口令框像素判据（helper_win.cpp 抽出的纯逻辑）：阈值 150 与框裁剪。
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_box_region_test.cpp
  # 帧亮度均值/标准差（lock_helper_win.cpp 抽出的纯逻辑）：全黑帧 vs 有内容、子采样。
  ${NYCDESK_UNLOCK_TEST_DIR}/unlock_frame_stats_test.cpp
  # 口令的「字符 → 击键」规划（unlock_type_keys_test.cpp）在下面的 if(WIN32) 里加：
  # 它要问一次系统键盘布局（VkKeyScanExW），非 Windows 侧编不了。
)
target_include_directories(unlock_service_tests PRIVATE ${NYCDESK_UNLOCK_TEST_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/support)
target_link_libraries(unlock_service_tests PRIVATE nycdesk_unlock_core)
if(WIN32)
  # 密钥生成走 BCryptGenRandom、原子写的 DACL 走 advapi32：两个系统库都只在这条路径上需要。
  target_link_libraries(unlock_service_tests PRIVATE bcrypt advapi32)
  # 安装落地的目录链**必须在真磁盘上验**：NYCD-155 的根因是单层 CreateDirectoryW 在
  # 父目录缺失时返回 ERROR_PATH_NOT_FOUND，而这件事只有真的去建一次目录才看得见。
  # 安装本身要管理员权限，这里只调纯函数（建目录/分类错误码），一次都不碰 SCM。
  # 自动解锁凭据的 DPAPI 往返（机器域在普通用户进程里可用）与文件格式的落盘往返。
  target_sources(unlock_service_tests PRIVATE src/utf8_win.cpp src/install_win.cpp
    src/lock_stop_event_win.cpp
    src/auto_unlock_win.cpp
    # 口令的击键规划要真的问一次系统布局（VkKeyScanExW），所以这个 TU 与它的用例
    # 都只在 Windows 侧编：非 Windows 侧没有 <windows.h>，也没有「键盘布局」这个概念。
    src/type_keys_win.cpp
    ${NYCDESK_UNLOCK_TEST_DIR}/unlock_type_keys_test.cpp)
  target_link_libraries(unlock_service_tests PRIVATE crypt32)
endif()
target_compile_options(unlock_service_tests PRIVATE ${NYCDESK_UNLOCK_WARNINGS})
if(TARGET nycdesk_mingw_static_runtime)
  target_link_libraries(unlock_service_tests PRIVATE nycdesk_mingw_static_runtime)
endif()
