# NYCDesk 桌面 FFI v1（冻结）

- 状态：**冻结**（W2.4）
- 头文件：`native/ffi/nycdesk_ffi.h`（纯 C，Dart FFI 逐函数对照）
- 实现：`native/ffi/nycdesk_ffi.cpp` → `build/win_media/nycdesk_ffi.dll`
- 绑定：`apps/desktop_ui/lib/native/ffi.dart`

本文件只描述**跨语言契约**。C++ 内部实现复用既有产品代码（`CreateVideoRenderer` /
`CreateRendererForTexture` / `CreateLocalInputSource` / `RunHost` / `RunClient`），
FFI 层不做协议编解码、不做会话状态机、不碰 D3D11 细节。

---

## 1. 版本与不兼容策略

| 项 | 值 |
|---|---|
| ABI 主版本 | `NYCDESK_FFI_VERSION_MAJOR = 1` |
| ABI 次版本 | `NYCDESK_FFI_VERSION_MINOR = 37`（v1.1 常驻会话；v1.2 帧就绪通知与模拟帧源；v1.3 主控端输入注入；v1.4 帧真实尺寸 + 帧级失败上报 + 文本注入；v1.5 锁定态相对位移直送；v1.6 帧状态追加 cursor_baked；v1.7 注入统计快照；v1.8 注入统计追加 rtt_ms；v1.9 会话通道 TLS 三个导出；v1.10 新增错误码 `NYCDESK_ERR_TLS_PIN_MISMATCH`；v1.11 manifest 验签原语 `nycdesk_verify_ecdsa_p256`；v1.12 多屏目标选择 `nycdesk_select_display`；v1.13 会话建立信号 `nycdesk_session_established`（COL-77）；v1.14 Linux CPU 上屏取帧 `nycdesk_frame_copy` + `NycdeskFrameView`；v1.15 `nycdesk_send_text` 增加 `covered_key`：同一物理键「扫描码 + 上屏文本」双通道的去重凭据，由被控端按实际注入过的键丢弃副本（schema_rev 20）。旧 DLL 会忽略该入参，桌面壳据此退回「客户端自己丢副本」；v1.16 文件互传导出；v1.17 监听必须表态认证方式（`nycdesk_listen_auth` / `nycdesk_listen_tls_auth`）；v1.18 新增错误码 `NYCDESK_ERR_ACCESS_DENIED` / `NYCDESK_ERR_ALREADY_EXISTS`（`Status::AccessDenied` / `AlreadyExists` 的原样映射，不再折叠成 `INTERNAL`）；v1.19 会话 pin 降为可选 + 新增只读导出 `nycdesk_peer_pin`（本次连接的对端 SPKI，失败时也有值）；v1.20 摄像头 `nycdesk_camera_*` 一组导出 + `CAMERA_STATE` / `CAMERA_FRAME_READY` 两个事件（协议早在 schema_rev 21 就有，缺的是桌面主控端的入口，见 §3.7c）；v1.21 经信令服务器连接 `nycdesk_connect_via_signaling` + `nycdesk_signaling_info` / `nycdesk_signaling_server` / `nycdesk_signaling_endpoint`（NYCD-178）；v1.22 光标状态快照 `nycdesk_cursor_state` / `nycdesk_cursor_pixels` + 声音与静音 `nycdesk_audio_*` / `nycdesk_host_audio_*` 一组导出 + `AUDIO_STATE` / `HOST_AUDIO_STATE` 两个事件（schema_rev 29，COL-255）；次版本 ←→ schema 变更的对照表写在 `tests/native/ffi_smoke_test.cpp` 的 ABI 断言旁，抬号时两边一起改；v1.23 `nycdesk_probe_signaling_pin`：信令服务器身份探测（COL-277），供 TOFU 用，不建会话；v1.24 `nycdesk_file_*` 一组导出 + `NYCDESK_EVENT_FILE_OP`：文件管理写操作（建目录/删除/移动/改名/批量 stat/复制进度），消息以生成 codec 的 JSON 交出；v1.25 新增错误码 `NYCDESK_ERR_RELAY_REJECTED`（中继拒票自成一码，映射到协议里早就有的 `RELAY_REJECTED` / wire 26；NYCD-252 B5 的后续）；v1.26 独立文件通道（schema_rev 33，NYCD-328）：新增 `nycdesk_transfer_pause` / `nycdesk_transfer_resume` 两个导出，`NycdeskTransferInfo` 末尾追加 `rate_bps` / `paused` 两个字段（`struct_size` 校验会拒绝旧布局，不会越界写）；v1.27 剪贴板延迟渲染（schema_rev 34，NYCD-328 阶段二）：新增 `nycdesk_clipboard_*` 一组导出、`NycdeskClipboardStatus` 快照与 `NYCDESK_EVENT_CLIPBOARD_STATE` 事件；v1.28 跨机复制双向补齐（schema_rev 30 的 `file_offer.target_dir` / `file_get` 接上 FFI）：新增 `nycdesk_transfer_send_to`（上传到被控端指定目录 + 落盘名）与 `nycdesk_file_get`（请求被控端把远端文件推给本端），老导出与老事件一个都没动；v1.29 画面开关 `nycdesk_video_enable(instance, enabled, detail)`（schema_rev 36，NYCD-433 任务 B，§3.13）：只入队，被控端全链路停采/恢复补关键帧；绑定侧 lookup 单独一组 try，缺符号只影响画面开关，声音/静音不受牵连；v1.30 新增 `nycdesk_audio_start_ex(instance, audio_id, kbps, source)`（§3.11）：source=1 采被控端正在播放的声音（扬声器 loopback）转发给主控端；不给 `nycdesk_audio_start` 加参数——老 DLL 有同名导出，没法用符号缺失探测能力，缺符号时绑定只显示麦克风设备；v1.31 摄像头遮挡（schema_rev 37，NYCD-446）：NycdeskCameraStatus 末尾追加 occluded（0/1），struct_size 校验拒绝旧布局，老 DLL 缺该字段时按未遮挡解释；v1.32 隐私屏（schema_rev 12，NYCD-462）：`nycdesk_privacy_screen_*` 一组导出 + `NycdeskPrivacyScreenStatus` 快照 + `NYCDESK_EVENT_PRIVACY_SCREEN_STATE` 事件，协议与宿主侧早就有，补的是桌面主控端入口，见 §3.14；v1.33 隐私屏补强（schema_rev 38，NYCD-463）：新增 `nycdesk_privacy_screen_set_ex(instance, enabled, block_input)`（新增导出而非改旧签名——老 DLL 有同名导出没法用符号缺失探测，`_ex` 缺符号时绑定退回老 set），`NycdeskPrivacyScreenStatus` 末尾追加 `input_blocked`（struct_size 校验拒绝旧布局，老 DLL 缺该字段时按未禁用解释），见 §3.14；v1.34 锁屏远端（schema_rev 12/13/32，NYCD-465）：`nycdesk_lock_screen_*` 一组导出 + `NycdeskLockState` 快照 + `NYCDESK_EVENT_LOCK_SCREEN_STATE` / `NYCDESK_EVENT_LOCK_STATE` 两个事件，协议与宿主侧早就有，补的是桌面主控端入口，见 §3.15；v1.35 解锁服务（schema_rev 14，NYCD-469）：`nycdesk_unlock_service_*` 一组导出 + `NycdeskUnlockServiceStatus` 快照 + `NYCDESK_EVENT_UNLOCK_SERVICE_STATE` 事件，协议与宿主侧早就有，补的是桌面主控端入口，见 §3.16；v1.36 远程解锁（schema_rev 14，NYCD-471）：`nycdesk_unlock_*` 4 个导出 + `NycdeskUnlockState` 快照 + `NYCDESK_EVENT_UNLOCK_STATE` 事件，口令只以 UTF-8 字节 + 显式长度进入 FFI，明文会话 fail-closed，见 §3.17；v1.37 桌面端录像（NYCD-499）：`nycdesk_record_*` 6 个导出 + `NycdeskRecordingStatus` 快照 + `NYCDESK_EVENT_RECORDING_STATE` 事件，主控端压缩帧旁路写单轨 H.264 MP4（不重编码、不含音频），见 §3.18） |
| 打包版本 | `NYCDESK_FFI_ABI = (major << 16) | minor = 0x00010025`（v1.37） |
| 运行时查询 | `int32_t nycdesk_abi_version(void)`、`const char* nycdesk_version(void)` |

规则：

1. **加函数 / 加枚举值 = 次版本 +1**，Dart 侧用 `nycdesk_abi_version()` 做能力探测，
   `major` 相同即可加载，缺少的新函数由 Dart 侧按 `LookupError` 降级。
2. **改签名 / 改结构体布局 / 改错误码语义 = 主版本 +1**，DLL 文件名不变但
   `major` 不匹配时 Dart 绑定必须拒绝加载并显示 `VERSION_UNSUPPORTED` 文案。
   次版本新增的符号必须容错查找（`LookupError` → 降级），老 DLL 仍可加载。
3. 已冻结的函数不得删除或改变参数含义；只能新增 `*_ex` 变体。
4. 结构体只允许在**末尾**追加字段，调用方必须传 `struct_size`（`NycdeskInputEvent` 除外：
   它由 DLL 填、Dart 只读，字段只追加不改序）。
5. `nycdesk_version()` 返回 `"<major>.<minor>.<patch>[+git sha]"`（v1.19 = `"1.19.0"`），
   只用于显示，不参与比较。
6. **错误码只追加不改义**：v1.10 追加 `-11` 时没有动 `-5`（`NYCDESK_ERR_IO`）的含义，
   只是把"TLS 握手内 pin 不符"从 IO 里分出来（见 §4）。

---

## 2. 类型与常量

```c
typedef struct NycdeskInstance NycdeskInstance;   // 不透明；只能经 nycdesk_create 获得
typedef void* NycdeskRenderer;                    // 不透明；VideoRenderer* 的 C 视图

typedef void (*NycdeskEventCallback)(void* ctx, int32_t kind,
                                     const uint8_t* payload, uint32_t len);
typedef void (*NycdeskInputCallback)(void* ctx, const NycdeskInputEvent* event);
```

### 2.1 事件 kind

| 值 | 名称 | payload | 触发时机 |
|---|---|---|---|
| 0 | `NYCDESK_EVENT_NONE` | 空 | 保留 |
| 1 | `NYCDESK_EVENT_CONNECTING` | 空 | 会话线程启动、拨号/监听开始 |
| 2 | `NYCDESK_EVENT_CONNECTED` | 空 | 既有 runner 返回 `Ok`（握手/配对 + 本轮消息闭环完成） |
| 3 | `NYCDESK_EVENT_DISCONNECTED` | 空 | 主动 disconnect 或 runner 正常结束 |
| 4 | `NYCDESK_EVENT_FAILED` | UTF-8 错误文本（`len` 不含结尾 NUL） | 拨号/配对/runner 失败 |
| 5 | `NYCDESK_EVENT_TEXTURE_READY` | 8 字节小端 `texture_id` | `texture_create/resize` 成功且共享句柄非 0 |
| 6 | `NYCDESK_EVENT_FRAME_READY` | 8 字节：小端 `uint32` 帧宽、`uint32` 帧高（v1.4） | 渲染器 `Present` 成功写完共享纹理（每帧一条） |
| 7 | `NYCDESK_EVENT_FRAME_FAILED` | 12 字节：小端 `int32` 原因码、`uint32` 帧宽、`uint32` 帧高（v1.4） | 帧没能写进共享纹理；**只在原因变化时**发一条，成功落帧后原因清零，再次失败重新上报 |
| 8 | `NYCDESK_EVENT_FILE_INCOMING` | 4 字节小端 `transfer id`（v1.16） | 对端要发文件：等接受/拒绝（默认拒绝）；字节数/名字/路径从 `nycdesk_transfer_snapshot` 与 `_name/_peer/_path/_detail` 取 |
| 9 | `NYCDESK_EVENT_FILE_PROGRESS` | 4 字节小端 `transfer id`（v1.16） | 真实字节进度（快照里取 `transferred/total`） |
| 10 | `NYCDESK_EVENT_FILE_RESULT` | 4 字节小端 `transfer id`（v1.16） | 结束：成功 / 失败 / 被拒 / 取消（快照 `outcome`） |
| 11 | `NYCDESK_EVENT_CAMERA_STATE` | 4 字节小端 `int32` state（v1.20） | 对端回报的摄像头状态变化（`NYCDESK_CAMERA_STATE_*`） |
| 12 | `NYCDESK_EVENT_CAMERA_FRAME_READY` | 8 字节：小端 `uint32` 宽、`uint32` 高（v1.20） | 摄像头帧写入**摄像头那块**纹理（每帧一条） |
| 13 | `NYCDESK_EVENT_AUDIO_STATE` | 8 字节小端：`int32` state、`int32` error_code（v1.22） | 声音状态或错误码真的变了时发一条 |
| 14 | `NYCDESK_EVENT_HOST_AUDIO_STATE` | 8 字节小端：`int32` ok、`int32` muted（v1.22） | 被控端外放的真实静音状态；按钮只跟这条走 |
| 15 | `NYCDESK_EVENT_FILE_OP` | 4 字节小端事件类型（`NYCDESK_FILE_OP_*`）（v1.24） | 文件管理应答/进度/结束；消息原文从 `nycdesk_file_op_json` 取 |
| 16 | `NYCDESK_EVENT_CLIPBOARD_STATE` | 4 字节小端 `remote_seq`（v1.27） | 剪贴板状态变化（对端通知到达、内容拉完、写本机完成/失败） |
| 17 | `NYCDESK_EVENT_PRIVACY_SCREEN_STATE` | 12 字节小端：`int32` ok、`int32` enabled、`int32` capture_excluded（v1.32；v1.33 的 `input_blocked` 从快照取） | 隐私屏状态变化（`privacy_screen_ack` 到达）；真实值从 `nycdesk_privacy_screen_status` 取 |
| 18 | `NYCDESK_EVENT_LOCK_SCREEN_STATE` | 12 字节小端：`int32` ok、`int32` lock_error、`uint32` seq（v1.34） | 锁屏结果（`lock_screen_ack` 到达）；真实值从 `nycdesk_lock_screen_status` 取 |
| 19 | `NYCDESK_EVENT_LOCK_STATE` | 12 字节小端：`int32` kind（0 = `lock_state`，1 = `lock_share_state`）、`int32` value、`uint32` seq（v1.34） | 宿主推送的锁状态 / 锁屏画面共享状态；新会话重置（全零）也走这条；真实值从快照取 |
| 20 | `NYCDESK_EVENT_UNLOCK_SERVICE_STATE` | 12 字节小端：`int32` running、`int32` available、`uint32` seq（v1.35） | 解锁服务状态（`unlock_service_state` 到达；get 与 set 的统一回包）；新会话重置（全零）也走这条；真实值从 `nycdesk_unlock_service_status` 取 |
| 21 | `NYCDESK_EVENT_UNLOCK_STATE` | 12 字节小端：`int32` ok、`int32` error_code（`NYCDESK_UNLOCK_ERR_*`）、`uint32` seq（v1.36） | 远程解锁结果（`unlock_ack` 到达，含老对端不支持翻译）；新会话重置（全零）也走这条；真实值从 `nycdesk_unlock_status` 取 |
| 22 | `NYCDESK_EVENT_RECORDING_STATE` | 8 字节小端：`int32` kind（`NYCDESK_RECORD_KIND_*`）、`int32` state（`NYCDESK_RECORD_STATE_*`）（v1.37） | 桌面端录像状态变化（waiting_keyframe/recording/finalizing/idle/failed）；新会话/断开重置发全零 payload（两路各一条）；真实值从 `nycdesk_record_status` 取 |

帧级失败原因码（`NYCDESK_FRAME_REASON_*`）：

| 值 | 名称 | 含义 | 用户侧动作 |
|---|---|---|---|
| 0 | `NONE` | 无失败 | — |
| 1 | `FRAME_INVALID` | 空指针 / stride / size 与声明的宽高不符 | 上报缺陷 |
| 2 | `SIZE_UNSUPPORTED` | 宽高为 0 或超出 D3D11 纹理上限（16384） | 调低远端分辨率 |
| 3 | `FORMAT_UNSUPPORTED` | 像素格式不支持（RGBA8 等） | 上报缺陷 |
| 4 | `DEVICE_LOST` | DXGI 设备丢失/重置 | 断开重连（只能重建设备） |
| 5 | `OTHER` | 着色器编译、贴图创建等内部失败 | 断开重连，仍失败则上报 |

