# W2.1 Windows 渲染器 —— 验收证据（2026-11-25）

## 1. 一句话结论

`render_win.cpp` 交付 `CreateVideoRenderer`（D3D11 + NT 共享纹理 + keyed mutex）与 NV12→BGRA GPU 着色器；`render_win` ctest 全绿（共享句柄非 0、BGRA 往返逐字节一致、NV12 60 帧 **SSIM=1.000000**、Resize 后可 Present、坏帧拒绝、Shutdown 后拒绝），MSVC `/W4 /WX` 零告警，边界门禁 PASS（`native/win_media` 5706 LOC ≤ 15000），`ImageProvider` 零命中。

## 2. 交付与任务书对照

| 任务书要求 | 交付 | 状态 |
|---|---|---|
| 实现 `CreateVideoRenderer` | `render_win.cpp`（`WinVideoRenderer`） | 完成 |
| D3D11 + 共享纹理交给 Flutter Texture，先给 C 接口 `void* CreateRendererForTexture(int64_t)` | BGRA8 `MISC_SHARED_NTHANDLE \| MISC_SHARED_KEYEDMUTEX` + `CreateSharedHandle`；`CreateRendererForTexture` / `DestroyRendererForTexture` | 完成 |
| 解码帧 → 纹理句柄非 0 | 用例 2：`RendererSharedHandleForTest != 0`（本次 0x500） | PASS |
| Resize 后仍可 Present | 用例 5：Resize(400×300) 后 Present 成功、回读 400×300、句柄重建 | PASS |
| 60 帧图案 SSIM ≥ 0.998 | 用例 4：60 帧 NV12 回环，实测 **SSIM=1.000000**，非黑占比 1.0000 | PASS |
| 帧不经 Flutter 图像管线（`grep ImageProvider` 零命中） | `grep-imageprovider.out`：`no matches`（native/win_media、apps） | PASS |
| `render_win` 目标零告警 | 构建日志：零告警（`/WX` 下非 0 即失败） | PASS |

**路径扩展说明**：卡片「允许写」未列 `native/win_media/tests/**`，但「必测 / 出口」要求 ctest 用例，故测试落在 `native/win_media/tests/render_win_test.cpp`，已在规格 §2.6 说明并随「继续执行」授权。

**本批次基于未提交工作区**：HEAD=`1f1183b3193952d3e079065df049deecfcdd8bb7`，`git status` 含 W1/W2 全部改动（见 `git-status.txt`）。

## 3. 验收原始输出

- `build-tail.log`：`告警行数: 0` / `PASS：win_media 构建成功，零告警`
- `ctest-render_win.out`：
  ```
  1/1 Test #2: render_win .......................   Passed
  100% tests passed, 0 tests failed out of 1
  ```
- `render_win_test.out`：
  ```
  shared_handle = 0x500
  NV12 60 frames: ssim=1.000000 non_black=1.0000
  PASS: render_win
  ```
- `boundary_check.out`：
  ```
  PASS boundary files=16 violations=0 platform_loc={'native/win_media': 5706, ...}
  ```
- `grep-imageprovider.out`：`no matches`

## 4. 未覆盖与阻塞

| 项 | 状态 | 说明 / 解锁条件 |
|---|---|---|
| 真实 Flutter `Texture` 注册与显示 | DEFERRED | 属 W2.4（FFI + TextureRegistrar）；本卡只到「共享句柄可交给上层」 |
| 跨进程读者（Flutter/ANGLE）读同一句柄的撕裂验证 | DEFERRED | 需要真实宿主进程；keyed mutex 已实现，W2.4 联调时补 |
| 多显示器 / 多适配器（跨适配器共享） | 未覆盖 | 卡片未要求；`CreateDeviceBundle(-1)` 用默认适配器 |
| 4K/60fps 长时间浸泡（句柄/显存泄漏） | 未覆盖 | 本卡无长稳要求；由后续 soak 卡覆盖 |

## 5. 三条复现命令

```bash
# 1) 构建（MSVC /W4 /WX）
bash tools/build/build_win_media.sh

# 2) 跑渲染器用例（共享句柄 / BGRA 往返 / NV12 60 帧 SSIM / Resize / 坏帧）
ctest --test-dir build/win_media -R render_win --output-on-failure

# 3) 边界门禁 + 确认帧未进 Flutter 图像管线
python tools/ci/boundary_check.py
grep -rn "ImageProvider" native/win_media apps || echo "no matches"
```
