# NYCDesk W2/W3/W4 平台线 —— 实施规格（Spec）

- 状态：待批准（批准后才进入执行）
- 制定日期：2026-11-25
- 依据：`DOC/plan/agent-task-cards.md` 波次 2（W2.1–W2.4 / W3.1–W3.5 / W4.1–W4.4）、`reports/stage-p1-g1-exit.md`、既有 W1 工作区
- 仓库：`D:\MyProg\NYCDesk`，HEAD=`1f1183b3193952d3e079065df049deecfcdd8bb7`（**工作区未提交**）

---

## 1. 背景与目标

W1 四卡（W1.4 / W1.6b / W1.6 / W1.5）已完成并留证，但按用户指令**尚未提交**。D-047 规定「平台线需 W1 合并后放行」，用户已明确覆盖该前提：「先不提交，继续执行 W2/W3/W4 平台线」。

因此本批次：

1. 在**未提交的 W1 工作区**上推进平台线；
2. 每份证据 README 必须显式写明「基于未提交工作区，HEAD=<sha>，`git status` 含 W1 改动」；
3. 完成 W2 全部四卡的代码 + 测试 + 证据；W3/W4 完成**可编译 / 可单测 / 静态可验证**部分，真机/真图形栈证据按环境如实标 `DEFERRED` / `BLOCKED-EXTERNAL`，并写解锁条件；
4. 不写 `coord/**`（除既有授权流程：清 ReadOnly → 编辑 → 恢复，仅 §45+ 状态条目）。

### 已探测环境（事实，不再重复探测）

| 项 | 值 |
|---|---|
| Flutter | `D:\flutter\bin\flutter.bat` |
| WSL | `Ubuntu-22.04` 可用（无真实 X11 会话证据） |
| Android SDK | `C:\Users\DHL\AppData\Local\Android\Sdk`（`ANDROID_HOME` 已设） |
| adb 设备 | **无设备连接** |
| Windows 构建 | `bash tools/build/build_win_media.sh`（MSVC + Ninja，`/W4 /WX`），产物 `build/win_media/` |
| ctest | `ctest --test-dir build/win_media --output-on-failure` |
| 平台目录上限 | `native/win_media` LOC ≤ 15000（`tools/ci/rules.toml`） |

---

## 2. 硬约束（全批次）

1. **不提交**：不执行 `git commit/push/reset/checkout/clean/stash`，不改 `.gitignore`。
2. **不改协议事实源与生成物**：`protocol/**`、`*_gen.go/.hpp/.dart` 禁手改。
3. **边界门禁**：平台目录禁 include `black_frame/capture_ladder/session_state/frame_assembler/display_map.hpp` 与 `profiles_gen.hpp`；禁 `ProfileId::`/`Chroma::`/`InputMode::`/`ProfileParams`；禁字面量 `Yuv444/Yuv420/Relative/1440/12000`；代码中禁出现 `json` 字样；禁让帧进入 Flutter 图像管线。
4. **证据五段式**（缺一不可）：一句话结论 / 交付与任务书对照 / 验收原始输出 / 未覆盖与阻塞 / 三条复现命令。
5. `SKIP` 不算 PASS；`DEFERRED` / `BLOCKED-EXTERNAL` 必须写解锁条件。
6. **路径扩展说明**（需 lead 默认授权，本 spec 视为已随「继续执行」一并授权）：
   - W2.1 / W2.2 的卡片「必测 / 出口」要求 ctest 用例，但允许写清单未含 `native/win_media/tests/**` → 测试落在 `native/win_media/tests/<card>_test.cpp`；
   - W2.3 出口是 `tools/test/matrix/loopback.sh`，允许写清单未含该文件 → 创建该脚本；
   - W3/W4 的构建入口需要 `native/CMakeLists.txt` / `apps/android/**` 最小工程文件。
   以上扩展逐条写进对应证据 README 的「交付与任务书对照」。
7. 判据阈值只能在 `tools/ci/rules.toml`，禁止为过测调阈值。

---

## 3. W2.1 —— Windows 渲染器

### 3.1 改动文件