> **payload 的生命周期（v1.4 明确）**：`FRAME_READY` / `FRAME_FAILED` 的 payload 指向**实例内的
> 固定缓冲**（不是栈上临时数组，也不是会话线程的局部对象），在 `destroy` 前地址不变，内容在
> 同实例后续事件时会被改写。Dart 侧用的是 `NativeCallable.listener`（**异步**派发），所以它
> 不能读 payload —— 需要值的地方一律调 `nycdesk_frame_status` 取快照（§3.2）。同步调用方
> （C/C++ 嵌入）可以在回调内直接读 payload。
>
> v1.16 起的 `FILE_*` / `CAMERA_*` / `AUDIO_*` / `FILE_OP` / `CLIPBOARD_STATE` payload 同样只在
> 回调执行期间有效（Dart 侧是异步派发）；需要值的地方走对应快照：`nycdesk_transfer_snapshot` /
> `nycdesk_camera_status` / `nycdesk_audio_status` / `nycdesk_host_audio_status` /
> `nycdesk_file_op_json` / `nycdesk_clipboard_status` / `nycdesk_privacy_screen_status` /
> `nycdesk_lock_screen_status` / `nycdesk_unlock_service_status` / `nycdesk_unlock_status`。

输入事件**只**经 `NycdeskInputCallback` 传递，不进通用事件通道（避免同一事件两条路径）。

`payload` 只在回调执行期间有效：Dart 必须**当场拷贝**，不得保存指针。

### 2.2 输入事件结构

```c
typedef struct NycdeskInputEvent {
  int32_t  kind;          // 与 protocol::InputKind 同值：0=MouseMove 1=MouseButton
                          // 2=MouseWheel 3=Key 4=ReleaseAll
  uint16_t x_norm;        // 0..10000
  uint16_t y_norm;        // 0..10000
  int32_t  dx;
  int32_t  dy;
  int32_t  button;        // protocol::MouseButton：0=None 1=Left 2=Right 3=Middle 4=X1 5=X2
  int32_t  down;
  int32_t  wheel;
  uint32_t scan_code;
  uint32_t modifiers;
  uint64_t timestamp_us;
} NycdeskInputEvent;
```

---

## 3. 函数表（v1 冻结）

标记：`[spec §6.2]` = 规格原样；`[v1 追加]` = 次版本新增（不改变已冻结签名）。

### 3.1 版本 / 实例

```c
int32_t     nycdesk_abi_version(void);                  // [v1.3 更新] 0x00010003
const char* nycdesk_version(void);                      // [spec §6.2] 静态常量，进程生命周期有效

NycdeskInstance* nycdesk_create(void);                  // [spec §6.2] 失败返回 NULL
void             nycdesk_destroy(NycdeskInstance*);     // [spec §6.2] 幂等，阻塞至线程收敛
```

### 3.2 回调 / 诊断

```c
int32_t     nycdesk_set_event_callback(NycdeskInstance*, NycdeskEventCallback cb, void* ctx);
int32_t     nycdesk_set_input_callback(NycdeskInstance*, NycdeskInputCallback cb, void* ctx);
const char* nycdesk_last_error(NycdeskInstance*);       // 线程私有缓冲，见 §5
/* v1.4 帧状态快照：真实帧尺寸 / 纹理尺寸 / 帧级失败原因（异步回调里读 payload 不安全）。 */
typedef struct NycdeskFrameStatus {
  uint32_t struct_size;      /* 调用方置 sizeof(NycdeskFrameStatus) */
  int32_t  failure_reason;   /* NYCDESK_FRAME_REASON_* */
  uint32_t frame_width;      /* 最近一次成功落帧的真实尺寸；0 = 还没落帧 */
  uint32_t frame_height;
  uint32_t texture_width;    /* 当前共享纹理尺寸 */
  uint32_t texture_height;
} NycdeskFrameStatus;
int32_t nycdesk_frame_status(NycdeskInstance*, NycdeskFrameStatus* out);
int32_t     nycdesk_last_error_code(NycdeskInstance*);  // 与 §4 错误码同值
```

回调可传 `NULL` 注销；注销与 `destroy` 的竞态由 §6 的线程模型界定。

- `nycdesk_last_error`（v1.4 起）返回**线程私有缓冲的副本**：本线程下次调用本函数或
  `destroy` 后失效。不再返回实例内 `std::string::c_str()`（拿到指针后锁已释放，会话线程
  随时重分配 → 调用方读到悬垂内存）。
- `nycdesk_frame_status`（v1.4）：帧状态快照，`struct_size` 必须等于
  `sizeof(NycdeskFrameStatus)`。为什么要这个函数：`FRAME_READY` 的 payload 只在回调期间
  有效，而 Dart 的回调是**异步**派发；异步消费者必须用快照，不能读 payload 指针。

#### 3.2.1 光标状态快照（v1.22）

```c
typedef struct NycdeskCursorState {
  uint32_t struct_size;
  int32_t  enabled;           /* 1 = 应该画本地合成光标（被控端 cursor_baked=false 且已收到可画的形状） */
  int32_t  visible;           /* 1 = 这一条要画；0 = 隐藏 / 形状还没到 / 烘焙着 */
  uint32_t x_norm;            /* 归一坐标 0..10000，相对被控端目标屏 */
  uint32_t y_norm;
  uint32_t shape_id;          /* 内容哈希；0 = 没有形状 */
  uint32_t transform_version; /* 几何版本（与视频帧同一口径） */
  uint32_t display_id;
  int32_t  width;             /* 位图尺寸（桌面物理像素） */
  int32_t  height;
  int32_t  hotspot_x;         /* 热点（桌面物理像素，左上为原点） */
  int32_t  hotspot_y;
  uint32_t pixels_len;        /* 位图字节数（BGRA，width*height*4）；用 nycdesk_cursor_pixels 取 */
  uint64_t revision;          /* 单调计数：变了就重绘（不必逐字段比较） */
} NycdeskCursorState;

int32_t nycdesk_cursor_state(NycdeskInstance* instance, NycdeskCursorState* out);
int32_t nycdesk_cursor_pixels(NycdeskInstance* instance, uint8_t* out,
                              uint32_t capacity, uint32_t* out_len);
```

- 为什么轮询快照而不是事件：光标是 60 Hz 的连续状态，事件回调会把 Dart 侧的异步派发压垮；
  而且「最新一条覆盖上一条」本来就是它的语义（单槽只保留最新，见 `docs/session-channels.md` §4）。
  画不画、画在哪由调用方决定；本结构只回答「现在是哪一条、长什么样」。
- 两条调用分开是为了让「形状没变」这一最常见的情形只花一次状态查询（位图只在 `shape_id`
  真的切换时才拷）。
- 字段只在 `struct_size` 覆盖到时才写（老调用方拿不到新字段，不会读越界）；`struct_size`
  至少要覆盖到 `pixels_len`，否则返回 `NYCDESK_ERR_INVALID_ARGUMENT`。
- `nycdesk_cursor_pixels`：没有可画的形状时返回 `NYCDESK_OK` 且 `*out_len = 0`（不是错误）；
  `out == NULL` 或 `capacity < pixels_len` 时返回 `NYCDESK_ERR_INVALID_ARGUMENT` 并回填
  `*out_len`（不写半张位图，调用方按 `pixels_len` 重试）。

### 3.3 会话（复用 `RunHost` / `RunClient`）

```c
int32_t nycdesk_connect(NycdeskInstance*, const char* endpoint);      // [spec §6.2]
int32_t nycdesk_connect_ex(NycdeskInstance*, const char* host, uint16_t port,
                           const char* code, uint32_t messages,
                           uint32_t timeout_ms);                      // [v1 追加]
int32_t nycdesk_connect_persistent(NycdeskInstance*, const char* host,
                                   uint16_t port, const char* code,
                                   uint32_t timeout_ms);              // [v1.1 追加]
int32_t nycdesk_connect_tls(NycdeskInstance*, const char* host, uint16_t port,
                            const char* code, const char* peer_spki_pin_sha256_hex,
                            uint32_t messages, uint32_t timeout_ms);   // [v1.9 追加]
int32_t nycdesk_connect_persistent_tls(NycdeskInstance*, const char* host, uint16_t port,
                                       const char* code, const char* peer_spki_pin_sha256_hex,
                                       uint32_t timeout_ms);           // [v1.9 追加]
int32_t nycdesk_listen(NycdeskInstance*, const char* bind_addr,
                       uint16_t port, int32_t allow_control);         // [v1 追加；v1.17 起恒拒绝]
int32_t nycdesk_listen_tls(NycdeskInstance*, const char* bind_addr, uint16_t port,
                           int32_t allow_control, const char* pfx_path,
                           const char* pfx_password,
                           const char* required_client_spki_pin_sha256_hex,
                           char* out_spki_pin, uint32_t out_spki_pin_capacity); // [v1.9 追加；v1.17 起恒拒绝]
void    nycdesk_disconnect(NycdeskInstance*);                         // [spec §6.2] 异步
int32_t nycdesk_session_running(NycdeskInstance*);                    // [v1 追加] 1/0
/* v1.3 主控端运行时输入注入：入队一条 session.input，由会话线程泵出并发送。 */
int32_t nycdesk_send_input(NycdeskInstance*, int32_t kind, uint16_t x_norm,
                           uint16_t y_norm, int32_t dx, int32_t dy,
                           int32_t button, int32_t down, int32_t wheel,
                           uint32_t scan_code, uint32_t modifiers);   // [v1.3 追加]
int32_t nycdesk_send_text(NycdeskInstance*, const char* utf8, uint32_t utf8_len,
                          uint32_t replace_len, uint32_t covered_key); // [v1.4 追加；v1.15 加 covered_key]
```

- `nycdesk_connect` 的 `endpoint`：`"host:port"` 或 `"host:port:配对码"`。
  配对码为空 = 不做 SRP 配对；端口缺省/非法返回 `NYCDESK_ERR_INVALID_ARGUMENT`。
- `nycdesk_connect_persistent` 是 v1.1 的可取消常驻模式：worker 循环执行
  `RunClient(count=1)`，每轮之间检查 `nycdesk_disconnect` 置位的 `cancel_requested`。
  首次成功发 `CONNECTED`，之后保持会话线程存活；取消或失败发 `DISCONNECTED`。
  注意：每轮是一次新拨号（既有 runner 无单连接常驻参数），**不是**单连接长流；
  双向视频流/逐帧落纹理仍为 DEFERRED。Dart 侧找不到该符号（老 DLL）时降级到
  `connect_ex`，返回 `NYCDESK_ERR_UNSUPPORTED`。不阻塞。
- `nycdesk_send_input` 是 v1.3 的主控端输入注入：只把一条 `protocol::Input`（字段与
  `session.input` 同口径，坐标 0..10000 归一）投入常驻会话的线程安全队列；seq 由
  native 单调分配，会话线程每拍用 `EncodeInput` 生成**裸 JSON**（不经 `{id,body}` 信封）
  发给 host。仅 `connect_persistent` 会话可用：无会话返回 `NYCDESK_ERR_NOT_FOUND`；
  字段越界（kind/button 枚举、x_norm/y_norm > 10000、wheel 超出 i16、
  scan_code/modifiers 超出 u16）返回 `NYCDESK_ERR_INVALID_ARGUMENT`；队列满时 native
  按安全策略丢弃最旧项（先丢 MouseMove/MouseWheel 等无副作用项，再丢任意 toggle down；
  **绝不丢弃 toggle up**，否则被控端会卡键），函数仍返回 OK。极端情况下整队列只剩 up
  （其 down 早已发出），native 会丢弃最旧 up 并在队列排空后补发一条 `ReleaseAll` 复位。
  与 §3.5 的本地输入采集方向相反，勿混用。
- `nycdesk_send_text`（v1.4）是主控端**文本**注入：把一段已上屏的 UTF-8 走 `session.text`
  发给被控端，native 侧用 `KEYEVENTF_UNICODE` 逐 UTF-16 码元注入（扫描码打不出中文）。
  与 `send_input` 的 seq **各自独立编号**；队列满返回 `NYCDESK_ERR_BUSY` 且**不丢文本**
  （文本没有配对语义，丢一次就是永久缺字）；非法 UTF-8 返回 `NYCDESK_ERR_INVALID_ARGUMENT`。
- `nycdesk_connect_ex` 是显式形式；`messages` 为既有 runner 的消息轮次（0 → 默认 1），
  `timeout_ms` 为 0 → 默认 15000。**它运行的是既有 `RunClient` 一轮会话**
  （拨号 → 可选 SRP 配对 → 消息回声闭环），不是新写的会话逻辑。
- `nycdesk_listen` 运行既有 `RunHost`（`echo_only = 1`，绝不注入本机键鼠）。
  v1 的 `allow_control != 0` 返回 `NYCDESK_ERR_UNSUPPORTED`（平台注入后端尚未接线，
  见 §8 的 DEFERRED 清单），不会静默降级成“看起来有控制”。**v1.17 起 `nycdesk_listen` /
  `nycdesk_listen_tls` 恒拒绝**（`NYCDESK_ERR_UNSUPPORTED`，文案指向 `nycdesk_listen_auth`），
  改用 §3.3.1 的 `nycdesk_listen_auth` / `nycdesk_listen_tls_auth`。
- `nycdesk_disconnect` 只置状态并唤醒等待者，**不 join**；它**不保证**立即中断
  正在阻塞的 dial（既有 runner 无 cancel 参数），因此 `destroy` 的阻塞上限 =
  最近一次 `timeout_ms`。Dart 侧不要把它放在 UI 帧回调里等待。
- 监听端口 0 = 内核分配，真实端口通过 `CONNECTING` 前的 `last_error` 不可得；
  v1 的 UI 不使用 `listen`，联调用 `nycdesk_peer --listen`。

#### 3.3.1 监听认证方式（v1.17）

```c
int32_t nycdesk_listen_auth(NycdeskInstance* instance, const char* bind_addr,
                            uint16_t port, int32_t allow_control,
                            const char* require_code,
                            int32_t allow_unauthenticated);
int32_t nycdesk_listen_tls_auth(
    NycdeskInstance* instance, const char* bind_addr, uint16_t port, int32_t allow_control,
    const char* pfx_path, const char* pfx_password,
    const char* required_client_spki_pin_sha256_hex, char* out_spki_pin,
    uint32_t out_spki_pin_capacity, const char* require_code, int32_t allow_unauthenticated);
```

- v1.17 起**认证方式必须表态**：`require_code` 非空 → 会话前强制 SRP-6a；`require_code` 为空
  且 `allow_unauthenticated != 0` → 明确不认证（启动行打 `auth mode=unauthenticated`，每条会话
  再打一行带 `peer=` 的）；两者都没有 → `NYCDESK_ERR_INVALID_ARGUMENT`，不监听、不建线程。
  **没有默认放行**（2026-12-02 起「空码」不再等于「跳过认证」）。
- 为什么是新增导出而不是给老签名加参数：C ABI 上加参数，用旧头文件编出来的调用方会把
  寄存器/栈上的垃圾当成新参数传进来；一个能开监听的入口读到垃圾指针，后果比「调用失败」
  严重得多。
- 老的 `nycdesk_listen` / `nycdesk_listen_tls` **保留符号但恒拒绝**（`NYCDESK_ERR_UNSUPPORTED`，
  错误文案指向 `nycdesk_listen_auth`）：它们没有「用什么认证」的位置，继续能开监听就等于
  给一个无法表态的入口留了一条不认证的路。`nycdesk_listen_tls_auth` 的其余参数含义同
  `nycdesk_listen_tls`（`pfx_path` 空 = 进程内生成一次性自签证书；`required_client_spki_pin_sha256_hex`
  非空 = 双向认证；`out_spki_pin` 写回本端叶子证书 pin，容量至少 65 字节）。

#### 3.3.2 经信令服务器连接（v1.21）

