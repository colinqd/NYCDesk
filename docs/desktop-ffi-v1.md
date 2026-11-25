# NYCDesk 桌面 FFI v1（冻结）

- 状态：**冻结**（W2.4；依据 `DOC/spec/w2-platform/spec.md` §6）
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
| ABI 次版本 | `NYCDESK_FFI_VERSION_MINOR = 3`（v1.1 常驻会话；v1.2 帧就绪通知与模拟帧源；v1.3 主控端输入注入） |
| 打包版本 | `NYCDESK_FFI_ABI = (major << 16) | minor = 0x00010003` |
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
5. `nycdesk_version()` 返回 `"<major>.<minor>.<patch>[+git sha]"`（v1.3 = `"1.3.0"`），
   只用于显示，不参与比较。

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
| 6 | `NYCDESK_EVENT_FRAME_READY` | 空 | 渲染器 `Present` 成功写完共享纹理（v1.2；复用既有 event callback 槽，Dart 只读 kind 不读 payload） |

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
const char* nycdesk_last_error(NycdeskInstance*);       // 实例自有，见 §5
int32_t     nycdesk_last_error_code(NycdeskInstance*);  // 与 §4 错误码同值
```

回调可传 `NULL` 注销；注销与 `destroy` 的竞态由 §6 的线程模型界定。

### 3.3 会话（复用 `RunHost` / `RunClient`）

```c
int32_t nycdesk_connect(NycdeskInstance*, const char* endpoint);      // [spec §6.2]
int32_t nycdesk_connect_ex(NycdeskInstance*, const char* host, uint16_t port,
                           const char* code, uint32_t messages,
                           uint32_t timeout_ms);                      // [v1 追加]
int32_t nycdesk_connect_persistent(NycdeskInstance*, const char* host,
                                   uint16_t port, const char* code,
                                   uint32_t timeout_ms);              // [v1.1 追加]
int32_t nycdesk_listen(NycdeskInstance*, const char* bind_addr,
                       uint16_t port, int32_t allow_control);         // [v1 追加]
void    nycdesk_disconnect(NycdeskInstance*);                         // [spec §6.2] 异步
int32_t nycdesk_session_running(NycdeskInstance*);                    // [v1 追加] 1/0
/* v1.3 主控端运行时输入注入：入队一条 session.input，由会话线程泵出并发送。 */
int32_t nycdesk_send_input(NycdeskInstance*, int32_t kind, uint16_t x_norm,
                           uint16_t y_norm, int32_t dx, int32_t dy,
                           int32_t button, int32_t down, int32_t wheel,
                           uint32_t scan_code, uint32_t modifiers);   // [v1.3 追加]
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
- `nycdesk_connect_ex` 是显式形式；`messages` 为既有 runner 的消息轮次（0 → 默认 1），
  `timeout_ms` 为 0 → 默认 15000。**它运行的是既有 `RunClient` 一轮会话**
  （拨号 → 可选 SRP 配对 → 消息回声闭环），不是新写的会话逻辑。
- `nycdesk_listen` 运行既有 `RunHost`（`echo_only = 1`，绝不注入本机键鼠）。
  v1 的 `allow_control != 0` 返回 `NYCDESK_ERR_UNSUPPORTED`（平台注入后端尚未接线，
  见 §8 的 DEFERRED 清单），不会静默降级成“看起来有控制”。
- `nycdesk_disconnect` 只置状态并唤醒等待者，**不 join**；它**不保证**立即中断
  正在阻塞的 dial（既有 runner 无 cancel 参数），因此 `destroy` 的阻塞上限 =
  最近一次 `timeout_ms`。Dart 侧不要把它放在 UI 帧回调里等待。
- 监听端口 0 = 内核分配，真实端口通过 `CONNECTING` 前的 `last_error` 不可得；
  v1 的 UI 不使用 `listen`，联调用 `nycdesk_peer --listen`。

### 3.4 纹理 / 渲染器

