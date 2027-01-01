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

# ---------------------------------------------------------------------------
# MinGW 运行时静态链接（每个可执行文件都要链这个）
#
# 为什么必须静态：本工程的产物只链 C++ 运行时、却不带自己的 libstdc++-6.dll，
# 于是运行时按 PATH 找。开发机上常有好几份（Git for Windows 自带一份，WinLibs/Qt
# 各一份），谁的目录排在前面就用谁的。新旧 libstdc++ 的
# codecvt_utf8_utf16_base<wchar_t>::do_unshift 虚函数签名从 fpos_t 换成了
# _Mbstatet（_ZNKSt25__codecvt_utf8_utf16_baseIwE10do_unshiftERiPcS2_RS2_ →
# ...ER9_MbstatetPcS3_RS3_），撞上旧 DLL 就是开机弹窗「无法定位程序输入点」，
# 进程直接起不来——这种故障只在用户双击 exe 时暴露，ctest 全绿也发现不了。
# 静态链进来之后 exe 不再依赖外部 libstdc++/libgcc/libwinpthread，PATH 顺序无关。
#
# 代价与取舍：静态链进来的 C++ 运行时是同一份代码，std::filesystem、locale facet
# 行为不变；唯一会变的是体积（Debug 下约 +2 MB）和「多个 DLL 共享同一份运行时」
# 的能力——本工程的 MinGW 侧产物全是 exe + 静态库，没有跨 DLL 传 C++ 对象，
# 所以不存在 typeinfo/异常跨边界不一致的问题。
# 只对 MinGW 生效：MSVC 的对应开关是 /MT 且 native/win_media 是独立工程，不受影响。
add_library(nycdesk_mingw_static_runtime INTERFACE)
if(MINGW)
  target_link_options(nycdesk_mingw_static_runtime INTERFACE
    -static
    -static-libgcc
    -static-libstdc++
  )
endif()