```c
int32_t nycdesk_connect_via_signaling(NycdeskInstance* instance,
                                      const char* server_host, uint16_t server_port,
                                      const char* pair_code,
                                      const char* server_spki_pin_sha256_hex,
                                      uint32_t timeout_ms);

typedef struct NycdeskSignalingInfo {
  uint32_t struct_size;
  int32_t  used;                   /* 1 = 本次会话经信令服务器解析 */
  int32_t  server_pin_verified;    /* 1 = 信令 TLS 已按 pin 校验通过（0 且 used=1 = 没校验成） */
  uint32_t lookup_ms;              /* 配对码 lookup 的往返毫秒；0 = 没走到/未测 */
  int32_t  channel;                /* NYCDESK_CHANNEL_*：最终走的通道 */
  uint32_t candidates;             /* 服务器给的候选条数 */
  uint32_t candidates_dialable;    /* 其中本机判为值得拨的条数 */
  int32_t  session_pin_from_lookup; /* 1 = 被控端会话证书的 pin 来自服务器 lookup（已严格校验） */
} NycdeskSignalingInfo;

#define NYCDESK_CHANNEL_UNKNOWN 0
#define NYCDESK_CHANNEL_DIRECT 1  /* 直连被控端（含经服务器 lookup 后直连） */
#define NYCDESK_CHANNEL_PUNCH 2   /* UDP 打洞出来的可靠流 */
#define NYCDESK_CHANNEL_RELAY 3   /* 中继（服务器转发） */

int32_t nycdesk_signaling_info(NycdeskInstance* instance, NycdeskSignalingInfo* out);
const char* nycdesk_signaling_server(NycdeskInstance* instance);
const char* nycdesk_signaling_endpoint(NycdeskInstance* instance);
```

- 与 `nycdesk_connect*` 的关系是「地址从哪来」不同：先向信令服务器 lookup 配对码，拿到被控端
  地址（或中继票）再建会话；会话本身仍是同一个 runner。不阻塞。
- `server_spki_pin_sha256_hex` 是信令服务器**中间 CA** 的 SPKI SHA-256（64 位 hex），**必填**：
  没有它就没有服务端身份，而「连不上就不校验」是本项目明令禁止的降级。形状不对在入口就拒。
- 失败分类（`nycdesk_last_error_code` + `nycdesk_last_error` 给一句话）：
  `-11` 服务器证书与 pin 不符；`-5` 连不上信令服务器；`-8` 配对码被拒（码错，或那台被控端
  已不在服务器上——服务端不区分）；`-3` 码有效但被控端没有上报可用地址（刚下线）；`-4`
  服务器没在预算内回话；`-1` 参数缺失/形状不对（含空 pin、空码、地址里带端口）。
- 诊断走 `nycdesk_signaling_info` 快照（`struct_size` 校验；只写调用方声明的那部分）：没有经
  信令的会话（直连）时 `used=0`，其余字段为 0/空。`nycdesk_signaling_server` 返回本次会话的
  信令服务器地址（`host:port`），`nycdesk_signaling_endpoint` 返回最终拨到的被控端地址；
  空串 = 不适用。两者都是线程私有副本，下次同线程调用或 `destroy` 后失效。

#### 3.3.3 信令服务器身份探测（v1.23）

```c
int32_t nycdesk_probe_signaling_pin(const char* server_host, uint16_t server_port,
                                    uint32_t timeout_ms, char* out_pin,
                                    uint32_t out_capacity);
```

- 用途（COL-277）：信令通道按 pin 校验服务端身份，而 pin 只能从服务器界面手抄；这条导出
  握手一次，把服务器**实际出示**的 CA SPKI SHA-256（64 位小写 hex）写进 `out_pin`（容量至少
  65），供「首次连接自动记住身份」（TOFU）用，免去用户手抄 64 位十六进制。
- **不建立会话、不注册、不监听**，连接随即关闭；**不做信任判断**：拿到值之后由界面显示、
  用户确认，再由调用方写进服务器条目。空 pin 走的是 `PeerPinSubject::kNone`（不校验），
  所以这条导出**不得**被当成连接路径复用。
- 同步调用（阻塞至握手完成或超时；`timeout_ms == 0` → 5000ms）。拿不到（超时 / 不是 TLS /
  没给证书）返回负错误码，`out_pin` 保持空串；服务器没有随叶子发送真实签发 CA 时返回
  `NYCDESK_ERR_UNSUPPORTED`（不退化成叶子 pin）。

### 3.4 纹理 / 渲染器

```c
// 实例拥有的“当前纹理”（同一实例同时只允许一个）
int64_t  nycdesk_texture_create(NycdeskInstance*, int32_t w, int32_t h);  // [spec §6.2]
uint64_t nycdesk_texture_shared_handle(NycdeskInstance*);                 // [spec §6.2]
int32_t  nycdesk_texture_resize(NycdeskInstance*, int32_t w, int32_t h);  // [spec §6.2]
void     nycdesk_texture_release(NycdeskInstance*);                       // [spec §6.2]
int32_t  nycdesk_texture_set_engine_id(NycdeskInstance*, int64_t engine_texture_id); // [v1 追加] ABI 保留的 no-op

// 独立渲染器（不绑定实例）
NycdeskRenderer nycdesk_renderer_create(void);                            // [v1 追加]
void            nycdesk_renderer_destroy(NycdeskRenderer);                // [v1 追加]
NycdeskRenderer nycdesk_renderer_create_for_texture(int64_t texture_id);  // [v1 追加]
void            nycdesk_renderer_destroy_for_texture(NycdeskRenderer);    // [v1 追加]
int32_t         nycdesk_renderer_init(NycdeskRenderer, int32_t w, int32_t h);
uint64_t        nycdesk_renderer_shared_handle(NycdeskRenderer);
/* v1.2 测试/开发用模拟帧源：灌一帧确定性 BGRA 到实例纹理并触发 FRAME_READY。 */
int32_t         nycdesk_simulate_frame(NycdeskInstance*, int32_t width, int32_t height);
```

- `texture_create` 内部 `CreateRendererForTexture(token)` + `Init(w,h)`，返回
  **纹理 token**：单调递增、从 1 开始、`<0` 表示错误（值为 §4 错误码）。
- token 是 Dart `Texture(textureId:)` 使用的句柄；它**必须在 Flutter 引擎侧先注册**
  （见 §8：v1 未内置注册器，Dart 侧已接线但屏幕不会出现远端画面）。
- `nycdesk_texture_set_engine_id` 是 **ABI 保留的 no-op**：FFI 不消费引擎纹理 id
  （纹理 token 才是 Dart 侧句柄；引擎 id 由 runner 的 `TextureRegistrar` 注册后直接返回给
  Dart）。保留导出只为兼容旧调用方，恒返回 OK。
- `nycdesk_texture_shared_handle` 返回 **legacy DXGI 共享句柄**（`D3D11_RESOURCE_MISC_SHARED` +
  `IDXGIResource::GetSharedHandle`，**不是** NT 句柄），只在 `texture_create/resize` 返回 Ok
  后有效；`resize` 后旧句柄失效。为什么必须是 legacy：Flutter/ANGLE 的
  `EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE` 用 `ID3D11Device::OpenSharedResource` 打开句柄，
  它打不开 `CreateSharedHandle` 导出的 NT 句柄（`SHARED_NTHANDLE`），引擎会绑定空表面、
  注册返回正 id 却显示黑屏。实现见 `render_win.cpp` 的 `EnsureSharedTexture` 与
  `native_texture_bridge.cpp`。
- 逐帧 `Present` 不在 v1 C ABI 内：帧由原生会话线程直接写入渲染器（FFI 边界不放帧数据，
  符合“帧不得进入 Flutter 图像管线”的纪律）。需要离线灌帧时用 C++ 侧测试探针。

```c
/* v1.14：Linux 的 CPU 上屏取帧（RGBA8888）。Windows 返回 NYCDESK_ERR_UNSUPPORTED。 */
typedef struct NycdeskFrameView {
  uint32_t struct_size;
  uint32_t width;
  uint32_t height;
  uint32_t stride;      /* RGBA8 行字节数 = width * 4 */
  uint64_t sequence;    /* 每次落帧 +1 */
  uint64_t timestamp_us;
} NycdeskFrameView;
int32_t nycdesk_frame_copy(NycdeskInstance*, uint8_t* out, uint32_t capacity, NycdeskFrameView* view);
```

- `nycdesk_frame_copy` 存在的理由只有一条：**Flutter 的 Linux embedder 不暴露外部纹理**
  （没有 `TextureRegistrar` 的像素纹理接口），远端画面在 Linux 上只能走 CPU：
  解码 → NV12→RGBA → Dart 的 `decodeImageFromPixels`。Windows 走共享纹理，调它会得到
  `NYCDESK_ERR_UNSUPPORTED`，这是如实口径而不是"没实现"。
- 语义：`out == NULL || capacity == 0` 只回填 `view`（先问尺寸再分配）；没有帧
  `NYCDESK_ERR_NOT_FOUND`；容量不够 `NYCDESK_ERR_INVALID_ARGUMENT` 但仍回填真实尺寸；
  `sequence` 与调用方上次读到的相同 = 没有新帧，调用方据此跳过上屏。
- 这是**已知偏离**："帧不得经过 Flutter 图像管线"这条纪律在 Linux 上做不到 ——
  没有外部纹理就没有第二条路。Dart 侧用 `RawImage` 直接画 `ui.Image`，不经 Widget 层的
  图片解码缓存（见 `apps/desktop_ui/lib/native/frame_pull.dart`）。

### 3.5 本地输入（控制端采集）

```c
int32_t nycdesk_input_enable(NycdeskInstance*, int32_t enable);  // [spec §6.2]
void    nycdesk_input_release_all(NycdeskInstance*);             // [spec §6.2]
int32_t nycdesk_input_capturing(NycdeskInstance*);               // [v1 追加] 1/0
```

- `input_enable(1)` → `CreateLocalInputSource` + `Start(sink, instance)`；重复 enable 返回
  `NYCDESK_ERR_BUSY`（与 `LocalInputSource::Start` 的 Busy 一致）。
- `input_enable(0)` → `Stop()`（幂等）；`release_all` → `ReleaseAll()`（幂等）。
- 回调线程：Raw Input 采集线程（**非 UI 线程**），见 §6。
- `destroy` 会先 `Stop()` 再释放，未 `release_all` 的按键也会被抬起。

#### 3.5.1 注入统计快照（v1.7 起，v1.8 追加 `rtt_ms`）

```c
int32_t nycdesk_input_stats(NycdeskInstance*, NycdeskInputStats* out);
```

- `NycdeskInputStats` 是**累计计数**快照（applied / dropped_stale / rejected / delivery_errors /
  text_applied / text_rejected / release_all_count），数据来自被控端 `session.input_stats`
  （schema_rev 5 起，host 按 1s 或 20 条节流推送，rejected 类立即推）。
- 为什么是轮询快照而不是事件回调：这条消息本身就是节流推送，状态条 1s 读一次足够；
  而回调只能带一个指针（异步派发后已失效），搬数字反而更绕更险。
- 无会话 / 尚未收到统计 → 全零 + `NYCDESK_OK`（「还没数据」不是错误）。
  老 DLL 没有这条导出 → Dart 侧 `LookupError` 降级，状态条按「暂无数据」显示。
- `rejected` 与 `delivery_errors` 必须分开显示：前者是「拒收」（非法扫描码等），
  后者是「收下了但注入没成功」（UIPI 拦截、桌面切换）。用户看到的都是「点了没反应」，
  只有这两个数能说清卡在哪一段。

- **v1.8（Q2）：`rtt_ms`** —— 输入往返延迟（毫秒，`uint32_t`，0 = 还没测到样本）。
  数据来源是被控端的 `session.input_ack{seq, host_recv_us}`：host 每收到 16 条输入回一条 ack
  （1:16 采样，避免在 120Hz 拖拽下把上行带宽和 host 主循环都吃满），主控端在发出输入时记下
  `seq → 本地时刻`，收到 ack 取差值。所以这是**整条链路**（主控端发送 → 网络 → host 收包）
  的单程延迟近似，不是 RPC 往返。
  为什么用 `uint32_t` 而不是放进那几个 `uint64_t` 计数里：它不是累计量，是瞬时量，
  语义与上面的计数不同；放进计数会让调用方误以为能算增量。
  **`rtt_ms` 只写调用方 `struct_size` 覆盖到的字段**：老调用方传旧 size 时这一项不会被写，
  不会越过它自己分配的缓冲区。读之前必须判 `struct_size >= offsetof(rtt_ms) + sizeof(uint32_t)`；
  读不到或值为 0，状态条显示 `—`（不是「0 ms」）——「还没样本」和「快到 0」是两件事。
  `session.stats.rtt_ms` 这条 schema 字段目前**没有被使用**：没有任何代码构造 `protocol::Stats`，
  延迟一律走 `session.input_ack`。留着它是因为它对端到端统计有意义，等真要用再接线。

#### 3.5.2 锁定态相对位移直送（v1.5）

```c
int32_t nycdesk_input_forward_relative(NycdeskInstance*, int32_t enable);
```

- `enable=1`：启动 Raw Input 采集，把鼠标移动按 `dx/dy` 直接投进发送队列
  （`kind=MouseMove`，`dx/dy` 非 0 → 被控端按相对位移注入，见 `docs/contracts.md` §4.2）。
  **键盘事件在本模式下由 sink 丢弃**：键盘仍走 Flutter 的转发路径（修饰键跟踪、失焦补 up、
  R-05 长按补发），两条通道都发就是双份按键。按键/滚轮也丢弃（Flutter 指针路径照常给出，
  且远端在自己的光标位置点击才是期望行为）。
- 为什么不经 Dart 回调：`NycdeskInputEvent` 的指针只在回调期间有效，而
  `NativeCallable.listener` 是异步派发；直送还省掉一次跨 isolate 派发的抖动。
- 已有采集（调用方自己 `input_enable` 过）时只打开直送，**不接管**其生命周期；
  `enable=0` 幂等，只停本模式启动的采集。
- 无会话时位移直接丢弃（不排队），返回 OK；老的 DLL 没有这条导出 → Dart 侧
  `LookupError` 降级为「不支持鼠标锁定」。
- 光标夹取本身**不在 FFI 里**：屏幕矩形需要窗口原点，只有 runner 有 HWND，
  所以 ClipCursor 落在 `windows/runner/CursorClipBridge`（`nycdesk/cursor_clip` 通道）。

---

### 3.6 manifest 验签原语（v1.11）

```c
int32_t nycdesk_verify_ecdsa_p256(const uint8_t* der_signature, size_t der_signature_len,
                                  const uint8_t* digest32,
                                  const uint8_t* public_key_spki, size_t public_key_spki_len);
```

manifest 签名（`docs/pin-manifest.md` §1.2）的**纯校验**入口。

**为什么这条导出必须在原生**：Dart 的标准库没有 ECDSA 实现（也没有 Ed25519），
Flutter 桌面端要么引第三方加密库（违反「不许新增第三方加密库」），要么手写点运算
（违反「不许手写密码学」）。Windows 侧 P-256 验签是系统 API（CNG），所以验签落在这一层。

**边界：只做数学与编码规则，不做任何策略判断。** 这条边界是刻意的：

| 在原生做 | 在 Dart 做（使用信任的那一侧） |
|---|---|
| ECDSA P-256 验签（CNG） | 选哪把公钥（`signing_key_id` → KeySet） |
| DER 最小长度编码检查 | 作废表 / 最低可接受版本 |
| 低 S 强制（`s <= n/2`） | 时间窗、`schema` 与字段表校验 |
| 摘要长度与公钥形态校验 | 回退链（候选 → 上次已验证副本 → 内置） |

参数语义：

- `der_signature`：X.509/JCA 口径的 `SEQUENCE { r, s }`，必须是**最小长度编码**且 **低 S**。
- `digest32`：**已经算好的** 32 字节 SHA-256——本入口不碰消息，也不决定用哪种哈希。
- `public_key_spki`：DER `SubjectPublicKeyInfo`。契约只接受 **P-256 + 未压缩点**
  （91 字节、固定 DER 前缀）；其他形态返回 `INVALID_ARGUMENT`，不做"尽力而为"的解析
  （原因见下）。