| 文件 | 动作 |
|---|---|
| `native/win_media/render_win.cpp` | 新建：`CreateVideoRenderer` 实现 + D3D11 共享纹理 + NV12 shader + C 入口 |
| `native/win_media/win_internal.hpp` | 增加测试探针声明与 `extern "C"` 入口声明 |
| `native/win_media/tests/render_win_test.cpp` | 新建：ctest 用例 |
| `native/win_media/CMakeLists.txt` | 源加入 `render_win.cpp`；链接 `d3dcompiler`；注册 `render_win` 测试 |

### 3.2 实现契约

```cpp
// nycdesk::media 命名空间内（产品导出符号，viewer.hpp 已声明）
Status CreateVideoRenderer(VideoRenderer** out);

// 全局 C 入口（W2.4 FFI 使用，win_internal.hpp 末尾声明）
extern "C" void* CreateRendererForTexture(std::int64_t texture_id);  // 返回 VideoRenderer*
extern "C" void DestroyRendererForTexture(void* renderer);
```

渲染器内部（匿名命名空间 `WinVideoRenderer final : public VideoRenderer`）：

- 设备：`win::CreateDeviceBundle(-1, &bundle_)` 惰性创建（默认适配器，失败自动 WARP 由既有实现兜底）。
- 共享纹理：`DXGI_FORMAT_B8G8R8A8_UNORM`、`D3D11_USAGE_DEFAULT`、`BindFlags = SHADER_RESOURCE | RENDER_TARGET`、`MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX`、`MipLevels=1 / ArraySize=1 / SampleDesc={1,0}`；用 `IDXGIResource1::CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ|WRITE, nullptr, &h)` 取 NT 句柄。
- 写入同步：所有写入均在 `IDXGIKeyedMutex::AcquireSync(0, 1ms)` 内完成；超时返回 `Status::Busy`（**不得**阻塞 UI 线程，符合 viewer.hpp 纪律 2）；写完 `ReleaseSync(0)`。
- BGRA8 路径：私有 `upload_tex_`（同格式 `DEFAULT`，拷贝源）→ `UpdateSubresource(upload_tex_)` → `CopyResource(shared_, upload_tex_)`（keyed mutex 内）。**不对共享纹理直接 `UpdateSubresource`**（共享资源更新路径在部分驱动上不可靠）。
- NV12 路径（解码器输出格式，`decoder_mf.cpp:516`）：
  - 两张 DYNAMIC + `SHADER_RESOURCE` 上传纹理：`y_tex_` = `R8_UNORM`（w×h）、`uv_tex_` = `R8G8_UNORM`（w/2×h/2）；`Map(WRITE_DISCARD)` 逐行拷入；UV 平面偏移 = `stride * height`，行宽 = `stride`。
  - 全屏三角形（`SV_VertexID`，无顶点缓冲）+ 像素着色器：`D3DCompile` 运行期编译 `vs_5_0` / `ps_5_0`；BT.601 limited（Y: `(y*255-16)/219`，Cb/Cr: `(c*255-128)/224`，系数 1.402 / 0.344136 / 0.714136 / 1.772，与 `bgra_to_nv12.cpp` 同一色彩空间）；点采样（`MIN_MAG_MIP_POINT` + `CLAMP`）。
  - 输出写 `shared_` 的 RTV；绘制前后绑定/解绑 SRV，避免释放与读取竞争。
- `Init`：宽高为 0 → `InvalidArgument`；`Shutdown` 后 → `InvalidArgument`；同尺寸重复 Init 幂等。
- `Present`：
  - 未 Init / 已 Shutdown → `InvalidArgument`；
  - `BGRA8`：`data==nullptr`、`size < w*h*4`、`stride < w*4`、尺寸超过当前纹理 → `InvalidArgument`；
  - `NV12`：宽或高为奇数、`size < stride*h + stride*(h/2)`、尺寸超过纹理 → `InvalidArgument`；
  - `RGBA8` / 其他 → `NotSupported`；
  - 平台层**不做**黑帧判定/阶梯/业务逻辑。
- `Resize(w,h)`：`w/h==0` → `InvalidArgument`；未 Init → `InvalidArgument`；重建共享纹理（调用方需重新取句柄）；之后 Present 新尺寸帧必须成功。
- `Shutdown`：幂等；关闭共享句柄（`CloseHandle`）、释放纹理/着色器/设备。