# 单测源码在仓库根的 tests/native/ 下（不属于 native/ 子树），这里显式列文件，
# 不额外增加 tests/native/CMakeLists.txt —— 保持文件清单与任务书一致。
set(NYCDESK_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../tests/native")

add_subdirectory(common)

# SYSTEM 助手服务（远程解锁阶段 1）：纯逻辑库 + 服务/客户端 exe。
# 平台层只在 Windows 上编，纯逻辑用例在两边都跑（父工程负责注册 ctest）。
add_subdirectory(unlock_service)

# viewer 契约的**参考实现**（W1.5）：不进 nycdesk_common。
# 平台层要导出的是真实实现（CreateVideoRenderer / CreateLocalInputSource），
# offscreen/脚本回放只是让无 GPU、无窗口、无手机的机器也能跑契约测试；
# 单独成库既能被测试链接，又不会和平台导出符号在同一静态库里撞车。
add_library(nycdesk_viewer_offscreen STATIC
  common/src/media/offscreen_renderer.cpp
  common/src/input/local_input_stub.cpp
)
target_link_libraries(nycdesk_viewer_offscreen PUBLIC nycdesk_common)
target_compile_options(nycdesk_viewer_offscreen PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(nycdesk_viewer_offscreen PRIVATE -Werror)
endif()

enable_testing()

set(NYCDESK_TEST_SOURCES
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  ${NYCDESK_TEST_DIR}/types_test.cpp
  ${NYCDESK_TEST_DIR}/black_frame_test.cpp
  ${NYCDESK_TEST_DIR}/window_region_verdict_test.cpp
  ${NYCDESK_TEST_DIR}/display_topology_test.cpp
  # 首帧自证与渲染后端降级（NYCD-262）：判空必须降级、有内容必须不动。
  ${NYCDESK_TEST_DIR}/render_fallback_test.cpp
  # GPU 设备丢失看门狗（NYCD-426）：设备丢失才重启、重启风暴升级软件渲染、健康够久清闸门。
  ${NYCDESK_TEST_DIR}/gpu_loss_test.cpp
  ${NYCDESK_TEST_DIR}/capture_ladder_test.cpp
  ${NYCDESK_TEST_DIR}/capture_reselect_test.cpp
  ${NYCDESK_TEST_DIR}/fault_backoff_test.cpp
  ${NYCDESK_TEST_DIR}/display_map_test.cpp
  ${NYCDESK_TEST_DIR}/coordinate_cases_test.cpp
  ${NYCDESK_TEST_DIR}/frame_assembler_test.cpp
  ${NYCDESK_TEST_DIR}/session_state_test.cpp
  ${NYCDESK_TEST_DIR}/profile_config_test.cpp
  ${NYCDESK_TEST_DIR}/protocol_header_test.cpp
  ${NYCDESK_TEST_DIR}/json_test.cpp
  ${NYCDESK_TEST_DIR}/protocol_codec_test.cpp
  ${NYCDESK_TEST_DIR}/caps_policy_test.cpp
  ${NYCDESK_TEST_DIR}/scancode_test.cpp
  ${NYCDESK_TEST_DIR}/framing_test.cpp
  ${NYCDESK_TEST_DIR}/channel_test.cpp
  ${NYCDESK_TEST_DIR}/color_convert_test.cpp
  ${NYCDESK_TEST_DIR}/cursor_bake_test.cpp
  # 光标通道发送侧（schema_rev 26，NYCD-201）：单槽只保留最新 / 60 Hz 节流 /
  # 形状按内容哈希去重 / 几何版本 +1 立刻同步位置。判据错的表现是「指针不跟手」
  # 或「每秒 60 条无用字节」，两种都只有真链路才看得出来，所以在这里钉住。
  ${NYCDESK_TEST_DIR}/cursor_channel_test.cpp
  # 降规格的尺寸决策（--max-width / --scale）：奇数宽高、极端长条、倍率夹取都在这里钉住。
  ${NYCDESK_TEST_DIR}/frame_scale_test.cpp
  # 可视区裁剪（schema_rev 22）：裁剪矩形算错 = 落点错位，所以断言的是具体像素。
  ${NYCDESK_TEST_DIR}/viewport_crop_test.cpp
  # 拥塞自适应的 AIMD 判据（降级顺序 / 迟滞带 / 升档上限）。
  ${NYCDESK_TEST_DIR}/adaptive_rate_test.cpp
  # 发送侧硬码率上限（NYCD-128）：编码器不执行码控时的兜底；它的错不会崩，只会让 --bitrate 变成空话。
  ${NYCDESK_TEST_DIR}/bitrate_budget_test.cpp
  # 反馈样本要不要当真（2026-11-30 P0）：静止态/空闲窗口的样本一律无信息，否则静止桌面
  # 会被自己的心跳反馈一路降档。判据抽成纯函数就是为了能在这里被钉住。
  ${NYCDESK_TEST_DIR}/feedback_gate_test.cpp
  # 视频积压预算与在途关键帧折算（NYCD-414）：单位错会让 250ms 判据静默失效。
  ${NYCDESK_TEST_DIR}/backpressure_test.cpp
  # 异步编码包装（NYCD-506 P1）：Encode 不阻塞会话循环，包晚一拍仍能取到。
  ${NYCDESK_TEST_DIR}/async_encoder_test.cpp
  # 「对端到底有没有画面」（NYCD-148）：主机侧的指标全在量自己，而对端屏幕是黑的这件事
  # 只有接收侧的自报（video_feedback.recv_frames）说得清。判据是纯状态机，假时钟钉住。
  ${NYCDESK_TEST_DIR}/peer_picture_test.cpp
  # 按需 IDR 的闸门（NYCD-150）：静止桌面上「30 帧内又出问题」恒成立，旧判据因此把对端的
  # 恢复请求永久压掉。判据是纯函数，假时钟把「每秒要一次、要 9 秒」直接摆成数据。
  ${NYCDESK_TEST_DIR}/idr_gate_test.cpp
  # 确定性丢包（2%）：不用 netem，丢包注入只活在测试二进制里。
  ${NYCDESK_TEST_DIR}/loss_injection_test.cpp
  # UDP 可靠流（schema_rev 23 的 UDP 打洞）：5% 丢包 + 乱序下 1 MiB 逐字节正确。
  ${NYCDESK_TEST_DIR}/udp_stream_test.cpp
  # UDP 打洞 + STUN 编解码 + 用户态 NAT 替身（对称型/锥型/全过滤三种）。
  ${NYCDESK_TEST_DIR}/udp_punch_test.cpp
  # 会话路径：打洞失败 3 秒必须给出可读原因并要求回退（不许静默变成某条 TCP 的超时）。
  ${NYCDESK_TEST_DIR}/p2p_path_test.cpp
  # 打洞接线（NYCD-158）：两端顺序、失败带 reason 回退、注入 300ms/1% 下的输入往返数字。
  ${NYCDESK_TEST_DIR}/p2p_wiring_test.cpp
  # P2P 在真会话里到底有没有生效（NYCD-164）：真 RunHost + 真回环 UDP + 假信令，
  # 断言会话打出 session_link=udp 与 local/remote/rtt_ms；以及重连窗口不刷错误行。
  ${NYCDESK_TEST_DIR}/p2p_host_link_test.cpp
  # 打洞与中继**并发**（NYCD-170）：打洞占着预算时中继照样 1 秒内拿票；打洞先成时那张票
  # 不会被拨出去；两条腿都失败时的归类；直连仍然优先。判据全在 `session_race` 的数上。
  # 另含 COL-256：中继在等配对的那几秒里直连必须照样被接住（真机第二次连接的死因）。
  ${NYCDESK_TEST_DIR}/host_punch_relay_race_test.cpp
  # 生效参数的三级诊断（设置值 → 生效值 → 实际输出）：用户定位"200 kbps"时缺的那一行。
  ${NYCDESK_TEST_DIR}/config_trace_test.cpp
  ${NYCDESK_TEST_DIR}/srp6a_test.cpp
  ${NYCDESK_TEST_DIR}/srp_handshake_test.cpp
  # 传输层的"对端要不要配对"判别（2026-11-30 P0，R-12 收紧）：有码时先收到业务帧 →
  # AuthDowngrade（AUTH_FAILED / SRP_DOWNGRADE）并断链，一声不响 → Timeout；没码 → 不握手。
  # 协议状态机（srp6a）由上面那份覆盖，这里只钉通道时序。
  ${NYCDESK_TEST_DIR}/srp_negotiation_test.cpp
  ${NYCDESK_TEST_DIR}/crypto_sha2_test.cpp
  ${NYCDESK_TEST_DIR}/pin_store_test.cpp
  # 被控端自设配对码的本地存储：缺失/损坏/格式三种失败必须能被区分（宿主据此决定告警）。
  ${NYCDESK_TEST_DIR}/host_settings_test.cpp
  # 配对码规范化（P2）：8 位字母数字 + 旧 6 位数字，取值向量与 Go 侧共用
  # tests/fixtures/paircode_vectors.json（同一份文件，两侧单测各读一遍）。
  ${NYCDESK_TEST_DIR}/pair_code_test.cpp
  # 宿主单实例的命名与元数据格式：桌面壳靠它判断"接管还是重起"，两端口径必须逐字节一致。
  ${NYCDESK_TEST_DIR}/host_instance_meta_test.cpp
  # 回声探针发什么（NYCD-139）：真 RunClient 跑 count 模式，假被控端在**线上**抓每一条载荷，
  # 断言没有 session.input、且探针确实发了。2026-11-30「幽灵 a」的根因就是这条路径发 Key。
  ${NYCDESK_TEST_DIR}/echo_probe_test.cpp
  ${NYCDESK_TEST_DIR}/session_pin_test.cpp
  ${NYCDESK_TEST_DIR}/input_pipeline_test.cpp
  # 锁屏输入路由：锁定后只走安全桌面通道，锁定且无通道时拒绝而不是回落。
  ${NYCDESK_TEST_DIR}/locked_input_router_test.cpp
  ${NYCDESK_TEST_DIR}/input_injector_test.cpp
  ${NYCDESK_TEST_DIR}/keymap_test.cpp
  ${NYCDESK_TEST_DIR}/video_wire_test.cpp
  # 摄像头会话状态机（schema_rev 21）：拒绝/无设备/被占用三条失败路径 + 降档顺序。
  ${NYCDESK_TEST_DIR}/camera_session_test.cpp
  # 摄像头遮挡检测（schema_rev 37，NYCD-446）：像素判据 + 硬件信号 mock + 合成源豁免。
  ${NYCDESK_TEST_DIR}/camera_occlusion_test.cpp
  # 麦克风会话状态机（schema_rev 24）：默认拒绝且不碰后端、设备消失必须报 AUDIO_NO_DEVICE、
  # 起停与换设备先停旧的。后半段的判别用例同时钉住 audio_* 与 camera_* 的线上互斥。
  ${NYCDESK_TEST_DIR}/audio_session_test.cpp
  # 音频帧时长换算：AAC 一帧 21.333ms，按整数毫秒累加必然漂移，差分取整才不漂。
  ${NYCDESK_TEST_DIR}/audio_timing_test.cpp
  # 音频链路与 OS 无关的两段纯逻辑：PCM 环形缓冲（丢最旧 + 计数）与 AAC 攒帧/ASC 解析。
  ${NYCDESK_TEST_DIR}/audio_codec_test.cpp
  ${NYCDESK_TEST_DIR}/quality_test.cpp
  ${NYCDESK_TEST_DIR}/peer_session_test.cpp
  ${NYCDESK_TEST_DIR}/transport_contract_test.cpp
  # 真 socket 的回环用例：需要平台 net 实现，见下面的 socket_win.cpp。
  ${NYCDESK_TEST_DIR}/socket_loopback_test.cpp
  # 长驻宿主的监听在会话之间不关闭（NYCD-202）：已信任地址的第二次连接不许落进
  # 「端口关着」的收尾窗口。用例驱动真 RunHostServe + 真 socket，红点在第二次 Dial。
  ${NYCDESK_TEST_DIR}/host_serve_test.cpp
  ${NYCDESK_TEST_DIR}/viewer_contract_test.cpp
  ${NYCDESK_TEST_DIR}/log_event_test.cpp
  ${NYCDESK_TEST_DIR}/receive_sec_test.cpp
  # 常驻会话的取消检查点（NYCD-396）：不限时的 RunVideoClient 收到 cancel 必须自己退出。
  ${NYCDESK_TEST_DIR}/client_cancel_test.cpp
  # 会话建立的**单一预算**（NYCD-250）：打洞/SRP/会话 TLS/对端首字节四个窗口由一个数派生。
  # 这些人快机器上看不出毛病的关系，只有在这里被钉住才不会被改回"各自一个常数"。
  ${NYCDESK_TEST_DIR}/session_budget_test.cpp
  ${NYCDESK_TEST_DIR}/relay_prelude_test.cpp
  # schema_rev 28（COL-248）：中继等配对的预算由票据寿命决定，不是拍脑袋的 7 秒。
  # 同一个 8 秒到达的对端：旧口径必红、新口径必绿（真回环 socket + 假中继）。
  ${NYCDESK_TEST_DIR}/relay_pair_budget_test.cpp
  # 中继重试的**分类**（F06 / NYCD-252 B5）：票被拒一次都不重试、链路抖动才换票重试。
  # 假中继用回环监听，把「中继回什么」变成测试数据。
  ${NYCDESK_TEST_DIR}/relay_retry_test.cpp
  # 桌面端录像（NYCD-499）：单轨 MP4 封装器（盒子/样本表/SPS 解析/.part 生命周期）与
  # 压缩帧旁路录制器（状态机/关键帧节拍/溢出/分辨率变化/收尾）。
  ${NYCDESK_TEST_DIR}/mp4_muxer_test.cpp
  ${NYCDESK_TEST_DIR}/h264_recorder_test.cpp
  # 桌面端录像接线（NYCD-499）：摄像头状态谓词 + 真回环会话（RunClient + 对端发帧）录出 MP4。
  ${NYCDESK_TEST_DIR}/client_recording_test.cpp
  # 候选可达性（NYCD-145）：蜂窝网络下拿到被控端的私网候选时不该死等 6 秒。
  # 判据必须是纯函数才测得了——真实现场的输入（本机 10.69.x / 候选 192.168.110.x）
  # 在这里就是几行数据。
  ${NYCDESK_TEST_DIR}/candidate_reach_test.cpp
  # 经信令连被控端的失败口径（NYCD-178）：五种失败态必须分得开，身份类失败不许被归成网络故障。
  ${NYCDESK_TEST_DIR}/signaling_bootstrap_test.cpp
  # 信令客户端的泵/分发/错误路径（NYCD-350 F-16①）：假 socket 驱动真 Client，不碰网络。
  ${NYCDESK_TEST_DIR}/signaling_client_test.cpp
  ${NYCDESK_TEST_DIR}/capture_plan_test.cpp
  # 静止检测 / 文字保护区 / 区域处理：都是产品判据（噪声不误判、脏区宏块对齐、
  # 强度为 0 时逐字节不变），用合成帧钉住。
  ${NYCDESK_TEST_DIR}/frame_change_test.cpp
  ${NYCDESK_TEST_DIR}/text_mask_test.cpp
  ${NYCDESK_TEST_DIR}/region_filter_test.cpp
  # schema_rev 12：隐私遮罩状态机（假后端；真窗口在 win_media 的 MSVC 单测里验）。
  ${NYCDESK_TEST_DIR}/session_control_test.cpp
  # schema_rev 29（COL-255）：被控端外放静音的判别 + 协议翻译（假后端；真 Core Audio
  # 只在 Windows 宿主里，单测不碰真设备的开关 —— 见 reports/COL-255.md 的用户三步验法）。
  ${NYCDESK_TEST_DIR}/host_mute_test.cpp
  # schema_rev 29（COL-255）：主控端播放侧的抖动缓冲 + 状态机（假后端；真播放设备
  # 只由用户在真机上验，单测不碰真外放）。
  ${NYCDESK_TEST_DIR}/audio_playback_test.cpp
  # schema_rev 13：会话锁状态观察（去重 / 未知 vs 解锁 / 注销幂等；真通知在 win_media 单测里验）。
  ${NYCDESK_TEST_DIR}/session_lock_monitor_test.cpp
  # 功能 2（自动解锁）的触发策略：一次锁屏只试一次、远端锁屏不自动撤销、进程内预算。
  ${NYCDESK_TEST_DIR}/session_auto_unlock_test.cpp
  # schema_rev 21：文件互传核心（分块/CRC/sha256/取消/续传/重名/磁盘满）与分级发送队列。
  ${NYCDESK_TEST_DIR}/file_transfer_test.cpp
  # schema_rev 30（NYCD-234）：文件管理器的路径边界（.. 逃逸 / 符号链接跳出）+ 分页 + 错误码。
  ${NYCDESK_TEST_DIR}/file_browse_test.cpp
  # schema_rev 31（NYCD-264）：写操作（建目录/删除/移动/改名/stat/复制）的正例与越权反例，
  # 含 1000 文件 × 50 轮的复制压测。夹具与实现共用同一条根内解析。
  ${NYCDESK_TEST_DIR}/file_manager_test.cpp
  # schema_rev 33（NYCD-328）：独立文件通道 —— 一次性令牌、任务表、续传、暂停、并行上限，
  # 以及一条**真回环 socket** 的端到端（双向各传一份文件，校验 sha256）。
  ${NYCDESK_TEST_DIR}/file_channel_test.cpp
  # schema_rev 34（NYCD-328 阶段二）：剪贴板延迟渲染 —— 通知只带格式、seq 一致性、
  # 分块与拼装、UTF-8 切点、三种失败码、三条消息的键集合判别。
  ${NYCDESK_TEST_DIR}/clipboard_channel_test.cpp
  # 剪贴板图片头解析（NYCD-351 N-05）：Describe 只读头不整块复制，头解析必须自己站得住。
  ${NYCDESK_TEST_DIR}/clipboard_header_test.cpp
  # 宿主侧「拉取对端剪贴板」入口（NYCD-332）：真 RunHost + 真 SRP，客户端发通知并应答内容。
  ${NYCDESK_TEST_DIR}/host_clipboard_test.cpp
  # 宿主 --send-file 走独立文件通道的收口（NYCD-349 S-05）：文件送达、宿主返回 Ok。
  ${NYCDESK_TEST_DIR}/host_file_channel_test.cpp
  ${NYCDESK_TEST_DIR}/send_queue_test.cpp
  # BMP 读取的失败原因（不存在 / 无权限 / 被占用 / 其他）：这些文件在 MSVC 侧由
  # win_media 的 media_bmp_tests 编同一份源码（发布构建与 MinGW 的告警口径不同）。
  ${NYCDESK_TEST_DIR}/media_bmp_test.cpp
  # OS 级打开/改名的失败分类与「不覆盖」语义（platform/file_ops）：上层只是原样上抛，
  # 所以分类本身必须单独钉住。MSVC 侧同样是这一份源码（common_fs_tests）。
  ${NYCDESK_TEST_DIR}/file_open_test.cpp
  # 信令存活监护（P0，2026-12-02）：心跳失败要退避重连并重新注册，不许停下。
  # 纯策略 + 假时钟，一秒都不睡 —— 这条护栏本身就是「断线会不会自愈」的判据。
  ${NYCDESK_TEST_DIR}/signaling_link_supervisor_test.cpp
  # 只含 static_assert + 取函数地址的编译门禁 TU（MSVC 侧由 win_media 的 CMake 编同一份文件）
  ${NYCDESK_TEST_DIR}/codec_compile_check.cpp
  # 多候选竞速（NYCD-146）：同网段优先、300ms 错开、单条预算、身份错误短路、
  # 失败文案的"为什么 + 该做什么"。拨号器脚本化，只有最后一条用真 loopback。
  ${NYCDESK_TEST_DIR}/candidate_race_test.cpp
  # 端口映射（NYCD-146）：PCP / NAT-PMP / UPnP 的报文布局 + 真 loopback 假服务器 +
  # 续租/回收 + CGNAT 不登记。假服务器验的是 port_map_net.cpp 的真 UDP/HTTP。
  ${NYCDESK_TEST_DIR}/port_map_test.cpp
  # 宿主注册 capabilities 与授权一致（NYCD-351 N-11）。
  ${NYCDESK_TEST_DIR}/host_capabilities_test.cpp
  # 端口映射与竞速的**产品源码**（薄壳目标里也编同一份）。
  ${CMAKE_CURRENT_SOURCE_DIR}/host/port_map.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/host/port_map_net.cpp
)

add_executable(nycdesk_tests ${NYCDESK_TEST_SOURCES})
if(WIN32)
  # 会话进行中父进程消失的端到端（NYCD-95）：它靠 TerminateProcess 杀壳进程，源码直接
  # #include <windows.h>。放进主清单会让 Linux 的 common-gcc-debug 整个测试二进制编不过。
  target_sources(nycdesk_tests PRIVATE ${NYCDESK_TEST_DIR}/host_parent_gone_test.cpp)
  # 用例里的 UTF-8 ↔ UTF-16 转换走 win_media 的同一份实现（win_text.hpp），不再自己贴一遍：
  # 转换的失败语义（坏字节 → 空串）必须与产品侧一致。
  target_include_directories(nycdesk_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/win_media)
endif()
# tests/support 这一层是公共夹具（check.hpp / unlock_fixture.hpp / check_text.hpp /
# recording_channel.hpp），按裸名引用；NYCDESK_TEST_DIR 仍是 tests/native。
target_include_directories(nycdesk_tests PRIVATE ${NYCDESK_TEST_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../tests/support
  ${CMAKE_CURRENT_SOURCE_DIR}/host)
# pin_store 的并发首连用例用 std::thread 制造竞争；POSIX 线程模型下需要 -pthread。
find_package(Threads REQUIRED)
# 平台 net 实现要一起编进测试二进制：socket_loopback 用例验的是 listen/connect/accept
# 的真实行为，而 transport_contract 只覆盖假后端上的契约逻辑。
# 每个平台只编自己的那份：之前这里无条件编 socket_win.cpp，Linux 上整个测试二进制
# 因为 winsock2.h 编不过（2026-12-05 修）。
if(WIN32)
  target_sources(nycdesk_tests PRIVATE win_media/socket_win.cpp)
  # 文件管理器（schema_rev 30）的规范路径：测试二进制不链 win_media 库，但越界判据要用
  # 真实实现（GetFinalPathNameByHandleW）。与产品同一份源码，不另写假实现。
  target_sources(nycdesk_tests PRIVATE win_media/file_canonical_win.cpp)
else()
  target_sources(nycdesk_tests PRIVATE linux_media/socket_linux.cpp)
  target_sources(nycdesk_tests PRIVATE linux_media/file_canonical_linux.cpp)
endif()
if(WIN32)
  # iphlpapi：net_platform 的本地地址枚举（GetAdaptersAddresses）。
  target_link_libraries(nycdesk_tests PRIVATE nycdesk_common nycdesk_viewer_offscreen Threads::Threads
    nycdesk_mingw_static_runtime ws2_32 iphlpapi)
else()
  target_link_libraries(nycdesk_tests PRIVATE nycdesk_common nycdesk_viewer_offscreen Threads::Threads)
endif()
# 三端共用的协议样本目录（P1-10 会拿同一批文件喂 Go / Dart）；
# 传绝对路径是为了让 ctest 在任何工作目录下都能跑。
target_compile_definitions(nycdesk_tests PRIVATE
  NYCDESK_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/contract/fixtures"
  # R-05：Kotlin 单测把构造出的报文写到仓库内的 build 目录，native 侧跨语言回放要能找到它。
  NYCDESK_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
  # 三端坐标一致性的用例文件：路径由 CMake 传绝对路径，测试里不写死盘符。
  NYCDESK_COORDINATE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures/geometry/coordinate_cases.json"
  # 配对码取值向量：Go 侧读的是同一个文件的相对路径，C++ 侧由 CMake 给绝对路径。
  NYCDESK_PAIR_CODE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures/paircode_vectors.json"
  # P2P 线上格式的金标向量（NYCD-158）：Kotlin 侧对着同一份文件断言，见 P2pWireVectorsTest。
  NYCDESK_P2P_VECTOR_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures/p2p_wire_vectors.json"
)
if(WIN32)
  # 跨进程验收要起的宿主进程：路径由 CMake 传，测试里不写死盘符/相对路径。
  # 只有 Windows 侧才存在这个子进程目标（它编的是 win_media 的平台出口），
  # 生成器表达式在目标不存在时会让 configure 直接失败，所以定义本身也要跟着平台走。
  target_compile_definitions(nycdesk_tests PRIVATE
    NYCDESK_HOST_GONE_CHILD="$<TARGET_FILE:nycdesk_host_gone_child>")
endif()
target_compile_options(nycdesk_tests PRIVATE -Wall -Wextra -Wpedantic)
# 回声探针用例要链真 RunClient，而它把两个平台出口拖进链接（本工程没有平台层）：
#   * DialTls / CreateTlsProvider —— 只此一份替身，与 host_parent_gone_child 共用；
#   * CreateVideoDecoder —— RunClient 与 RunVideoClient 在同一个 TU；
#   * relay —— 建链路径里的中继拨号，历史上只进 win_media 清单。
# 两者都如实返回 NotSupported：本用例走明文回声，它们一次都不会被调用。
target_sources(nycdesk_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../tests/support/tls_stub.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../tests/support/decoder_stub.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/common/src/transport/relay.cpp
  # NYCD-164：要把「信令链路断开时等待口怎么回答」接进真 RunHost 里验，就得链接
  # signaling::Client 本身。它同样只进 MSVC 清单（与 relay.cpp 同一先例），
  # 这里显式编进测试二进制，避免用例对着一个复制品断言。
  ${CMAKE_CURRENT_SOURCE_DIR}/common/src/signaling/signaling_client.cpp
)
if(NYCDESK_WERROR)
  target_compile_options(nycdesk_tests PRIVATE -Werror)
endif()
if(MINGW)
  # COFF 的节数上限是 32767。protocol_codec_test.cpp 把生成物里每一条消息的编解码都
  # 实例化一遍，-g 下每个内联函数各自成节 —— schema_rev 34 加完剪贴板三条之后实测
  # 33337 节，as 直接报 "too many sections (33337)" / "file too big"，而**报错位置在
  # 汇编器、离原因很远**（看起来像磁盘满或路径太长）。
  # -mbig-obj 把上限抬到 65279，是 MinGW 对这条 COFF 限制的标准解法。
  # 只给测试目标加：产品目标没有这种"一个 TU 实例化整个协议"的形状。
  target_compile_options(nycdesk_tests PRIVATE -Wa,-mbig-obj)
endif()

# ---------------------------------------------------------------------------
# 「UDP 是进程里第一条网络调用」的探针（NYCD-164）
# ---------------------------------------------------------------------------
# 必须独立进程：缺陷只在网络层尚未初始化时出现，而 nycdesk_tests 里前面的 TCP 用例
# 早就初始化了 —— 把它并进去等于让这条判据永远绿（CREW：绿但没跑）。
#
# 只在 Windows 构建：被测对象是 Winsock 的惰性初始化（第一条 socket 调用前必须先
# WSAStartup），POSIX 没有这个状态；而且本目标只链 win_media 的 socket 实现，
# Linux 上平台表由 linux_media 提供，硬编进来只会缺符号。
if(WIN32)
  add_executable(udp_first_call_test ${NYCDESK_TEST_DIR}/udp_first_call_test.cpp)
  target_sources(udp_first_call_test PRIVATE win_media/socket_win.cpp)
  target_link_libraries(udp_first_call_test PRIVATE nycdesk_common nycdesk_mingw_static_runtime
    ws2_32)
  target_compile_options(udp_first_call_test PRIVATE -Wall -Wextra -Wpedantic)
  if(NYCDESK_WERROR)
    target_compile_options(udp_first_call_test PRIVATE -Werror)
  endif()
  add_test(NAME udp_first_call COMMAND udp_first_call_test)
endif()

# 一个二进制跑全部用例（不引入 gtest）；每个套件另注册一条 CTest，
# 这样 `ctest -R "black_frame|capture_ladder"` 也能按套件跑。
set(NYCDESK_TEST_SUITES
    types
    black_frame
    capture_ladder
    capture_reselect
    # 「只有虚拟显示器」自证（NYCD-243）：用例名前缀即过滤词。
    display_topology
    render_fallback
    gpu_loss
    fault_backoff
    display_map
    coordinate_cases
    frame_assembler
    session_state
    profile_config
    protocol_header
    json
    protocol_codec
    caps_policy
    scancode
    framing
    channel
    color_convert
    cursor_bake
    frame_scale
    viewport_crop
    adaptive_rate
    bitrate_budget
    # 视频积压预算与在途关键帧折算（NYCD-414）：前缀即过滤词，拼错 = 一条都没跑。
    backpressure
    async_encoder
    srp6a
    srp_handshake
    crypto_sha2
    pin_store
    host_settings
    # 配对码规范化（P2）：不在这里登记的话用例只存在于二进制里，ctest 一条都不会跑。
    pair_code
    # 跨进程验收：父子两个真进程，会话进行中杀父进程（不经过 echo-only，也不看注入计数）。
    # 回声探针发什么（NYCD-139）：真 RunClient 跑 count 模式，假被控端在线上抓每一条载荷。
    # 用例名以 echo_probe_guard 开头，所以这条 ctest 名必须与它一致（拼错会变成"注册了但一条没跑"）。
    echo_probe_guard
    input_pipeline
    input_injector
    # 锁屏输入路由：锁定后只走锁屏通道，无通道必须拒绝（前缀即过滤词，拼错=一条都没跑）。
    locked_input_router
    keymap
    video_wire
    quality
    peer_session
    peer_media
    transport_contract
    viewer_contract
    log_event
    receive_sec
    # 常驻会话的取消检查点（NYCD-396）：用例名前缀即过滤词，拼错 = 一条都没跑。
    client_cancel
    # 会话建立的单一预算（NYCD-250）：用例名前缀即过滤词，拼错 = 一条都没跑。
    session_budget
    relay_prelude
    candidate_reach
    # 长驻宿主：会话之间的监听存活（NYCD-202）；前缀即过滤词，拼错 = 一条都没跑。
    host_serve
    # 信令解析的失败分类（NYCD-178）：前缀即过滤词，拼错 = 一条都没跑。
    signaling_bootstrap
    # 信令客户端的泵/分发/错误路径（NYCD-350 F-16①）：前缀即过滤词，拼错 = 一条都没跑。
    signaling_client
    capture_plan
    # 「对端到底有没有画面」（NYCD-148）：用例名前缀即过滤词；不登记就是"写了但一条没跑"。
    peer_picture
    frame_change
    text_mask
    region_filter
    session_control
    # 功能 2（自动解锁）触发策略：前缀即过滤词，拼错 = 一条都没跑。
    session_auto_unlock
    file_transfer
    # 文件管理器（schema_rev 30）：用例名前缀即过滤词，拼错 = 一条都没跑。
    file_browse
    # schema_rev 31：写操作的用例前缀（建目录/删除/移动/改名/stat/复制）。
    file_manager
    send_queue
    media_bmp
    file_ops
    signaling_link
    # UDP 打洞（schema_rev 23）：用例名以 udp_stream_ / udp_punch_ / udp_stun_ 开头，
    # 三个前缀各一条 ctest —— 前缀拼错会变成"注册了但一条没跑"（CREW 2026-11-26 的教训）。
    udp_stream
    udp_punch
    udp_stun
    p2p_path
    # 打洞接线（NYCD-158）：判据是"注入链路成本之后，打洞路径的输入往返 ≤ 1.2×RTT+50"。
    p2p_wiring
    # 打洞在真会话里生效的证据（NYCD-164）：用例名前缀即过滤词。
    p2p_host_link
    host_punch_relay_race
    # 摄像头遮挡检测（schema_rev 37，NYCD-446）：用例名前缀即过滤词。
    camera_occlusion
    # 麦克风会话状态机（schema_rev 24）：用例名前缀即过滤词。
    audio_session
    # 宿主文件复制吞吐（PR-2 复核 medium 3）：用例名前缀即过滤词，拼错 = 一条都没跑。
    host_file_copy
    # 被控端外放静音（schema_rev 29）：用例名前缀即过滤词，拼错 = 一条都没跑。
    host_mute
    # 主控端播放（schema_rev 29）：抖动缓冲与状态机各一条 ctest。
    audio_jitter
    audio_client
    audio_timing
    audio_codec
    # 多候选竞速与端口映射（NYCD-146）：用例名前缀即过滤词，注册名拼错 = 一条都没跑。
    candidate_race
    port_map
    # 中继等配对的预算（schema_rev 28 / COL-248）：用例名前缀即过滤词。
    relay_pair_budget
    # 中继重试分类（NYCD-252 B5）：用例名前缀即过滤词。
    relay_retry
    # 桌面端录像（NYCD-499）：封装器与录制器各一条 ctest（前缀即过滤词，拼错 = 一条没跑）。
    mp4_muxer
    h264_recorder
    client_recording
  )
if(WIN32)
  list(APPEND NYCDESK_TEST_SUITES host_parent_gone)
endif()
foreach(suite IN LISTS NYCDESK_TEST_SUITES)
  add_test(NAME ${suite} COMMAND nycdesk_tests --filter=${suite})
endforeach()
add_test(NAME all_suites COMMAND nycdesk_tests)

# ---------------------------------------------------------------------------
# 跨进程验收用的**宿主进程**（NYCD-95：会话进行中父进程消失）
# ---------------------------------------------------------------------------
# 为什么必须是独立可执行文件：第一个要断言的事实是「宿主 exit 0」——强杀（TerminateProcess /
# Job 的 KILL_ON_JOB_CLOSE）拿不到这个码，在测试进程里跑 RunHost 就更拿不到。而那正是
# 「收工」与「死掉」的分水岭：强杀会留下按下的键、留下实例记录让下一任只能捡无主锁。
#
# 它编的是**同一份 common 会话层**（RunHost / SRP / 通道 / InputPipeline / HostInstance /
# ParentLifetime 全是真的），只有"注入这一跳到 OS"换成记录型后端（tests/support/
# recording_input_backend.hpp）。产品宿主的平台层（WGC/DXGI/SendInput）只在 MSVC 工程里
# 链接得到，而这条验收在 MinGW 侧也要跑 —— 于是把 win_media 里那两个只有 Win32 调用的
# 源文件直接编进来（与 socket_win.cpp 同一条先例，不是为了绕开 common_sync 门禁）。
#
# 只在 Windows 构建：子进程要的是 win_media 的 parent_watch / host_instance 实现，
# Linux 上没有对应的「父进程消失」平台出口，硬编进来只会缺符号。
if(WIN32)
add_executable(nycdesk_host_gone_child
  ${NYCDESK_TEST_DIR}/host_parent_gone_child.cpp
  # 平台出口的替身（TLS / 编码器）：本工程没有平台层，理由写在这个文件头部。
  ${NYCDESK_TEST_DIR}/host_parent_gone_child_stubs.cpp
  # TLS 出口替身只此一份（两个目标共用），理由见 tls_stub.hpp。
  ${CMAKE_CURRENT_SOURCE_DIR}/../tests/support/tls_stub.cpp
  # 中继拨号是 common 的纯逻辑，只是历史上只进 win_media 清单（只有薄壳用它）。
  ${CMAKE_CURRENT_SOURCE_DIR}/common/src/transport/relay.cpp
  win_media/socket_win.cpp
  win_media/host_instance_win.cpp
  win_media/parent_watch_win.cpp
  # 文件管理器（schema_rev 30）：nycdesk_common 里的 file_browse.cpp 引用它（符号链接解析），
  # 每个链 nycdesk_common 的可执行文件都必须带上这一份 —— 与 socket_win.cpp 同一条先例。
  win_media/file_canonical_win.cpp
)
target_include_directories(nycdesk_host_gone_child PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../tests/support)
target_link_libraries(nycdesk_host_gone_child PRIVATE
  nycdesk_common nycdesk_mingw_static_runtime ws2_32)
target_compile_options(nycdesk_host_gone_child PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(nycdesk_host_gone_child PRIVATE -Werror)
endif()
endif()  # WIN32

# ---------------------------------------------------------------------------
# viewport_ack 的真话（NYCD-105）：ack 的 out_* 必须等于真正送进编码器的宽高
# ---------------------------------------------------------------------------
# 为什么是独立可执行文件而不是并进 nycdesk_tests：用例要**真跑 RunHost**（真 TCP、真
# SRP、真会话循环），而 RunHost 引用平台出口（TLS / 编码器）。这里用记录型 sink 顶替
# 编码器，"送进去多大"才能当一个进程内的事实来断言；产品 MF 编码器只回答"编成功了吗"。
# 只注册在 MinGW 侧：MSVC 工程的宿主链接的是真编码器（win_media），记录面在那里不存在；
# 发布构建上的同一结论由真宿主 + 真客户端的 HIL 运行交叉验证（ack.out == 解出的首帧尺寸）。
#
# 只在 Windows 构建：夹具里的记录型输入后端直接 include <windows.h>，平台出口也只有
# win_media 那一份；这条验收在 MinGW 侧跑，Linux 侧的同一批 common 判据由 nycdesk_tests
# 的各套件覆盖（本车道要守的是 common 层的 POSIX 分支，不是平台注入后端）。
if(WIN32)
add_executable(viewport_ack_truth_tests
  ${NYCDESK_TEST_DIR}/run_tests.cpp
  # 用例 + 平台替身（记录型编码器 / CPU 裁剪缩放器）同一个 TU：这份可执行文件的全部
  # 夹具与断言都在这里，理由见该文件头。
  ${NYCDESK_TEST_DIR}/viewport_ack_truth_test.cpp
  # 全黑帧不许被当「静止」（NYCD-133）：同样必须真跑 RunHost，只是捕获后端换成
  # "总是交出全黑帧"的假后端；编码器/TLS 替身与上面同一个可执行文件共用（复制第二份
  # 替身就是第二份语义）。
  ${NYCDESK_TEST_DIR}/host_black_frame_test.cpp
  # 一整拍花了多久（NYCD-134）：同样必须真跑 RunHost，捕获后端换成"按命令卡住/超时"的假后端。
  # 理由与上一条相同 —— 慢拍要能在**真会话循环**里量出来，而不是在一个自己拼的循环里。
  ${NYCDESK_TEST_DIR}/host_tick_span_test.cpp
  # 三条媒体源互不依赖（NYCD-154）：只开音频也要出声、开视频不影响音频时序、关音频后
  # 视频不掉帧、未授权时拒绝且不发一个字节。判据读的是**线上**的音频包/视频包。
  ${NYCDESK_TEST_DIR}/host_audio_test.cpp
  # TLS 出口替身（与 host_parent_gone_child 共用同一份实现）。
  ${CMAKE_CURRENT_SOURCE_DIR}/../tests/support/tls_stub.cpp
  # 中继拨号是 common 的纯逻辑，只是历史上只进 win_media 清单（与 host_parent_gone_child 同一条先例）。
  ${CMAKE_CURRENT_SOURCE_DIR}/common/src/transport/relay.cpp
  win_media/socket_win.cpp
  # 与 host_parent_gone_child 同一条理由：common 的 file_browse.cpp 引用规范路径实现。
  win_media/file_canonical_win.cpp
)
target_include_directories(viewport_ack_truth_tests PRIVATE ${NYCDESK_TEST_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/../tests/support)
target_link_libraries(viewport_ack_truth_tests PRIVATE
  nycdesk_common nycdesk_mingw_static_runtime ws2_32)
target_compile_options(viewport_ack_truth_tests PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(viewport_ack_truth_tests PRIVATE -Werror)
endif()
add_test(NAME viewport_ack_truth COMMAND viewport_ack_truth_tests --filter=viewport_ack_truth)
# 同一条「宿主侧真话」的产品判据：释放判据（静默 3 秒不许放键、Bye 才放）。它与 viewport ack
# 共用这份可执行文件，理由同上一段——两者都必须在**真 RunHost** 里观测，而 RunHost 需要
# 平台出口替身；替身只此一份，复制第二个可执行文件就是复制第二份替身。
add_test(NAME session_release COMMAND viewport_ack_truth_tests --filter=session_release)
# 「变清楚」的上限（2026-12-03，NYCD-125）：上报可视区 → 按新几何编码的那一帧 ≤300ms。
# 单独注册一条 ctest：用例名不含 viewport_ack_truth，挂在原来那两条下面会变成
# "注册了但一条都没跑"（CREW：`-R` 拼不中就打印 [no tests to run] 并照常退 0）。
add_test(NAME viewport_clear_budget COMMAND viewport_ack_truth_tests --filter=viewport_clear_budget)
# 改分辨率必须新建编码器（2026-12-12）：修前活动编码器被 Configure 拒绝后不再出帧。
add_test(NAME viewport_resize_rebuild
  COMMAND viewport_ack_truth_tests --filter=viewport_resize_rebuild)
# 同一条「宿主侧真话」的第三、四条产品判据：IDR 的账（请求 vs 兑现）与视频发送失败计数。
add_test(NAME session_video COMMAND viewport_ack_truth_tests --filter=session_video)
# 全黑帧的账（NYCD-133）：捕获交出合法但全空的帧时，宿主必须降级、且不许把它当"静止"。
add_test(NAME host_black_frame COMMAND viewport_ack_truth_tests --filter=host_black_frame)
# 单拍时长（NYCD-134）：坏输入（每次采集卡 2 秒）必须让 `host_slow_loop` 记到 2 秒、且记在采集
# 侧（pump_us 很小）；采集超时报 Busy 必须降一档并打 capture_fallback。用例名前缀就是这条 ctest 的过滤词。
add_test(NAME host_tick_span COMMAND viewport_ack_truth_tests --filter=host_tick_span)
# 新会话首帧必须是 IDR（NYCD-152）：`--serve` 每场新建编码器，而会话开头从来没有人请求过
# IDR —— 第二次连接的主控端是干净解码器，首包是 P 帧就黑到下一个 GOP。
add_test(NAME session_first_frame_idr COMMAND viewport_ack_truth_tests --filter=session_first_frame_idr)
# 三条媒体源的独立性（NYCD-154）：用例名前缀即这条 ctest 的过滤词。
add_test(NAME host_audio COMMAND viewport_ack_truth_tests --filter=host_audio)
# 解码器重建之后对端的恢复请求不许被闸门压掉（COL-264）：锁屏销毁 Surface → 新解码器 →
# 静止桌面上对端反复要 IDR。用例名前缀即过滤词，两条各自一条 ctest（一条是红点、一条是
# 雪崩防线必须留着）。
add_test(NAME host_idr_recovery COMMAND viewport_ack_truth_tests --filter=host_idr_recovery)
add_test(NAME host_idr_gap_backoff COMMAND viewport_ack_truth_tests --filter=host_idr_gap)
# 摄像头编码器失败必须回 Error/CAPTURE_FAILED（NYCD-349 S-16）：用例名前缀即过滤词。
add_test(NAME camera_encoder_failure COMMAND viewport_ack_truth_tests --filter=camera_encoder_failure)
# 静止冻结与「跳不跳帧」解耦（NYCD-414）：--no-static-skip 下静止画面仍须 static_freeze，
# 画面在动时同样的反馈必须降档（正对照）。用例名前缀即过滤词。
add_test(NAME host_static_freeze COMMAND viewport_ack_truth_tests --filter=host_static_freeze)
endif()  # WIN32

# ---------------------------------------------------------------------------
# W2.3 peer 单二进制
# ---------------------------------------------------------------------------
# 参数解析是纯逻辑，MinGW 口径无条件构建并把守（不需要任何平台实现）。
add_executable(peer_args_test
  ${CMAKE_CURRENT_SOURCE_DIR}/peer/tests/args_test.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/peer/args.cpp
)
target_include_directories(peer_args_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/peer
  ${CMAKE_CURRENT_SOURCE_DIR}/../tests/support)
target_link_libraries(peer_args_test PRIVATE nycdesk_mingw_static_runtime)
target_compile_options(peer_args_test PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(peer_args_test PRIVATE -Werror)
endif()
add_test(NAME peer_args COMMAND peer_args_test)

# 助手服务的纯逻辑用例（协议/控制命令/客户端分类/密钥文件）。
# 单独一个二进制：它不依赖平台层，未来即便服务只剩 Windows 实现，这四组也能在任何机器上跑。
set(NYCDESK_UNLOCK_SUITES unlock_protocol unlock_control unlock_client unlock_keyfile
    unlock_service_json unlock_inject_guard unlock_lock_share unlock_auto_unlock
    unlock_secure_capture unlock_desktop_restore unlock_pipe_session unlock_bounded_call)
if(WIN32)
  # 击键规划要问一次系统键盘布局（VkKeyScanExW），非 Windows 侧这个用例根本不存在 ——
  # 登记了就会以「过滤器没有匹配任何用例」判红（mini_test 对空选择返回 1）。
  list(APPEND NYCDESK_UNLOCK_SUITES unlock_type_keys)
endif()
foreach(suite ${NYCDESK_UNLOCK_SUITES})
  add_test(NAME ${suite} COMMAND unlock_service_tests --filter=${suite})
endforeach()

# peer 可执行文件本身要链接平台层的 OpenListener/Dial 与媒体引擎符号；本工程是
# MinGW/GCC 口径，没有这些实现（真实构建入口是 native/win_media），所以默认不登记。
# 打开 NYCDESK_BUILD_PEER 时仍需由宿主工程提供平台实现，否则会在链接期缺符号。
option(NYCDESK_BUILD_PEER "在 MinGW 工程里构建 nycdesk_peer（需要外部平台实现，默认 OFF）" OFF)
if(NYCDESK_BUILD_PEER)
  add_executable(nycdesk_peer
    ${CMAKE_CURRENT_SOURCE_DIR}/peer/main.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/peer/args.cpp
  )
  target_include_directories(nycdesk_peer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/peer
    ${CMAKE_CURRENT_SOURCE_DIR}/win_media)
  target_link_libraries(nycdesk_peer PRIVATE nycdesk_common nycdesk_mingw_static_runtime)
  target_compile_options(nycdesk_peer PRIVATE -Wall -Wextra -Wpedantic)
  if(NYCDESK_WERROR)
    target_compile_options(nycdesk_peer PRIVATE -Werror)
  endif()
endif()

# ---------------------------------------------------------------------------
# 跨语言互通工具（Go 编码 → C++ 解码/重编码 → Go 验，驱动脚本 tools/test/interop-codec.sh）
# ---------------------------------------------------------------------------
# 它不是单测：单测进程里跑不了 Go 的编码器，跨语言只有跨进程才测得了。
# 不进 CTest —— 那条链需要 Go 工具链，CMake 侧不该假定它存在（脚本自己会检查并给结论）。
add_executable(nycdesk_interop ${CMAKE_CURRENT_SOURCE_DIR}/../tools/test/interop/cpp_interop.cpp)
target_link_libraries(nycdesk_interop PRIVATE nycdesk_common nycdesk_mingw_static_runtime)
target_compile_options(nycdesk_interop PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(nycdesk_interop PRIVATE -Werror)
endif()