返回三态：

| 返回 | 含义 |
|---|---|
| `NYCDESK_OK` | 签名对这份摘要有效 |
| `NYCDESK_ERR_AUTH` (-8) | 签名不通过：签名值不符、DER 非法、高 S |
| `NYCDESK_ERR_INVALID_ARGUMENT` (-1) | 参数或公钥不可用：空指针、长度不对、曲线/点形态不符 |

**高 S 由原生拒**（实测记录）：`BCryptVerifySignature` 自己**接受**高 S——同一签名的
`(r, s)` 与 `(r, n-s)` 在数学上都成立。所以低 S 由本入口在调用 CNG **之前**判掉，
单测 `native/win_media/tests/ecdsa_verify_test.cpp` 同时打印两侧结论
（当前实测：`cng_high_s=accept gate_high_s=reject`）。这条结论不能靠假设：CNG 的实现
换了，这个用例会立刻红。

**为什么按固定前缀匹配 SPKI 而不是通用 ASN.1 解析**：实测
`CryptDecodeObjectEx(X509_PUBLIC_KEY_INFO)` 对 91 字节的 ECC SPKI 返回
`0x8009310B`（`CRYPT_E_ASN1_BADTAG`）——CryptoAPI 的公钥信息解码对 ECC 的支持不可依赖。
契约只接受一种公钥形态，于是"解析"退化成可以逐字节断言的匹配：不匹配即
`INVALID_ARGUMENT`，不猜、不尽力。

**老 DLL 没有这条导出时的 Dart 行为（硬要求）**：`LookupError` 必须映射成
「本机无法验签」并走**无 manifest 的降级路径**（显式提示 + 明确记录的降级原因），
**绝不允许**把 `LookupError` 当成验签通过——那等于给"老 DLL"开了一个跳过信任判定的后门。
这条与 §3.3 的 `_plaintextReason`、§7 的降级可见性是同一条纪律。

---

### 3.7 会话建立信号（v1.13）

```c
/* 1 = 通道已 Open 且（配置了配对码时）SRP 已通过；0 = 还没到那一步。 */
NYCDESK_FFI_API int32_t nycdesk_session_established(NycdeskInstance* instance);
```

**为什么需要它（COL-77）**：`nycdesk_session_running` 在**拨号之前**就置 1，而失败要等
SRP 超时（10s）才收敛。桌面壳拿「线程在跑」当「已连接」，于是配对码错了也先显示
「已连接」，失败只落在日志里。这个导出只在成功路径置 1：`RunVideoClient` 等到通道
Open（且 SRP 已过）之后回调 `ClientConfig::on_session_ready`，FFI 把它落成原子量。

语义边界：
* 新会话开始时清零；失败、断开（`nycdesk_disconnect`）、会话线程收尾都保持/回到 0。
* **不**表示"画面已经在出帧"（那要看 `FRAME_READY`），只表示"链路与身份握手都过了"。
* 老 DLL 没有这条导出：Dart 绑定拿到 `null`，网关退回旧的"固定宽限期"判据并在日志里
  写明这件事——绝不把"不知道"当成"已建立"。

### 3.7b 对端指纹（v1.19）

```c
/* 写 64 位小写 hex + NUL 到 out_pin（容量至少 65）。 */
NYCDESK_FFI_API int32_t nycdesk_peer_pin(NycdeskInstance* instance, char* out_pin,
                                        uint32_t out_capacity);
```

**成功时** = 握手内部实际校验过的那个身份（配了 pin 时就是那条 pin，没配时是对端自报的）；
**失败时** = 最后一次握手中对端实际出示的指纹。失败路径的值是这条导出存在的主要理由：
错的会话 pin 唯一的处置办法是把配置改成"对面实际是谁"，而这句话只存在于握手内部
（NYCD-118 之前 `DialTls` 失败即销毁流，上层只能报一句"连不上"）。

语义边界：
* 本次会话还没观察到对端证书（线程没起、TCP 都没通）→ `NYCDESK_ERR_NOT_FOUND`；
* 容量不足 → `NYCDESK_ERR_INVALID_ARGUMENT`（**不截断**：半条指纹比没有更误导）；
* 新会话开始时清零，只读、可在任意线程调用；
* 老 DLL 没有这条导出 → Dart 绑定 `peerPin` 拿到 `null`（与"本次会话还没观察到对端证书"同形）。
  桌面壳不再退回"先握一次手取叶子"的旧办法：空 pin 会话拿不到指纹就断开并报
  `kSessionPeerPinMissingMessage`（请升级 `nycdesk_ffi.dll` ≥ v1.19）；错 pin 时拿不到
  "对面现在是谁"也只提示升级 DLL，不自动更新身份。

### 3.7c 摄像头（v1.20）

```c
int32_t  nycdesk_camera_available(NycdeskInstance* instance);
int32_t  nycdesk_camera_start(NycdeskInstance* instance, const char* camera_id,
                              int32_t width, int32_t height, int32_t fps, int32_t kbps);
int32_t  nycdesk_camera_stop(NycdeskInstance* instance);
int32_t  nycdesk_camera_status(NycdeskInstance* instance, NycdeskCameraStatus* out);
const char* nycdesk_camera_message(NycdeskInstance* instance);
int64_t  nycdesk_camera_texture_create(NycdeskInstance* instance, int32_t width, int32_t height);
uint64_t nycdesk_camera_texture_shared_handle(NycdeskInstance* instance);
void     nycdesk_camera_texture_release(NycdeskInstance* instance);
```

`start` / `stop` **只入队**：真正的 `session.camera_start` / `session.camera_stop` 由会话线程
在下一拍发出（与 `nycdesk_select_display` 同一条纪律，UI 线程不碰通道）。因此
`start` 返回 `NYCDESK_OK` 只表示"请求已排好"，起流结果只经 `CAMERA_STATE` 事件回报：

| state | 含义 | 界面处置 |
|---|---|---|
| `STARTING` (1) | 请求已发出，等对端判定 | 显示"正在启动" |
| `STREAMING` (2) | 对端在推 `stream_id=1` | 建/复用摄像头纹理，`CAMERA_FRAME_READY` 每帧一条 |
| `DENIED` (3) | 对端未授权（`--allow-camera`） | **不重试**：重试同一请求不会变对 |
| `ERROR` (4) | 无设备 / 被占用 / 枚举失败 | 可以再试一次 |
| `OFF` (0) | 没起流或被控端已确认停止 | 回到"可以打开" |

语义边界：
* `nycdesk_camera_available` = 常驻会话在跑 **且** 本 DLL 有这组导出；0 时界面不显示入口。
* `start` 的宽/高/帧率非正或超过 `uint16` → `NYCDESK_ERR_INVALID_ARGUMENT`（**不截断**：
  截断后界面显示的值会对不上对端实际在推的流）。
* 一次性会话（`nycdesk_connect` / `_ex`）没有摄像头通道 → `NYCDESK_ERR_UNSUPPORTED`。
* 摄像头纹理与桌面纹理是**两块**资源：共用一个渲染器时两路帧互相覆盖，
  表现为"摄像头画面跳帧"（桌面 60fps 会盖掉 15fps 的那一路）。
* 老 DLL 没有这组导出 → Dart 绑定整组降级为 null（`supportsCamera` 为 false）。
* v1.31：`NycdeskCameraStatus.occluded`（0/1）表示对端画面是否被遮挡（硬件隐私开关/
  挡板/合盖）。宿主在遮挡状态变化时发一条 `state=Streaming` 的 `camera_state` 带上
  `occluded`；主控端据此在摄像头窗口显示提示，解除后自动消失。老 DLL 没有该字段时
  按未遮挡解释（`struct_size` 校验拒绝旧布局，不会越界写）。

### 3.8 多屏目标选择（v1.12）

```c
int32_t nycdesk_select_display(NycdeskInstance* instance, uint32_t display_id);
```

选择**输入**的目标显示器：0 = 主屏，其余取对端屏表里的 id（`signaling.lookup_reply.device.displays`）。

**为什么切屏是会话级状态而不是每条输入一个参数**：归一坐标是相对一块屏算的，一次会话里
同一时刻只可能看着一块屏。让「移动」「按键」「滚轮」各自带一个 id，迟早出现「移动在副屏、
点击在主屏」这种只有多屏机器上才现形的错位；一个会话级的选中值没有第二个真值源。

**本函数做两件事，缺一不可**：

1. 此后 `nycdesk_send_input` 投出的每条 `session.input` 都带这个 `display_id`；
2. 会话线程发一条 `session.start(display_id)`，请被控端把**采集目标**换过去。

只做第 1 步就够了吗？不够。只改输入的 `display_id` 会把点击投到一块**画面里看不见**的屏上：
用户看不到自己点到哪，比不切换更糟。只做第 2 步也不行：坐标仍按旧屏解释。所以两者绑定在
同一个导出里，调用方无法只做一半。

| 返回 | 含义 |
|---|---|
| `NYCDESK_OK` | 已记录选择；切屏请求交给会话线程（队列里只保留最新一次） |
| `NYCDESK_ERR_NO_INSTANCE` (-10) | 实例为空 |
| `NYCDESK_ERR_NOT_FOUND` (-3) | 会话未运行，或该会话不是常驻会话（没有输入队列） |
| `NYCDESK_ERR_INVALID_ARGUMENT` (-1) | `display_id > 0xFFFF`：媒体头的 `display_id` 是 u16，超了在线上表达不出来 |

**屏表的来源（v1.12 已接）**：`nycdesk_displays`（见下）返回被控端在 `session.start` 里
回报的屏表（schema_rev 10，`protocol/schema/protocol.toml`）。常驻会话建立后由会话线程
自动发一条 `session.start(display_id=0)`，被控端据此回一条带屏表的 START —— 这是**直连**
路径（桌面壳不经信令）唯一能拿到屏表的途径。屏表为空（老被控端 / 单屏）时界面不显示
选择入口，与多屏支持之前逐字节一致。

```c
int32_t nycdesk_displays(NycdeskInstance* instance, NycdeskDisplayInfo* out,
                         uint32_t capacity, uint32_t* count);
```

两段式快照：`*count` 总是写回**真实行数**（可能大于 `capacity`），只写前
`min(capacity, 真实行数)` 行；调用方先 `capacity=0` 问长度，再按长度分配。这样「屏表在
两问之间变了」只会少写几行，不会越界。`out==NULL && capacity>0` 或 `count==NULL` →
`INVALID_ARGUMENT`。

**永不因「没有屏表」返回错误**：空表是合法状态（单屏 / 老被控端 / 会话未建立），调用方
不需要为它分支。`NycdeskDisplayInfo.primary` 由原生按「虚拟桌面原点 (0,0)」算出来，
wire 上没有这个字段——**主屏判定 = 虚拟桌面原点**是三端共同的约定，不是遗漏。

### 3.9 文件互传（v1.16，v1.26 暂停/继续，v1.28 双向补齐）

```c
/* 事件 8/9/10 的 payload = 4 字节小端 transfer id；字节数/名字/路径在快照里取。 */
#define NYCDESK_TRANSFER_NONE 0
#define NYCDESK_TRANSFER_SENT 1
#define NYCDESK_TRANSFER_RECEIVED 2
#define NYCDESK_TRANSFER_FAILED 3
#define NYCDESK_TRANSFER_DECLINED 4
#define NYCDESK_TRANSFER_CANCELLED 5

typedef struct NycdeskTransferInfo {
  uint32_t struct_size;
  uint32_t id;
  int32_t  event;       /* NYCDESK_EVENT_FILE_* */
  int32_t  outcome;     /* NYCDESK_TRANSFER_* */
  int32_t  outgoing;
  uint64_t total;
  uint64_t transferred;
  /* v1.26（schema_rev 33）：当前速率（字节/秒；0 = 未知或暂停）与暂停态。 */
  uint64_t rate_bps;
  int32_t  paused;
} NycdeskTransferInfo;

int32_t nycdesk_transfer_available(NycdeskInstance* instance);
int32_t nycdesk_transfer_send(NycdeskInstance* instance, const char* path, uint32_t* out_id);
/* v1.28：上传到被控端指定目录（file_offer.target_dir）并可指定落盘文件名。 */
int32_t nycdesk_transfer_send_to(NycdeskInstance* instance, const char* path,
                                 const char* target_dir, const char* name, uint32_t* out_id);
/* v1.28：请求被控端把远端文件推给本端（session.file_get）。 */
int32_t nycdesk_file_get(NycdeskInstance* instance, const char* path, uint64_t offset);
int32_t nycdesk_transfer_accept(NycdeskInstance* instance, uint32_t id, const char* directory);
int32_t nycdesk_transfer_reject(NycdeskInstance* instance, uint32_t id);
int32_t nycdesk_transfer_cancel(NycdeskInstance* instance, uint32_t id);
int32_t nycdesk_transfer_pause(NycdeskInstance* instance, uint32_t id);
int32_t nycdesk_transfer_resume(NycdeskInstance* instance, uint32_t id);
int32_t nycdesk_transfer_snapshot(NycdeskInstance* instance, NycdeskTransferInfo* out);
const char* nycdesk_transfer_name(NycdeskInstance* instance);
const char* nycdesk_transfer_peer(NycdeskInstance* instance);
const char* nycdesk_transfer_path(NycdeskInstance* instance);
const char* nycdesk_transfer_detail(NycdeskInstance* instance);
```

- `nycdesk_transfer_available` = 常驻会话 + 会话线程在跑；0 时界面禁用入口，而不是给一个
  按下去永远失败的按钮。
- `send` / `accept` / `reject` / `cancel` **只入队**，真正的网络动作在会话线程；结果经
  `FILE_*` 事件回来。`accept` 的 `directory` 是用户选的落盘**目录**（重名自动加 `" (1)"`）；
  `reject` 立刻回 `file_reject`，对端当场停发，不留 `.part`。
- **v1.26 暂停/继续**：`nycdesk_transfer_pause` / `nycdesk_transfer_resume` 只支持**独立文件
  通道**上的任务（schema_rev 33）。暂停 = 本端停止发块、保留 `.part`；对端界面同步显示
  「已暂停」（`file_task_control`）。返回 `NYCDESK_ERR_UNSUPPORTED` = 这条任务在会话内文件族
  上（没有暂停语义），调用方应当把按钮隐藏而不是显示一个按下去没反应的控件。
- `NycdeskTransferInfo` 末尾的 `rate_bps` / `paused` 是 v1.26 追加字段：`struct_size` 校验会
  拒绝旧布局，不会越界写；只有独立文件通道会填它们，会话内文件族的进度回调只给字节数，
  界面按「没有速率」显示。
- `nycdesk_transfer_snapshot` 取最近一次传输事件的快照；`_name` / `_peer` / `_path` / `_detail`
  是快照里的字符串（文件名 / 来源设备 / 落盘路径 / 失败原文），线程私有副本，下次同线程调用
  或 `destroy` 后失效。`FILE_RESULT` 之后读 `outcome`；失败原因原文在 `_detail`（Dart 侧按
  白名单分类，原生不猜）。
- **v1.28 上传到指定目录**：`nycdesk_transfer_send_to` 的 `target_dir` 是相对被控端允许的根
  的路径（`/` 分隔；空串 = 被控端默认接收目录，`.` = 根）；被控端用与 `file_list` 相同的根
  校验（拒 `..` 逃逸与符号链接跳出），越界回 `file_reject`。`name` 是落盘文件名（仅基名；
  空串 = 用 `path` 的基名）：冲突策略选了「重命名」时由调用方给出新名字 —— 接收端遇到同名
  只会自动加序号，不会覆盖，靠它才能落到用户看到的名字。与 `nycdesk_transfer_send` 一样
  只入队，`out_id` 回填本次传输 id（与 `FILE_*` 事件同一个）。
- **v1.28 从被控端取文件**：`nycdesk_file_get` 发 `session.file_get`（`path` 相对被控端允许
  的根，`offset` 是接收端已有的字节数，0 = 从头）。成功时被控端回 `file_offer`，本端收到
  `NYCDESK_EVENT_FILE_INCOMING`（`id` 与这次 `file_get` 请求同一个），调用方再用
  `nycdesk_transfer_accept(id, directory)` 落到本机目录；失败时经 `NYCDESK_EVENT_FILE_RESULT`
  （`outcome=FAILED`，`detail` 带 `FILE_*` 错误码）回来。只入队；返回 `NYCDESK_OK` 表示请求
  已排队。