### 3.3 测试（`native/win_media/tests/render_win_test.cpp`，注册为 ctest `render_win`）

用例（逐条打印 PASS/FAIL，任一失败退出码非 0）：

1. `CreateVideoRenderer` 返回 `Ok` 且指针非空；未 Init 时 `Present` → `InvalidArgument`。
2. `Init(320×240)` 后 `RendererSharedHandleForTest` 非 0。
3. BGRA 往返：构造 320×240 BGRA 图案 → Present `Ok` → `ReadRendererBgraForTest` → 与输入逐字节一致。
4. NV12 60 帧：每帧 BGRA 图案 → `BgraToNv12` → Present → 回读 BGRA；用 `BgraToNv12` 对回读结果取 Y 作「解码 Y」，原图 `BgraToNv12` 的 Y 作参考，`AccumulateYPlane` 累加，`SsimY ≥ 0.998` 且 `NonBlackRatioY > 0.9`。
5. `Resize(400×300)` 后 Present 400×300 NV12 帧 `Ok`；回读尺寸 400×300；句柄非 0。
6. 坏帧：`data=nullptr` → `InvalidArgument`；`size` 不足 → `InvalidArgument`；NV12 奇数尺寸 → `InvalidArgument`；`PixelFmt::RGBA8` → `NotSupported`。
7. `Shutdown` 后 `Present` 非 `Ok`；二次 `Shutdown` 不崩。
8. C 入口：`CreateRendererForTexture(7)` 非空 → `DestroyRendererForTexture` 不崩。

### 3.4 验证命令

```bash
bash tools/build/build_win_media.sh
ctest --test-dir build/win_media -R render_win --output-on-failure
python tools/ci/boundary_check.py
grep -rn "ImageProvider" native/win_media apps 2>/dev/null   # 期望零命中
git rev-parse HEAD; git status --porcelain
```

### 3.5 证据

`reports/evidence/w2-1/20261125/`：`README.md`（五段）、`build.log`（构建尾部）、`ctest-render_win.out`、`boundary_check.out`、`grep-imageprovider.out`、`git-meta.txt`。

---

## 4. W2.2 —— Windows 本地输入采集

### 4.1 改动文件

| 文件 | 动作 |
|---|---|
| `native/win_media/local_input_win.cpp` | 新建：`CreateLocalInputSource` 实现 |
| `native/win_media/win_internal.hpp` | 增加 `WinLocalInput` 声明（或前置声明 + 工厂） |
| `native/win_media/CMakeLists.txt` | 源加入；注册测试（见 4.4） |
| `native/win_media/tests/local_input_test.cpp` | 新建：录制/回放对比 + 状态机断言 |

### 4.2 实现契约

实现 `media::LocalInputSource`（`native/common/include/nycdesk/input/local_input.hpp`）：

- **采集通道**：专用线程 + `HWND_MESSAGE` 消息窗口，`RegisterRawInputDevices` 订阅鼠标（`RIDEV_INPUTSINK`，含非前台）与键盘；`WM_INPUT` 内 `GetRawInputData` 解析：
  - 鼠标：绝对/相对双模式判定（`MOUSE_MOVE_ABSOLUTE` 位），绝对坐标按虚拟桌面 → `x_norm/y_norm`（0..10000，夹紧，`Clamp01` 语义）；相对位移填 `dx/dy`；
  - 按键：`WM_INPUT` 的 `RAWKEYBOARD.MakeCode` + `E0` 标志 → set-1 扫描码（`0x0100` 扩展位约定，与 `media/scancode.hpp` 一致），拒绝非法编码；
  - 滚轮：`RI_MOUSE_WHEEL` 的 `usButtonData`（有符号）→ `wheel`，按 120 的整数倍语义（`WHEEL_DELTA`），非 120 倍数按原值如实上报，不四舍五入成 0；
  - 事件 `timestamp_us` 用 `win::NowMicros()`。
- `Start(sink, ctx)`：已采集 → `Busy`；创建线程与设备注册成功 → `Ok`；失败 → `StatusFromHr`/`Internal`，并清理句柄。
- `Stop()`：幂等；停止线程 → `ReleaseAll` → `capturing()==false`；停止后不再回调 sink。
- `ReleaseAll()`：抬起本端按下的所有键与鼠标键（记录自身按下的集合，参照 `WinInput` 的 held 集合纪律），清空集合，返回 `Ok`。
- 正文**不含**黑帧/阶梯/profile 相关词，不含 `json` 字样。

