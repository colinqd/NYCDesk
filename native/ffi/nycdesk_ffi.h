// NYCDesk 桌面 FFI v1 —— 纯 C ABI（冻结，规范见 docs/desktop-ffi-v1.md）。
//
// 纪律：
//   * 本头文件只能被 C 与 Dart 等价定义理解：不允许出现 C++ 类型、模板、std::string；
//   * 所有入口都可从 Flutter UI 线程调用；内部阻塞工作在实例私有线程；
//   * 回调在非 UI 线程触发；回调内不得反向调用本文件的阻塞入口；
//   * 任何实现都必须 catch(...)，异常不得穿越 C ABI。

#ifndef NYCDESK_FFI_H_
#define NYCDESK_FFI_H_

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#if defined(NYCDESK_FFI_BUILD)
#define NYCDESK_FFI_API __declspec(dllexport)
#else
#define NYCDESK_FFI_API __declspec(dllimport)
#endif
#else
#define NYCDESK_FFI_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define NYCDESK_FFI_VERSION_MAJOR 1
#define NYCDESK_FFI_VERSION_MINOR 37
/* major << 16 | minor；Dart 侧只比较 major。 */
/* v1.15：nycdesk_send_text 增加 covered_key（同一物理键的跨通道去重凭据）。
   旧 DLL 没有这个参数，第五个入参会被忽略 → 去重退化成「客户端自己丢」，主版本号未变。
   v1.16：文件互传（事件 8/9/10 + 快照 + send/accept/reject/cancel），见 §3.x。
   v1.17：被控端监听必须表态认证方式（NYCDESK-83）。新增 nycdesk_listen_auth /
   nycdesk_listen_tls_auth 两个导出，老的 nycdesk_listen / nycdesk_listen_tls **保留符号
   但恒拒绝**（NYCDESK_ERR_UNSUPPORTED）—— 见下面 listen_auth 的注释。
   v1.18：新增两个错误码 NYCDESK_ERR_ACCESS_DENIED / NYCDESK_ERR_ALREADY_EXISTS
   （NYCD-86 的 Status::AccessDenied / AlreadyExists 一路映射到 ABI；不新增就只能折叠成
   INTERNAL，那正是 NYCD-86 修掉的病）。没有新增导出，老 DLL 按次版本能力探测即可。
   v1.19：会话 pin 降为可选（信任引导方案 §P1）。新增只读导出 nycdesk_peer_pin（本次连接
   实际校验过的对端 SPKI，失败时为最后观察到的），nycdesk_connect[_persistent]_tls 的 pin 允许
   为空（此时必须给配对码）；老导出一个都没动，调用方按次版本能力探测即可。
   v1.20：摄像头（NYCD-140）。协议（schema_rev 21）与宿主侧早就有了，桌面壳一直没有入口，
   所以「主控端有摄像头功能」只是文档里的话。新增 §3.x 的 nycdesk_camera_* 一组导出 +
   两个事件（CAMERA_STATE / CAMERA_FRAME_READY）；老导出与老事件一个都没动，没有摄像头
   的调用方行为逐字节不变。
   v1.21：主控端经信令服务器连接（NYCD-178）。CLI 早就能 `--via-signaling`，桌面壳没有
   出口，于是界面上写着「本端暂不支持信令」。新增 nycdesk_connect_via_signaling 与
   nycdesk_signaling_info 两个导出；老导出一个都没动。
   v1.22：声音与静音（schema_rev 29，COL-255）。声音 = 被控端麦克风下行 → 本机播放；
   静音 = **被控端本机扬声器**的开关（远端静音，不是关掉本端播放）。新增 §3.x 的
   nycdesk_audio_* / nycdesk_host_audio_* 一组导出、两个事件（AUDIO_STATE /
   HOST_AUDIO_STATE）与两个状态快照；老导出与老事件一个都没动。
   v1.23：信令服务器身份探测（COL-277）。新增只读导出 nycdesk_probe_signaling_pin ——
   握手一次报出服务器出示的 SPKI 指纹，用于「首次连接自动记住身份」（TOFU），
   免去让用户从服务器界面手抄 64 位十六进制。它不建会话、不注册，拿到指纹也不等于已信任。
   v1.24：文件管理写操作（schema_rev 31，NYCD-264）。新增 nycdesk_file_* 一组导出与
   NYCDESK_EVENT_FILE_OP；消息正文以生成 codec 的 JSON 交出，Dart 侧解同一份消息。
   老导出与老事件一个都没动。
   v1.25：新增错误码 NYCDESK_ERR_RELAY_REJECTED（Status::RelayTicketRejected 的原样映射，
   对应协议里的 RELAY_REJECTED / wire 26）。没有新增导出，老 DLL 按次版本能力探测即可。
   v1.26：独立文件通道（schema_rev 33，NYCD-328）。新增 nycdesk_transfer_pause /
   nycdesk_transfer_resume 两个导出；NycdeskTransferInfo 末尾追加 rate_bps / paused
   两个字段（struct_size 校验会拒绝旧布局，不会越界写）。老导出一个都没动。
   v1.27：剪贴板延迟渲染（schema_rev 34，NYCD-328 阶段二）。新增 §3.x 的
   nycdesk_clipboard_* 一组导出、NycdeskClipboardStatus 快照与
   NYCDESK_EVENT_CLIPBOARD_STATE 事件；老导出与老事件一个都没动。
   v1.28：跨机复制双向补齐（schema_rev 30 的 file_offer.target_dir / file_get 接上 FFI）。
   新增 nycdesk_transfer_send_to（上传到被控端指定目录）与 nycdesk_file_get（请求被控端
   把远端文件推给本端）；老导出与老事件一个都没动。
   v1.29：画面开关 nycdesk_video_enable(instance, enabled, detail)（schema_rev 36，
   NYCD-433 任务 B）。v1.22–v1.28 的 DLL 没有这条导出（功能没进发布版）；绑定侧的查找
   单独一组 try，缺符号只让画面开关退回本地行为，声音/静音不受牵连。
   v1.30：新增 nycdesk_audio_start_ex(instance, audio_id, kbps, source)（PR-2，NYCD-433）——
   source=1 走被控端扬声器 loopback（采被控端正在播放的声音）。**新增导出而不给
   nycdesk_audio_start 加参数**：老 DLL 有同名导出，加参数没法用符号缺失探测能力，
   调用方会以为「能选设备」却悄悄开成麦克风；_ex 缺符号时绑定只显示麦克风设备。
   v1.31：摄像头遮挡（schema_rev 37，NYCD-446）。NycdeskCameraStatus 末尾追加 occluded
   字段（struct_size 校验拒绝旧布局，不会越界写）；老 DLL 没有该字段时按未遮挡解释。
   v1.32：隐私屏（schema_rev 12 的 privacy_screen / privacy_screen_ack，NYCD-462）。协议与
   宿主侧早就有，缺的是桌面主控端入口。新增 §3.14 的 nycdesk_privacy_screen_* 一组导出、
   NycdeskPrivacyScreenStatus 快照与 NYCDESK_EVENT_PRIVACY_SCREEN_STATE 事件；老导出与
   老事件一个都没动。
   v1.33：隐私屏补强（schema_rev 38，NYCD-463）。新增 nycdesk_privacy_screen_set_ex
   (instance, enabled, block_input) —— **新增导出而不是改 nycdesk_privacy_screen_set 签名**：
   老 DLL 有同名导出，加参数没法用符号缺失探测能力，旧调用方会把寄存器/栈上的垃圾当
   block_input 传进来（与 v1.30 nycdesk_audio_start_ex 同一条理由）；_ex 缺符号时绑定退回
   老 set（block_input=false）。NycdeskPrivacyScreenStatus 末尾追加 input_blocked 字段
   （struct_size 校验拒绝旧布局，不会越界写）；老 DLL 没有该字段时按未禁用解释。
   v1.34：锁屏远端（schema_rev 12/13/32，NYCD-465）。协议与宿主侧早就有（lock_screen /
   lock_screen_ack / lock_state / lock_share_state），缺的是桌面主控端入口。新增 §3.15 的
   nycdesk_lock_screen_* 一组导出、NycdeskLockState 快照与 NYCDESK_EVENT_LOCK_SCREEN_STATE /
   NYCDESK_EVENT_LOCK_STATE 两个事件；老导出与老事件一个都没动。
   v1.35：解锁服务（schema_rev 14，NYCD-469）。协议与宿主侧早就有（unlock_service_get /
   unlock_service_set / unlock_service_state），缺的是桌面主控端入口。新增 §3.16 的
   nycdesk_unlock_service_* 一组导出、NycdeskUnlockServiceStatus 快照与
   NYCDESK_EVENT_UNLOCK_SERVICE_STATE 事件；老导出与老事件一个都没动。
   v1.36：远程解锁（schema_rev 14，NYCD-471）。协议（unlock / unlock_ack）与宿主执行端
   早就有，缺的是桌面主控端入口。新增 §3.17 的 nycdesk_unlock_* 一组导出、NycdeskUnlockState
   快照与 NYCDESK_EVENT_UNLOCK_STATE 事件；口令只以 UTF-8 字节 + 显式长度进入 FFI，
   非 TLS 会话 fail-closed，老导出与老事件一个都没动。
   v1.37：桌面端录像（NYCD-499）。主控端把远程桌面画面（stream 0）与摄像头播放画面
   （stream 1）在解码前旁路压缩帧写成 MP4（不重编码、不含音频）。新增 §3.18 的
   nycdesk_record_* 6 个导出、NycdeskRecordingStatus 快照与 NYCDESK_EVENT_RECORDING_STATE
   事件；老导出与老事件一个都没动。 */
#define NYCDESK_FFI_ABI 0x00010025

/* ------------------------------------------------------------------------- */
/* 错误码（0 成功，负数失败；与 docs/desktop-ffi-v1.md §4 一一对应）           */
/* ------------------------------------------------------------------------- */
#define NYCDESK_OK 0
#define NYCDESK_ERR_INVALID_ARGUMENT (-1)
#define NYCDESK_ERR_UNSUPPORTED (-2)
#define NYCDESK_ERR_NOT_FOUND (-3)
#define NYCDESK_ERR_TIMEOUT (-4)
#define NYCDESK_ERR_IO (-5)
#define NYCDESK_ERR_INTERNAL (-6)
#define NYCDESK_ERR_BUSY (-7)
#define NYCDESK_ERR_AUTH (-8)
#define NYCDESK_ERR_ALREADY_RUNNING (-9)
#define NYCDESK_ERR_NO_INSTANCE (-10)
/* v1.10：会话通道 TLS 握手内部判定"对端身份不符"（SPKI pin 与配置的不一致）。
   与 NYCDESK_ERR_IO 分开是刻意的：IO 该重连，pin 不符重连不会变对，而且 UI 必须能说
   「服务器证书不匹配」而不是笼统的「连接失败」——这两件事的排查方向相反。 */
#define NYCDESK_ERR_TLS_PIN_MISMATCH (-11)
/* v1.18：文件/落盘路径的两种「名字存在，但当前用户不能这么用」。与 -3 (NOT_FOUND) 分开：
   把权限错报成「不存在」会让调用方从头重来或换名字覆盖用户文件（NYCD-86 的根因）。
   与 -5 (IO) 也分开：IO 该重连，这两条重连一万次也不会变。 */
#define NYCDESK_ERR_ACCESS_DENIED (-12)
/* 目标名字已被占用（只在「不能覆盖」的语义里出现：落盘改名、建独占文件）。
   调用方应换下一个候选名或如实告诉用户重名，**绝不能**退回覆盖。 */
#define NYCDESK_ERR_ALREADY_EXISTS (-13)
/* v1.25：中继明确拒了本次票据（replay / superseded / expired / bad_token / role_taken）。
   与 NYCDESK_ERR_IO 分开是刻意的：IO 该重连，票据被拒**换票才有救**、同一张票重试必然
   再被拒一次；与 -12（落盘路径的「不能这么用」）也分开，因为那条在 Dart 的映射表里
   没有对应项、落进默认分支会被说成「内部错误」。 */
#define NYCDESK_ERR_RELAY_REJECTED (-14)

/* 事件 kind（docs §2.1）。 */
#define NYCDESK_EVENT_NONE 0
#define NYCDESK_EVENT_CONNECTING 1
#define NYCDESK_EVENT_CONNECTED 2
#define NYCDESK_EVENT_DISCONNECTED 3
#define NYCDESK_EVENT_FAILED 4
#define NYCDESK_EVENT_TEXTURE_READY 5
/* 帧已写入共享纹理（v1.4 起 payload = 8 字节：小端 uint32 帧宽、uint32 帧高）。
   payload 指向实例内的固定缓冲，不是临时内存；只在下一次同实例事件前有效。 */