### 3.10 文件管理写操作（v1.24）

```c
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

#define NYCDESK_FILE_CONFLICT_FAIL 0
#define NYCDESK_FILE_CONFLICT_OVERWRITE 1
#define NYCDESK_FILE_CONFLICT_SKIP 2
#define NYCDESK_FILE_CONFLICT_RENAME 3
#define NYCDESK_FILE_DELETE_RECURSIVE 1

int32_t nycdesk_file_available(NycdeskInstance* instance);
int32_t nycdesk_file_list(NycdeskInstance* instance, const char* path, const char* page_token);
int32_t nycdesk_file_mkdir(NycdeskInstance* instance, const char* path, int32_t parents);
int32_t nycdesk_file_delete(NycdeskInstance* instance, const char* path, int32_t flags);
int32_t nycdesk_file_move(NycdeskInstance* instance, const char* from, const char* to);
int32_t nycdesk_file_rename(NycdeskInstance* instance, const char* path, const char* name);
int32_t nycdesk_file_stat(NycdeskInstance* instance, const char* const* paths, uint32_t count);
int32_t nycdesk_file_copy(NycdeskInstance* instance, const char* copy_id,
                          const char* const* sources, uint32_t count,
                          const char* dest_dir, int32_t recursive, int32_t conflict);
int32_t nycdesk_file_op_kind(NycdeskInstance* instance);
const char* nycdesk_file_op_json(NycdeskInstance* instance);
```

- 每次应答/进度/结束发一条 `NYCDESK_EVENT_FILE_OP`，payload = 4 字节小端事件类型
  （`NYCDESK_FILE_OP_*`）。消息原文从 `nycdesk_file_op_json` 取，Dart 用生成 codec 解码——
  原生不在这里再抄一份字段表。事件顺序与线上一致；复制的三类事件用 `copy_id` 认领。
- 所有写操作**只入队**，真正的网络动作在会话线程；返回 `NYCDESK_OK` 表示已排队。
  `nycdesk_file_available` = 常驻会话 + 会话线程在跑；0 = 现在发不了。
- `nycdesk_file_stat` 的 `paths` 是 `count` 个 UTF-8 字符串（最多 4096 条）；`nycdesk_file_copy`
  的 `copy_id` 由调用方生成（UUID），进度/结束事件回显它；`conflict` 取
  `NYCDESK_FILE_CONFLICT_*`（零值 `FAIL` = 绝不覆盖）；`nycdesk_file_delete` 的 `flags` 取
  `NYCDESK_FILE_DELETE_RECURSIVE`。
- `nycdesk_file_op_kind` 返回最近一条文件管理事件的类型（没有事件时为 -1）；
  `nycdesk_file_op_json` 返回最近一条消息的 JSON（UTF-8，线程私有副本，下一次同线程调用后
  失效）。

### 3.11 声音与静音（v1.22，v1.30 指定源）

```c
#define NYCDESK_EVENT_AUDIO_STATE 13
#define NYCDESK_EVENT_HOST_AUDIO_STATE 14

#define NYCDESK_AUDIO_STATE_OFF 0
#define NYCDESK_AUDIO_STATE_STARTING 1
#define NYCDESK_AUDIO_STATE_STREAMING 2
#define NYCDESK_AUDIO_STATE_DENIED 3
#define NYCDESK_AUDIO_STATE_ERROR 4

#define NYCDESK_AUDIO_ERR_NONE 0
#define NYCDESK_AUDIO_ERR_NO_DEVICE 1
#define NYCDESK_AUDIO_ERR_BUSY 2
#define NYCDESK_AUDIO_ERR_DENIED 3
#define NYCDESK_AUDIO_ERR_FAILED 4
#define NYCDESK_AUDIO_ERR_UNSUPPORTED 5

#define NYCDESK_HOST_AUDIO_ERR_NONE 0
#define NYCDESK_HOST_AUDIO_ERR_UNSUPPORTED 1
#define NYCDESK_HOST_AUDIO_ERR_FAILED 2

typedef struct NycdeskAudioStatus {
  uint32_t struct_size;
  int32_t  state;      /* NYCDESK_AUDIO_STATE_* */
  int32_t  error_code; /* NYCDESK_AUDIO_ERR_* */
} NycdeskAudioStatus;

typedef struct NycdeskHostAudioStatus {
  uint32_t struct_size;
  int32_t  have_state; /* 1 = 收到过 host_audio_state */
  int32_t  ok;         /* 最近一次动作是否执行成功 */
  int32_t  muted;      /* 被控端默认输出设备此刻是否静音（真实值） */
  int32_t  error_code; /* NYCDESK_HOST_AUDIO_ERR_* */
} NycdeskHostAudioStatus;

int32_t nycdesk_audio_available(NycdeskInstance* instance);
int32_t nycdesk_audio_start(NycdeskInstance* instance, const char* audio_id, int32_t kbps);
/* v1.30：请求开声音并指定源（只入队）。source：0 = 麦克风（与 nycdesk_audio_start 同义）；
   1 = 扬声器 loopback——采被控端正在播放的声音转发给主控端（NYCD-433 任务 B PR-2）。
   audio_id 为空 = 该类型的系统默认设备。结果同样经 AUDIO_STATE 事件回来。
   老 DLL 没有这条导出：绑定只显示麦克风设备（audio_list 里 endpoint=render 的项不显示）。 */
int32_t nycdesk_audio_start_ex(NycdeskInstance* instance, const char* audio_id, int32_t kbps,
                               int32_t source);
int32_t nycdesk_audio_stop(NycdeskInstance* instance);
int32_t nycdesk_audio_status(NycdeskInstance* instance, NycdeskAudioStatus* out);
const char* nycdesk_audio_message(NycdeskInstance* instance);
int32_t nycdesk_host_audio_available(NycdeskInstance* instance);
int32_t nycdesk_host_audio_set_mute(NycdeskInstance* instance, int32_t muted);
int32_t nycdesk_host_audio_status(NycdeskInstance* instance, NycdeskHostAudioStatus* out);
const char* nycdesk_host_audio_message(NycdeskInstance* instance);
```

- 两件事必须分开，这是本节的唯一要点：**声音** = 被控端麦克风收音 → 本端 AAC-LC 解码 →
  本机扬声器播放（`session.audio_*`）；**静音** = 被控端**本机扬声器**的开关
  （`session.host_audio*`）——远端静音。用户说「静音」时指的是后者：关掉本端播放不会让对面
  房间安静下来。
- `nycdesk_audio_available` = 常驻会话在跑 + 本构建有播放后端；0 = 界面不显示声音开关（宁可
  没有入口，也不要一个按下去永远静默的按钮）。`nycdesk_host_audio_available` 是**另一个**
  判据：本端没有播放设备照样可以请对端静音。
- `start` / `stop` / `set_mute` **只入队**；结果经 `AUDIO_STATE` / `HOST_AUDIO_STATE` 事件回来。
  `audio_id` 为空 = 让被控端用系统默认麦克风；`kbps` 为 0 = 协议默认。关声音不等于静音：
  它只是不再听被控端的麦克风。
- 静音按钮**不得**在调用 `set_mute` 时乐观置位：真实状态经 `HOST_AUDIO_STATE` 回来，否则一次
  失败之后按钮与被控端长期相反。`have_state=0` 表示还没收到过被控端的真实状态——界面此时
  必须显示「未知」而不是默认的「未静音」（后者是猜的）。
- 状态快照：没有音频会话时返回全零（`state=OFF`），不返回错误；`struct_size` 校验只写调用方
  声明的那部分。`nycdesk_audio_message` / `nycdesk_host_audio_message` 是最近一次状态/失败
  原因的说明文字（空串 = 没有说明），线程私有副本，下次同线程调用或 `destroy` 后失效。

### 3.12 剪贴板延迟渲染（v1.27）

```c
#define NYCDESK_EVENT_CLIPBOARD_STATE 16

#define NYCDESK_CLIPBOARD_FORMAT_TEXT 0x1u
#define NYCDESK_CLIPBOARD_FORMAT_PNG 0x2u
#define NYCDESK_CLIPBOARD_FORMAT_DIB 0x4u
#define NYCDESK_CLIPBOARD_FORMAT_FILES 0x8u

typedef struct NycdeskClipboardStatus {
  uint32_t struct_size;
  int32_t  local_available;      /* 1 = 本端剪贴板后端可用（Linux 本版为 0） */
  int32_t  has_remote;           /* 1 = 对端通知过（0 = 对端没开剪贴板或还没复制过） */
  uint32_t remote_seq;           /* 对端那一版的序号 */
  uint32_t remote_formats;       /* NYCDESK_CLIPBOARD_FORMAT_* 的位或 */
  int32_t  remote_sensitive;     /* 1 = 源应用标记为敏感（密码管理器）；界面必须显式提示 */
  int32_t  pending_ready;        /* 1 = 已拉到内容，可以 apply */
  uint32_t assembling_total;     /* 正在收的那一份的总字节数（0 = 没有在收） */
  uint32_t assembling_received;  /* 已收字节数 */
  uint32_t applied_seq;          /* 最近一次成功写进本机剪贴板的版本（0 = 还没写过） */
} NycdeskClipboardStatus;

int32_t nycdesk_clipboard_available(NycdeskInstance* instance);
int32_t nycdesk_clipboard_status(NycdeskInstance* instance, NycdeskClipboardStatus* out);
int32_t nycdesk_clipboard_fetch(NycdeskInstance* instance, int32_t format);
int32_t nycdesk_clipboard_apply(NycdeskInstance* instance);
int32_t nycdesk_clipboard_push(NycdeskInstance* instance);
const char* nycdesk_clipboard_hint(NycdeskInstance* instance);
const char* nycdesk_clipboard_detail(NycdeskInstance* instance);
```

- 延迟渲染：对端复制东西时本端只收到「有什么」（格式 + 尺寸提示），**内容不传**。用户点
  「粘贴到本机」时才 `fetch` 一次，拉完再 `apply` 写进本机剪贴板。为什么拆成两个动作：合成
  一个之后点一下就等于「把对端剪贴板覆盖到本机」，而用户可能只是想看看那是什么；两条失败
  路径（对端内容变了 / 本端剪贴板被占用）要说的也不是同一句话。
- `nycdesk_clipboard_available` = 常驻会话在跑；0 = 界面不显示剪贴板入口。
  `nycdesk_clipboard_status` 没有会话时返回全零，不返回错误。
- `fetch` / `apply` / `push` **只入队**；结果经 `CLIPBOARD_STATE` 事件回来（payload = 4 字节
  小端 `remote_seq`，0 = 对端还没有内容；Dart 侧按它去重）。`fetch` 的 `format` 取
  `NYCDESK_CLIPBOARD_FORMAT_*` 的**位号**（0=Text 1=Png 2=Dib 3=Files），不是位掩码；之后
  `pending_ready=1` 才能 `apply`。`apply` 对 Files 格式返回 `NYCDESK_ERR_UNSUPPORTED`：文件要
  逐条 `file_get` 落盘，不走剪贴板。
- `nycdesk_clipboard_hint` 是对端剪贴板的人类可读提示（「文本 1.2 KB」/「图片 1920x1080」/
  「3 个文件」；空串 = 对端没有内容）；`nycdesk_clipboard_detail` 是最近一次动作的结果/失败
  原因（**不含内容**；空串 = 还没做过动作）。两者都是线程私有副本，下次同线程调用或
  `destroy` 后失效。

### 3.14 隐私屏（v1.32，schema_rev 12；v1.33 补强，schema_rev 38）

```c
#define NYCDESK_EVENT_PRIVACY_SCREEN_STATE 17

#define NYCDESK_PRIVACY_ERR_NONE 0
#define NYCDESK_PRIVACY_ERR_UNSUPPORTED 1 /* CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED */
#define NYCDESK_PRIVACY_ERR_FAILED 2      /* INTERNAL / 其它：看 message */

typedef struct NycdeskPrivacyScreenStatus {
  uint32_t struct_size;
  int32_t  have_state;        /* 1 = 收到过 privacy_screen_ack */
  int32_t  ok;                /* 最近一次 ack 是否成功 */
  int32_t  enabled;           /* 遮罩实际状态（以 ack 为准，不是回显请求） */
  int32_t  capture_excluded;  /* 1 = 遮罩已从捕获排除（远端画面正常）；0 且 enabled=1 = 降级 */
  int32_t  error_code;        /* NYCDESK_PRIVACY_ERR_* */
  uint32_t seq;               /* 最近一次 ack 回显的请求序号 */
  int32_t  pending;           /* 1 = 请求已登记/已发出、在等 ack */
  int32_t  input_blocked;     /* v1.33：本地键鼠是否实际被禁用（以 ack 为准） */
} NycdeskPrivacyScreenStatus;

int32_t nycdesk_privacy_screen_available(NycdeskInstance* instance);
int32_t nycdesk_privacy_screen_set(NycdeskInstance* instance, int32_t enabled);
int32_t nycdesk_privacy_screen_set_ex(NycdeskInstance* instance, int32_t enabled,
                                      int32_t block_input);
int32_t nycdesk_privacy_screen_status(NycdeskInstance* instance,
                                      NycdeskPrivacyScreenStatus* out);
const char* nycdesk_privacy_screen_message(NycdeskInstance* instance);
```

- 被控端本机屏幕全黑、远端画面不受影响（`capture_excluded=1`）。宿主侧遮罩是点击穿透、
  不抢焦点、不进 Alt+Tab 的全屏黑窗，本机软件照常运行。
- `nycdesk_privacy_screen_available` = 常驻会话在跑 + 本构建有这条通道；0 = 界面不显示开关
  （宁可没有入口，也不要一个按下去永远失败的按钮）。
- `nycdesk_privacy_screen_set` **只入队**；界面**不得**在这里改按钮状态：真实状态经
  `PRIVACY_SCREEN_STATE` 事件回来。`enabled` 是目标状态（true = 显示遮罩，false = 撤掉），
  同值重发幂等由宿主保证。老行为：`block_input=false`（只遮罩）。
- `nycdesk_privacy_screen_set_ex`（v1.33）另带 `block_input`：true = 同时禁用被控端本地键鼠
  （只吞本地物理输入，远程 SendInput 注入照常放行；`enabled=false` 时一律撤钩子）。
  **新增导出而不是改旧签名**：老 DLL 有同名导出，加参数没法用符号缺失探测能力，旧调用方会
  把寄存器/栈上的垃圾当 `block_input` 传进来；`_ex` 缺符号时，`block_input=false` 退回老 set，
  `block_input=true` 返回 `NYCDESK_ERR_UNSUPPORTED`（不静默降级成只遮罩），Dart 绑定用
  `privacyScreenInputBlockSupported` 区分并提示「需要更新桌面组件」。
- `input_blocked` 是**实际**状态（钩子装没装上），不是回显请求：钩子可能因权限/策略装不上，
  界面必须按 ack 显示。逃生口：Ctrl+Alt+Del（SAS）由系统直接送到 Winlogon 安全桌面，
  低级钩子不跨桌面，拦不了 —— 这是天然逃生口。局限：Raw Input / 驱动级输入可能绕过钩子；
  触摸/笔转鼠标事件是否带 INJECTED 标志需真机验证。
- 主控端 UI（NYCD-468）：隐私屏行旁有「禁用本地键鼠」（默认开，请求带 `block_input=true`，
  状态按本快照的 `input_blocked` 显示）与「隐私屏时静音被控端」（默认开，走已有
  `nycdesk_host_audio_set_muted` 导出，无新增导出）两个开关；联动语义见
  `docs/session-channels.md` §5.7.1。
- 降级必须与成功/失败分开：`ok=1, enabled=1, capture_excluded=0` 表示遮罩在但没能从捕获
  排除 —— 远端也会黑，界面要显示「隐私屏·降级（远端也会黑）」，不能报成成功。