### 4.3 NDJSON 录制格式

一行一个 `protocol::Input` 语义的最小 JSON 对象（**测试进程内**序列化，不进产品代码，避免 `json` 禁词规则落在平台目录）：
`{"t":<us>,"k":"<move|button|wheel|key>","x":..,"y":..,"dx":..,"dy":..,"b":..,"down":..,"wheel":..,"sc":..,"mod":..}`

### 4.4 测试

1. 用 `CreateScriptLocalInputSource`（W1.5 已有）回放固定 NDJSON，断言事件序列逐条一致（作为「回放对比」基线）。
2. 真实采集路径：`Start` → 用 `SendInput` 造鼠标移动/滚轮/按键（测试进程内注入）→ 断言收到对应 `LocalInputEvent`（坐标容差 ±1、扫描码精确、滚轮 120 倍数）。
3. `Stop` 后再注入 → sink 零回调；二次 `Stop` → `Ok`。
4. 失焦/停止后 `ReleaseAll`：注入 Ctrl 按下后 `ReleaseAll`，断言抬起事件与 `capturing()==false`。
5. 双重 `Start` → `Busy`。

### 4.5 验证命令

```bash
bash tools/build/build_win_media.sh
ctest --test-dir build/win_media -R local_input --output-on-failure
python tools/ci/boundary_check.py
```

### 4.6 证据

`reports/evidence/w2-2/20261125/`：README 五段、`session-<ts>.ndjson`（真实采集录制）、`replay-diff.out`、`ctest-local_input.out`、`boundary_check.out`、`git-meta.txt`。

---

## 5. W2.3 —— peer 单二进制

### 5.1 改动文件

| 文件 | 动作 |
|---|---|
| `native/peer/main.cpp` | 新建：`nycdesk_peer` 入口（`--listen/--connect/--both`） |
| `native/peer/args.hpp` / `args.cpp` | 新建：纯参数解析（可单测） |
| `native/peer/tests/args_test.cpp` | 新建：参数/退出码单测 |
| `native/CMakeLists.txt` | 增加 `nycdesk_peer` 目标（MinGW 可编部分） |
| `native/win_media/CMakeLists.txt` | 在 MSVC 工程增加 `nycdesk_peer` 目标并链接 `nycdesk_win_media` |
| `tools/test/matrix/loopback.sh` | 新建：`--both` 自连回环脚本 |

### 5.2 契约

```
nycdesk_peer --listen <addr:port> [--allow-control]
             --connect <addr> [--control]
             --both
             --help
```

- 参数互斥：`--listen` 与 `--connect` 同时给 → 退出码 2；`--both` 与其他角色同给 → 2；缺少地址/地址非法 → 2；`--help` → 打印全部角色与示例，退出 0。
- 运行语义复用既有 `RunHost` / `RunClient`（`native/common/src/session/host_runner.cpp`、`client_runner.cpp`）；`--both` 在本进程内起 listener + 本机回环 connect（L4 自连），跑一次握手 → 双向 pump → BYE 正常结束。
- 旧 `nycdesk_host` / `nycdesk_client` 保留（薄壳），不改其命令行行为。

### 5.3 测试

- `args_test`：非法组合返回 2、`--help` 返回 0、各角色解析正确（纯函数，无网络）。
- `tools/test/matrix/loopback.sh`：启动 `nycdesk_peer --both`（超时 20s），断言退出码 0 且日志含握手成功/正常结束标记。

### 5.4 验证命令

```bash
bash tools/build/build_win_media.sh
ctest --test-dir build/win_media -R peer_args --output-on-failure
bash tools/test/matrix/loopback.sh
```

### 5.5 证据

`reports/evidence/w2-3/20261125/`：README 五段、`loopback.out`（含两端角色日志）、`peer-help.out`、`ctest-peer_args.out`、`git-meta.txt`。

---

## 6. W2.4 —— Flutter FFI v1 + 产品 UI 壳

### 6.1 改动文件