```c
// 实例拥有的“当前纹理”（同一实例同时只允许一个）
int64_t  nycdesk_texture_create(NycdeskInstance*, int32_t w, int32_t h);  // [spec §6.2]
uint64_t nycdesk_texture_shared_handle(NycdeskInstance*);                 // [spec §6.2]
int32_t  nycdesk_texture_resize(NycdeskInstance*, int32_t w, int32_t h);  // [spec §6.2]
void     nycdesk_texture_release(NycdeskInstance*);                       // [spec §6.2]
int32_t  nycdesk_texture_set_engine_id(NycdeskInstance*, int64_t engine_texture_id); // [v1 追加]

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
- `nycdesk_texture_set_engine_id` 是给嵌入层预留的桥：C++ runner 的 `TextureRegistrar`
  注册拿到引擎 id 后回填。未调用时 token 即占位 id。
- `nycdesk_texture_shared_handle` 返回 NT 共享句柄（`D3D11_RESOURCE_MISC_SHARED_NTHANDLE` +
  KEYEDMUTEX），只在 `texture_create/resize` 返回 Ok 后有效；`resize` 后旧句柄失效。
- 逐帧 `Present` 不在 v1 C ABI 内：帧由原生会话线程直接写入渲染器（FFI 边界不放帧数据，
  符合“帧不得进入 Flutter 图像管线”的纪律）。需要离线灌帧时用 C++ 侧测试探针。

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

- `nycdesk_connect_ex` 在 `RunClient` 返回 `Status::Internal` 且配对未通过时返回
  `NYCDESK_ERR_AUTH`；其余原样映射。
- Dart 侧**不得**自造错误文案：先查上表得到 `ProtocolErrorCode`，再走
  `pairingErrorMessage()`（取 `lib/protocol/gen/errors_gen.dart` 的 `description`）。

---

## 5. 字符串所有权（UTF-8）

| 返回 | 所有权 | 失效条件 |
|---|---|---|
| `nycdesk_version()` | DLL 静态常量 | 进程退出 |
| `nycdesk_last_error(inst)` | **实例私有缓冲**，调用方只读 | 同一实例下一次返回字符串的调用、或 `destroy` |
| 回调 `payload` | 回调线程的临时缓冲 | 回调返回即失效 |
| `const char* code/endpoint/host` 入参 | 调用方（Dart）持有 | 函数返回后 DLL 不再引用 |

- 所有字符串均为 **UTF-8 无 BOM、NUL 结尾**；Dart 侧 `toDartString()` 读取后立即转成
  Dart `String`，不得 `free`（跨 CRT 释放是未定义行为）。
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
| Flutter 引擎侧 `TextureRegistrar` 注册 | **已接通（v1.2 修复）** | `apps/desktop_ui/windows/runner/native_texture_bridge.cpp` 用 `FlutterDesktopTextureRegistrarRegisterExternalTexture` 把共享句柄注册为 GPU surface，引擎 id 经 `nycdesk_texture_set_engine_id` 回填。**关键**：必须用 `kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle` 且句柄是 **legacy DXGI 共享句柄**（`D3D11_RESOURCE_MISC_SHARED` + `IDXGIResource::GetSharedHandle`）；ANGLE 的 `EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE` 用 `OpenSharedResource` 打开，不认 NT 句柄（`SHARED_NTHANDLE`）。曾因用 NT 句柄导致引擎绑定空表面、注册返回正 id 却显示黑屏。 |
| 可取消常驻会话 | **v1.1 已提供** | `nycdesk_connect_persistent` 循环执行 `RunClient(count=1)` 并在轮次间检查取消标志，`nycdesk_disconnect` 可让线程收敛。边界：每轮重新拨号，不是单连接长流；一轮 `RunClient` 内部的阻塞仍受 `timeout_ms` 约束。persistent 会话设 `config.receive_sec = timeout_ms/1000`，确保 `RunClient` 进入 `RunVideoClient` 收帧分支（否则走 Input 回声模式，视频帧被当回声消息解码失败）。 |
| 帧就绪通知链（v1.2 已接通） | **已提供** | `WinVideoRenderer::Present` 写完共享纹理后 `Flush()` 提交 GPU 工作，再同步触发 `FrameReadyCallback` → FFI 既有 event callback 发 `NYCDESK_EVENT_FRAME_READY`（payload 空）→ Dart 订阅 → MethodChannel `markFrame` → runner `MarkTextureFrameAvailable`。测试/开发可用 `nycdesk_simulate_frame` 灌一帧确定性 BGRA 验证全链路。 |
| 真实帧来源（v1.2 已接线并实证） | **已接通** | `native/common` 的 `ClientConfig::on_decoded_frame` 在 `drain_decoded` 取到 NV12 帧后回调；FFI `StartClientSession` 注入 lambda，复用 decoder 的 `size/width/height/stride/format/pts_us` 把帧 `Present` 到 `state->renderer`（`shared_ptr` + 实例锁保护生命周期，renderer 为 null 时静默跳过）。CLI 调用方不设置回调时行为完全不变。**交互式桌面截图已证明 stimulus 图案真正上屏**（gradient + 红绿蓝色块 + "NYC" 字样，见 g4-a 画面验证），不再仅是"已接线"。模拟帧源只用于测试，**禁止**当成真实远端画面。 |
| `listen` 的控制注入 | **DEFERRED** | `allow_control != 0` 返回 `NYCDESK_ERR_UNSUPPORTED`；平台注入后端未注入到 `HostConfig.input`。解锁：在 FFI 里构造 `media::InputBackend`（需平台工厂）。 |
| 逐帧 `Present` 跨 FFI | **不做** | 帧不进 Dart；由原生会话线程直接写渲染器。 |

---

## 9. 与头文件逐函数对照

| 文档章节 | 头文件函数 |
|---|---|
| §3.1 | `nycdesk_abi_version` / `nycdesk_version` / `nycdesk_create` / `nycdesk_destroy` |
| §3.2 | `nycdesk_set_event_callback` / `nycdesk_set_input_callback` / `nycdesk_last_error` / `nycdesk_last_error_code` |
| §3.3 | `nycdesk_connect` / `nycdesk_connect_ex` / `nycdesk_connect_persistent` / `nycdesk_send_input` / `nycdesk_listen` / `nycdesk_disconnect` / `nycdesk_session_running` |
| §3.4 | `nycdesk_texture_create` / `nycdesk_texture_shared_handle` / `nycdesk_texture_resize` / `nycdesk_texture_release` / `nycdesk_texture_set_engine_id` / `nycdesk_renderer_create` / `nycdesk_renderer_destroy` / `nycdesk_renderer_create_for_texture` / `nycdesk_renderer_destroy_for_texture` / `nycdesk_renderer_init` / `nycdesk_renderer_shared_handle` / `nycdesk_simulate_frame` |
| §3.5 | `nycdesk_input_enable` / `nycdesk_input_release_all` / `nycdesk_input_capturing` |

共 30 个导出函数；`native/ffi/nycdesk_ffi.h` 与上表一一对应，新增函数必须同步本文并升次版本。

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