- 失败时保持原状态（`enabled` / `input_blocked` 仍是远端实际状态），原因在 `error_code` /
  `message`；`nycdesk_privacy_screen_message` 是最近一次失败/降级说明（空串 = 没有说明），
  线程私有副本，下次同线程调用或 `destroy` 后失效。
- 状态快照：没有会话时返回全零，不返回错误；`struct_size` 校验只写调用方声明的那部分
  （`seq` / `pending` / `input_blocked` 是尾部追加字段，旧调用方传旧 size 时不会被写）。
- 自定义隐私画面（schema_rev 38，被控端本地配置）：`host-settings.json` 的 `privacy_text` /
  `privacy_image`（PNG/JPG 本地路径）或宿主 CLI `--privacy-text` / `--privacy-image` 覆盖；
  有图片优先居中按比例绘制，无图片有文本绘制多行文本，都没有 = 默认纯黑（无文字）；图片加载失败
  保持纯黑并打一行日志。只读本地文件，不做网络拉取。


### 3.15 锁屏远端（v1.34，schema_rev 12/13/32）

```c
#define NYCDESK_EVENT_LOCK_SCREEN_STATE 18
#define NYCDESK_EVENT_LOCK_STATE 19

#define NYCDESK_LOCK_ERR_NONE 0
#define NYCDESK_LOCK_ERR_UNSUPPORTED 1 /* CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED */
#define NYCDESK_LOCK_ERR_FAILED 2      /* INTERNAL / 其它：看 message 与 lock_error */

#define NYCDESK_LOCK_SHARE_STOPPED 0
#define NYCDESK_LOCK_SHARE_SHARING 1
#define NYCDESK_LOCK_SHARE_FAILED 2

#define NYCDESK_LOCK_SHARE_REASON_OK 0
#define NYCDESK_LOCK_SHARE_REASON_SERVICE_UNAVAILABLE 1
#define NYCDESK_LOCK_SHARE_REASON_SERVICE_BUSY 2
#define NYCDESK_LOCK_SHARE_REASON_SERVICE_TOO_OLD 3
#define NYCDESK_LOCK_SHARE_REASON_LOCAL 4

typedef struct NycdeskLockState {
  uint32_t struct_size;
  int32_t  have_state;        /* 1 = 收到过 lock_screen_ack */
  int32_t  ok;                /* 最近一次 ack 是否成功 */
  int32_t  locked;            /* 1 = 远端此刻锁着（ack ok 或 lock_state=Locked） */
  int32_t  lock_error;        /* LockWorkStation 失败时的 GetLastError；0 = 无 */
  int32_t  error_code;        /* NYCDESK_LOCK_ERR_* */
  uint32_t seq;               /* 最近一次 ack 回显的请求序号 */
  int32_t  pending;           /* 1 = 请求已登记/已发出、在等 ack */
  int32_t  have_lock_state;   /* 1 = 收到过 lock_state 推送 */
  uint32_t lock_state_seq;    /* 最近一次 lock_state 的 seq（宿主实例内单调，宿主重启归零） */
  int32_t  lock_share_state;  /* NYCDESK_LOCK_SHARE_* */
  int32_t  lock_share_reason; /* NYCDESK_LOCK_SHARE_REASON_* */
  uint32_t lock_share_seq;    /* 最近一次 lock_share_state 的 seq */
} NycdeskLockState;

int32_t nycdesk_lock_screen_available(NycdeskInstance* instance);
int32_t nycdesk_lock_screen_set(NycdeskInstance* instance);
int32_t nycdesk_lock_screen_status(NycdeskInstance* instance, NycdeskLockState* out);
const char* nycdesk_lock_screen_message(NycdeskInstance* instance);
```

- 锁屏是**单程动作**：锁上之后被控端输入失效、画面切到 Windows 锁屏桌面，直到有人在被控端
  本机解锁（或在锁屏画面里直接输入密码）。协议（`lock_screen` / `lock_screen_ack` /
  `lock_state` / `lock_share_state`）与宿主侧早就有，这一组导出补的是桌面主控端入口。
- `nycdesk_lock_screen_available` = 常驻会话在跑 + 本构建有这条通道；0 = 界面不显示入口
  （宁可没有入口，也不要一个按下去永远失败的按钮）。
- `nycdesk_lock_screen_set` **只入队**；界面**不得**乐观置位：真实结果经 `LOCK_SCREEN_STATE`
  事件（`lock_screen_ack`）回来。已在途或已锁屏时返回 `NYCDESK_ERR_BUSY`（不重复发第二条）；
  没有会话 / 会话未在运行时返回 `NYCDESK_ERR_UNSUPPORTED`。
- `LOCK_SCREEN_STATE` payload = 12 字节小端：`int32 ok`、`int32 lock_error`、`uint32 seq`；
  `LOCK_STATE` payload = 12 字节小端：`int32 kind`（0 = `lock_state`，1 = `lock_share_state`）、
  `int32 value`（`lock_state`：1 = 锁着、0 = 解锁；`lock_share_state`：`NYCDESK_LOCK_SHARE_*`）、
  `uint32 seq`。真实值一律取快照。
- `lock_state` 的 `seq` 只在宿主实例内单调（宿主重启归零），消费方按「不重复」去重而不是
  「更大」；`lock_share_state` 的 `seq` 同一实例内单调，旧值丢弃。
- 失败时保持原状态（`locked` 仍是远端实际状态），原因在 `error_code` / `lock_error` /
  `message`：`lock_error` 是 `LockWorkStation` 的 `GetLastError`（优先于协议错误码，用户
  排查方向只有它给得出来）。`nycdesk_lock_screen_message` 是最近一次 ack 或
  `lock_share_state` 的说明（空串 = 没有说明），线程私有副本，下次同线程调用或 `destroy`
  后失效。
- 锁屏画面共享失败原因（`lock_share_state=Failed`）：`ServiceUnavailable` = 被控端远程解锁
  服务没运行；`ServiceBusy` = 正忙；`ServiceTooOld` = 组件过旧；`Local` = 被控端本侧起不来。
  四条对应四个不同的下一步，界面必须把原因与下一步送到用户，并说清「画面黑不是断线」。
- 新会话（`StartClientSession`）清零快照并先推一条**全零** `LOCK_STATE` 重置事件，界面据此
  清掉自己的去重水位（否则新宿主实例的 `seq=1` 会被当成重复丢掉，NYCD-322 同款）。
- 状态快照：没有会话时返回全零，不返回错误；`struct_size` 校验只写调用方声明的那部分
  （基础前缀到 `error_code`；`seq` / `pending` / `have_lock_state` / `lock_state_seq` /
  `lock_share_state` / `lock_share_reason` / `lock_share_seq` 为尾部字段，旧调用方传旧 size
  时不会被写）。

### 3.16 解锁服务（v1.35，schema_rev 14）

```c
#define NYCDESK_EVENT_UNLOCK_SERVICE_STATE 20

#define NYCDESK_UNLOCK_SERVICE_ERR_NONE 0
#define NYCDESK_UNLOCK_SERVICE_ERR_UNSUPPORTED 1 /* CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED */
#define NYCDESK_UNLOCK_SERVICE_ERR_FAILED 2      /* set 未达到目标状态 / 其它：看 message */

typedef struct NycdeskUnlockServiceStatus {
  uint32_t struct_size;
  int32_t  have_state;   /* 1 = 收到过 unlock_service_state（或 UNSUPPORTED 失败结论） */
  int32_t  running;      /* SCM 真值：服务是否在运行 */
  int32_t  available;    /* 此刻能真的解锁（在跑 + 有交互会话）；与 running 分开 */
  int32_t  error_code;   /* NYCDESK_UNLOCK_SERVICE_ERR_* */
  uint32_t seq;          /* 最近一次回包回显的请求序号 */
  int32_t  pending;      /* 1 = 请求已登记/已发出、在等回包 */
} NycdeskUnlockServiceStatus;

int32_t nycdesk_unlock_service_available(NycdeskInstance* instance);
int32_t nycdesk_unlock_service_get(NycdeskInstance* instance);
int32_t nycdesk_unlock_service_set(NycdeskInstance* instance, int32_t enabled);
int32_t nycdesk_unlock_service_status(NycdeskInstance* instance, NycdeskUnlockServiceStatus* out);
const char* nycdesk_unlock_service_message(NycdeskInstance* instance);
```

- 查询 / 启停被控端的远程解锁服务（Windows SYSTEM 服务 `NYCDeskInput`）。协议
  （`unlock_service_get` / `unlock_service_set` / `unlock_service_state`，schema_rev 14）与
  宿主侧早就有，这一组导出补的是桌面主控端入口。
- `nycdesk_unlock_service_available` = 常驻会话在跑 + 本构建有这条通道；0 = 界面不显示入口。
- `nycdesk_unlock_service_get` / `nycdesk_unlock_service_set` **只入队**；界面**不得**乐观
  置位：真实结果经 `UNLOCK_SERVICE_STATE` 事件（`unlock_service_state`）回来。已有请求在途时
  返回 `NYCDESK_ERR_BUSY`；没有会话 / 会话未在运行时返回 `NYCDESK_ERR_UNSUPPORTED`。
- **`set` 是高影响操作**（启停被控端 SYSTEM 服务）：调用方必须先二次确认，并把文案写明
  「被控端 / 对方机器」，与设置页本机 `UnlockServiceControl`（走本机 ctl 子进程的
  「接受远程解锁请求」）区分开。
- `running` 与 `available` 必须分开：`running` 是 SCM 真值（服务跑没跑）；`available` 是此刻
  能不能真的解锁（在跑 + 有交互会话）。服务在跑但无交互会话时下一步是「去被控端登录」，
  服务停了下一步是「去启动服务」。
- `unlock_service_state` 没有 `ok` / `error_code` 字段：**set 失败时回包仍是 SCM 真值**
  （例如权限不足时 `running` 保持原状态、`reason` 写明需要管理员权限）。FFI 层把「请求目标
  与回包 `running` 不一致」记为 `NYCDESK_UNLOCK_SERVICE_ERR_FAILED`，`running` / `available`
  照回包写；老被控端回的 `VERSION_UNSUPPORTED` / `CAPABILITY_UNSUPPORTED` 记为
  `NYCDESK_UNLOCK_SERVICE_ERR_UNSUPPORTED`。AccessDenied 等分类提示由主控端按 `reason` 文本
  翻译（协议里没有独立错误码）。
- `UNLOCK_SERVICE_STATE` payload = 12 字节小端：`int32 running`、`int32 available`、`uint32 seq`；
  真实值一律取快照。`seq` 由主控端在会话内单调分配（`TakePending`），迟到的旧 seq 在 native
  层就被忽略，界面再按 seq 丢弃重复/迟到状态。
- `nycdesk_unlock_service_message` 是最近一次回包的 `reason`（SCM 原话，按协议契约绝不含
  口令/密钥/管道名）或失败说明（空串 = 没有说明），线程私有副本，下次同线程调用或
  `destroy` 后失效。
- 新会话（`StartClientSession`）清零快照并先推一条**全零** `UNLOCK_SERVICE_STATE` 重置事件，
  界面据此清掉自己的 seq 水位（新会话 seq 从 1 重新数）。
- 状态快照：没有会话时返回全零，不返回错误；`struct_size` 校验只写调用方声明的那部分
  （基础前缀到 `error_code`；`seq` / `pending` 为尾部字段，旧调用方传旧 size 时不会被写）。

### 3.17 远程解锁（v1.36，schema_rev 14）

```c
#define NYCDESK_EVENT_UNLOCK_STATE 21

#define NYCDESK_UNLOCK_ERR_NONE 0
#define NYCDESK_UNLOCK_ERR_UNSUPPORTED 1    /* CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED */
#define NYCDESK_UNLOCK_ERR_WRONG_PASSWORD 2 /* UNLOCK_WRONG_PASSWORD：输错或输入未到登录框 */
#define NYCDESK_UNLOCK_ERR_NOT_LOCKED 3     /* UNLOCK_NOT_LOCKED */
#define NYCDESK_UNLOCK_ERR_UNAVAILABLE 4    /* UNLOCK_UNAVAILABLE */
#define NYCDESK_UNLOCK_ERR_DISABLED 5       /* UNLOCK_DISABLED */
#define NYCDESK_UNLOCK_ERR_FAILED 6         /* UNLOCK_FAILED / INTERNAL / 其它：看 message */

typedef struct NycdeskUnlockState {
  uint32_t struct_size;
  int32_t  have_state;   /* 1 = 本会话收到过 unlock_ack */
  int32_t  ok;           /* 最近一次 ack 是否成功 */
  int32_t  error_code;   /* NYCDESK_UNLOCK_ERR_* */
  uint32_t seq;          /* 最近一次 ack 回显的请求序号 */
  int32_t  pending;      /* 1 = 请求已登记/已发出、在等 ack */
} NycdeskUnlockState;

int32_t nycdesk_unlock_available(NycdeskInstance* instance);
int32_t nycdesk_unlock_send(NycdeskInstance* instance,
                            const uint8_t* password_utf8, uint32_t len, uint32_t* out_seq);
int32_t nycdesk_unlock_status(NycdeskInstance* instance, NycdeskUnlockState* out);
const char* nycdesk_unlock_message(NycdeskInstance* instance);
```

- 把被控端的 Windows 口令送到被控端，由它在被控端本机的 Windows 登录界面输入，以解锁
  被控端的锁屏会话。协议 `unlock`(20) / `unlock_ack`(21)（schema_rev 14）与宿主执行链早就有，
  这一组导出补的是桌面主控端入口。
- **发送前必须 TLS**：`nycdesk_unlock_available` = 常驻会话在跑 + 本构建有这条通道 +
  会话通道 TLS。明文会话（包括 `NYCDESK_ALLOW_PLAINTEXT=1` 的开发路径）恒 0，
  `nycdesk_unlock_send` 返回 `NYCDESK_ERR_UNSUPPORTED`，口令不出门。
- **口令只以 UTF-8 字节 + 显式长度进入 FFI**（不是 C 字符串）：空、超过 256 字节、内嵌 NUL、
  非法 UTF-8、空指针一律 `NYCDESK_ERR_INVALID_ARGUMENT`，不写 `out_seq`、不置 pending、
  不消耗尝试次数、不发事件；已有请求在途/已登记返回 `NYCDESK_ERR_BUSY`；没有会话/会话未在跑
  返回 `NYCDESK_ERR_UNSUPPORTED`；`instance == nullptr` 返回 `NYCDESK_ERR_NO_INSTANCE`。
  原生侧拷贝后立刻清零，Dart 侧用 `Uint8List` 并在 `finally` 清零（不使用 `toNativeUtf8`）。
  口令绝不进入快照、事件 payload、`message` 或日志。
- `nycdesk_unlock_send` **只入队**；界面不得乐观置位，真实结论经 `UNLOCK_STATE` 事件回来
  （`unlock_ack` 到达，或老对端 `CAPABILITY_UNSUPPORTED` / `VERSION_UNSUPPORTED` 被客户端
  翻译成一条失败 ack）。事件 payload = 12 字节小端：`int32 ok`、`int32 error_code`、
  `uint32 seq`；真实值一律取 `nycdesk_unlock_status` 快照。
- 错误码白名单映射：`UNLOCK_WRONG_PASSWORD` → `WRONG_PASSWORD`；`UNLOCK_NOT_LOCKED` →
  `NOT_LOCKED`；`UNLOCK_UNAVAILABLE` → `UNAVAILABLE`；`UNLOCK_DISABLED` → `DISABLED`；
  `CAPABILITY_UNSUPPORTED` / `VERSION_UNSUPPORTED` → `UNSUPPORTED`；`UNLOCK_FAILED` /
  `INTERNAL` / 其它/未知串 → `FAILED`；`ack.ok` 时恒为 `NONE`。`WRONG_PASSWORD` 语义模糊
  （真错 vs 输入未到登录框），界面文案必须同时给出两种可能与本机解锁出路。
- 35 秒超时（宿主助手 30s + 5s 余量）由 native `UnlockClient` 与会话循环清理：到点清
  pending/awaiting 并擦除 pending 口令，**不伪造 ack、不发事件**；之后迟到的 ack 因 seq 不匹配
  被忽略。界面层同样 35s 复位 pending 并提示「版本过旧或链路已断」，不自动重试。