| 文件 | 动作 |
|---|---|
| `docs/desktop-ffi-v1.md` | 新建：冻结 C ABI（实例/销毁、事件回调、纹理 id、输入注入、错误码、字符串所有权、线程模型） |
| `native/ffi/nycdesk_ffi.h` | 新建：C 头（纯 C，可被 Dart FFI 直接 include 的等价定义） |
| `native/ffi/nycdesk_ffi.cpp` | 新建：实现（调用 `CreateRendererForTexture`、`CreateLocalInputSource`、peer/session 入口） |
| `apps/desktop_ui/lib/native/ffi.dart` | 新建：薄绑定 |
| `apps/desktop_ui/lib/**` | 连接页 / dock 视图 / 状态机 |
| `apps/desktop_ui/test/**` | widget 测试 |

### 6.2 C ABI（冻结草案，批准即冻结）

```c
typedef struct NycdeskInstance NycdeskInstance;   // 不透明
typedef void (*NycdeskEventCallback)(void* ctx, int kind, const uint8_t* payload, size_t len);

NycdeskInstance* nycdesk_create(void);
void             nycdesk_destroy(NycdeskInstance*);          // 幂等，阻塞至线程收敛
int              nycdesk_connect(NycdeskInstance*, const char* code);   // 0=Ok，负=错误码
void             nycdesk_disconnect(NycdeskInstance*);
int              nycdesk_set_event_callback(NycdeskInstance*, NycdeskEventCallback, void* ctx);

// 纹理
int64_t          nycdesk_texture_create(NycdeskInstance*, int32_t w, int32_t h);  // 返回 Flutter texture id，<0 错误
uint64_t         nycdesk_texture_shared_handle(NycdeskInstance*);
int              nycdesk_texture_resize(NycdeskInstance*, int32_t w, int32_t h);
void             nycdesk_texture_release(NycdeskInstance*);

// 输入（控制端 → 会话）
int              nycdesk_input_enable(NycdeskInstance*, int enable);
void             nycdesk_input_release_all(NycdeskInstance*);

// 字符串所有权：返回的 const char* 归实例所有，下次调用或 destroy 后失效（不得 free）
const char*      nycdesk_last_error(NycdeskInstance*);
const char*      nycdesk_version(void);
```

线程模型：所有 C 入口必须可在 Flutter UI 线程调用；内部阻塞工作（连接、收帧）走实例私有线程；回调在**非 UI 线程**触发，Dart 侧自行 `scheduleMicrotask`。纹理句柄只在 `texture_create/resize` 返回后有效。

### 6.3 测试

- `flutter analyze` 0 问题、`flutter test`：连接页空输入禁用/错误配对码/超时/重试/成功态、dock 纹理在不同窗口尺寸下的布局断言（widget 级）。
- `docs/desktop-ffi-v1.md` 与 `nycdesk_ffi.h` 逐函数对照（脚本或人工清单）。
- 若 Flutter 依赖需联网且离线不可得：`flutter pub get` 已成功过则沿用；否则该卡测试标 `BLOCKED-EXTERNAL` 并写解锁条件（网络）。

### 6.4 证据

`reports/evidence/w2-4/20261125/`：README 五段、`flutter-analyze.out`、`flutter-test.out`、`ffi-abi-checklist.md`、`git-meta.txt`。

---

## 7. W3 —— Linux 基础层（限定范围）

### 7.1 范围决策

W3.1–W3.5 中，**本轮只做可编译/可单测部分**（WSL Ubuntu-22.04 可验证）：

- W3.1：`native/linux_media/socket_linux.cpp`（POSIX socket，`OpenListener`/`DialTcp`）+ `CMakeLists.txt` 骨架；TLS 若需要 vendored mbedtls 且依赖下载不可得 → `TlsProvider` 用 stub + `NotSupported` 并标 `DEFERRED`（解锁：允许 vendoring mbedtls 或系统 OpenSSL 方案由 lead 裁定）。
- W3.2/W3.4/W3.5：仅建 0 实现骨架 + 能力探测如实返回 `NotSupported`；真实 X11 捕获/注入/编解码证据 `DEFERRED`（解锁：真实 X11 会话机器）。
- W3.3：只做 `keymap_evdev` 映射表 + 单测（30 个常见键），不碰 `/dev/input`。

