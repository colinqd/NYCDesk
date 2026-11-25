# NYCDesk W2/W3/W4 平台线 —— 任务清单（Tasks）

> 对应 `DOC/spec/w2-platform/spec.md`。批准后按序执行；每项完成即更新状态。

## 状态图例

- `[ ]` 未开始
- `[~]` 进行中
- `[x]` 完成（PASS）
- `[!]` 阻塞（BLOCKED-EXTERNAL / DEFERRED，必须附解锁条件）

---

## 阶段 A：W2.1 Windows 渲染器（最高优先）

- [x] **T1.1** 修改 `native/win_media/win_internal.hpp`
  - 增加 `#include "nycdesk/media/viewer.hpp"`
  - 增加 `std::uint64_t RendererSharedHandleForTest(VideoRenderer*) noexcept;`
  - 增加 `Status ReadRendererBgraForTest(VideoRenderer*, std::vector<std::uint8_t>*, std::uint32_t*, std::uint32_t*, std::uint32_t*);`
  - 文件末尾增加 `extern "C" { void* CreateRendererForTexture(std::int64_t); void DestroyRendererForTexture(void*); }`

- [x] **T1.2** 新建 `native/win_media/render_win.cpp`
  - `WinVideoRenderer final : public VideoRenderer`
  - 设备惰性创建（`win::CreateDeviceBundle(-1, ...)`）
  - `EnsureSharedTexture(w,h)`：BGRA8 + `SHARED_NTHANDLE | SHARED_KEYEDMUTEX` + `CreateSharedHandle` + RTV
  - BGRA 路径：私有 upload 纹理 + `UpdateSubresource` + `CopyResource`（keyed mutex 内）
  - NV12 路径：`R8_UNORM` Y 纹理 + `R8G8_UNORM` UV 纹理（DYNAMIC Map 上传）+ `D3DCompile` 的 vs_5_0/ps_5_0 BT.601 limited 全屏三角形
  - `Init / Present / Resize / Shutdown` 全部按 spec §3.2 的错误码
  - 测试探针：`RendererSharedHandleForTest` / `ReadRendererBgraForTest`（`dynamic_cast`）
  - C 入口：`CreateRendererForTexture` / `DestroyRendererForTexture`
  - `CreateVideoRenderer` 产品导出

- [x] **T1.3** 新建 `native/win_media/tests/render_win_test.cpp`（8 组用例，见 spec §3.3）
  - `CHECK` 宏 + 逐条 PASS/FAIL 输出 + 失败非零退出
  - SSIM 用 `AccumulateYPlane` / `SsimY`（参考 Y 与解码 Y 都由 `BgraToNv12` 产出，不复制颜色公式）

- [x] **T1.4** 修改 `native/win_media/CMakeLists.txt`
  - `nycdesk_win_media` 源列表加 `render_win.cpp`
  - `target_link_libraries` 加 `d3dcompiler`
  - 新增 `add_executable(render_win_test tests/render_win_test.cpp)` + `/W4 /WX` 口径 + 链接 `nycdesk_win_media d3d11 d3dcompiler` + `add_test(NAME render_win ...)`

- [x] **T1.5** 构建与验收
  - `bash tools/build/build_win_media.sh` → 零告警
  - `ctest --test-dir build/win_media -R render_win --output-on-failure`
  - `python tools/ci/boundary_check.py`
  - `grep -rn "ImageProvider" native/win_media apps` 零命中
  - 证据落 `reports/evidence/w2-1/20261125/`（五段 README + 原始输出 + git-meta）

- [x] **T1.6** 更新 `DOC/STATUS.md`；`coord/status.md` 追加 §45（清 ReadOnly → 编辑 → 恢复）

---

## 阶段 B：W2.2 Windows 本地输入采集

- [x] **T2.1** `win_internal.hpp` 增加本地输入工厂/类声明（如需）
- [x] **T2.2** 新建 `native/win_media/local_input_win.cpp`
  - `HWND_MESSAGE` 消息线程 + `RegisterRawInputDevices`（鼠标 `RIDEV_INPUTSINK` + 键盘）
  - 绝对/相对鼠标、set-1 扫描码（E0 扩展位 `0x0100`）、滚轮 120 倍数
  - `Start` 重复 → `Busy`；`Stop` 幂等；`ReleaseAll` 抬起自身按下集合
- [x] **T2.3** 新建 `native/win_media/tests/local_input_test.cpp`
  - NDJSON 回放对比（`CreateScriptLocalInputSource`）
  - `SendInput` 造事件 → 断言 `LocalInputEvent`
  - `Stop` 后零回调、`ReleaseAll` 后 `capturing()==false`、双重 `Start` → `Busy`