- `nycdesk_unlock_status` 读 `UnlockClient` 快照为唯一真相：`have_state` = 收到过 ack；
  `ok` / `error_code` / `seq` = 最近一次 ack；`pending` = 请求已登记/已发出、在等 ack
  （入队后立刻为 1）。没有会话时返回全零、不返回错误；`struct_size` 校验只写调用方声明的
  那部分（基础前缀到 `error_code`；`seq` / `pending` 为尾部字段，过小/空 out 返回
  `NYCDESK_ERR_INVALID_ARGUMENT`）。
- `nycdesk_unlock_message` 是最近一次 ack 的 `message`（宿主保证不含口令）或本地失败说明
  （如明文/无通道/不支持），空串 = 没有说明；线程私有副本，下次同线程调用或 `destroy` 后失效。
- 新会话（`StartClientSession`）清零快照并先推一条**全零** `UNLOCK_STATE` 重置事件，界面据此
  清掉 seq 水位与次数；断开/`FinishSession` 同样清零状态并擦除 pending 口令，
  `nycdesk_unlock_available` 回到 0。
- 桌面控制器（Dart `RemoteUnlockController`）规则：3 次上限 / 10 分钟窗口 / 35 秒超时 /
  仅 `lock_state=Locked` 才可发 / 服务真值只消费 NYCD-469 的 `unlock_service_state`
  （未知 fail-closed）/ 只有 `nycdesk_unlock_send` 返回 `NYCDESK_OK` 才消耗一次机会 /
  不自动重试 / `lock_state` 按 seq 不重复去重（宿主重启 seq=1 要接受）/ 新会话与锁态变化
  重置次数。
- 诚实限制：Dart `String` 无法清零（`TextEditingController`/输入法副本），但字节与原生缓冲
  会清零、不日志不落盘、输入框禁建议/纠错/自动填充、关闭即清空；若要求全链路硬清零需原生
  安全输入对话框（另立任务）。桌面**不做**「记住密码」。宿主侧既有 `auto_unlock` 学习行为
  （成功解锁后可能由被控端本机 DPAPI 保存口令）不属于桌面主控端，桌面不读取/不展示该凭据。


### 3.18 桌面端录像（v1.37，NYCD-499）

主控端把**收到的**远程桌面画面（`NYCDESK_RECORD_KIND_SCREEN = 0`，协议 stream 0）与摄像头
播放画面（`NYCDESK_RECORD_KIND_CAMERA = 1`，stream 1）在解码前旁路压缩帧，直接写成单轨
H.264 MP4（**不重编码、不含音频**）。两路各自独立录制、互不混流。Linux 只做远程桌面录像
（Linux 无摄像头画面通道，摄像头入口由 UI 按 `nycdesk_camera_texture_shared_handle != 0` /
有画面门控；native 的 kind=1 录制器两端同码且已测）。

```c
#define NYCDESK_EVENT_RECORDING_STATE 22
#define NYCDESK_RECORD_KIND_SCREEN 0
#define NYCDESK_RECORD_KIND_CAMERA 1
#define NYCDESK_RECORD_STATE_IDLE 0
#define NYCDESK_RECORD_STATE_WAITING_KEYFRAME 1
#define NYCDESK_RECORD_STATE_RECORDING 2
#define NYCDESK_RECORD_STATE_FINALIZING 3
#define NYCDESK_RECORD_STATE_FAILED 4

typedef struct NycdeskRecordingStatus {
  uint32_t struct_size;
  int32_t state;        /* NYCDESK_RECORD_STATE_* */
  uint64_t frames;      /* 已写入文件的视频样本数 */
  uint64_t bytes;       /* 已写入的样本载荷累计字节数 */
  uint64_t duration_ms; /* 已录时长（毫秒；录制中/封装中实时为首末样本差，封装后为 MP4 时长） */
} NycdeskRecordingStatus;

int32_t nycdesk_record_available(NycdeskInstance* instance);
int32_t nycdesk_record_start(NycdeskInstance* instance, int32_t kind, const char* directory);
int32_t nycdesk_record_stop(NycdeskInstance* instance, int32_t kind);
int32_t nycdesk_record_status(NycdeskInstance* instance, int32_t kind,
                              NycdeskRecordingStatus* out);
const char* nycdesk_record_message(NycdeskInstance* instance, int32_t kind);
const char* nycdesk_record_path(NycdeskInstance* instance, int32_t kind);
```

- **状态机**：`idle(0)` → `waiting_keyframe(1)`（`start` 入队后立即进入，等首个「wire keyframe
  位 + 真实 IDR NAL」；每 500ms 重发 `keyframe_request(Recovery, frame_id=0, stream_id)`，
  5s 超时 → `failed(4)` + message「未等到关键帧：请确认画面正在推流」）→ `recording(2)` →
  `finalizing(3)`（`stop` 后排空队列、回填 mdat、写 moov、校验、`.part`→`.mp4`）→
  `idle(0)`（`path` 为最终 `.mp4` 路径）或 `failed(4)`（message 给原因，`.part` 已删）。
- **start**：只入队/登记；`kind` 非法或目录空 → `NYCDESK_ERR_INVALID_ARGUMENT`；无会话/一次性
  会话/会话未在跑 → `NYCDESK_ERR_UNSUPPORTED`；该路正在 waiting/recording/finalizing →
  `NYCDESK_ERR_BUSY`；目录不存在会创建（失败 → `NYCDESK_ERR_IO`，路径是普通文件 →
  `NYCDESK_ERR_INVALID_ARGUMENT`）；同名冲突换 `-2`/`-3`… 后缀，绝不覆盖已有文件。
- **stop**：幂等。idle/failed → 返回 OK 不发事件；waiting_keyframe → 取消回 idle（不产生
  文件，message 提示未收到关键帧）；recording → finalizing，封装完成后经事件 22 回报；
  无会话/没有录制器 → `NYCDESK_ERR_UNSUPPORTED`。
- **分辨率/参数集变化**（录中 SPS/PPS 或宽高与录制初始不同）：保留已录部分并 finalize
  （**选 idle + message**，不用 failed）：封装成功 → state=idle、path=已保存 `.mp4`、
  message=「分辨率已变化，已停止，请重新开始」；封装失败 → failed。
- **队列溢出/写入失败**：有界队列 90 帧；溢出 → failed + message「写入速度跟不上帧率，已停止
  以避免生成不完整文件」；写盘失败按原因分类（磁盘空间不足/无写入权限/同名已存在/超过
  4 GiB/无法创建/写入失败），`.part` 一律删除、不产出可发布 `.mp4`。
- **摄像头流停止/会话结束**：摄像头进入 `Stopped`/`Denied`/`Error` 或从 `Streaming` 切到其它
  状态（重复 `state=Streaming` 的通知与 `Starting` 都不误停）时，正在录的那段保留已录部分并停
  （message「摄像头画面已停止，已保存已录部分」）；会话断开/取消/销毁时两路收尾（有界等待写线程
  最多 5s，超时 detach 持有共享 Core 的写线程自行收尾，不无限 join），之后 `FinishSession` 把
  录制器摘掉、快照/path/message 清空，旧录制器的迟到回调不再改写状态。
- **事件 22**：每次状态转换一条，payload = 8 字节小端 `(int32 kind, int32 state)`；新会话
  （`StartClientSession`）与断开重置发**全零** payload（两路各一条），真实值一律取
  `nycdesk_record_status` 快照。
- **落盘**：目录由调用方传入（默认 `~/Videos/NYCDesk`），文件名
  `NYCDesk-{screen,camera}-<epochMs>.mp4`，录制中写 `.part`，校验通过后不覆盖 rename；
  `nycdesk_record_path` 返回最近一次成功保存的最终路径（空串 = 还没保存成功）。
- **struct_size**：`nycdesk_record_status` 最小前缀到 `state`（8 字节），尾部字段按调用方声明
  的 `struct_size` 逐段写；`out == nullptr` / 非法 kind / 过小 `struct_size` 返回
  `NYCDESK_ERR_INVALID_ARGUMENT`；没有会话/没有录制器时返回全零（state=IDLE）+ OK。
- **message/path**：线程私有 UTF-8 副本，下次同线程调用或 `destroy` 后失效；没有时返回空串
  （非空指针）。

---

## 4. 错误码 ↔ `Status` 映射

`int32_t` 返回值：`0` 成功，负数为错误。`StatusName` 只用于日志，不进 C ABI 文本。

| FFI 码 | 值 | C++ `Status` | Dart 映射的 wire 错误码（生成物） |
|---|---|---|---|
| `NYCDESK_OK` | 0 | `Ok` | — |
| `NYCDESK_ERR_INVALID_ARGUMENT` | -1 | `InvalidArgument` | `INTERNAL` |
| `NYCDESK_ERR_UNSUPPORTED` | -2 | `NotSupported` | `CAPABILITY_UNSUPPORTED` |
| `NYCDESK_ERR_NOT_FOUND` | -3 | `NotFound` | `DEVICE_OFFLINE` |
| `NYCDESK_ERR_TIMEOUT` | -4 | `Timeout` | `TIMEOUT` |
| `NYCDESK_ERR_IO` | -5 | `IoError` | `NETWORK_UNREACHABLE` |
| `NYCDESK_ERR_INTERNAL` | -6 | `Internal` | `INTERNAL` |
| `NYCDESK_ERR_BUSY` | -7 | `Busy` | `BUSY` |
| `NYCDESK_ERR_AUTH` | -8 | （由 SRP 结果推出，非 Status） | `PAIR_CODE_INVALID` |
| `NYCDESK_ERR_ALREADY_RUNNING` | -9 | （会话线程已在跑） | `BUSY` |
| `NYCDESK_ERR_NO_INSTANCE` | -10 | （NULL 实例/渲染器） | `INTERNAL` |
| `NYCDESK_ERR_TLS_PIN_MISMATCH` | -11 | `PinMismatch` | `TLS_PIN_MISMATCH`（本端常量，不在生成物里） |
| `NYCDESK_ERR_ACCESS_DENIED` | -12 | `AccessDenied` | —（本端常量 `nycdeskErrAccessDenied`，不在生成物里） |
| `NYCDESK_ERR_ALREADY_EXISTS` | -13 | `AlreadyExists` | —（本端常量 `nycdeskErrAlreadyExists`，不在生成物里） |
| `NYCDESK_ERR_RELAY_REJECTED` | -14 | `RelayTicketRejected` | `RELAY_REJECTED`（生成物里本来就有，wire 26） |

- `nycdesk_connect_ex` 在 `RunClient` 返回 `Status::Internal` 且配对未通过时返回
  `NYCDESK_ERR_AUTH`；其余原样映射。
- **v1.10 为什么要单独一个码**：pin 不符若继续走 `-5`，界面只能报「连接失败」，
  排查方向指向网络，而真实原因是证书/配置。`TLS_PIN_MISMATCH` 只在握手内部判定、
  不重试（`client_runner.cpp` 收到它就停止退避重连），因此它可以稳定地落到 UI 上。
  该码**不是**协议错误码：它产生的时机早于任何协议消息，所以 Dart 侧用本端常量
  `kTlsPinMismatchWire` 处理文案，不去生成物里查。
- **v1.18 为什么各占一个码**：`Status::AccessDenied` / `AlreadyExists` 是 NYCD-86 为落盘路径
  分开的两种失败（没权限 / 重名）。折叠进 `-6`（`INTERNAL`）或彼此折叠，用户看到的就是
  「内部错误」而不是「没有权限」/「名字已存在」，而这两件事的下一步动作不同（开权限 /
  换名字），也正是 NYCD-86 修掉的病。两者都**不是**协议错误码（产生在本地文件系统），
  Dart 侧用本端常量 `nycdeskErrAccessDenied` / `nycdeskErrAlreadyExists` 处理，
  不去生成物里查。
- **v1.11 复用 `-8`**：`nycdesk_verify_ecdsa_p256` 用它表示"签名不通过"。
  与 SRP 的配对失败是同一类语义（"你给的凭据/身份不对"），但**调用方不得据此重试或重新配对**：
  manifest 签名不通过意味着内容或密钥被改，重试只会得到同一个结论（见 §3.6）。
- Dart 侧**不得**自造错误文案：先查上表得到 `ProtocolErrorCode`，再走
  `pairingErrorMessage()`（取 `lib/protocol/gen/errors_gen.dart` 的 `description`）。

---

## 5. 字符串所有权（UTF-8）

| 返回 | 所有权 | 失效条件 |
|---|---|---|
| `nycdesk_version()` | DLL 静态常量 | 进程退出 |
| `nycdesk_last_error(inst)` | **线程私有缓冲**，调用方只读 | 本线程下一次调用本函数、或 `destroy` |
| 回调 `payload` | 回调线程的临时缓冲 | 回调返回即失效 |
| `const char* code/endpoint/host` 入参 | 调用方（Dart）持有 | 函数返回后 DLL 不再引用 |

- 所有字符串均为 **UTF-8 无 BOM、NUL 结尾**；Dart 侧 `toDartString()` 读取后立即转成
  Dart `String`，不得 `free`（跨 CRT 释放是未定义行为）。
- 所有返回 `const char*` 的实例级查询（`nycdesk_last_error` / `nycdesk_camera_message` /
  `nycdesk_transfer_name|peer|path|detail` / `nycdesk_file_op_json` / `nycdesk_audio_message` /
  `nycdesk_host_audio_message` / `nycdesk_clipboard_hint|detail` / `nycdesk_signaling_server|endpoint`）
  都是**线程私有副本**：本线程下一次调用同一函数或 `destroy` 后失效，调用方只读、不得 `free`。
- DLL 与调用方各自持有自己的分配器：C ABI 不返回需要调用方 `free` 的指针。

---

## 6. 线程模型

| 入口 | 允许调用线程 | 是否阻塞 |
|---|---|---|
| `create/destroy` | 任意（通常 UI 线程） | `create` 不阻塞；`destroy` 最多等 16s，超时（典型是 `listen` 无客户端）则 detach 会话线程 |
| `abi_version/version/last_error` | 任意 | 否 |
| `set_event_callback/set_input_callback` | 任意 | 否；与回调并发安全 |
| `connect/connect_ex/connect_persistent/listen` | 任意 | **不阻塞**：只起实例私有线程，立即返回 |
| `disconnect` | 任意 | 否；置状态并唤醒等待者，不 join |
| `texture_create/resize/release` | 任意（通常 UI 线程） | D3D 初始化可能偶发数十毫秒，但不做 GPU 回读 |
| `input_enable/release_all` | 任意 | `enable` 会启动采集线程（非阻塞），`release_all` 短暂阻塞返回 |
| 事件/输入回调 | **实例私有线程**（会话线程或 Raw Input 线程） | 回调内不得反向调用 FFI 的阻塞函数 |

- 回调在**非 Flutter UI 线程**触发。Dart 侧必须 `scheduleMicrotask` / `Isolate` 转发，
  或使用 `NativeCallable.listener`（本仓库绑定用同步函数指针，由 Dart 侧排队）。
- 实例级互斥：`NycdeskInstance` 内部用一把互斥锁保护回调槽与纹理句柄；回调**在锁外**
  执行（否则回调里再调 `set_*` 会自锁）。
- `destroy` 顺序固定：置 `stopping` → `input.release_all + Stop` → `disconnect + join`
  → `texture_release` → 释放实例。因此 `destroy` 返回后不会再有任何回调。
  会话线程由 `shared_ptr<State>` 持有状态：若 16s 内未收敛（`listen` 等待连接），
  `destroy` 分离线程而不释放状态，避免 use-after-free，也避免卡死 Flutter UI。
- 任何 C 入口都不得抛异常穿越边界：实现统一 `try/catch(...)` → `NYCDESK_ERR_INTERNAL`。

---

## 7. 生命周期与创建/销毁顺序

**推荐顺序（Dart 侧）**

```
create
  set_event_callback / set_input_callback
  connect_ex(...) / connect_persistent(...)  # 异步；等 CONNECTED/FAILED 事件
  texture_create(w,h)                  # 成功 → token（送给 Texture(textureId:)）
  input_enable(1)
  ...
  input_enable(0) / input_release_all
  texture_release
  disconnect
destroy                                # 幂等；保证线程收敛、回调停止
```

