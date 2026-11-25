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
#define NYCDESK_FFI_VERSION_MINOR 3
/* major << 16 | minor；Dart 侧只比较 major。 */
#define NYCDESK_FFI_ABI 0x00010003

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

/* 事件 kind（docs §2.1）。 */
#define NYCDESK_EVENT_NONE 0
#define NYCDESK_EVENT_CONNECTING 1
#define NYCDESK_EVENT_CONNECTED 2
#define NYCDESK_EVENT_DISCONNECTED 3
#define NYCDESK_EVENT_FAILED 4
#define NYCDESK_EVENT_TEXTURE_READY 5
/* 帧已写入共享纹理，payload 为空；Dart 收到后让引擎 MarkTextureFrameAvailable。 */
#define NYCDESK_EVENT_FRAME_READY 6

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
/* 实例私有缓冲；下次同实例出错调用或 destroy 后失效；UTF-8、只读、不得 free。 */
NYCDESK_FFI_API const char* nycdesk_last_error(NycdeskInstance* instance);
NYCDESK_FFI_API int32_t nycdesk_last_error_code(NycdeskInstance* instance);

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
/* v1 跑 RunHost(echo_only=1)；allow_control != 0 返回 NYCDESK_ERR_UNSUPPORTED。不阻塞。 */
NYCDESK_FFI_API int32_t nycdesk_listen(NycdeskInstance* instance, const char* bind_addr,
                                       uint16_t port, int32_t allow_control);
/* 置取消标志并异步 join；不保证立即中断阻塞中的 dial。 */
NYCDESK_FFI_API void nycdesk_disconnect(NycdeskInstance* instance);
/* 1 = 会话线程在跑，0 = 空闲。 */
NYCDESK_FFI_API int32_t nycdesk_session_running(NycdeskInstance* instance);

/* ------------------------------------------------------------------------- */
/* §3.4 纹理 / 渲染器                                                         */
/* ------------------------------------------------------------------------- */
/* 成功返回纹理 token（>0，单调递增）；失败返回错误码（<0）。 */
NYCDESK_FFI_API int64_t nycdesk_texture_create(NycdeskInstance* instance, int32_t width,
                                               int32_t height);
/* NT 共享句柄；只在 create/resize 成功后有效，resize 后旧值失效。 */
NYCDESK_FFI_API uint64_t nycdesk_texture_shared_handle(NycdeskInstance* instance);
NYCDESK_FFI_API int32_t nycdesk_texture_resize(NycdeskInstance* instance, int32_t width,
                                               int32_t height);
NYCDESK_FFI_API void nycdesk_texture_release(NycdeskInstance* instance);
/* 嵌入层拿到 Flutter 引擎纹理 id 后回填；未调用时 token 即占位 id。 */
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

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* NYCDESK_FFI_H_ */