- [x] **T2.4** `CMakeLists.txt` 注册源与 `add_test(NAME local_input ...)`
- [x] **T2.5** 构建 + ctest + boundary + 证据 `reports/evidence/w2-2/20261125/`
- [x] **T2.6** 更新 `DOC/STATUS.md` 与 `coord/status.md` §46

---

## 阶段 C：W2.3 peer 单二进制

- [x] **T3.1** 新建 `native/peer/args.hpp` / `args.cpp`（纯解析，无网络）
- [x] **T3.2** 新建 `native/peer/main.cpp`（`--listen/--connect/--both/--help`；非法 → 2；复用 `RunHost`/`RunClient`）
- [x] **T3.3** 新建 `native/peer/tests/args_test.cpp`
- [x] **T3.4** `native/CMakeLists.txt` + `native/win_media/CMakeLists.txt` 增加 `nycdesk_peer` 目标与 `peer_args` 测试
- [x] **T3.5** 新建 `tools/test/matrix/loopback.sh`（`--both` 20s 超时，断言退出码 0 与握手日志）
- [x] **T3.6** 验收：build + `ctest -R peer_args` + `bash tools/test/matrix/loopback.sh` + 证据 `reports/evidence/w2-3/20261125/`
- [x] **T3.7** 更新 `DOC/STATUS.md` 与 `coord/status.md` §47

---

## 阶段 D：W2.4 Flutter FFI v1 + UI 壳

- [x] **T4.1** 新建 `docs/desktop-ffi-v1.md`（冻结 spec §6.2 的 C ABI、线程模型、字符串所有权、错误码表）
- [x] **T4.2** 新建 `native/ffi/nycdesk_ffi.h` + `nycdesk_ffi.cpp`（调用 W2.1/W2.2 入口与 peer 会话）
- [x] **T4.3** `apps/desktop_ui/lib/native/ffi.dart` 薄绑定
- [x] **T4.4** `apps/desktop_ui/lib/**` 连接页 + dock 纹理视图 + 状态机
- [x] **T4.5** `apps/desktop_ui/test/**` widget 测试（空输入/错误配对码/超时/重试/成功/缩放布局）
- [x] **T4.6** `flutter analyze` + `flutter test`；不可离线则标 `BLOCKED-EXTERNAL` + 解锁条件
- [x] **T4.7** 证据 `reports/evidence/w2-4/20261125/`；更新 `DOC/STATUS.md` 与 `coord/status.md` §48

---

## 阶段 E：W3 Linux 限定范围

- [x] **T5.1** `native/linux_media/socket_linux.cpp` + `CMakeLists.txt`（`OpenListener`/`DialTcp`）
- [x] **T5.2** `native/linux_media/keymap_evdev.cpp` 映射表 + 30 键单测
- [x] **T5.3** 其余 W3 目标建能力探测骨架（`NotSupported` 如实返回），真实 X11/VAAPI 标 `DEFERRED`
- [x] **T5.4** WSL 构建 + ctest；证据 `reports/evidence/w3/20261125/`
- [x] **T5.5** `DOC/STATUS.md` 更新（DEFERRED 清单 + 解锁条件）

---

## 阶段 F：W4 Android 限定范围

- [x] **T6.1** `apps/android/` 最小 Gradle 工程骨架 + `com.nycdesk.app` 包 + 生成物信令封装
- [x] **T6.2** 输入映射纯 Kotlin 类 + 单测（0..10000 归一化）
- [x] **T6.3** `./gradlew test` 可运行则跑；否则 `BLOCKED-EXTERNAL`（附 Gradle/JDK/网络状态）
- [x] **T6.4** W4.3 标 `BLOCKED-EXTERNAL`（缺 D-052）；W4.4 HIL `DEFERRED`（adb 无设备）
- [x] **T6.5** 证据 `reports/evidence/w4/20261125/`；`DOC/STATUS.md` 支持矩阵更新

---

## 阶段 G：收尾（不提交）

- [x] **T7.1** 全量门禁：`python tools/ci/runall.py`（沿用既有默认参数）
- [x] **T7.2** 汇总已改文件清单、新增/变更契约（函数签名/消息字段/错误码）、下游需知事项
- [x] **T7.3** `DOC/STATUS.md` 一致性检查（W2/W3/W4 行与证据链接）
- [x] **T7.4** 输出交付摘要；**不执行任何 git 写操作**