**DLL 内部顺序（`destroy`）**

```
input.Stop → input.ReleaseAll → session.cancel → session.join
→ texture.Shutdown → DestroyRendererForTexture → 清回调槽 → delete instance
```

- `renderer_create_for_texture` / `renderer_destroy_for_texture` 是**无实例**的独立路径，
  供测试探针或嵌入层使用；销毁顺序：`renderer_destroy_for_texture` 内部调用
  `Shutdown()` 再 `delete`。
- 同一实例同时只允许一个 `texture_*`（重复 create 返回 `NYCDESK_ERR_BUSY`）；
  `texture_release` 后可再 create。
- `resize` 后旧句柄失效，必须重新 `nycdesk_texture_shared_handle` 并重新注册引擎纹理。

---

## 8. v1 已知边界（如实记录）

| 项 | 状态 | 说明 / 解锁条件 |
|---|---|---|
| Flutter 引擎侧 `TextureRegistrar` 注册 | **已接通（v1.2 修复）** | `apps/desktop_ui/windows/runner/native_texture_bridge.cpp` 用 `FlutterDesktopTextureRegistrarRegisterExternalTexture` 把共享句柄注册为 GPU surface，引擎 id 由该注册调用直接返回给 Dart（`nycdesk_texture_set_engine_id` 是 ABI 保留的 no-op）。**关键**：必须用 `kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle` 且句柄是 **legacy DXGI 共享句柄**（`D3D11_RESOURCE_MISC_SHARED` + `IDXGIResource::GetSharedHandle`）；ANGLE 的 `EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE` 用 `OpenSharedResource` 打开，不认 NT 句柄（`SHARED_NTHANDLE`）。曾因用 NT 句柄导致引擎绑定空表面、注册返回正 id 却显示黑屏。 |
| 可取消常驻会话 | **v1.1 已提供** | `nycdesk_connect_persistent` 循环执行 `RunClient(count=1)` 并在轮次间检查取消标志，`nycdesk_disconnect` 可让线程收敛。边界：每轮重新拨号，不是单连接长流；一轮 `RunClient` 内部的阻塞仍受 `timeout_ms` 约束。persistent 会话设 `config.receive_sec = timeout_ms/1000`，确保 `RunClient` 进入 `RunVideoClient` 收帧分支（否则走 Input 回声模式，视频帧被当回声消息解码失败）。 |
| 帧就绪通知链（v1.2 起，v1.4 带真实尺寸） | **已提供** | `WinVideoRenderer::Present` 写完共享纹理后 `Flush()` 提交 GPU 工作，再同步触发 `FrameReadyCallback`（带帧宽高）→ FFI event callback 发 `NYCDESK_EVENT_FRAME_READY`（payload = 帧宽高）→ Dart 订阅 → `markFrame`。**帧尺寸是远端分辨率的唯一事实源**：Dart 首次收到（或尺寸变化时）调 `texture_resize` 按真实尺寸重建纹理，再 `unregister` + 重新 `register` 引擎纹理（`resize` 后旧句柄失效），会话页的 letterbox 与点击落点随之改用真实比例。测试/开发可用 `nycdesk_simulate_frame` 灌一帧确定性 BGRA 验证全链路。 |
| 帧与纹理尺寸不一致 | **已支持（v1.4）** | `Present` 不再对「帧大于纹理」返回 `InvalidArgument`：帧按 `min(纹理宽/帧宽, 纹理高/帧高)` 等比缩进纹理并居中，余下部分刷黑（对称黑边）。这样 1920×1080 远端 + 建纹理时猜的 1280×720 也能**先有画面**，等首帧尺寸到了再重建纹理，此后缩放退化为恒等。 |
| 渲染器线程安全 | **v1.4 加锁** | `Present / Resize / ReadBackBgra / Shutdown` 与全部探针都在渲染器内部一把锁内（UI 线程改窗口尺寸 + 解码线程落帧并发用同一个 `ID3D11DeviceContext`）。帧就绪回调在**锁外**触发，避免与 FFI 的 `state` 锁形成反序死锁。 |
| 真实帧来源（v1.2 已接线并实证） | **已接通** | `native/common` 的 `ClientConfig::on_decoded_frame` 在 `drain_decoded` 取到 NV12 帧后回调；FFI `StartClientSession` 注入 lambda，复用 decoder 的 `size/width/height/stride/format/pts_us` 把帧 `Present` 到 `state->renderer`（`shared_ptr` + 实例锁保护生命周期，renderer 为 null 时静默跳过）。CLI 调用方不设置回调时行为完全不变。**交互式桌面截图已证明 stimulus 图案真正上屏**（gradient + 红绿蓝色块 + "NYC" 字样，见 g4-a 画面验证），不再仅是"已接线"。模拟帧源只用于测试，**禁止**当成真实远端画面。 |
| `listen` 的控制注入 | **DEFERRED** | `allow_control != 0` 返回 `NYCDESK_ERR_UNSUPPORTED`；平台注入后端未注入到 `HostConfig.input`。解锁：在 FFI 里构造 `media::InputBackend`（需平台工厂）。 |
| 逐帧 `Present` 跨 FFI | **不做** | 帧不进 Dart；由原生会话线程直接写渲染器。 |
| 远端是否把光标画进帧（M6） | **v1.6 提供** | blob 在 `NycdeskFrameStatus.cursor_baked`（末尾追加字段，老调用方传旧 `struct_size` 时不会写）。数据源是被控端 `session.start.cursor_baked`（schema_rev 7）→ `CaptureBackend::cursor_baked()`（WGC 设了 `IsCursorCaptureEnabled` 才 true，DXGI/GDI 恒 false）。缺省 0 = 不画/未知：桌面壳据此**不隐藏**本地光标（失败安全）。 |
| 多屏的屏表来源 | **v1.12 已接** | 被控端在 `session.start` 里回报**自己枚举到**的屏表（schema_rev 10）；常驻会话建立后会话线程自动发一条 `session.start(display_id=0)` 索要它。屏表为空 = 老被控端/单屏，界面不给选择入口。变更前它只存在于 `signaling.lookup_reply`，而桌面壳是直连（不经信令），结构上拿不到。 |
| 鼠标锁定（`ClipCursor`） | **v1.5 提供（在 runner，不在 FFI）** | 屏幕矩形需要窗口在屏幕上的原点，只有 runner 持有 HWND，所以夹取走 `nycdesk/cursor_clip` 通道（`windows/runner/CursorClipBridge`）：Dart 给客户端物理像素矩形，runner 做 `ClientToScreen` + `ClipCursor`，并负责窗口移动（`WM_MOVE`/`WM_SIZE`/`WM_DPICHANGED`）重算、失焦（`WM_ACTIVATE`）与销毁时无条件清除。让 FFI 去猜窗口（枚举本进程窗口 / 取前台窗口）在远程接管场景下是安全缺口，因此不做。 |

---

## 9. 与头文件逐函数对照

| 文档章节 | 头文件函数 |
|---|---|
| §3.1 | `nycdesk_abi_version` / `nycdesk_version` / `nycdesk_create` / `nycdesk_destroy` |
| §3.2 | `nycdesk_set_event_callback` / `nycdesk_set_input_callback` / `nycdesk_last_error` / `nycdesk_last_error_code` / `nycdesk_frame_status` / `nycdesk_cursor_state` / `nycdesk_cursor_pixels` |
| §3.3 | `nycdesk_connect` / `nycdesk_connect_ex` / `nycdesk_connect_persistent` / `nycdesk_connect_tls` / `nycdesk_connect_persistent_tls` / `nycdesk_connect_via_signaling` / `nycdesk_signaling_info` / `nycdesk_signaling_server` / `nycdesk_signaling_endpoint` / `nycdesk_send_input` / `nycdesk_send_text` / `nycdesk_listen` / `nycdesk_listen_auth` / `nycdesk_listen_tls` / `nycdesk_listen_tls_auth` / `nycdesk_probe_signaling_pin` / `nycdesk_disconnect` / `nycdesk_session_running` |
| §3.4 | `nycdesk_texture_create` / `nycdesk_texture_shared_handle` / `nycdesk_texture_resize` / `nycdesk_texture_release` / `nycdesk_texture_set_engine_id` / `nycdesk_renderer_create` / `nycdesk_renderer_destroy` / `nycdesk_renderer_create_for_texture` / `nycdesk_renderer_destroy_for_texture` / `nycdesk_renderer_init` / `nycdesk_renderer_shared_handle` / `nycdesk_simulate_frame` / `nycdesk_frame_copy` |
| §3.5 | `nycdesk_input_enable` / `nycdesk_input_release_all` / `nycdesk_input_capturing` / `nycdesk_input_forward_relative` / `nycdesk_input_stats` |
| §3.6 | `nycdesk_verify_ecdsa_p256` |
| §3.7 | `nycdesk_session_established` |
| §3.7b | `nycdesk_peer_pin` |
| §3.7c | `nycdesk_camera_available` / `nycdesk_camera_start` / `nycdesk_camera_stop` / `nycdesk_camera_status` / `nycdesk_camera_message` / `nycdesk_camera_texture_create` / `nycdesk_camera_texture_shared_handle` / `nycdesk_camera_texture_release` |
| §3.8 | `nycdesk_select_display` / `nycdesk_displays` |
| §3.9 | `nycdesk_transfer_available` / `nycdesk_transfer_send` / `nycdesk_transfer_send_to` / `nycdesk_file_get` / `nycdesk_transfer_accept` / `nycdesk_transfer_reject` / `nycdesk_transfer_cancel` / `nycdesk_transfer_pause` / `nycdesk_transfer_resume` / `nycdesk_transfer_snapshot` / `nycdesk_transfer_name` / `nycdesk_transfer_peer` / `nycdesk_transfer_path` / `nycdesk_transfer_detail` |
| §3.10 | `nycdesk_file_available` / `nycdesk_file_list` / `nycdesk_file_mkdir` / `nycdesk_file_delete` / `nycdesk_file_move` / `nycdesk_file_rename` / `nycdesk_file_stat` / `nycdesk_file_copy` / `nycdesk_file_op_kind` / `nycdesk_file_op_json` |
| §3.11 | `nycdesk_audio_available` / `nycdesk_audio_start` / `nycdesk_audio_start_ex` / `nycdesk_audio_stop` / `nycdesk_audio_status` / `nycdesk_audio_message` / `nycdesk_host_audio_available` / `nycdesk_host_audio_set_mute` / `nycdesk_host_audio_status` / `nycdesk_host_audio_message` |
| §3.12 | `nycdesk_clipboard_available` / `nycdesk_clipboard_status` / `nycdesk_clipboard_fetch` / `nycdesk_clipboard_apply` / `nycdesk_clipboard_push` / `nycdesk_clipboard_hint` / `nycdesk_clipboard_detail` |
| §3.13 | `nycdesk_video_enable`（v1.29） |
| §3.14 | `nycdesk_privacy_screen_available` / `nycdesk_privacy_screen_set` / `nycdesk_privacy_screen_set_ex` / `nycdesk_privacy_screen_status` / `nycdesk_privacy_screen_message`（v1.32；`_set_ex` 为 v1.33） |
| §3.15 | `nycdesk_lock_screen_available` / `nycdesk_lock_screen_set` / `nycdesk_lock_screen_status` / `nycdesk_lock_screen_message`（v1.34） |
| §3.16 | `nycdesk_unlock_service_available` / `nycdesk_unlock_service_get` / `nycdesk_unlock_service_set` / `nycdesk_unlock_service_status` / `nycdesk_unlock_service_message`（v1.35） |
| §3.17 | `nycdesk_unlock_available` / `nycdesk_unlock_send` / `nycdesk_unlock_status` / `nycdesk_unlock_message`（v1.36） |
| §3.18 | `nycdesk_record_available` / `nycdesk_record_start` / `nycdesk_record_stop` / `nycdesk_record_status` / `nycdesk_record_message` / `nycdesk_record_path`（v1.37） |

共 **126** 个导出函数（v1.37 实测；v1.16 文件互传 12 个、v1.17 监听认证 2 个、v1.20 摄像头 8 个、
v1.21 经信令连接 4 个、v1.22 光标 2 个 + 声音与静音 9 个、v1.23 信令探测 1 个、v1.24 文件管理
10 个、v1.26 传输暂停/继续 2 个、v1.27 剪贴板 7 个、v1.28 跨机复制 2 个、v1.29 画面开关 1 个、
v1.30 指定源 1 个；v1.31 摄像头遮挡字段无新增导出；v1.32 隐私屏 4 个；v1.33 隐私屏 `_set_ex` 1 个；v1.34 锁屏远端 4 个；v1.35 解锁服务 5 个；v1.36 远程解锁 4 个；v1.37 桌面端录像 6 个）；
`native/ffi/nycdesk_ffi.h` 与上表一一对应，新增函数必须同步本文并升次版本。

**v1.9 会话通道 TLS 的语义**（`nycdesk_ffi.h` §3.3 有完整注释）：`nycdesk_connect_tls` /
`nycdesk_connect_persistent_tls` 只比老入口多一个 `peer_spki_pin_sha256_hex`。
**v1.19 起 pin 可选**（信任引导方案 §P1）：pin 非空 → 严格校验，不符返回
`NYCDESK_ERR_TLS_PIN_MISMATCH`；pin 为空且 `code` 非空 → 不钉身份、由配对码（SRP-6a）认两端；
两者都空 → `NYCDESK_ERR_INVALID_ARGUMENT`（**认证不能两头都空**，文案说明原因）。**返回值只说「会话线程起来了」**（这三个入口都不阻塞）：配对码
错时 `rc=0`、`last_error_code` 非 0、`session_established=0` 会同时成立，这不是矛盾而是三个字段
各答一个问题（线程起来了吗 / 为什么没建立 / 到底建立了吗）；判「已连接」只能看
`nycdesk_session_established`（COL-77）。老签名 `nycdesk_connect*` **保持明文语义不变**（ABI 兼容），
桌面壳应迁移到 TLS 入口——迁移后的降级路径（老 DLL 缺符号）必须在界面上显式可见，
见 `apps/desktop_ui/lib/src/pairing/ffi_pairing_gateway.dart` 的 `_plaintextReason`。

---

## 10. 桌面窗口显示模式（`NYCDESK_WINDOW_MODE`）

桌面 shell（`apps/desktop_ui/windows/runner/`）支持通过环境变量选择窗口显示方式：
`NYCDESK_WINDOW_MODE=hidden|normal`，**大小写不敏感，默认 `normal`**。

| 模式 | 行为 | 实现位置 |
|---|---|---|
| `normal`（默认，含变量未设置） | 标准 `WS_OVERLAPPEDWINDOW`，有任务栏图标；最小化后点击任务栏图标即可恢复。这是 Win32 标准行为，不添加 `WS_EX_TOOLWINDOW`。 | `main.cpp` 读取 env → `FlutterWindow(project, hidden=false)` → `Win32Window::Create(..., hidden=false)` → `CreateWindowEx(ex_style=0, ...)`；首帧回调正常 `Show()`。 |
| `hidden` | 用 `CreateWindowEx` 加 `WS_EX_TOOLWINDOW`（实测 `GWL_EXSTYLE & 0x80 != 0`），窗口不出现在任务栏；`IsWindowVisible=false`。用于无人值守截图/自动化。首帧回调与 `Show()` 双重拦截，窗口永不显示。 | `main.cpp` → `FlutterWindow(project, hidden=true)` → `Win32Window::Create(..., hidden=true)`；`flutter_window.cpp` 首帧回调 `if (!hidden_) Show();`，`win32_window.cpp::Show()` 内 `if (hidden_) return true;`。 |

- 两种模式都保留 `SetQuitOnClose(true)` 与原消息循环，**不引入窗口自我退出**；`hidden` 模式下进程常驻、能正常收帧（实测 453 帧、`decode_errors=0`）。
- 实测证据与窗口样式枚举见 `reports/evidence/g4a/window-mode/`。
- 注意：窗口“消失”通常是启动进程被 shell 会话回收，而非 app 自身隐藏；无人值守场景仍应使用**受管后台任务**保活进程。