#define NYCDESK_EVENT_FRAME_READY 6
/* v1.4：帧没能写进共享纹理（尺寸/格式不支持、设备丢失等）。
   payload = 12 字节：小端 int32 原因码（下表）+ uint32 帧宽 + uint32 帧高。
   只在原因**变化**时发一次，成功落帧后原因清零，下一次失败会重新上报。 */
#define NYCDESK_EVENT_FRAME_FAILED 7
/* v1.16 文件互传（schema_rev 21）。payload = 4 字节小端 transfer id；真正的字节数 / 名字 /
   路径在快照里取（nycdesk_transfer_snapshot 与 _name/_peer/_path/_detail）——与 FRAME_READY
   同一条纪律：Dart 侧回调是异步派发的，payload 指针那时早已失效。 */
#define NYCDESK_EVENT_FILE_INCOMING 8   /* 对端要发文件：等你接受/拒绝（默认拒绝） */
#define NYCDESK_EVENT_FILE_PROGRESS 9   /* 真实字节进度 */
#define NYCDESK_EVENT_FILE_RESULT 10    /* 结束：成功 / 失败 / 被拒 / 取消 */

/* NYCDESK_EVENT_FRAME_FAILED 的原因码（与 win_media 的 FrameFailure 一一对应）。
   为什么要区分：这几类失败对用户的意义完全不同 —— 尺寸/格式要换配置，
   设备丢失只能重建设备，其它可以等下一帧。 */
#define NYCDESK_FRAME_REASON_NONE 0
#define NYCDESK_FRAME_REASON_FRAME_INVALID 1        /* 帧数据非法：空指针 / stride / size 不符 */
#define NYCDESK_FRAME_REASON_SIZE_UNSUPPORTED 2     /* 宽高为 0 或超出 D3D11 纹理上限 */
#define NYCDESK_FRAME_REASON_FORMAT_UNSUPPORTED 3   /* 像素格式不支持（RGBA8 等） */
#define NYCDESK_FRAME_REASON_DEVICE_LOST 4          /* DXGI 设备丢失/重置 */
#define NYCDESK_FRAME_REASON_OTHER 5                /* 其它（着色器、贴图创建失败等） */

/* v1.4 帧状态快照。调用方先置 struct_size = sizeof(NycdeskFrameStatus)。 */
typedef struct NycdeskFrameStatus {
  uint32_t struct_size;
  int32_t failure_reason;  /* 0 = 当前无失败，见 NYCDESK_FRAME_REASON_* */
  uint32_t frame_width;    /* 最近一次成功落帧的真实尺寸；0 = 还没有落过帧 */
  uint32_t frame_height;
  uint32_t texture_width;  /* 当前共享纹理尺寸（texture_create/resize 的入参） */
  uint32_t texture_height;
  /* v1.6（schema_rev 7 / M6）：被控端采集是否把光标画进了帧（1=画了，0=没画/未知）。
     只写调用方 struct_size 覆盖到的字段：老调用方传旧 size 时这一项不会被写。 */
  int32_t cursor_baked;
} NycdeskFrameStatus;

/* v1.22 光标状态快照（schema_rev 26，NYCD-201）。调用方先置 struct_size = sizeof(NycdeskCursorState)。
   为什么要轮询快照而不是事件：光标是 60 Hz 的连续状态，事件回调会把 Dart 侧的异步派发压垮，
   而且"最新一条覆盖上一条"本来就是它的语义（单槽只保留最新，见 docs/session-channels.md §2.1）。
   画不画、画在哪由调用方决定；本结构只回答"现在是哪一条、长什么样"。
   字段只在 struct_size 覆盖到时才写（老调用方拿不到新字段，不会读越界）。 */
typedef struct NycdeskCursorState {
  uint32_t struct_size;
  /* 1 = 应该画本地合成光标（被控端 cursor_baked=false 且已收到可画的形状） */
  int32_t enabled;
  /* 1 = 这一条要画；0 = 隐藏 / 形状还没到 / 烘焙着 */
  int32_t visible;
  /* 归一坐标（0..10000，相对被控端目标屏；映射到控件由 UI 侧按 letterbox 几何换算） */
  uint32_t x_norm;
  uint32_t y_norm;
  uint32_t shape_id;         /* 内容哈希；0 = 没有形状 */
  uint32_t transform_version; /* 几何版本（与视频帧同一口径，见 §3.5） */
  uint32_t display_id;
  int32_t width;             /* 位图尺寸（桌面物理像素） */
  int32_t height;
  int32_t hotspot_x;         /* 热点（桌面物理像素，左上为原点） */
  int32_t hotspot_y;
  uint32_t pixels_len;       /* 位图字节数（BGRA，width*height*4）；用 nycdesk_cursor_pixels 取 */
  uint64_t revision;         /* 单调计数：变了就重绘（不必逐字段比较） */
} NycdeskCursorState;

/* v1.7 注入统计快照（session.input_stats）。调用方先置 struct_size = sizeof(NycdeskInputStats)。
   为什么是**轮询快照**而不是事件回调：input_stats 是被控端按 1s/20 条的节流推送，本身不需要
   实时性；而回调只带一个指针（异步派发后已失效），把数字搬出来用快照最省事也最不容易错。
   计数全部是**累计值**，调用方自己算增量；两次读到相同数字是正常现象。 */
typedef struct NycdeskInputStats {
  uint32_t struct_size;
  /* 以下全部为累计计数（u64），0 = 未知/尚未收到统计。 */
  uint64_t applied;          /* 成功注入的输入条数 */
  uint64_t dropped_stale;    /* seq 过期/重复被丢弃（网络乱序，正常） */
  uint64_t rejected;         /* 被策略层/平台拒收（非法扫描码等，需要关注） */
  uint64_t delivery_errors;  /* 收下了但注入没成功（UIPI 拦截、桌面切换等） */
  uint64_t text_applied;
  uint64_t text_rejected;
  uint64_t release_all_count;
  /* v1.8（schema_rev 7 / Q2）：输入往返延迟（毫秒）。0 = 还没测到样本。
     只写调用方 struct_size 覆盖到的字段：老调用方传旧 size 时这一项不会被写。 */
  uint32_t rtt_ms;
} NycdeskInputStats;

/* ------------------------------------------------------------------------- */
/* 不透明句柄                                                                 */
/* ------------------------------------------------------------------------- */
typedef struct NycdeskInstance NycdeskInstance;
typedef struct NycdeskRendererOpaque* NycdeskRenderer;

/* payload 只在回调期间有效，调用方必须当场拷贝。 */
typedef void (*NycdeskEventCallback)(void* ctx, int32_t kind, const uint8_t* payload, uint32_t len);

/* 字段与 protocol::InputKind / MouseButton 同值；只由 DLL 填、调用方只读。 */
typedef struct NycdeskInputEvent {
  int32_t kind;       /* 0=MouseMove 1=MouseButton 2=MouseWheel 3=Key 4=ReleaseAll */
  uint16_t x_norm;    /* 0..10000 */
  uint16_t y_norm;    /* 0..10000 */
  int32_t dx;
  int32_t dy;
  int32_t button;     /* 0=None 1=Left 2=Right 3=Middle 4=X1 5=X2 */
  int32_t down;
  int32_t wheel;
  uint32_t scan_code;
  uint32_t modifiers;
  uint64_t timestamp_us;
} NycdeskInputEvent;

typedef void (*NycdeskInputCallback)(void* ctx, const NycdeskInputEvent* event);

