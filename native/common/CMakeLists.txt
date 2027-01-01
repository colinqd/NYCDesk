# nycdesk_common 静态库：平台无关的纯逻辑（黑帧判定、回退阶梯、坐标映射、帧重组、
# 会话状态机、profile 参数）。平台层只允许依赖它的**头文件接口**，不允许反向依赖。
#
# 平台无关性自检（B4 验收）：在 native/common 下 grep 平台头与图形 API 的三个关键字，
# 必须零命中。注意本文件也不能出现那三个字面量，否则自检会命中自己。
# 例外只有四处（均用 #if 分派、对外接口不暴露平台类型）：src/crypto/random.cpp（系统 CSPRNG）、
# src/crypto/secure_file.cpp（文件 ACL/原子替换）、src/transport/net_bsd.cpp（getaddrinfo）、
# src/host_settings.cpp（读一个**宽字符**环境变量定位私有目录 —— getenv 走 ANSI 代码页，
# 遇到非当前代码页的用户名会静默拼出错误路径）——这四件事没有平台中立的实现，
# 而各写两份的代价是同一段骨架维护两处。

add_library(nycdesk_common STATIC
  src/clock.cpp
  src/black_frame.cpp
  # 显式清零（口令/密钥用完即抹）：不能交给 std::fill/memset 的「写后没人读」优化。
  src/zeroize.cpp
  src/capture_ladder.cpp
  # 同一级重建连续失败之后该按什么顺序重探阶梯（NYCD-322：同一级重建 160 次仍黑屏）。
  src/capture_reselect.cpp
  src/fault_backoff.cpp
  src/display_map.cpp
  src/display_wire.cpp
  src/frame_assembler.cpp
  src/session_state.cpp
  src/profile_config.cpp
  # 崩溃取证命令行里的 UTF-16 路径编解码：纯位运算，无 OS 调用；崩溃线程不许分配，
  # 所以它只写调用方给的缓冲区（native/win_media/crash_handler_win.cpp 的用法）。
  src/platform/utf16_hex.cpp
  # 被控端本地设置（自设配对码）：与身份同目录的私有文件，写入走 secure_file 的 ACL/原子替换。
  src/host_settings.cpp
  src/json/json.cpp
  src/log/event.cpp
  src/transport/framing.cpp
  src/transport/channel.cpp
  # 分级发送队列（Input.reliable > File > Video）：文件互传的「不挡输入」就落在这一层。
  src/transport/send_queue.cpp
  # 传输契约的唯一实现（全量发送/空轮询/幂等关闭）；平台侧只提供 net_platform.hpp 的那张表。
  src/transport/net_socket.cpp
  # getaddrinfo 的骨架（两端逐行相同）：第三个用 #if 分派平台头的例外，理由见文件头。
  src/transport/net_bsd.cpp
  # UDP 数据报端点（schema_rev 23 的 UDP 打洞）：契约逻辑，平台侧只填 PlatformUdp 那张表。
  src/transport/udp_socket.cpp
  # RFC 5389 Binding 的客户端编解码：拿 srflx 用。标准协议由这一份承接，平台层不碰字节。
  src/transport/stun.cpp
  # 可靠有序 UDP 字节流：会话 TLS 跑在它上面的那一层（分片/确认/重传/拥塞退避）。
  src/transport/udp_stream.cpp
  # 打洞状态机（多轮探测 + peer-reflexive 学地址 + 对称×对称判死）。
  src/transport/udp_punch.cpp
  # 会话路径（UDP 这一级）：打洞结果 → 可读原因 → 回退标志 → 会话 TLS 的唯一入口。
  src/session/p2p_path.cpp
  # 把打洞接进会话（NYCD-158）：信令交换 → STUN → 打洞 → 交出通道；两端共用的那一份。
  src/session/p2p_wiring.cpp
  # 会话通道的 TLS 建链（客户端 Dial / 服务端 Accept）：媒体与输入的加密入口。
  src/transport/session_tls.cpp
  src/transport/stored_identity_file.cpp
  # 中继前导协议的纯逻辑（格式化/解析）：无平台依赖，所以能进 MinGW 的 ctest。
  src/transport/relay_prelude.cpp
  src/session/host_runner.cpp
  # 宿主「等一条会话」与启动闸门（NYCD-372）：直连/中继/打洞三条腿的编排从
  # host_runner.cpp 拆出，host_runner 只留会话本体。
  src/session/host_session_acquire.cpp
  # 长驻会话循环（--serve）与看门狗（NYCD-372）：从 host_runner.cpp 拆出的两个 TU。
  src/session/host_serve.cpp
  src/session/host_watchdog.cpp
  # 宿主视频泵（NYCD-372）：采集/判黑/静止/裁剪缩放/编码/发送/恢复，从 host_runner.cpp 拆出。
  src/session/host_video_pipeline.cpp
  # 宿主媒体流（NYCD-372）：摄像头/麦克风的接线、编码与每秒读数，从 host_runner.cpp 拆出。
  src/session/host_media_streams.cpp
  # 宿主文件互传与剪贴板（NYCD-372）：会话内文件族/独立文件通道/文件管理器/剪贴板，从 host_runner.cpp 拆出。
  src/session/host_file_session.cpp
  # 背压与丢帧的纯计算（R-17）：两路积压预算 + 可复现的概率丢帧，从 host_runner 的
  # 6000 行里搬出来的第一段；主控端的判定用的是同一个 250 ms（media/backlog_budget.hpp）。
  src/session/backpressure.cpp
  # 中继授权 → 接入参数的唯一转换点（host/client 两个薄壳共用）
  src/session/relay_grant.cpp
  src/session/client_runner.cpp
  # 多候选竞速（NYCD-146）：lookup 给了多条候选时并行拨，先连上的赢。
  # 纯策略 + 可注入拨号器，判据（同网段优先、300ms 错开、单条预算、失败文案）可单测。
  src/net/candidate_race.cpp
  # 信令注册的存活监护（P0，2026-12-02）：心跳失败 → 退避重连 + 重新注册。
  # 纯策略（不含 IO、不睡眠），所以进 common 才能被 MinGW 单测用假时钟钉住。
  # 真正建连的 signaling_client.cpp 依赖平台 DialTls，仍只进平台工程。
  src/signaling/link_supervisor.cpp
  # 「经信令连被控端」失败在哪一跳、该怎么说（NYCD-178）：纯判据，无 IO。
  # 建连那一半（session_bootstrap.cpp）依赖平台 TLS，只进平台工程。
  src/signaling/bootstrap_outcome.cpp
  src/session/receive_budget.cpp
  src/session/peer_session.cpp
  # 会话控制（schema_rev 12）：锁屏/隐私遮罩的会话级状态机。平台后端由壳注入，
  # 所以这一份在 MinGW 单测里也能编、能用假后端钉住「会话结束一定撤掉」这条不变量。
  src/session/session_control.cpp
  # 自动解锁（功能 2）的触发策略：纯判断，平台层报事实（凭据/服务状态）。
  src/session/auto_unlock.cpp
  src/session/srp_handshake.cpp
  # 双向文件互传（schema_rev 21）：发送端/接收端与传输层解耦（只依赖 MessageSink），
  # 窗口、CRC32C、续传、原子改名这些判据必须在 common 且有单测。
  src/session/file_transfer.cpp
  # 主控端的文件模式循环（--send-file / --recv-dir）：与视频接收互斥，单独成 TU。
  src/session/file_transfer_client.cpp
  # 文件管理器（schema_rev 30，NYCD-234）：协议路径 → 根内绝对路径的纯函数 + 目录分页。
  # 越界/符号链接跳出的判定必须只有一份（file_list / file_get / 上传落点三处共用）。
  src/session/file_browse.cpp
  src/session/file_manager.cpp
  src/session/file_manager_bridge.cpp
  # 独立文件通道（schema_rev 33，NYCD-328）：一次性令牌 + 任务表 + 多任务并行。
  # 文件字节走**另一条** Channel，与画面/输入彻底解耦；窗口/CRC/校验仍复用 file_transfer.cpp。
  src/session/file_channel.cpp
  # 剪贴板（schema_rev 34，NYCD-328 阶段二）：延迟渲染状态机 + 分块 + 主控端桥。
  # 平台后端由壳注入 —— MinGW 单测用假后端把"内容变了/被占用/超上限"三条路径钉住。
  src/session/clipboard_channel.cpp
  src/session/clipboard_bridge.cpp
  # CRC32C（文件块早失败）：纯查表实现，无平台依赖。
  src/crc32c.cpp
  # 摄像头会话状态机（schema_rev 21）：同意判定 + 起停 + 带宽从属策略。纯逻辑，
  # 平台后端由壳注入 —— MinGW 单测用合成后端把拒绝/无设备/被占用三条路径钉住。
  src/session/camera_session.cpp
  # 麦克风会话状态机（schema_rev 24，NYCD-154）：与摄像头同构，但同意开关独立。
  src/session/audio_session.cpp
  # 主控端播放（schema_rev 29，COL-255）：抖动缓冲（口径移植自 Android）+ 播放状态机。
  src/media/audio_jitter.cpp
  src/session/audio_client.cpp
  # 被控端外放静音（schema_rev 29，COL-255）：平台接口 + 协议翻译。平台后端由壳注入，
  # 所以这条纯逻辑能在 MinGW 单测里用假后端把"不支持/失败/成功回读"三条路径钉住。
  src/session/host_mute.cpp
  # 合成麦克风：没有麦克风的机器也能跑第三路流的端到端验证（宿主 --audio-synthetic 显式选择）。
  src/media/audio_synthetic.cpp
  # 采集侧的 PCM 环形缓冲（引擎线程 push、主循环 take）与 AAC 攒帧/ASC 解析：
  # 这两件与操作系统无关，所以在 common 而不在平台层（平台层只调 OS API）。
  # 异步视频编码包装（NYCD-506 P1）：编码线程与宿主会话循环解耦。
  src/media/async_encoder.cpp
  src/media/audio_pcm_ring.cpp
  src/media/audio_encoder.cpp
  # 合成摄像头：没有镜头的机器也能跑第二路流的端到端验证（宿主 --camera-synthetic 显式选择）。
  src/media/camera_synthetic.cpp
  # 摄像头遮挡检测（schema_rev 37，NYCD-446）：像素判据 + 硬件信号状态机。纯逻辑，
  # 平台层只把硬件遮挡状态喂进来；MinGW 单测用夹具帧与 mock 信号钉住。
  src/media/camera_occlusion.cpp
  # 桌面端录像（NYCD-499）：单轨 H.264 MP4 封装器 + 压缩帧旁路录制器（有界队列 + 写线程）。
  # 放 common 是因为 Win/Linux 要同一份字节，平台层预算也放不下第二套封装器。
  src/media/mp4_muxer.cpp
  src/media/h264_recorder.cpp
  src/media/bgra_to_nv12.cpp
  # NV12 → RGBA8：Linux 主控端的 CPU 渲染路径用（Flutter 的图像管线只吃 RGBA8888）。
  # 放 common 是因为它是跨平台的颜色口径，平台层不许各写一份。
  src/media/nv12_to_rgba.cpp
  # 设备标识的派生（device_id / 日志用的短指纹）：纯字符串，两端各写一份迟早写歪。
  src/platform/device_identity_common.cpp
  # 带原因分类的「打开」与「不覆盖」改名：std::filesystem 的 exists 不报错、file_size
  # 分不开权限与共享冲突（NYCD-86），所以文件状态只能问 OS。第五个按平台分派的 TU，
  # 理由与 crypto/secure_file.cpp 相同：打开语义与原子性没有平台中立的实现。
  src/platform/file_ops.cpp
  # 宿主单实例的命名与元数据格式：锁名/参数摘要必须与桌面壳逐字节一致，
  # 两份实现里只要一份写歪，接管就永远不成立（表现为"每次都提示版本不符"）。
  src/platform/host_instance_meta.cpp
  # 光标合成（GDI/DXGI 两条不含指针的捕获路径共用）：纯像素运算，与 BGRA→NV12 同性质。
  src/media/cursor_bake.cpp
  # 光标通道的发送侧（schema_rev 26，NYCD-201）：单槽只保留最新 + 形状按内容哈希去重 +
  # 归一坐标。与视频解耦的那条逻辑必须在 common 且有单测（平台层只提供只读的 CursorSource）。
  src/session/cursor_channel.cpp
  # 合成光标源：只服务自动化验收（宿主 --cursor-synthetic），不读也不写系统光标。
  src/session/synthetic_cursor.cpp
  # 光标通道的接收侧（schema_rev 26）：seq 丢旧值 + 形状 LRU + 帧时间戳对齐。
  # 桌面壳经 FFI、Android 经 Kotlin 各自有一份 UI，但"该画哪一条"只能有一份判据。
  src/session/cursor_client.cpp
  src/media/video_wire.cpp
  src/media/bmp.cpp
  src/media/quality.cpp
  # 捕获计划（选适配器 / 单帧等待预算）：纯数据规则，平台层只喂数据，单测钉住判定。
  # 降规格的尺寸决策（--max-width / --scale）：纯数学 + 偶数对齐，平台层只负责 Stretch
  # 那一步；两个平台必须得出同一个目标尺寸，所以判定只能在 common。
  src/media/frame_scale.cpp
  # 可视区裁剪（schema_rev 22）：先 crop 后 scale 两步的几何判定。与 frame_scale 同一条理由 ——
  # 两个平台的裁剪矩形必须逐像素相同，否则同一次手势在两端落到的桌面位置不同。
  src/media/viewport_crop.cpp
  src/media/feedback_gate.cpp
  src/media/config_trace.cpp
  src/session/inject_gate.cpp
  # 拥塞自适应（schema_rev 18）：接收端反馈 → 目标码率/帧率/分辨率。纯逻辑，
  # 判据（降级顺序、迟滞、升档上限）必须两个平台同一份。
  src/media/adaptive_rate.cpp
  # 发送侧硬码率上限（NYCD-128）：编码器不执行码控时的兜底，host_runner 直接调用。
  src/media/bitrate_budget.cpp
  src/media/capture_plan.cpp
  src/media/peer_picture.cpp
  # 单拍时长的分布与判据（NYCD-134）：会话循环的一整轮（读、采集、编码、发送）都要计时。
  # 放进 common 的理由与 capture_plan 相同 —— 判据的边界值必须被单测钉住，而"停了几秒"
  # 这种数字在真机上只能靠日志采，不能进 CI。
  src/media/tick_span.cpp
  # 静止检测（降采样亮度格 + 脏块）与文字区检测/区域处理：纯像素运算，无平台依赖。
  # 静止判据必须在 common：整帧哈希那一版就是因为「噪声永不相等」而永远进不去静止，
  # 而这四个数字（脏块/总面积/包围盒/覆盖率）同时决定发不发帧、ROI 在哪。
  src/media/frame_change.cpp
  src/media/text_mask.cpp
  src/media/region_filter.cpp
  src/input/input_pipeline.cpp
  # 锁屏输入路由：锁定后走 SYSTEM 助手的锁屏通道，锁定且无通道时拒绝而不是回落。
  src/input/locked_input_router.cpp
  src/input/keymap.cpp
  src/crypto/bignum_vendor.cpp
  src/crypto/random.cpp
  src/crypto/sha2.cpp
  src/crypto/srp6a.cpp
  src/crypto/pin_store.cpp
  src/crypto/session_pin.cpp
  src/crypto/secure_file.cpp
)

target_include_directories(nycdesk_common PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# random.cpp 走 BCryptGenRandom（D-018）；secure_file.cpp 的 DACL 走 advapi32（P1-4）。
# 两个系统库都由静态库消费者继承。
if(WIN32)
  # iphlpapi：本机网卡枚举（net_local.hpp 的实现，GetAdaptersAddresses）与宿主探默认网关。
  # 两件事都是 OS 调用，没有平台中立的替代实现。
  target_link_libraries(nycdesk_common PUBLIC bcrypt advapi32 iphlpapi)
endif()

target_compile_options(nycdesk_common PRIVATE -Wall -Wextra -Wpedantic)
if(NYCDESK_WERROR)
  target_compile_options(nycdesk_common PRIVATE -Werror)
endif()
