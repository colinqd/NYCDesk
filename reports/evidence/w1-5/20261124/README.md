# W1.5 viewer 契约 + offscreen 参考实现 —— 证据（2026-11-24）

## 1. 一句话结论

`media/viewer.hpp`（`VideoRenderer` / `RenderTarget`）与 `input/local_input.hpp`（`LocalInputSource` / `LocalInputEvent`）两份冻结契约已落地，并附带可在**无 GPU、无窗口、无手机**机器上运行的参考实现（BMP 落盘渲染器 + NDJSON 脚本输入源）；`viewer_contract` 4 个用例进 ctest，全量 **31/31** 通过、`-Werror` 构建零告警、`boundary_check` PASS。

## 2. 交付与任务书对照

| 任务书条目 | 结果 | 落点 |
|---|---|---|
| `video/viewer.hpp`：`VideoRenderer` + `RenderTarget`，`Present` 在下一帧前返回 | ✅ | [viewer.hpp](../../../native/common/include/nycdesk/media/viewer.hpp)（头注释写明三条纪律） |
| `input/local_input.hpp`（原方案 §5.1 的 `LocalInputSource`） | ✅ | [local_input.hpp](../../../native/common/include/nycdesk/input/local_input.hpp) |
| offscreen 参考实现：每帧写 `frame_<stream_id>_<frame_id>.bmp` | ✅ | [offscreen_renderer.cpp](../../../native/common/src/media/offscreen_renderer.cpp) |
| 脚本输入源：回放顺序一致、`Stop` 幂等、`ReleaseAll` 后未捕获 | ✅ | [local_input_stub.cpp](../../../native/common/src/input/local_input_stub.cpp) |
| `viewer_contract_test` 进 ctest | ✅ | [viewer_contract_test.cpp](../../../tests/native/viewer_contract_test.cpp)、`native/CMakeLists.txt` |
| 不改 `CreateVideoRenderer`/`CreateLocalInputSource` 的语义 | ✅ | 两者仍为**平台导出符号**，common 只声明不定义（与 `CreateMediaEngine` 同一纪律），避免链接撞符号 |

新增构建目标：`nycdesk_viewer_offscreen`（静态库，只含两个参考实现，不并入 `nycdesk_common`）。理由：平台层要实现的是真渲染器/真钩子；把参考实现塞进 common 会让"common 里已经有一个渲染器"变成误解，并可能与平台导出符号重名。

用例覆盖：

| 用例 | 断言 |
|---|---|
| `viewer_contract_offscreen_writes_frame_files` | 两帧落 `frame_7_1.bmp` / `frame_7_2.bmp`；读回尺寸与首像素逐字节一致；`Shutdown` 后 `Present` → `InvalidArgument` |
| `viewer_contract_offscreen_rejects_bad_frames` | 未 Init、`NV12`、`size` 不足、`Resize(0,h)`、重复 `Shutdown` 均有确定结果 |
| `viewer_contract_local_input_replays_script_in_order` | 3 条事件顺序/x_norm/y_norm/scan_code/down 一致；重复 `Start` → `Busy`；`ReleaseAll` 追加一条并回到未捕获；`Stop` 两次幂等 |
| `viewer_contract_local_input_rejects_bad_script` | 非法行 → `InvalidArgument` 且**一行都不投递**；文件缺失 → `NotFound`；空路径 → `InvalidArgument` |

## 3. 验收原始输出

- [ctest.out](ctest.out)：`ctest --test-dir build/native` → **31/31 通过**（新增 #29 `viewer_contract`）
- [werror-build.out](werror-build.out)：`-DNYCDESK_WERROR=ON` 全量重建零告警（69/69 目标），`viewer_contract` PASS
- [boundary.out](boundary.out)：`PASS boundary files=14 violations=0`（新头文件未把平台类型漏进 common）
- [git-meta.txt](git-meta.txt)：HEAD=`1f1183b`，本卡新增/修改清单（其中 `native/win_media/**`、`transport/**` 等为 W1.4/W1.6b 的既有未提交改动，不属于本卡）

## 4. 未覆盖与阻塞

- **未实现真实平台 viewer**：`CreateVideoRenderer` / `CreateLocalInputSource` 仍无 Windows/Linux/Android 定义，接真实 GPU/输入钩子是 W2/W3 的平台卡。本卡只冻结契约 + 参考实现。
- **offscreen 的 `frame_id` 是呈现序号**，不是 `FrameBuffer` 的字段（schema/结构体暂无 `frame_id`）；若后续 wire 增加帧号，需要改文件名口径。
- **脚本输入源的 `timestamp_us` 恒为 0**：wire 的 `Input` 没有时间戳，伪造时序会让"回放顺序"与"真实节奏"混淆；真实实现由平台钩子给时钟。
- 未跑 MSVC `/W4 /WX`（本卡不涉及 `win_media` 源码；MSVC 侧编译门禁 `codec_compile_check` 未受影响）。
- 无 `BLOCKED-EXTERNAL`。

## 5. 三条复现命令

```powershell
cd d:\MyProg\NYCDesk
cmake -S native -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/native
ctest --test-dir build/native --output-on-failure
```

```powershell
cmake -S native -B build/native-werror-w15 -G Ninja -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON
cmake --build build/native-werror-w15
ctest --test-dir build/native-werror-w15 -R viewer_contract --output-on-failure
```

```powershell
python tools/ci/boundary_check.py
```