**不做**：`third_party/**` 的实际 vendoring（体积/许可/网络风险），除非 lead 明确要求。

### 7.2 验证

```bash
wsl -d Ubuntu-22.04 -- bash -lc 'cd /mnt/d/MyProg/NYCDesk && cmake -S native -B build/native-linux -G Ninja -DNYCDESK_LINUX_MEDIA=ON && cmake --build build/native-linux'
wsl -d Ubuntu-22.04 -- bash -lc 'cd /mnt/d/MyProg/NYCDesk && ctest --test-dir build/native-linux --output-on-failure'
```

### 7.3 证据

`reports/evidence/w3/20261125/`：README 五段（明确 `DEFERRED` 清单与解锁条件）、`cmake-linux.out`、`ctest-linux.out`。

---

## 8. W4 —— Android（限定范围）

### 8.1 范围决策

- W4.1：`apps/android/` 最小 Gradle 工程骨架 + Kotlin 包 `com.nycdesk.app` + 使用**生成物**的信令客户端封装（不手写 JSON）；`./gradlew test` 能否运行取决于本机 Gradle/JDK 与网络 → 若不可运行，标 `BLOCKED-EXTERNAL`（解锁：可用 Gradle 分发与依赖缓存）。
- W4.2：只做 `MotionEvent`/`KeyEvent` → Input 消息的纯 Kotlin 映射（0..10000 归一化）+ 单测；真机画面/落点证据 `DEFERRED`（adb 无设备）。
- W4.3：**不实现**（缺 D-052），标 `BLOCKED-EXTERNAL`，并在 `DOC/STATUS.md` 支持矩阵注明。
- W4.4：HIL 矩阵不跑（无设备），`DEFERRED`，只留工具与模板。

### 8.2 证据

`reports/evidence/w4/20261125/`：README 五段 + `BLOCKED/DEFERRED` 逐条 + 解锁条件；不伪造设备证据。

---

## 9. 验证与证据矩阵（汇总）

| 卡 | 代码 | 测试命令 | 证据目录 | 允许状态 |
|---|---|---|---|---|
| W2.1 | render_win.cpp | build_win_media + ctest -R render_win | w2-1 | PASS 必须 |
| W2.2 | local_input_win.cpp | build_win_media + ctest -R local_input | w2-2 | PASS 必须 |
| W2.3 | native/peer/** | ctest -R peer_args + loopback.sh | w2-3 | PASS 必须 |
| W2.4 | ffi + desktop_ui | flutter analyze/test | w2-4 | PASS 或 BLOCKED-EXTERNAL（附原因） |
| W3 | linux_media | WSL cmake/ctest | w3 | 部分 DEFERRED |
| W4 | apps/android | gradle test / 无 | w4 | 部分 BLOCKED/DEFERRED |

每卡完成后追加 `DOC/STATUS.md` 一行；`coord/status.md` 追加 §45+（清 ReadOnly → 编辑 → 恢复）；**不 commit**。

---

## 10. 风险与需 lead 决策点

1. **路径扩展**：W2.1/W2.2 的 `native/win_media/tests/**`、W2.3 的 `tools/test/matrix/loopback.sh`、W3/W4 最小工程文件不在卡片允许写清单 → 本 spec 视为随「继续执行」授权，执行时在证据中逐条列明。
2. **Flutter 纹理互操作**：W2.4 若 Flutter Windows 引擎只接受 legacy `GetSharedHandle`，则 W2.1 的 NTHANDLE 需切为 `D3D11_RESOURCE_MISC_SHARED`（改动仅在 render_win.cpp 一行 + 句柄读取），届时记 D- 决策。**本轮先在 W2.4 文档中明确句柄语义，W2.1 按 NTHANDLE 实现并保留切换点。**
3. **W3 TLS**：vendored mbedtls 与 `third_party/**` 的许可/网络条件未确认 → 默认走系统 OpenSSL 或 stub，需 lead 裁定。
4. **W4 Gradle**：若本机无 Gradle 分发，W4.1 只能交付源码骨架 + Kotlin 单测（若有 kotlinc）或纯静态检查，必须如实标 `BLOCKED-EXTERNAL`。
5. **未提交工作区**：所有证据必须写明 HEAD 与 `git status` 摘要，避免后续误认为已合并。