/* ------------------------------------------------------------------------- */
/* §3.1 版本 / 实例                                                           */
/* ------------------------------------------------------------------------- */
NYCDESK_FFI_API int32_t nycdesk_abi_version(void);
/* 静态常量，进程生命周期有效；不得 free。 */
NYCDESK_FFI_API const char* nycdesk_version(void);
/* 失败返回 NULL。 */
NYCDESK_FFI_API NycdeskInstance* nycdesk_create(void);
/* 幂等；阻塞至会话/输入线程退出，返回后不再有回调。 */
NYCDESK_FFI_API void nycdesk_destroy(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.2 回调 / 诊断                                                           */
/* ------------------------------------------------------------------------- */
NYCDESK_FFI_API int32_t nycdesk_set_event_callback(NycdeskInstance* instance,
                                                   NycdeskEventCallback callback, void* ctx);
NYCDESK_FFI_API int32_t nycdesk_set_input_callback(NycdeskInstance* instance,
                                                   NycdeskInputCallback callback, void* ctx);
/* 线程私有缓冲的副本；本线程下次调用本函数或 destroy 后失效；UTF-8、只读、不得 free。 */
NYCDESK_FFI_API const char* nycdesk_last_error(NycdeskInstance* instance);
NYCDESK_FFI_API int32_t nycdesk_last_error_code(NycdeskInstance* instance);
/* v1.4 帧状态快照（真实帧尺寸 / 纹理尺寸 / 帧级失败原因）。
   为什么还要这个函数：FRAME_READY 的 payload 只在回调期间有效，而 Dart 的
   NativeCallable.listener 是异步派发；异步消费者必须用这里取快照，不能去读 payload 指针。 */
NYCDESK_FFI_API int32_t nycdesk_frame_status(NycdeskInstance* instance,
                                             NycdeskFrameStatus* out);

/* v1.22 光标通道（schema_rev 26，NYCD-201）：状态快照 + 形状位图，见上面 NycdeskCursorState。
   两条调用分开是为了让「形状没变」这一最常见的情形只花一次状态查询（位图只在 shape_id
   真的切换时才拷）。 */
NYCDESK_FFI_API int32_t nycdesk_cursor_state(NycdeskInstance* instance, NycdeskCursorState* out);
NYCDESK_FFI_API int32_t nycdesk_cursor_pixels(NycdeskInstance* instance, uint8_t* out,
                                              uint32_t capacity, uint32_t* out_len);

/* v1.14（Linux 视频路径）：把最近一帧以 **RGBA8888** 拷进调用方缓冲。
   为什么 Linux 需要它：Flutter 的 Linux embedder 不对外暴露外部纹理（没有
   TextureRegistrar 的像素纹理接口），所以远端画面只能走 CPU：解码 → NV12→RGBA →
   Dart 的 decodeImageFromPixels。Windows 上这个函数返回 NYCDESK_ERR_UNSUPPORTED，
   那边走共享纹理。

   view 必填，调用方先置 struct_size。语义：
     * out == NULL 或 capacity == 0 → 只回填 view（先问尺寸再分配）；
     * 还没有帧 → NYCDESK_ERR_NOT_FOUND；
     * capacity 不够 → NYCDESK_ERR_INVALID_ARGUMENT，view 仍回填真实尺寸；
     * sequence 与调用方上次读到的相同 = 没有新帧（调用方据此跳过上屏）。 */
typedef struct NycdeskFrameView {
  uint32_t struct_size;
  uint32_t width;
  uint32_t height;
  uint32_t stride;      /* RGBA8 行字节数 = width * 4 */
  uint64_t sequence;    /* 每次落帧 +1 */
  uint64_t timestamp_us;
} NycdeskFrameView;

NYCDESK_FFI_API int32_t nycdesk_frame_copy(NycdeskInstance* instance, uint8_t* out,
                                           uint32_t capacity, NycdeskFrameView* view);

/* ------------------------------------------------------------------------- */
/* §3.3 会话（复用 RunHost / RunClient，不在 FFI 里重写会话逻辑）               */
/* ------------------------------------------------------------------------- */
/* endpoint = "host:port" 或 "host:port:配对码"；不阻塞。 */
NYCDESK_FFI_API int32_t nycdesk_connect(NycdeskInstance* instance, const char* endpoint);
/* messages=0 -> 1；timeout_ms=0 -> 15000；code 为空表示不做配对。不阻塞。 */
NYCDESK_FFI_API int32_t nycdesk_connect_ex(NycdeskInstance* instance, const char* host,
                                           uint16_t port, const char* code, uint32_t messages,
                                           uint32_t timeout_ms);
/* 常驻会话：循环执行 RunClient(count=1)，每轮之间检查 nycdesk_disconnect 的取消标志。
   首次成功即发 CONNECTED；取消/失败发 DISCONNECTED。不阻塞。v1.1 新增。 */
NYCDESK_FFI_API int32_t nycdesk_connect_persistent(NycdeskInstance* instance, const char* host,
                                                   uint16_t port, const char* code,
                                                   uint32_t timeout_ms);
/* v1.9 会话通道 TLS（P2P 媒体与键鼠加密）。语义同上面两条，只多一个对端身份：

   `peer_spki_pin_sha256_hex` 是**被控端**叶子证书 SPKI 的 SHA-256（64 位 hex），值与
   被控端启动时打印的 `session_tls=on spki_pin=<hex>`（或 nycdesk_listen_tls 回填的
   out_spki_pin）相同。pin 不符时握手**在内部**失败：连接建立不起来，不存在
   "连上了再校验"的中间态。

   **v1.19 起 pin 可选**（方案 §P1，会话认证交给 SRP-6a）：
     * pin 非空 → 严格校验，不符返回 NYCDESK_ERR_TLS_PIN_MISMATCH；
     * pin 为空 + code 非空 → 不钉身份，由配对码（SRP-6a）认两端的身份；
     * pin 为空 + code 也为空 → NYCDESK_ERR_INVALID_ARGUMENT，不建线程。
       **认证不能两头都空**：加密但谁都能冒充的会话比明文更危险，因为它看起来是安全的。
   桌面文案统一为「会话 pin（可选）：填了就严格校验，留空则由配对码认证」。

   返回值只说「会话线程起来了」（本函数不阻塞）：配对/握手的结果稍后由
   nycdesk_last_error_code（为什么失败）与 nycdesk_session_established（到底建没建立）
   回答。判「已连接」必须看后者——rc==0 曾经被当成已连接，于是对方拒绝配对时界面仍然
   显示已连接（COL-77）。rc != 0 说明线程都没起来（参数错/重入），不是配对失败。

   老签名保持明文语义不变（ABI 兼容），桌面壳应迁移到本组入口。 */
NYCDESK_FFI_API int32_t nycdesk_connect_tls(NycdeskInstance* instance, const char* host, uint16_t port,
                                            const char* code, const char* peer_spki_pin_sha256_hex,
                                            uint32_t messages, uint32_t timeout_ms);
NYCDESK_FFI_API int32_t nycdesk_connect_persistent_tls(NycdeskInstance* instance, const char* host,
                                                       uint16_t port, const char* code,
                                                       const char* peer_spki_pin_sha256_hex,
                                                       uint32_t timeout_ms);
/* v1.21 经信令服务器连接（NYCD-178）：先向服务器 lookup 配对码，拿到被控端地址（或中继票）
   再建会话。与上面几条的关系是「地址从哪来」不同，会话本身仍是同一个 runner。

   参数：
     server_host / server_port       信令服务器（不是被控端）
     pair_code                       配对码；被控端重启后码会变
     server_spki_pin_sha256_hex      信令服务器**中间 CA** 的 SPKI SHA-256（64 位 hex）。
                                     **必填**：没有它就没有服务端身份，而"连不上就不校验"
                                     是本项目明令禁止的降级。形状不对在入口就拒。
     timeout_ms                      整轮预算（0 -> 15000）。

   失败分类（nycdesk_last_error_code + nycdesk_last_error 给一句话）：
     -11 TLS_PIN_MISMATCH  服务器证书与 pin 不符（换了服务器/证书，或 pin 抄错）
     -5  IO                连不上信令服务器
     -8  AUTH              配对码被拒（码错，或那台被控端已不在服务器上——服务端不区分）
     -3  NOT_FOUND         码有效但被控端没有上报可用地址（刚下线）
     -4  TIMEOUT           服务器没在预算内回话
     -1  INVALID_ARGUMENT  参数缺失/形状不对（含空 pin、空码、地址里带端口）

   诊断（这次经了服务器、pin 是否校验过、lookup 用时、最终走的通道）走
   nycdesk_signaling_info 快照 —— 与 FRAME_READY 同一条纪律：值是快照，不是回调 payload。 */
NYCDESK_FFI_API int32_t nycdesk_connect_via_signaling(NycdeskInstance* instance,
                                                      const char* server_host, uint16_t server_port,
                                                      const char* pair_code,
                                                      const char* server_spki_pin_sha256_hex,
                                                      uint32_t timeout_ms);

/* v1.21 信令诊断快照。调用方先置 struct_size = sizeof(NycdeskSignalingInfo)。
   只写 struct_size 覆盖到的字段。没有经信令的会话（直连）时 used=0，其余字段为 0/空。 */
typedef struct NycdeskSignalingInfo {
  uint32_t struct_size;
  int32_t used;                 /* 1 = 本次会话经信令服务器解析 */
  int32_t server_pin_verified;  /* 1 = 信令 TLS 已按 pin 校验通过（0 且 used=1 = 没校验成） */
  uint32_t lookup_ms;           /* 配对码 lookup 的往返毫秒；0 = 没走到/未测 */
  int32_t channel;              /* NYCDESK_CHANNEL_*：最终走的通道 */
  uint32_t candidates;          /* 服务器给的候选条数 */
  uint32_t candidates_dialable; /* 其中本机判为值得拨的条数 */
  int32_t session_pin_from_lookup; /* 1 = 被控端会话证书的 pin 来自服务器 lookup（已严格校验） */
} NycdeskSignalingInfo;

/* 最终走的通道。UNKNOWN 是**诚实的缺省**：拿不到就写它，不许猜成"直连"。 */
#define NYCDESK_CHANNEL_UNKNOWN 0
#define NYCDESK_CHANNEL_DIRECT 1  /* 直连被控端（含经服务器 lookup 后直连） */
#define NYCDESK_CHANNEL_PUNCH 2   /* UDP 打洞出来的可靠流 */
#define NYCDESK_CHANNEL_RELAY 3   /* 中继（服务器转发） */

NYCDESK_FFI_API int32_t nycdesk_signaling_info(NycdeskInstance* instance,
                                               NycdeskSignalingInfo* out);
/* 本次会话的信令服务器地址（host:port）与最终拨到的被控端地址。空串 = 不适用。
   线程私有副本，下次同线程调用或 destroy 后失效；UTF-8、只读、不得 free。 */
NYCDESK_FFI_API const char* nycdesk_signaling_server(NycdeskInstance* instance);
NYCDESK_FFI_API const char* nycdesk_signaling_endpoint(NycdeskInstance* instance);
/* v1.3 主控端运行时输入注入：把一条输入事件投入常驻会话的发送队列，由会话线程
   以裸 JSON session.input 发给被控端（seq 由 native 单调分配）。不阻塞；仅
   nycdesk_connect_persistent 建立的会话可用。队列满时 native 按安全策略丢弃最旧项
   （先丢无副作用的 MouseMove/MouseWheel，再丢任意 down；绝不丢弃 up，否则被控端会
   卡键；极端全 up 时补发 ReleaseAll 复位），函数仍返回 NYCDESK_OK；会话未运行 ->
   NYCDESK_ERR_NOT_FOUND，字段越界 -> NYCDESK_ERR_INVALID_ARGUMENT。
   注意：这与 §3.5 的 LocalInputSource（被控端采集本机输入）方向相反，勿混用。 */
NYCDESK_FFI_API int32_t nycdesk_send_input(NycdeskInstance* instance, int32_t kind,
                                           uint16_t x_norm, uint16_t y_norm, int32_t dx,
                                           int32_t dy, int32_t button, int32_t down,
                                           int32_t wheel, uint32_t scan_code,
                                           uint32_t modifiers);
/* v1.4 主控端文本注入：把一段已上屏文本（UTF-8）投入常驻会话发送队列，由会话线程
   以 session.text 发给被控端，被控端用 KEYEVENTF_UNICODE 逐码元注入。

   为什么必须有这条独立通道：`nycdesk_send_input` 的按键走 PC/AT 扫描码，受被控端
   键盘布局约束，**物理上打不出中文**（扫描码只表达「哪个物理键」，不表达「哪个字」）。
   文本必须走 Unicode 通道，两者不可互相替代。

   参数语义：
     utf8 / utf8_len  —— 必须是合法 UTF-8；非法序列返回 NYCDESK_ERR_INVALID_ARGUMENT，
                         不静默替换成 U+FFFD（乱码比报错更难排查）。
     replace_len      —— 从**已注入文本末尾**删除多少个 UTF-16 码元后再追加（拼音回改
                         用）。0 表示纯追加。注意这里是 UTF-16 码元数，不是 UTF-8 字节数，
                         也不是「字符数」（emoji 占 2 个码元）。
     covered_key      —— v1.15：这段上屏是**哪个物理键的副本**（set-1 扫描码；0 = 不是按键
                         产生的）。Windows 上一次物理按键既有 WM_KEYDOWN（→ send_input 的
                         扫描码）也有 WM_CHAR（→ 这段文本），两条都送远端就是「aa」。
                         由被控端在窗口内比对「刚注入过这个键」后丢弃文本副本，见 schema_rev 18。
   不阻塞。seq 由 native 单调分配，且与 session.input 的 seq **各自独立编号**——共用一个
   序列会让文本把输入窗口推高，导致后续输入被判 stale 丢弃。
   仅 nycdesk_connect_persistent 建立的会话可用；会话未运行 -> NYCDESK_ERR_NOT_FOUND；
   utf8 为 NULL 且 utf8_len > 0 -> NYCDESK_ERR_INVALID_ARGUMENT；utf8_len > 65536 ->
   NYCDESK_ERR_INVALID_ARGUMENT（单条文本上限，防止误传巨大缓冲）。
   队列满时与 send_input 同策略丢弃，但**文本永不整段丢弃**：它没有「抬起」配对语义，
   丢一次就是永久缺字，所以队列满时返回 NYCDESK_ERR_BUSY，由调用方稍后重试。 */
NYCDESK_FFI_API int32_t nycdesk_send_text(NycdeskInstance* instance, const char* utf8,
                                         uint32_t utf8_len, uint32_t replace_len,
                                         uint32_t covered_key);
/* v1 跑 RunHost(echo_only=1)；allow_control != 0 返回 NYCDESK_ERR_UNSUPPORTED。不阻塞。

   **v1.17 起恒拒绝**（NYCDESK_ERR_UNSUPPORTED，错误文案指向 nycdesk_listen_auth）。
   这条导出没有"用什么认证"的位置，而 2026-12-01 之后"不给码"不再等于"跳过认证"——
   让它继续能开监听，就等于给一个无法表态的入口留了一条不认证的路。
   符号保留是为了让旧调用方拿到一条能照做的错误，而不是链接失败。 */
NYCDESK_FFI_API int32_t nycdesk_listen(NycdeskInstance* instance, const char* bind_addr,
                                       uint16_t port, int32_t allow_control);
/* v1.17 被控端监听（明文 TCP），**认证方式必须表态**。

   require_code 非空 → 会话前强制 SRP-6a，客户端必须持有同一个码；
   require_code 为空且 allow_unauthenticated != 0 → 明确不认证（启动行会打
   `auth mode=unauthenticated`，每条会话再打一行带 peer= 的）；
   两者都没有 → NYCDESK_ERR_INVALID_ARGUMENT，不监听、不建线程。**没有默认放行**。

   为什么是新增导出而不是给老签名加参数：C ABI 上加参数，用旧头文件编出来的调用方会把
   寄存器/栈上的垃圾当成新参数传进来 —— 一个能开监听的入口读到垃圾指针，后果比"调用失败"
   严重得多。老导出的处理见上一条。 */
NYCDESK_FFI_API int32_t nycdesk_listen_auth(NycdeskInstance* instance, const char* bind_addr,
                                            uint16_t port, int32_t allow_control,
                                            const char* require_code,
                                            int32_t allow_unauthenticated);
/* v1.9 被控端会话通道 TLS：证书来源 + 本端 pin 回填。

   pfx_path 空 = 进程内生成一次性自签证书（开发/自动化）；非空 = PKCS#12 服务端身份
   （私钥不进仓库）。required_client_spki_pin_sha256_hex 非空时要求双向认证：客户端必须
   出示证书，且其 SPKI pin 与之相符（在握手内部校验）。
   out_spki_pin 写回本端叶子证书的 pin（容量至少 65 字节）。
   **v1.17 起恒拒绝**（同 nycdesk_listen：没有认证位置就不许开监听）。 */
NYCDESK_FFI_API int32_t nycdesk_listen_tls(NycdeskInstance* instance, const char* bind_addr,
                                           uint16_t port, int32_t allow_control,
                                           const char* pfx_path, const char* pfx_password,
                                           const char* required_client_spki_pin_sha256_hex,
                                           char* out_spki_pin, uint32_t out_spki_pin_capacity);
/* v1.17 被控端监听（会话通道 TLS），认证语义与 nycdesk_listen_auth 完全相同。
   其余参数含义见 nycdesk_listen_tls。 */
NYCDESK_FFI_API int32_t nycdesk_listen_tls_auth(
    NycdeskInstance* instance, const char* bind_addr, uint16_t port, int32_t allow_control,
    const char* pfx_path, const char* pfx_password,
    const char* required_client_spki_pin_sha256_hex, char* out_spki_pin,
    uint32_t out_spki_pin_capacity, const char* require_code, int32_t allow_unauthenticated);
/* v1.19 本次会话的对端证书 SPKI 指纹（64 位小写 hex）：**成功与失败都可用**。

   成功时 = 握手内部实际校验过的那个身份（等于配置里的 pin，pin 为空时等于对端自报的）；
   失败时 = 最后一次握手中**对端实际出示**的指纹。后者是错 pin 唯一的出路：用户要做的
   就是把配置改成「对面到底是谁」，而这句话只有握手内部拿得到（NYCD-118 之前，
   Dialog 失败即销毁那条流，上层只能报一句「连不上」）。

   写 64 位 hex + NUL 到 out_pin（容量至少 65）；容量不足 -> NYCDESK_ERR_INVALID_ARGUMENT。
   本次会话还没观察到对端证书（线程没起、TCP 都没通）-> NYCDESK_ERR_NOT_FOUND。
   只读：不改会话状态，可在任意线程调用。 */
NYCDESK_FFI_API int32_t nycdesk_peer_pin(NycdeskInstance* instance, char* out_pin,
                                        uint32_t out_capacity);

/* v1.23 TOFU：读一台信令服务器**实际出示**的身份指纹（CA 的 SPKI SHA-256，64 位小写 hex）。
 *
 * 为什么要它：信令通道是按 pin 校验服务端身份的，而 pin 只能从服务器界面手抄。
 * 用户 2026-12-11 用自己的安卓信令服务器时卡在「这台信令服务器还没有确认身份（缺 pin）」——
 * 地址填对了也没用，他得先去手机上把那 64 位十六进制抄到电脑上。
 *
 * 语义与边界：
 *   * 只用来看「对面是谁」：本调用**不建立会话**，连接随即关闭，不注册、不监听；
 *   * 不做信任判断：拿到值之后由界面显示、用户确认，再由调用方写进服务器条目；
 *   * 空 pin 走的是 `PeerPinSubject::kNone`（不校验），所以这个导出**不得**被当成连接路径
 *     复用——它存在的唯一理由就是让用户不必手抄；
 *   * 拿不到（超时/不是 TLS/没给证书）返回负错误码，out_pin 保持空串。
 */
NYCDESK_FFI_API int32_t nycdesk_probe_signaling_pin(const char* server_host, uint16_t server_port,
                                                    uint32_t timeout_ms, char* out_pin,
                                                    uint32_t out_capacity);

/* 置取消标志并异步 join；不保证立即中断阻塞中的 dial。 */
NYCDESK_FFI_API void nycdesk_disconnect(NycdeskInstance* instance);
/* 1 = 会话线程在跑，0 = 空闲。 */
NYCDESK_FFI_API int32_t nycdesk_session_running(NycdeskInstance* instance);

/* 会话是否**真的建立**：1 = 通道已 Open 且（配置了配对码时）SRP 已通过；0 = 还没到
   那一步（含线程没起、拨号中、握手失败）。
   与 nycdesk_session_running 的区别就是 COL-77 的病根：后者在拨号前就置 1，失败要等
   超时才收敛（SRP 10s），壳拿它当「已连接」就会在配对失败后仍显示「会话进行中」。
   新会话开始时清零；失败与显式断开后保持 0；**成功跑完**的会话保留 1，直到下一次
   连接或断开（一次性会话返回 Ok 就收尾，若此时清零，壳在读到之前就看不到结果了）。 */
NYCDESK_FFI_API int32_t nycdesk_session_established(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.4 纹理 / 渲染器                                                         */
/* ------------------------------------------------------------------------- */
/* 成功返回纹理 token（>0，单调递增）；失败返回错误码（<0）。 */
NYCDESK_FFI_API int64_t nycdesk_texture_create(NycdeskInstance* instance, int32_t width,
                                               int32_t height);
/* legacy DXGI 共享句柄（D3D11_RESOURCE_MISC_SHARED + IDXGIResource::GetSharedHandle，
   不是 NT 句柄：ANGLE 只能用 OpenSharedResource 打开 legacy 句柄）；只在 create/resize
   成功后有效，resize 后旧值失效。 */
NYCDESK_FFI_API uint64_t nycdesk_texture_shared_handle(NycdeskInstance* instance);
NYCDESK_FFI_API int32_t nycdesk_texture_resize(NycdeskInstance* instance, int32_t width,
                                               int32_t height);
NYCDESK_FFI_API void nycdesk_texture_release(NycdeskInstance* instance);
/* ABI 保留的 no-op：FFI 不消费引擎纹理 id（纹理 token 才是 Dart 侧句柄，引擎 id 由
   runner 的 RegisterTexture 返回）。保留导出只为兼容旧调用方，恒返回 OK。 */
NYCDESK_FFI_API int32_t nycdesk_texture_set_engine_id(NycdeskInstance* instance,
                                                      int64_t engine_texture_id);

NYCDESK_FFI_API NycdeskRenderer nycdesk_renderer_create(void);
NYCDESK_FFI_API void nycdesk_renderer_destroy(NycdeskRenderer renderer);
/* 复用平台层 CreateRendererForTexture；texture_id 仅作为归属标记。 */
NYCDESK_FFI_API NycdeskRenderer nycdesk_renderer_create_for_texture(int64_t texture_id);
NYCDESK_FFI_API void nycdesk_renderer_destroy_for_texture(NycdeskRenderer renderer);
NYCDESK_FFI_API int32_t nycdesk_renderer_init(NycdeskRenderer renderer, int32_t width,
                                              int32_t height);
NYCDESK_FFI_API uint64_t nycdesk_renderer_shared_handle(NycdeskRenderer renderer);
/* 测试/开发用模拟帧源：灌一帧确定性 BGRA 到实例纹理，触发 FRAME_READY。v1.2 新增。 */
NYCDESK_FFI_API int32_t nycdesk_simulate_frame(NycdeskInstance* instance, int32_t width,
                                               int32_t height);

/* ------------------------------------------------------------------------- */
/* §3.5 本地输入（控制端采集）                                                 */
/* ------------------------------------------------------------------------- */
/* enable=1 启动（重复 enable -> BUSY）；enable=0 停止（幂等）。 */
NYCDESK_FFI_API int32_t nycdesk_input_enable(NycdeskInstance* instance, int32_t enable);
/* 抬起本端按下的全部键；幂等。 */
NYCDESK_FFI_API void nycdesk_input_release_all(NycdeskInstance* instance);
NYCDESK_FFI_API int32_t nycdesk_input_capturing(NycdeskInstance* instance);

/* v1.7 注入统计快照（Q1）。无会话/尚未收到统计时返回全零并返回 OK —— 「还没数据」
   不是错误，调用方不需要为它分支。 */
NYCDESK_FFI_API int32_t nycdesk_input_stats(NycdeskInstance* instance, NycdeskInputStats* out);

/* v1.5 锁定态相对位移直送。enable=1：启动 Raw Input 采集，并把鼠标移动按 dx/dy 直送
   会话（kind=MouseMove；dx/dy 非 0 → 被控端按相对位移注入，见 docs/contracts.md §4.2）。
   为什么不经 Dart：Raw Input 线程 → 发送队列是一跳，绕 Dart 要多一次跨 isolate 派发，
   锁定态下这份抖动直接变成手感。enable=0：关直送（幂等）。
   本模式下 sink 收到的键盘事件**一律丢弃** —— 键盘仍走 Flutter 的转发路径（修饰键跟踪、
   失焦补 up、长按补发），两条通道都发就是双份按键。
   已有采集（调用方自己 enable 过）时只打开直送，不接管其生命周期。
   老 DLL 没有这条导出 → Dart 侧按 LookupError 降级为「不支持锁定」。 */
NYCDESK_FFI_API int32_t nycdesk_input_forward_relative(NycdeskInstance* instance, int32_t enable);

/* ------------------------------------------------------------------------- */
/* §3.6 manifest 验签原语（v1.11）                                             */
/* ------------------------------------------------------------------------- */
/* ECDSA P-256 + SHA-256 的**纯校验**入口：manifest 签名（docs/pin-manifest.md §1.2）。

   为什么要有这条导出：Flutter/Dart 的标准库没有 ECDSA 实现，桌面端要到原生来验。
   本入口**只做数学与编码规则**，不做任何策略判断：
     - 不读 signing_key_id、不看作废表、不判时间窗、不认识 manifest 结构——
       这些都在 Dart 侧（策略属于使用信任的那一侧）；
     - 不决定用哪种哈希：digest32 是调用方算好的 SHA-256。

   参数：
     der_signature / len —— X.509/JCA 口径的 DER `SEQUENCE { r, s }`。
                            必须是**最小长度编码**且 **s <= n/2**（低 S）；
                            高 S 在这里被拒（实测 CNG 自己接受高 S，见
                            docs/pin-manifest.md §5 与 win_media/tests/ecdsa_verify_test.cpp）。
     digest32            —— 32 字节摘要（SHA-256），不是消息。
     public_key_spki / len —— DER `SubjectPublicKeyInfo`。契约只接受 **P-256 + 未压缩点**
                            （91 字节、固定 DER 前缀）；别的形态返回 INVALID_ARGUMENT，
                            不做"尽力而为"的解析。

   返回（三态，语义与 §4 一致）：
     NYCDESK_OK                    签名对这份摘要有效
     NYCDESK_ERR_AUTH              签名不通过（签名值不符 / DER 非法 / 高 S）
     NYCDESK_ERR_INVALID_ARGUMENT  参数或公钥不可用（空指针、长度不对、曲线/点形态不符）

   线程安全；不依赖实例；不阻塞。
   老 DLL 没有这条导出 → Dart 侧必须**明确报「本机无法验签」并按无 manifest 降级**，
   绝不允许把 LookupError 当成"验签通过"。 */
NYCDESK_FFI_API int32_t nycdesk_verify_ecdsa_p256(const uint8_t* der_signature,
                                                  size_t der_signature_len,
                                                  const uint8_t* digest32,
                                                  const uint8_t* public_key_spki,
                                                  size_t public_key_spki_len);

/* ------------------------------------------------------------------------- */
/* §3.7 多屏（v1.12）                                                        */
/* ------------------------------------------------------------------------- */
/* 一台显示器（对端屏表的一行，来自被控端 session.start.displays）。
   坐标是**虚拟桌面**坐标：副屏在主屏左侧/上方时为负。id 是 host 分配的真实 id（从 1 起），
   不是数组下标；`session.input.display_id` 的 0 是「主屏」别名，与 primary=1 那项的 id 等价。
   primary 没有线上字段：三端一律以「虚拟桌面原点 (0,0)」判定主屏（Windows 上恒成立）。 */
/* v1.16 一次文件传输的结局。FILE_RESULT 之后读 outcome；失败原因原文在
   nycdesk_transfer_detail（Dart 侧按白名单分类，原生不猜）。 */
#define NYCDESK_TRANSFER_NONE 0
#define NYCDESK_TRANSFER_SENT 1
#define NYCDESK_TRANSFER_RECEIVED 2
#define NYCDESK_TRANSFER_FAILED 3
#define NYCDESK_TRANSFER_DECLINED 4
#define NYCDESK_TRANSFER_CANCELLED 5

/* v1.16 文件传输快照。调用方先置 struct_size = sizeof(NycdeskTransferInfo)。
   total/transferred 是真实字节数（0 = 还不知道）；outgoing 非 0 = 本端在发。 */
typedef struct NycdeskTransferInfo {
  uint32_t struct_size;
  uint32_t id;
  int32_t event;    /* NYCDESK_EVENT_FILE_* */
  int32_t outcome;  /* NYCDESK_TRANSFER_* */
  int32_t outgoing;
  uint64_t total;
  uint64_t transferred;
  /* v1.26（schema_rev 33）：当前速率（字节/秒；0 = 未知或暂停）与暂停态。
     只有独立文件通道会填它们；会话内文件族的进度回调只给字节数，界面按"没有速率"显示。 */
  uint64_t rate_bps;
  int32_t paused;
} NycdeskTransferInfo;

typedef struct NycdeskDisplayInfo {
  uint32_t id;
  int32_t x;
  int32_t y;
  uint32_t width;
  uint32_t height;
  float scale;     /* DPI 倍率，1.0 = 96dpi；0 = 未上报（按 1.0 处理） */
  int32_t primary; /* 1 = 主屏（虚拟桌面原点须为 (0,0)） */
} NycdeskDisplayInfo;
/* 选择**输入**的目标显示器（0 = 主屏，其余取对端屏表里的 id）。

   两件事一起做，缺一不可：
     1. 此后 nd_send_input 投出的每条 session.input 都带这个 display_id；
     2. 会话线程发一条 session.start(display_id)，请被控端把**采集目标**换过去。

   为什么必须同时改采集：只改输入的 display_id，点击会落到一块画面里看不见的屏——
   用户看不到自己点到哪，比不切换更糟。

   返回：NYCDESK_OK；会话未运行 -> NYCDESK_ERR_NOT_FOUND；display_id > 0xFFFF ->
   NYCDESK_ERR_INVALID_ARGUMENT（媒体头的 display_id 是 u16，超了在线上表达不出来）。

   ⚠ 取值合法性只能由**对端屏表**判定，而屏表目前还没有会话内的承载（见
   docs/desktop-ffi-v1.md §8「多屏的屏表来源」）。本函数因此在拿不到屏表时**不做
   合法性校验**：被控端切不过去会回 session.error(CAPTURE_FAILED) 并保持原采集目标。
   调用方不要在没拿到屏表时自己造一个 id。 */
NYCDESK_FFI_API int32_t nycdesk_select_display(NycdeskInstance* instance, uint32_t display_id);

/* 对端屏表快照（v1.12）。数据源是被控端在 session.start 里回报的屏表（schema_rev 10），
   也就是它**自己枚举到的**显示器表；没收到过 START（老被控端 / 会话未建立）时 count=0。

   写入规则：*count 总是写回**真实行数**（可能大于 capacity）；只写前 min(capacity, 真实行数)
   行。调用方先用 capacity=0 问一次长度，再按长度分配——这样「屏表在两问之间变了」只会
   导致少写几行，不会越界。
   out 为 NULL 且 capacity>0 -> NYCDESK_ERR_INVALID_ARGUMENT；count 为 NULL 同样。
   永不因「没有屏表」返回错误：空表是合法状态（单屏 / 老被控端），调用方不需要为它分支。 */
NYCDESK_FFI_API int32_t nycdesk_displays(NycdeskInstance* instance, NycdeskDisplayInfo* out,
                                        uint32_t capacity, uint32_t* count);

/* ------------------------------------------------------------------------- */
/* §3.x 摄像头（v1.20）                                                       */
/* ------------------------------------------------------------------------- */
/* 主控端看被控端的摄像头：协议与宿主侧在 schema_rev 21 就有了，缺的只是这条 C 入口。
   语义照抄 `session.camera_start/stop/state`，本层只做搬运：
   * 起流要用户按按钮才发生（被控端的 --allow-camera 是对方的事，两边都要同意）；
   * `Denied` 与 `Error` 必须能分开：前者是对面没授权（重试不会变对），后者是本机/链路
     出错（可以再试一次）。界面拿 state 决定文案，不许把它折叠成一个"失败"。
   * 摄像头帧走**独立的**共享纹理：与桌面共用一块会让两路互相顶掉（桌面 60fps 覆盖
     摄像头 15fps 的帧，用户看到的是跳帧的摄像头画面）。 */

/* 对端回报的摄像头状态变化（payload = 4 字节小端 int32，见 NYCDESK_CAMERA_STATE_*）。
   只在状态真的变了时发一次；细计数走 nycdesk_camera_status 快照。 */
#define NYCDESK_EVENT_CAMERA_STATE 11
/* 摄像头帧已写入**摄像头那块**纹理（payload = 8 字节：uint32 宽、uint32 高）。
   与 FRAME_READY 同一条纪律：调用方据此 markFrame，不读 payload 指针以外的任何东西。 */
#define NYCDESK_EVENT_CAMERA_FRAME_READY 12

#define NYCDESK_CAMERA_STATE_OFF 0       /* 没起流（或被控端已确认停止） */
#define NYCDESK_CAMERA_STATE_STARTING 1  /* 请求已发出，等对端回状态 */
#define NYCDESK_CAMERA_STATE_STREAMING 2 /* 正在看 */
#define NYCDESK_CAMERA_STATE_DENIED 3    /* 对端未授权（--allow-camera）；重试同一请求不会变对 */
#define NYCDESK_CAMERA_STATE_ERROR 4     /* 无设备 / 被占用 / 链路失败 */

/* v1.20 摄像头状态快照。调用方先置 struct_size = sizeof(NycdeskCameraStatus)。
   只写 struct_size 覆盖到的字段（老调用方传旧 size 时后面的字段不会被碰）。 */
typedef struct NycdeskCameraStatus {
  uint32_t struct_size;
  int32_t state;        /* NYCDESK_CAMERA_STATE_* */
  uint32_t frames;      /* 已解码并落进摄像头纹理的帧数（累计；0 = 还没有画面） */
  uint32_t width;       /* 对端回报的流尺寸；0 = 还没收到状态 */
  uint32_t height;
  uint32_t fps;
  int32_t occluded;     /* v1.31：画面是否被遮挡（硬件隐私开关/挡板/合盖）；0/1 */
} NycdeskCameraStatus;

/* 摄像头通道是否可用：常驻会话在跑 + 本构建有摄像头控制。
   0 = 界面不显示开关（宁可没有入口，也不要一个按下去永远失败的按钮）。 */
NYCDESK_FFI_API int32_t nycdesk_camera_available(NycdeskInstance* instance);
/* 请求起流（只入队）。camera_id 为空 = 让被控端选第一台。宽/高/帧率/码率必须是
   正数；被控端会按设备能力夹取并在 CAMERA_STATE 里回报**实际**值。 */
NYCDESK_FFI_API int32_t nycdesk_camera_start(NycdeskInstance* instance, const char* camera_id,
                                             int32_t width, int32_t height, int32_t fps,
                                             int32_t kbps);
/* 请求停流（只入队）。关窗就必须调它：摄像头是"被看"的设备，窗口关了还开着摄像头
   等于用户以为自己已经关了。 */
NYCDESK_FFI_API int32_t nycdesk_camera_stop(NycdeskInstance* instance);
/* 状态快照。没有摄像头会话时返回全零（state=OFF），不返回错误。 */
NYCDESK_FFI_API int32_t nycdesk_camera_status(NycdeskInstance* instance,
                                              NycdeskCameraStatus* out);
/* 最近一次对端状态里的说明文字（例如 denied 的原因）。空串 = 没有说明。
   线程私有副本，下次同线程调用或 destroy 后失效；UTF-8、只读、不得 free。 */
NYCDESK_FFI_API const char* nycdesk_camera_message(NycdeskInstance* instance);
/* 摄像头纹理：成功返回正 token（失败 0 或负错误码）。与 texture_create 同一套
   生命周期，只是**另一块**资源 —— 两路帧不许共用一块纹理。 */
NYCDESK_FFI_API int64_t nycdesk_camera_texture_create(NycdeskInstance* instance, int32_t width,
                                                      int32_t height);
/* 摄像头纹理的共享句柄；没有纹理/本平台无共享纹理时为 0。 */
NYCDESK_FFI_API uint64_t nycdesk_camera_texture_shared_handle(NycdeskInstance* instance);
/* 释放摄像头纹理（已在途的那一帧会跑完再析构）。 */
NYCDESK_FFI_API void nycdesk_camera_texture_release(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.x 文件互传（v1.16）                                                     */
/* ------------------------------------------------------------------------- */
/* 是否已挂载文件通道（常驻会话 + 会话线程在跑）。0 = 现在发不了：界面据此禁用入口，
   而不是给一个按下去永远失败的按钮。 */
NYCDESK_FFI_API int32_t nycdesk_transfer_available(NycdeskInstance* instance);
/* 发送本机文件。只入队，真正的网络动作在会话线程；结果经 FILE_* 事件回来。 */
NYCDESK_FFI_API int32_t nycdesk_transfer_send(NycdeskInstance* instance, const char* path,
                                              uint32_t* out_id);
/* v1.28：发送本机文件到被控端的指定目录（file_offer.target_dir）。
   target_dir 是**相对被控端允许的根**的路径（'/' 分隔；空串 = 被控端默认接收目录）。
   被控端用与 file_list 相同的根校验（拒 .. 逃逸与符号链接跳出），越界回 file_reject。
   name 是落盘文件名（仅基名；空串 = 用 path 的基名）。冲突策略选了「重命名」时由调用方
   给出新名字：接收端遇到同名只会自动加序号，不会覆盖，靠它才能落到用户看到的名字。
   与 nycdesk_transfer_send 一样只入队；out_id 回填本次传输 id（与 FILE_* 事件同一个）。 */
NYCDESK_FFI_API int32_t nycdesk_transfer_send_to(NycdeskInstance* instance, const char* path,
                                                 const char* target_dir, const char* name,
                                                 uint32_t* out_id);
/* v1.28：请求被控端把远端一个文件推给本端（session.file_get）。
   path 是相对被控端允许的根的路径；offset 是接收端已有的字节数（0 = 从头）。
   成功时被控端回 file_offer（NYCDESK_EVENT_FILE_INCOMING），调用方再用
   nycdesk_transfer_accept(id, directory) 落到本机用户选的目录；失败时经
   NYCDESK_EVENT_FILE_RESULT（outcome=FAILED，detail 带 FILE_* 错误码）回来。
   只入队；返回 NYCDESK_OK 表示请求已排队。 */
NYCDESK_FFI_API int32_t nycdesk_file_get(NycdeskInstance* instance, const char* path,
                                         uint64_t offset);
/* 接受对端发来的文件：directory 是用户选的落盘**目录**（重名自动加 " (1)"）。 */
NYCDESK_FFI_API int32_t nycdesk_transfer_accept(NycdeskInstance* instance, uint32_t id,
                                                const char* directory);
/* 拒绝：立刻回 file_reject，对端当场停发，不留 .part。 */
NYCDESK_FFI_API int32_t nycdesk_transfer_reject(NycdeskInstance* instance, uint32_t id);
/* 取消一条在途传输（发送或接收）。 */
NYCDESK_FFI_API int32_t nycdesk_transfer_cancel(NycdeskInstance* instance, uint32_t id);
/* 暂停/继续一条在途传输（v1.26，只有独立文件通道上的任务支持）。
   暂停 = 本端停止发块、保留 .part；对端界面同步显示"已暂停"（file_task_control）。
   返回 NYCDESK_ERR_UNSUPPORTED = 这条任务在会话内文件族上（没有暂停语义），
   调用方应当把按钮隐藏而不是显示一个按下去没反应的控件。 */
NYCDESK_FFI_API int32_t nycdesk_transfer_pause(NycdeskInstance* instance, uint32_t id);
NYCDESK_FFI_API int32_t nycdesk_transfer_resume(NycdeskInstance* instance, uint32_t id);
/* 最近一次传输事件的快照。 */
NYCDESK_FFI_API int32_t nycdesk_transfer_snapshot(NycdeskInstance* instance,
                                                  NycdeskTransferInfo* out);
/* 快照里的字符串（文件名 / 来源设备 / 落盘路径 / 失败原文）。线程私有副本，
   下次同线程调用或 destroy 后失效；UTF-8、只读、不得 free。 */
NYCDESK_FFI_API const char* nycdesk_transfer_name(NycdeskInstance* instance);
NYCDESK_FFI_API const char* nycdesk_transfer_peer(NycdeskInstance* instance);
NYCDESK_FFI_API const char* nycdesk_transfer_path(NycdeskInstance* instance);
NYCDESK_FFI_API const char* nycdesk_transfer_detail(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.x 文件管理写操作（v1.23，schema_rev 31 / NYCD-264）                      */
/* ------------------------------------------------------------------------- */
/* 每次应答/进度/结束发一条 NYCDESK_EVENT_FILE_OP，payload = 4 字节小端事件类型
   （NYCDESK_FILE_OP_*）。消息原文从 nycdesk_file_op_json 取，Dart 用生成 codec 解码
   —— 原生不在这里再抄一份字段表。事件顺序与线上一致；复制的三类事件用 copy_id 认领。 */
#define NYCDESK_EVENT_FILE_OP 15

#define NYCDESK_FILE_OP_LIST 0
#define NYCDESK_FILE_OP_MKDIR 1
#define NYCDESK_FILE_OP_DELETE 2
#define NYCDESK_FILE_OP_MOVE 3
#define NYCDESK_FILE_OP_RENAME 4
#define NYCDESK_FILE_OP_STAT 5
#define NYCDESK_FILE_OP_COPY_START 6
#define NYCDESK_FILE_OP_COPY_PROGRESS 7
#define NYCDESK_FILE_OP_COPY_DONE 8

/* 复制冲突策略（与 protocol FileConflictPolicy 同值）。零值 Fail = 绝不覆盖。 */
#define NYCDESK_FILE_CONFLICT_FAIL 0
#define NYCDESK_FILE_CONFLICT_OVERWRITE 1
#define NYCDESK_FILE_CONFLICT_SKIP 2
#define NYCDESK_FILE_CONFLICT_RENAME 3

/* 是否已挂载文件管理通道（常驻会话 + 会话线程在跑）。0 = 现在发不了。 */
NYCDESK_FFI_API int32_t nycdesk_file_available(NycdeskInstance* instance);
/* 以下全部只入队，真正的网络动作在会话线程；返回 NYCDESK_OK 表示已排队。 */
NYCDESK_FFI_API int32_t nycdesk_file_list(NycdeskInstance* instance, const char* path,
                                          const char* page_token);
NYCDESK_FFI_API int32_t nycdesk_file_mkdir(NycdeskInstance* instance, const char* path,
                                           int32_t parents);
#define NYCDESK_FILE_DELETE_RECURSIVE 1
NYCDESK_FFI_API int32_t nycdesk_file_delete(NycdeskInstance* instance, const char* path,
                                            int32_t flags);
NYCDESK_FFI_API int32_t nycdesk_file_move(NycdeskInstance* instance, const char* from,
                                          const char* to);
NYCDESK_FFI_API int32_t nycdesk_file_rename(NycdeskInstance* instance, const char* path,
                                            const char* name);
/* 批量 stat：paths 是 count 个 UTF-8 字符串（最多 4096 条）。 */
NYCDESK_FFI_API int32_t nycdesk_file_stat(NycdeskInstance* instance,
                                          const char* const* paths, uint32_t count);
/* 发起复制。copy_id 由调用方生成（UUID），进度/结束事件回显它。 */
NYCDESK_FFI_API int32_t nycdesk_file_copy(NycdeskInstance* instance, const char* copy_id,
                                          const char* const* sources, uint32_t count,
                                          const char* dest_dir, int32_t recursive,
                                          int32_t conflict);
/* 最近一条文件管理事件的类型（NYCDESK_FILE_OP_*）；没有事件时为 -1。 */
NYCDESK_FFI_API int32_t nycdesk_file_op_kind(NycdeskInstance* instance);
/* 最近一条文件管理消息的 JSON（UTF-8）。线程私有副本，下一次同线程调用后失效。 */
NYCDESK_FFI_API const char* nycdesk_file_op_json(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.x 声音与静音（v1.22，schema_rev 29 / COL-255）                          */
/* ------------------------------------------------------------------------- */
/* 两件事必须分开，这是本节的唯一要点：
   * **声音**：被控端麦克风收音 → 本端 AAC-LC 解码 → 本机扬声器播放（session.audio_*）；
   * **静音**：被控端**本机扬声器**的开关（session.host_audio*）—— 远端静音。
   用户说"静音"时指的是后者：关掉本端播放不会让对面房间安静下来。 */

/* 声音这一路的状态变化（payload = 8 字节小端：int32 state、int32 error_code）。
   只在状态或错误码真的变了时发一次。 */
#define NYCDESK_EVENT_AUDIO_STATE 13
/* 被控端外放的真实静音状态（payload = 8 字节小端：int32 ok、int32 muted）。
   ★ 按钮只跟这条走：主控端不做乐观置位，否则一次失败之后按钮与被控端长期相反。 */
#define NYCDESK_EVENT_HOST_AUDIO_STATE 14

#define NYCDESK_AUDIO_STATE_OFF 0       /* 没在听（被控端已确认停止 / 还没请求） */
#define NYCDESK_AUDIO_STATE_STARTING 1  /* 请求已发出，等对端回状态 */
#define NYCDESK_AUDIO_STATE_STREAMING 2 /* 正在播放 */
#define NYCDESK_AUDIO_STATE_DENIED 3    /* 对端未允许麦克风（--allow-audio）；重试不会变对 */
#define NYCDESK_AUDIO_STATE_ERROR 4     /* 无设备 / 被占用 / 本机播放设备打不开 */

#define NYCDESK_AUDIO_ERR_NONE 0
#define NYCDESK_AUDIO_ERR_NO_DEVICE 1  /* AUDIO_NO_DEVICE：换设备 / 插耳机 */
#define NYCDESK_AUDIO_ERR_BUSY 2       /* AUDIO_BUSY：关掉占用设备的程序再试 */
#define NYCDESK_AUDIO_ERR_DENIED 3     /* AUDIO_DENIED：对方没授权，重试无用 */
#define NYCDESK_AUDIO_ERR_FAILED 4     /* INTERNAL：看 message */
#define NYCDESK_AUDIO_ERR_UNSUPPORTED 5 /* CAPABILITY_UNSUPPORTED：本端没有播放实现 */

#define NYCDESK_HOST_AUDIO_ERR_NONE 0
#define NYCDESK_HOST_AUDIO_ERR_UNSUPPORTED 1 /* HOST_AUDIO_UNSUPPORTED：被控端本版没有实现 */
#define NYCDESK_HOST_AUDIO_ERR_FAILED 2      /* HOST_AUDIO_FAILED：设备被切走/被卸载，可重试 */

/* 声音状态快照。调用方先置 struct_size = sizeof(NycdeskAudioStatus)；
   只写 struct_size 覆盖到的字段（老调用方传旧 size 时后面的字段不会被碰）。 */
typedef struct NycdeskAudioStatus {
  uint32_t struct_size;
  int32_t state;      /* NYCDESK_AUDIO_STATE_* */
  int32_t error_code; /* NYCDESK_AUDIO_ERR_* */
} NycdeskAudioStatus;

/* 静音状态快照。have_state=0 表示**还没收到过**被控端的真实状态 ——
   界面此时必须显示"未知"而不是默认的"未静音"（后者是猜的）。 */
typedef struct NycdeskHostAudioStatus {
  uint32_t struct_size;
  int32_t have_state; /* 1 = 收到过 host_audio_state */
  int32_t ok;         /* 最近一次动作是否执行成功 */
  int32_t muted;      /* 被控端默认输出设备此刻是否静音（真实值） */
  int32_t error_code; /* NYCDESK_HOST_AUDIO_ERR_* */
} NycdeskHostAudioStatus;

/* 声音通道是否可用：常驻会话在跑 + 本构建有播放后端。
   0 = 界面不显示声音开关（宁可没有入口，也不要一个按下去永远静默的按钮）。 */
NYCDESK_FFI_API int32_t nycdesk_audio_available(NycdeskInstance* instance);
/* 请求开声音（只入队）。audio_id 为空 = 让被控端用系统默认麦克风；kbps 为 0 = 协议默认。
   结果（含 denied / no_device）经 AUDIO_STATE 事件回来。 */
NYCDESK_FFI_API int32_t nycdesk_audio_start(NycdeskInstance* instance, const char* audio_id,
                                            int32_t kbps);
/* v1.30：请求开声音并指定源（只入队）。source：0 = 麦克风（与 nycdesk_audio_start 同义）；
   1 = 扬声器 loopback——采被控端**正在播放**的声音转发给主控端（NYCD-433 任务 B PR-2）。
   audio_id 为空 = 该类型的系统默认设备。结果同样经 AUDIO_STATE 事件回来。
   老 DLL 没有这条导出：绑定只显示麦克风设备（audio_list 里 endpoint=render 的项不显示）。 */
NYCDESK_FFI_API int32_t nycdesk_audio_start_ex(NycdeskInstance* instance, const char* audio_id,
                                               int32_t kbps, int32_t source);
/* 请求关声音（只入队）。关声音不等于静音：它只是不再听被控端的麦克风，
   对面房间照样听得见自己的声音。 */
NYCDESK_FFI_API int32_t nycdesk_audio_stop(NycdeskInstance* instance);
/* 声音状态快照。没有音频会话时返回全零（state=OFF），不返回错误。 */
NYCDESK_FFI_API int32_t nycdesk_audio_status(NycdeskInstance* instance,
                                             NycdeskAudioStatus* out);
/* 最近一次声音状态里的说明文字（denied / 设备打不开的原因）。空串 = 没有说明。
   线程私有副本，下次同线程调用或 destroy 后失效；UTF-8、只读、不得 free。 */
NYCDESK_FFI_API const char* nycdesk_audio_message(NycdeskInstance* instance);

/* 静音通道是否可用（常驻会话在跑）。0 = 界面不显示静音开关。
   ★ 与 nycdesk_audio_available 是**两个**判据：本端没有播放设备照样可以请对端静音。 */
NYCDESK_FFI_API int32_t nycdesk_host_audio_available(NycdeskInstance* instance);
/* 请求把被控端本机扬声器静音/取消静音（只入队）。界面**不得**在这里改按钮状态：
   真实状态经 HOST_AUDIO_STATE 事件回来。 */
NYCDESK_FFI_API int32_t nycdesk_host_audio_set_mute(NycdeskInstance* instance, int32_t muted);
/* 被控端外放状态快照（含"还没收到过"的 have_state）。 */
NYCDESK_FFI_API int32_t nycdesk_host_audio_status(NycdeskInstance* instance,
                                                  NycdeskHostAudioStatus* out);
/* 最近一次失败原因（HOST_AUDIO_UNSUPPORTED / HOST_AUDIO_FAILED 的说明）。 */
NYCDESK_FFI_API const char* nycdesk_host_audio_message(NycdeskInstance* instance);

/* 画面开关（schema_rev 36，NYCD-433 任务 B；v1.29 加 detail）：只入队。enabled=false
   请被控端停采停编停发（键鼠不受影响）；true 恢复并补关键帧。detail（可 null）是来源
   标记，被控端日志用它区分是谁关的画面。video_enable 没有应答消息，返回值只表示请求
   是否已交给会话通道。 */
NYCDESK_FFI_API int32_t nycdesk_video_enable(NycdeskInstance* instance, int32_t enabled,
                                             const char* detail);

/* ------------------------------------------------------------------------- */
/* §3.x 隐私屏（v1.32，schema_rev 12 / NYCD-462）                              */
/* ------------------------------------------------------------------------- */
/* 被控端本机屏幕全黑、远端画面不受影响（capture_excluded=1）。宿主侧遮罩是点击穿透、
   不抢焦点、不进 Alt+Tab 的全屏黑窗，本机软件照常运行。主控端只发请求，实际状态以
   privacy_screen_ack 为唯一真相：降级（capture_excluded=0，远端也会黑）与失败必须能分开。 */

/* 隐私屏状态变化（payload = 12 字节小端：int32 ok、int32 enabled、int32 capture_excluded）。
   真实值一律取 nycdesk_privacy_screen_status 快照（异步派发后 payload 指针已失效）。 */
#define NYCDESK_EVENT_PRIVACY_SCREEN_STATE 17

#define NYCDESK_PRIVACY_ERR_NONE 0
#define NYCDESK_PRIVACY_ERR_UNSUPPORTED 1 /* CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED：被控端本版没有实现 */
#define NYCDESK_PRIVACY_ERR_FAILED 2      /* INTERNAL / 其它：看 message */

/* 隐私屏状态快照。调用方先置 struct_size = sizeof(NycdeskPrivacyScreenStatus)；
   只写 struct_size 覆盖到的字段（老调用方传旧 size 时后面的字段不会被碰）。 */
typedef struct NycdeskPrivacyScreenStatus {
  uint32_t struct_size;
  int32_t have_state;        /* 1 = 收到过 privacy_screen_ack */
  int32_t ok;                /* 最近一次 ack 是否成功 */
  int32_t enabled;           /* 遮罩实际状态（以 ack 为准，不是回显请求） */
  int32_t capture_excluded;  /* 1 = 遮罩已从捕获排除（远端画面正常）；0 且 enabled=1 = 降级 */
  int32_t error_code;        /* NYCDESK_PRIVACY_ERR_* */
  uint32_t seq;              /* 最近一次 ack 回显的请求序号 */
  int32_t pending;           /* 1 = 请求已登记/已发出、在等 ack */
  int32_t input_blocked;     /* v1.33：本地键鼠是否实际被禁用（以 ack 为准） */
} NycdeskPrivacyScreenStatus;

/* 隐私屏通道是否可用：常驻会话在跑 + 本构建有这条通道。
   0 = 界面不显示开关（宁可没有入口，也不要一个按下去永远失败的按钮）。 */
NYCDESK_FFI_API int32_t nycdesk_privacy_screen_available(NycdeskInstance* instance);
/* 请求开启/关闭被控端隐私屏（只入队）。界面**不得**在这里改按钮状态：
   真实状态经 PRIVACY_SCREEN_STATE 事件回来。老行为：block_input=false（只遮罩）。 */
NYCDESK_FFI_API int32_t nycdesk_privacy_screen_set(NycdeskInstance* instance, int32_t enabled);
/* v1.33：同 nycdesk_privacy_screen_set，另带 block_input（true = 同时禁用被控端本地键鼠，
   只吞本地物理输入、远程注入照常；缺省/0 = 老行为）。**新增导出而不是改旧签名**：老 DLL
   有同名导出，加参数没法用符号缺失探测能力；_ex 缺符号时绑定退回老 set（block_input=false）。
   实际是否禁上以 ack 的 input_blocked 为准（钩子可能装不上）。 */
NYCDESK_FFI_API int32_t nycdesk_privacy_screen_set_ex(NycdeskInstance* instance, int32_t enabled,
                                                      int32_t block_input);
/* 状态快照。没有会话时返回全零，不返回错误。 */
NYCDESK_FFI_API int32_t nycdesk_privacy_screen_status(NycdeskInstance* instance,
                                                      NycdeskPrivacyScreenStatus* out);
/* 最近一次失败/降级说明（空串 = 没有说明）。线程私有副本，下次同线程调用或 destroy 后失效。 */
NYCDESK_FFI_API const char* nycdesk_privacy_screen_message(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.15 锁屏远端（v1.34，schema_rev 12/13/32 / NYCD-465）                      */
/* ------------------------------------------------------------------------- */
/* 锁屏是单程动作：锁上之后被控端输入失效、画面切到 Windows 锁屏桌面，直到有人在被控端
   本机解锁（或在锁屏画面里直接输入密码）。真实状态以 lock_screen_ack 与宿主推送为唯一
   真相：界面不得乐观置位，也不得在已锁屏/在途时重复请求。 */

/* 锁屏结果（lock_screen_ack 到达）。payload = 12 字节小端：int32 ok、int32 lock_error、
   uint32 seq。真实值一律取 nycdesk_lock_screen_status 快照。 */
#define NYCDESK_EVENT_LOCK_SCREEN_STATE 18

/* 宿主推送的锁相关状态（lock_state 或 lock_share_state 到达；新会话重置也走这条）。
   payload = 12 字节小端：int32 kind（0 = lock_state，1 = lock_share_state）、int32 value
   （lock_state：1 = 锁着、0 = 解锁；lock_share_state：NYCDESK_LOCK_SHARE_*）、uint32 seq。
   真实值一律取快照。 */
#define NYCDESK_EVENT_LOCK_STATE 19

#define NYCDESK_LOCK_ERR_NONE 0
#define NYCDESK_LOCK_ERR_UNSUPPORTED 1 /* CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED：被控端本版没有实现 */
#define NYCDESK_LOCK_ERR_FAILED 2      /* INTERNAL / 其它：看 message 与 lock_error */

/* 锁屏画面共享状态（与协议 LockSharePhase 同值）。 */
#define NYCDESK_LOCK_SHARE_STOPPED 0
#define NYCDESK_LOCK_SHARE_SHARING 1
#define NYCDESK_LOCK_SHARE_FAILED 2

/* 锁屏画面共享失败原因（与协议 LockShareReason 同值）。四条对应四个不同的下一步：
   ServiceUnavailable = 到被控端装/启解锁服务；ServiceBusy = 等一会或重连重试；
   ServiceTooOld = 重装解锁服务；Local = 被控端本侧起不来（看 message）。 */
#define NYCDESK_LOCK_SHARE_REASON_OK 0
#define NYCDESK_LOCK_SHARE_REASON_SERVICE_UNAVAILABLE 1
#define NYCDESK_LOCK_SHARE_REASON_SERVICE_BUSY 2
#define NYCDESK_LOCK_SHARE_REASON_SERVICE_TOO_OLD 3
#define NYCDESK_LOCK_SHARE_REASON_LOCAL 4

/* 锁屏远端状态快照。调用方先置 struct_size = sizeof(NycdeskLockState)；只写 struct_size
   覆盖到的字段（老调用方传旧 size 时后面的字段不会被碰）。说明文字不嵌在结构体里，走
   nycdesk_lock_screen_message（与隐私屏/静音同一条纪律）。 */
typedef struct NycdeskLockState {
  uint32_t struct_size;
  int32_t have_state;        /* 1 = 收到过 lock_screen_ack */
  int32_t ok;                /* 最近一次 ack 是否成功 */
  int32_t locked;            /* 1 = 远端此刻锁着（ack ok 或 lock_state=Locked） */
  int32_t lock_error;        /* LockWorkStation 失败时的 GetLastError；0 = 无 */
  int32_t error_code;        /* NYCDESK_LOCK_ERR_* */
  uint32_t seq;              /* 最近一次 ack 回显的请求序号 */
  int32_t pending;           /* 1 = 请求已登记/已发出、在等 ack */
  int32_t have_lock_state;   /* 1 = 收到过 lock_state 推送 */
  uint32_t lock_state_seq;   /* 最近一次 lock_state 的 seq（宿主实例内单调，宿主重启归零） */
  int32_t lock_share_state;  /* NYCDESK_LOCK_SHARE_* */
  int32_t lock_share_reason; /* NYCDESK_LOCK_SHARE_REASON_* */
  uint32_t lock_share_seq;   /* 最近一次 lock_share_state 的 seq */
} NycdeskLockState;

/* 锁屏远端通道是否可用：常驻会话在跑 + 本构建有这条通道。
   0 = 界面不显示入口（宁可没有入口，也不要一个按下去永远失败的按钮）。 */
NYCDESK_FFI_API int32_t nycdesk_lock_screen_available(NycdeskInstance* instance);
/* 请求锁屏被控端（只入队，单程动作）。界面**不得**在这里改状态：真实结果经
   LOCK_SCREEN_STATE 事件回来。已在途或已锁屏时返回 NYCDESK_ERR_BUSY（不重复发第二条）。 */
NYCDESK_FFI_API int32_t nycdesk_lock_screen_set(NycdeskInstance* instance);
/* 状态快照。没有会话时返回全零，不返回错误。 */
NYCDESK_FFI_API int32_t nycdesk_lock_screen_status(NycdeskInstance* instance,
                                                   NycdeskLockState* out);
/* 最近一次 ack 或 lock_share_state 的说明（空串 = 没有说明）。
   线程私有副本，下次同线程调用或 destroy 后失效。 */
NYCDESK_FFI_API const char* nycdesk_lock_screen_message(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.16 解锁服务（v1.35，schema_rev 14 / NYCD-469）                            */
/* ------------------------------------------------------------------------- */
/* 查询 / 启停被控端的远程解锁服务（Windows SYSTEM 服务 NYCDeskInput）。get 与 set 共用
   同一条回包 unlock_service_state：running = SCM 真值，available = 此刻能真的解锁
   （在跑 + 有交互会话）。set 是**高影响操作**（启停被控端 SYSTEM 服务），调用方必须先
   二次确认；回包永远是 SCM 真值，失败时界面不得乐观置位。 */

/* 解锁服务状态（unlock_service_state 到达；get 与 set 的统一回包；新会话重置也走这条）。
   payload = 12 字节小端：int32 running、int32 available、uint32 seq。
   真实值一律取 nycdesk_unlock_service_status 快照。 */
#define NYCDESK_EVENT_UNLOCK_SERVICE_STATE 20

#define NYCDESK_UNLOCK_SERVICE_ERR_NONE 0
#define NYCDESK_UNLOCK_SERVICE_ERR_UNSUPPORTED 1 /* CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED：被控端本版没有实现 */
#define NYCDESK_UNLOCK_SERVICE_ERR_FAILED 2      /* set 未达到目标状态 / 其它：看 message（回包仍是 SCM 真值） */

/* 解锁服务状态快照。调用方先置 struct_size = sizeof(NycdeskUnlockServiceStatus)；
   只写 struct_size 覆盖到的字段（老调用方传旧 size 时后面的字段不会被碰）。
   说明文字不嵌在结构体里，走 nycdesk_unlock_service_message（与隐私屏/锁屏同一条纪律）。 */
typedef struct NycdeskUnlockServiceStatus {
  uint32_t struct_size;
  int32_t have_state;   /* 1 = 收到过 unlock_service_state（或 UNSUPPORTED 失败结论） */
  int32_t running;      /* SCM 真值：服务是否在运行 */
  int32_t available;    /* 此刻能真的解锁（在跑 + 有交互会话）；与 running 分开 */
  int32_t error_code;   /* NYCDESK_UNLOCK_SERVICE_ERR_* */
  uint32_t seq;         /* 最近一次回包回显的请求序号 */
  int32_t pending;      /* 1 = 请求已登记/已发出、在等回包 */
} NycdeskUnlockServiceStatus;

/* 解锁服务通道是否可用：常驻会话在跑 + 本构建有这条通道。
   0 = 界面不显示入口（宁可没有入口，也不要一个按下去永远失败的按钮）。 */
NYCDESK_FFI_API int32_t nycdesk_unlock_service_available(NycdeskInstance* instance);
/* 查被控端解锁服务的真值（只入队）。已有请求在途时返回 NYCDESK_ERR_BUSY；
   没有会话 / 会话未在运行时返回 NYCDESK_ERR_UNSUPPORTED。 */
NYCDESK_FFI_API int32_t nycdesk_unlock_service_get(NycdeskInstance* instance);
/* 请求启停被控端的解锁服务（只入队；enabled=1 启动、0 停止）。界面**不得**在这里改
   状态：真实结果经 UNLOCK_SERVICE_STATE 事件回来，失败时回包仍是 SCM 真值。
   已有请求在途时返回 NYCDESK_ERR_BUSY；没有会话 / 会话未在运行时返回
   NYCDESK_ERR_UNSUPPORTED。 */
NYCDESK_FFI_API int32_t nycdesk_unlock_service_set(NycdeskInstance* instance, int32_t enabled);
/* 状态快照。没有会话时返回全零，不返回错误。 */
NYCDESK_FFI_API int32_t nycdesk_unlock_service_status(NycdeskInstance* instance,
                                                      NycdeskUnlockServiceStatus* out);
/* 最近一次回包或失败说明（SCM 的 reason，按协议契约绝不含口令/密钥/管道名）。
   空串 = 没有说明。线程私有副本，下次同线程调用或 destroy 后失效。 */
NYCDESK_FFI_API const char* nycdesk_unlock_service_message(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.17 远程解锁（v1.36，schema_rev 14 / NYCD-471）                            */
/* ------------------------------------------------------------------------- */
/* 在远程会话里用被控端 Windows 口令解锁其锁屏会话。口令是协议里唯一的秘密字段：
   只以 UTF-8 字节 + 显式长度进入 FFI（不是 C 字符串）；空/超 256 字节/内嵌 NUL/非法
   UTF-8 在入口直接拒绝，不消耗尝试次数、不发送；原生侧拷贝后立刻清零；明文会话即使
   设了 NYCDESK_ALLOW_PLAINTEXT=1 也 fail-closed 拒绝发送。口令绝不进日志/事件/快照。 */

/* 解锁结果（unlock_ack 到达；新会话重置也走这条）。
   payload = 12 字节小端：int32 ok、int32 error_code（NYCDESK_UNLOCK_ERR_*）、uint32 seq。
   真实值一律取 nycdesk_unlock_status 快照。 */
#define NYCDESK_EVENT_UNLOCK_STATE 21

#define NYCDESK_UNLOCK_ERR_NONE 0
#define NYCDESK_UNLOCK_ERR_UNSUPPORTED 1   /* CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED */
#define NYCDESK_UNLOCK_ERR_WRONG_PASSWORD 2 /* UNLOCK_WRONG_PASSWORD：输错或输入未到登录框 */
#define NYCDESK_UNLOCK_ERR_NOT_LOCKED 3    /* UNLOCK_NOT_LOCKED */
#define NYCDESK_UNLOCK_ERR_UNAVAILABLE 4   /* UNLOCK_UNAVAILABLE */
#define NYCDESK_UNLOCK_ERR_DISABLED 5      /* UNLOCK_DISABLED */
#define NYCDESK_UNLOCK_ERR_FAILED 6        /* UNLOCK_FAILED / INTERNAL / 其它：看 message */

/* 远程解锁状态快照。调用方先置 struct_size = sizeof(NycdeskUnlockState)；只写 struct_size
   覆盖到的字段（老调用方传旧 size 时后面的字段不会被碰）。说明文字不嵌在结构体里，走
   nycdesk_unlock_message（与隐私屏/锁屏同一条纪律）。 */
typedef struct NycdeskUnlockState {
  uint32_t struct_size;
  int32_t have_state;   /* 1 = 本会话收到过 unlock_ack */
  int32_t ok;           /* 最近一次 ack 是否成功 */
  int32_t error_code;   /* NYCDESK_UNLOCK_ERR_* */
  uint32_t seq;         /* 最近一次 ack 回显的请求序号 */
  int32_t pending;      /* 1 = 请求已登记/已发出、在等 ack */
} NycdeskUnlockState;

/* 远程解锁通道是否可用：常驻会话在跑 + 本构建有这条通道 + 会话通道 TLS。
   0 = 界面不显示入口（宁可没有入口，也不要一个按下去永远失败的按钮）；明文会话恒 0。 */
NYCDESK_FFI_API int32_t nycdesk_unlock_available(NycdeskInstance* instance);
/* 发送一次远程解锁请求（只入队）。口令以 UTF-8 字节 + 显式长度传入（不是 C 字符串）：
   空、超过 256 字节、内嵌 NUL、非法 UTF-8 返回 NYCDESK_ERR_INVALID_ARGUMENT 且不消耗
   次数；明文会话 / 无通道返回 NYCDESK_ERR_UNSUPPORTED；已有在途请求返回
   NYCDESK_ERR_BUSY。out_seq 必须非空，仅在返回 NYCDESK_OK 时写入本次请求序号。 */
NYCDESK_FFI_API int32_t nycdesk_unlock_send(NycdeskInstance* instance,
                                            const uint8_t* password_utf8, uint32_t len,
                                            uint32_t* out_seq);
/* 状态快照。没有会话时返回全零，不返回错误。 */
NYCDESK_FFI_API int32_t nycdesk_unlock_status(NycdeskInstance* instance,
                                              NycdeskUnlockState* out);
/* 最近一次 ack 或本地错误说明（空串 = 没有说明）。线程私有副本，下次同线程调用或
   destroy 后失效；只含 ack 的 message 或本地错误说明，绝不拼接口令。 */
NYCDESK_FFI_API const char* nycdesk_unlock_message(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.18 桌面端录像（v1.37 / NYCD-499）                                         */
/* ------------------------------------------------------------------------- */
/* 主控端把**收到的**远程桌面画面（kind=0，协议 stream 0）与摄像头播放画面（kind=1，
   stream 1）在解码前旁路压缩帧，直接写成单轨 H.264 MP4（不重编码、不含音频）。
   两路各自独立录制、互不混流；停止即封装（finalizing → idle 或 failed）。

   状态机：0 idle → 1 waiting_keyframe（已入队，等首个「keyframe 位 + 真实 IDR」；
   每 500ms 重发 keyframe_request(Recovery)，5s 超时 → failed）→ 2 recording →
   3 finalizing（排空队列、回填 mdat、写 moov、校验、.part→.mp4）→ 0 idle（path 为
   最终 .mp4 路径）或 4 failed（message 给原因，.part 已删）。
   录中分辨率/参数集变化：保留已录部分并停（封装成功 → idle，message 提示重新开始）。
   保存目录由调用方传入（默认 ~/Videos/NYCDesk），文件名 NYCDesk-{screen,camera}-<epochMs>.mp4。 */

/* 录制状态变化（waiting/recording/finalizing/idle/failed 每次转换一条）。
   payload = 8 字节小端：int32 kind（NYCDESK_RECORD_KIND_*）、int32 state（NYCDESK_RECORD_STATE_*）。
   真实值一律取 nycdesk_record_status 快照；新会话重置（全零）也走这条（kind=0、1 各一条）。 */
#define NYCDESK_EVENT_RECORDING_STATE 22

#define NYCDESK_RECORD_KIND_SCREEN 0 /* 远程桌面画面（stream 0） */
#define NYCDESK_RECORD_KIND_CAMERA 1 /* 摄像头播放画面（stream 1） */

#define NYCDESK_RECORD_STATE_IDLE 0
#define NYCDESK_RECORD_STATE_WAITING_KEYFRAME 1
#define NYCDESK_RECORD_STATE_RECORDING 2
#define NYCDESK_RECORD_STATE_FINALIZING 3
#define NYCDESK_RECORD_STATE_FAILED 4

/* 录制状态快照。调用方先置 struct_size = sizeof(NycdeskRecordingStatus)；只写
   struct_size 覆盖到的字段（老调用方传旧 size 时后面的字段不会被碰）。
   bytes = 已写入的样本载荷累计字节（Annex-B 访问单元原始字节，首帧含参数集）；
   duration_ms = 首末样本区间（封装完成后为文件时长）。 */
typedef struct NycdeskRecordingStatus {
  uint32_t struct_size;
  int32_t state;        /* NYCDESK_RECORD_STATE_* */
  uint64_t frames;      /* 已写入文件的视频样本数 */
  uint64_t bytes;       /* 已写入的样本载荷累计字节数（Annex-B 访问单元原始字节，首帧含参数集） */
  uint64_t duration_ms; /* 已录时长（毫秒；录制中/封装中实时为首末样本差，封装后为 MP4 时长） */
} NycdeskRecordingStatus;

/* 录制通道是否可用：常驻会话在跑 + 本构建有录像控制。
   0 = 界面不显示录像入口（宁可没有入口，也不要一个按下去永远失败的按钮）。 */
NYCDESK_FFI_API int32_t nycdesk_record_available(NycdeskInstance* instance);
/* 开始录制（只入队）：kind = NYCDESK_RECORD_KIND_*；directory = 保存目录（UTF-8，空 = 非法）。
   返回：0 已入队；INVALID_ARGUMENT（kind 非法/目录为空）；UNSUPPORTED（无会话/一次性会话）；
   BUSY（该路正在 waiting/recording/finalizing）；IO（目录创建失败）。成功后状态经
   RECORDING_STATE 事件推进（waiting_keyframe → recording 或 failed + message）。 */
NYCDESK_FFI_API int32_t nycdesk_record_start(NycdeskInstance* instance, int32_t kind,
                                             const char* directory);
/* 停止录制（幂等）：idle/failed 时直接返回 0（不产生事件）；waiting_keyframe 时取消并回
   idle（不产生文件）；recording 时进入 finalizing，封装完成后经事件回报 idle/failed。
   无会话/没有录制器时返回 UNSUPPORTED。 */
NYCDESK_FFI_API int32_t nycdesk_record_stop(NycdeskInstance* instance, int32_t kind);
/* 状态快照：kind 非法返回 INVALID_ARGUMENT；没有会话/没有录制器时返回全零（state=IDLE）。 */
NYCDESK_FFI_API int32_t nycdesk_record_status(NycdeskInstance* instance, int32_t kind,
                                              NycdeskRecordingStatus* out);
/* 最近一次状态说明/失败原因（空串 = 没有说明）。线程私有副本，下次同线程调用或 destroy 后失效。 */
NYCDESK_FFI_API const char* nycdesk_record_message(NycdeskInstance* instance, int32_t kind);
/* 最近一次成功保存的最终 .mp4 路径（空串 = 还没有保存成功）。线程私有副本，下次同线程调用或
   destroy 后失效。 */
NYCDESK_FFI_API const char* nycdesk_record_path(NycdeskInstance* instance, int32_t kind);

/* ------------------------------------------------------------------------- */
/* §3.x 剪贴板（v1.27，schema_rev 34 / NYCD-328 阶段二）                       */
/* ------------------------------------------------------------------------- */
/* 延迟渲染：对端复制东西时本端只收到"有什么"（格式 + 尺寸提示），**内容不传**。
   用户点"粘贴到本机"时才 fetch 一次，拉完再 apply 写进本机剪贴板。
   为什么拆成两个动作：合成一个之后点一下就等于"把对端剪贴板覆盖到本机"，
   而用户可能只是想看看那是什么；两条失败路径（对端内容变了 / 本端剪贴板被占用）
   要说的也不是同一句话。 */

/* 剪贴板状态变化（对端通知到达、内容拉完、写本机完成/失败）。
   payload = 4 字节小端 remote_seq（0 = 对端还没有内容）。Dart 侧按它去重。 */
#define NYCDESK_EVENT_CLIPBOARD_STATE 16

/* remote_formats 的位（与协议枚举 ClipboardFormat 的取值一致）。 */
#define NYCDESK_CLIPBOARD_FORMAT_TEXT 0x1u
#define NYCDESK_CLIPBOARD_FORMAT_PNG 0x2u
#define NYCDESK_CLIPBOARD_FORMAT_DIB 0x4u
#define NYCDESK_CLIPBOARD_FORMAT_FILES 0x8u

typedef struct NycdeskClipboardStatus {
  uint32_t struct_size;         /* 调用方填 sizeof(NycdeskClipboardStatus) */
  int32_t local_available;      /* 1 = 本端剪贴板后端可用（Linux 本版为 0） */
  int32_t has_remote;           /* 1 = 对端通知过（0 = 对端没开剪贴板或还没复制过） */
  uint32_t remote_seq;          /* 对端那一版的序号 */
  uint32_t remote_formats;      /* NYCDESK_CLIPBOARD_FORMAT_* 的位或 */
  int32_t remote_sensitive;     /* 1 = 源应用标记为敏感（密码管理器）；界面必须显式提示 */
  int32_t pending_ready;        /* 1 = 已拉到内容，可以 apply */
  uint32_t assembling_total;    /* 正在收的那一份的总字节数（0 = 没有在收） */
  uint32_t assembling_received; /* 已收字节数 */
  uint32_t applied_seq;         /* 最近一次成功写进本机剪贴板的版本（0 = 还没写过） */
} NycdeskClipboardStatus;

/* 剪贴板是否已挂载（常驻会话在跑）。0 = 界面不显示剪贴板入口。 */
NYCDESK_FFI_API int32_t nycdesk_clipboard_available(NycdeskInstance* instance);
/* 状态快照。没有会话时返回全零，不返回错误。 */
NYCDESK_FFI_API int32_t nycdesk_clipboard_status(NycdeskInstance* instance,
                                                 NycdeskClipboardStatus* out);
/* 拉对端某一版的内容（只入队）。format 取 NYCDESK_CLIPBOARD_FORMAT_* 的**位号**
   （0=Text 1=Png 2=Dib 3=Files），不是位掩码。结果经 CLIPBOARD_STATE 事件回来，
   之后 pending_ready=1 才能 apply。 */
NYCDESK_FFI_API int32_t nycdesk_clipboard_fetch(NycdeskInstance* instance, int32_t format);
/* 把最近一次拉到的内容写进本机剪贴板（只入队）。
   Files 格式返回 NYCDESK_ERR_UNSUPPORTED：文件要逐条 file_get 落盘，不走剪贴板。 */
NYCDESK_FFI_API int32_t nycdesk_clipboard_apply(NycdeskInstance* instance);
/* 把本端剪贴板推给对端（只入队，发一条 clipboard 通知）。 */
NYCDESK_FFI_API int32_t nycdesk_clipboard_push(NycdeskInstance* instance);
/* 对端剪贴板的人类可读提示（"文本 1.2 KB" / "图片 1920x1080" / "3 个文件"）。
   空串 = 对端没有内容。线程私有副本，下次同线程调用或 destroy 后失效。 */
NYCDESK_FFI_API const char* nycdesk_clipboard_hint(NycdeskInstance* instance);
/* 最近一次动作的结果/失败原因（**不含内容**）。空串 = 还没做过动作。 */
NYCDESK_FFI_API const char* nycdesk_clipboard_detail(NycdeskInstance* instance);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* NYCDESK_FFI_H_ */
