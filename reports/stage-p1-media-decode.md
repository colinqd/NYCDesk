# P1-5 媒体层：H.264 解码器（Windows / Media Foundation 同步 MFT）

日期：2026-11-23
范围：`native/win_media` MF 解码实现 + `decoder.hpp` 既有接口的实现 + 探针图案抽取 + 离线回环验收探针 + 本报告。
未改动任何 `CMakeLists.txt`、`coord/`、`README.md`、`DOC/`、`native/common/include/nycdesk/media/{encoder,decoder,interfaces,annexb,color_convert}.hpp`、
`native/common/src/session/*`、`native/client/*`、`native/host/*`、`native/win_media/encoder_mf.cpp`（除探针图案外未动编码器实现）。

## 1. 交付文件

| 文件 | 类型 |
| --- | --- |
| `d:\MyProg\NYCDesk\native\win_media\decoder_mf.cpp` | 新增：MFT 枚举/激活/协商/解密，实现 `CreateVideoDecoder` |
| `d:\MyProg\NYCDesk\tests\hil\gcad0\probe\pattern.hpp` | 新增：header-only 运动图案 `MakePatternBackground` / `MakePatternFrame`（编码/解码探针逐像素同源） |
| `d:\MyProg\NYCDesk\tests\hil\gcad0\probe\mf_encode_probe.cpp` | 修改：删除内置图案实现，改为调用 `pattern.hpp`（行为与 JSON 完全不变） |
| `d:\MyProg\NYCDesk\tests\hil\gcad0\probe\mf_decode_probe.cpp` | 新增：Annex-B → MF 解码 → PSNR/SSIM/非黑占比 + JSON |
| `d:\MyProg\NYCDesk\reports\stage-p1-media-decode.md` | 本报告 |

给 CMake 注册用的最小信息（按纪律未改 CMake）：
- `win_media` 库加入 `native/win_media/decoder_mf.cpp`，链接 `mfplat mfuuid ole32 oleaut32`；
- 探针加入 `tests/hil/gcad0/probe/mf_decode_probe.cpp`（仅依赖 `decoder_mf.cpp` + `bgra_to_nv12.cpp`，**不需要** `encoder_mf.cpp`）。

## 2. 实测解码参数

| 项 | 值 |
| --- | --- |
| 实现 | Windows MF `MFT_CATEGORY_VIDEO_DECODER` + 输入 `MFVideoFormat_H264` → 输出 `MFVideoFormat_NV12`，同步 MFT（`MFT_ENUM_FLAG_SYNCMFT|SORTANDFILTER`，为空回退 `MFT_ENUM_FLAG_ALL`） |
| 异步 MFT | 若属性带 `MF_TRANSFORM_ASYNC`，写 `MF_TRANSFORM_ASYNC_UNLOCK=FALSE` 当同步 MFT 用 |
| 输入 | Annex-B（AUD/SPS/PPS/SEI/多 slice 原样喂给 MFT，不重封装、不改起始码） |
| 输出 | 紧密 NV12：`stride = width`，UV 紧随 Y 平面；`DecodedFrame.size = width*height*3/2` |
| 码流尺寸 | 编码侧 1920×1080；解码器输出类型的 `MF_MT_FRAME_SIZE` 先是 1920×1080，随后 `MF_E_TRANSFORM_STREAM_CHANGE` 变为 1920×1088（宏块对齐），其 `MF_MT_MINIMUM_DISPLAY_APERTURE = 1920×1080 + 0 + 0`。实现按 aperture 裁掉底部 8 行填充，对外 `DecodedFrame` 为 1920×1080 |
| 输出缓冲 | 本机 MFT 不自带 sample（`MFT_OUTPUT_STREAM_PROVIDES_SAMPLES` 未置位），`GetOutputStreamInfo.cbSize = 4,177,920`（1920×1088×2，MFT 给的偏大上界）；自建 `IMFSample + IMFMediaBuffer` 复用 |
| 行距 | 输出 sample 支持 `IMF2DBuffer`，`Lock2D` 拿到 pitch=1920；无 2D 时退化为「连续缓冲 + stride=编码宽度」，并用 `GetCurrentLength()` 反推对齐高度 |
| 实测帧数 | 60 个访问单元 → 60 帧（1 进 1 出，无积压） |
| 实测耗时 | 1080p 软件解码约 35.3 ms/帧（≈28 fps，本机 CPU；探针含逐像素 PSNR/SSIM 计算） |
| Flush | `MFT_MESSAGE_COMMAND_DRAIN` 排空后置 `needs_restart_`；下一次 `Decode` 先 `COMMAND_FLUSH` + `BEGIN_STREAMING` + `START_OF_STREAM` |
| 错误码 | 所有 HRESULT 经 `FromHr` 映射到既有 `Status`；原始值存私有 `last_hresult_` 并 `OutputDebugStringA` |

## 3. 可复现的编译与运行命令

PowerShell（MSVC 14.44.35207 / SDK 26100，x64）。本轮没有使用 VS 的 DevShell 以外的手工 INCLUDE，也没有跑 `cmake --build build/win_media`：

```powershell
$vs = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'
$T = "$env:TEMP\nycdesk-dec"
New-Item -ItemType Directory -Force -Path $T | Out-Null
Set-Location 'd:\MyProg\NYCDesk'

# 编码探针（回归验证，图案已改走 pattern.hpp）
cl /nologo /W4 /WX /permissive- /utf-8 /EHsc /std:c++17 `
   /I native\common\include /I tests\hil\gcad0\probe `
   /Fo:"$T\" /Fe:"$T\mf_encode_probe.exe" `
   native\common\src\media\bgra_to_nv12.cpp native\win_media\encoder_mf.cpp `
   tests\hil\gcad0\probe\mf_encode_probe.cpp `
   /link mfplat.lib mfuuid.lib ole32.lib oleaut32.lib

# 解码探针（不含 encoder_mf.cpp，依赖最小化）
cl /nologo /W4 /WX /permissive- /utf-8 /EHsc /std:c++17 `
   /I native\common\include /I tests\hil\gcad0\probe `
   /Fo:"$T\" /Fe:"$T\mf_decode_probe.exe" `
   native\common\src\media\bgra_to_nv12.cpp native\win_media\decoder_mf.cpp `
   tests\hil\gcad0\probe\mf_decode_probe.cpp `
   /link mfplat.lib mfuuid.lib ole32.lib oleaut32.lib

Set-Location $T
.\mf_encode_probe.exe --make-bmp "$T\pattern.bmp" --width 1920 --height 1080
.\mf_encode_probe.exe --encode "$T\pattern.bmp" --frames 60 --out "$T\out.h264" --bitrate 8000 --json
.\mf_decode_probe.exe --h264 "d:\MyProg\NYCDesk\build\p1-media\out.h264" --frames 60 --json
```

三个 TU（`bgra_to_nv12.cpp`、`decoder_mf.cpp`、`mf_decode_probe.cpp`）在 `/W4 /WX /permissive- /utf-8` 下均 0 告警、0 错误。

## 4. 探针原始输出

### 4.1 编码探针（回归）

`--make-bmp`：

```json
{"bmp":"C:\\Users\\DHL\\AppData\\Local\\Temp\\nycdesk-dec\\pattern.bmp","width":1920,"height":1080,"bytes":8294400,"ok":true}
```

`--encode --frames 60 --bitrate 8000 --json`：

```json
{"frames":60,"bytes":274471,"nals":726,"vcl":660,"keyframes":2,"first_has_sps_pps":true,"avg_bytes_per_frame":4575,"ok":true}
```

同次运行 stderr：

```
输入=1920×1080 帧=60 码率=8000kbps 关键帧=2 起始码=726 VCL=660 首帧SPS+PPS=是 写出=成功
```

与上一轮基准**逐字节一致**：临时目录产物 `out.h264` 与 `build/p1-media/out.h264` 的 SHA256 都是
`D786ACE35CE99BD2C08EEE737F19D2B98C5D8AB2FE8C0A95F59229B0BEBD3A2C`，大小都是 274,471 字节。

### 4.2 解码探针

`--h264 build/p1-media/out.h264 --frames 60 --json`（stdout 单行 JSON）：

```json
{"frames":60,"bytes_in":274471,"decode_errors":0,"avg_ms_per_frame":35.310,"non_black_ratio":1.0000,"psnr_y_db":56.35,"ssim_y":0.9987,"ok":true}
```

同次运行 stderr：

```
输入=274471 字节 访问单元=60 解码帧=60 尺寸=1920x1080 解码错误=0 PSNR_Y=56.35 dB SSIM_Y=0.9987 非黑占比=1.0000 平均=35.310 ms/帧
```

判据对照：

| 判据 | 要求 | 实测 |
| --- | --- | --- |
| `frames` | ≥ 55 | 60 |
| `decode_errors` | == 0 | 0 |
| `psnr_y_db` | ≥ 35 | 56.35 |
| `ssim_y` | ≥ 0.90 | 0.9987 |
| `non_black_ratio` | 仅辅助打印 | 1.0000 |

进程退出码 0（`ok=true`）。

## 5. 关键实现说明（与代码注释对应）

1. **枚举与激活**：优先 `MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER`；为 0 时回退 `MFT_ENUM_FLAG_ALL`（文档禁止 ALL 与 SORTANDFILTER 组合）。逐个 `ActivateObject`，失败继续下一个；全部失败返回 `NotSupported`。
2. **异步解锁**：若 `MF_TRANSFORM_ASYNC` 为真，写 `MF_TRANSFORM_ASYNC_UNLOCK=FALSE`；失败直接 `NotSupported`，避免 `ProcessOutput` 永久 `NEED_MORE_INPUT`。同时设 `MF_LOW_LATENCY=TRUE`。
3. **类型协商**：先 `SetInputType(H264)`（只给 major/subtype/逐行扫描，尺寸由 SPS 决定），再枚举 `GetOutputAvailableType` 取 `MFVideoFormat_NV12`。第一次可能拿不到类型（`MF_E_TRANSFORM_NEED_MORE_INPUT`/`NO_MORE_TYPES`），此时不失败，等 `ProcessOutput` 返回 `MF_E_TRANSFORM_STREAM_CHANGE` 再协商。
4. **流内变尺寸 / 宏块对齐**：本机先给 1920×1080，首个 `ProcessOutput` 返回 `STREAM_CHANGE` → 重新 SetOutputType 得到 1920×1088，再读 `MF_MT_MINIMUM_DISPLAY_APERTURE`（1920×1080+0+0）得到可见区域；`CopyFrame` 按 aperture 裁剪，UV 平面起点按「对齐高度 × pitch」计算。这样对外输出始终是 1920×1080，PSNR 不会把 8 行填充算成误差（不裁剪时 PSNR 只有 24.89 dB）。
5. **输出样本复用**：`MFT_OUTPUT_STREAM_PROVIDES_SAMPLES` 未置位时自建 `IMFSample+IMFMediaBuffer`（容量取 `max(cbSize, 编码尺寸 NV12)`）。实测复用时必须在取走一帧后把 buffer 的 `SetCurrentLength(0)`，否则第二次 `ProcessOutput` 直接 `E_FAIL`（0x80004005）——这是本轮踩到并修复的一个真实 MFT 行为。
6. **NV12 拷贝**：优先 `IMF2DBuffer::Lock2D` 取真实 pitch，行拷贝 `width` 字节（跳过右侧 padding）；UV 平面 = `base + aligned_height*pitch`，再按 `crop_y/2` 行、`crop_x` 列偏移复制 `height/2` 行。
7. **非阻塞语义**：`Decode` 建 sample（复制字节 + `SetSampleTime(pts_us*10)`）→ `ProcessInput`；`MF_E_NOTACCEPTING` 时先 `DrainOutputs()` 再重试一次，仍满返回 `Busy`。`TakeFrame` 从内部 `frames_` 队列取，空则 `NotFound`；`Decode` 开头清空 `delivered_`，保证返回指针「下一次 Decode 前有效」。
8. **Flush**：`MFT_MESSAGE_COMMAND_DRAIN` + `DrainOutputs()`，置 `needs_restart_`；下一次 `Decode` 先 `COMMAND_FLUSH` 清状态再 `BEGIN_STREAMING`/`START_OF_STREAM`，实现「Flush 后视为新一段码流」。
9. **关键帧**：优先输出样本的 `MFSampleExtension_CleanPoint`，否则用送入时 `ScanAnnexB` 扫描到的 IDR/SPS 标记（队列 FIFO 对齐）。
10. **时间戳**：优先输出样本 `GetSampleTime()`；缺失则用送入顺序队列队首。pts 本身不参与参考帧选择（参考帧按输出序号生成）。
11. **探针切分**：`ScanNals` 扫起始码得到 NAL 偏移与类型；有 AUD（type 9）时以 AUD 为访问单元边界，无 AUD 时整文件作为一个包。首帧起始偏移取第一个 NAL 的实际偏移（避免 4 字节起始码 `00 00 00 01` 造成的「1 字节空单元」）。
12. **参考帧同源**：`pattern.hpp` 是编码/解码探针唯一的图案来源。解码探针按「输出序号 + `--skip`」调用 `MakePatternFrame(width,height,skip+index)`，再用 `BgraToNv12` 生成参考 Y 平面。PSNR 为全局 MSE、SSIM 为 8×8 非重叠块（`C1=(0.01*255)^2`、`C2=(0.03*255)^2`），`non_black_ratio` 统计解码 Y>24 的样本。

## 6. 已知缺口与不确定的地方

1. **B 帧 / 重排序未验证**：P1 编码器关闭了 B 帧，回环是严格 1 进 1 出。解码器接口支持 `Flush` 排空，并维护 pts/keyframe 的 FIFO 队列，但「B 帧重排序后队列顺序与显示顺序」只在无 B 帧下验证过；遇到 B 帧时 `pending_pts_`/`pending_keys_` 的对齐假设需要重新审查。
2. **色彩矩阵未显式声明**：解码 Y 与参考 Y 都按 BT.601 limited 口径（`bgra_to_nv12.cpp`）比较，但 SPS VUI 里的 matrix_coefficients 未解析；本机 MF 解码器与编码器默认一致，所以 PSNR 很高（56 dB）。若码流声明 BT.709 或 full-range，Y 平面会整体偏移，本探针的 PSNR 会偏低；需要后续解析 SPS VUI 或改用 `MFFrameRate/ColorInfo` 属性。
3. **丢帧对齐依赖 `--skip`**：参考帧按**输出序号**生成，`--skip N` 表示「解码输出的第 0 帧对应图案第 N 帧」。若解码器在开头丢帧（例如缺少 SPS/PPS 的前导包）或发生时间戳重排，需要人工指定 `--skip`，探针不会自动对齐。当前 60/60 无需 skip。
4. **软件解码性能**：1080p 单线程约 35 ms/帧（≈28 fps），不满足 30fps 实时余量；本探针还额外做了逐像素 PSNR/SSIM。产品路径若要 1080p30，需要评估硬解（本实现明确只选同步软件 MFT，`caps().hardware=false`）或多线程。
5. **仅 NV12**：输出类型枚举里若没有 NV12（例如只有 YUY2/P010），返回 `NotSupported`，不做软件二次转换。`DecoderConfig.chroma` 只接受 `Yuv420`。
6. **aperture 裁剪只处理整数偏移**：`MFVideoArea` 的 `OffsetX/Y.value` 按整数像素处理，`fract` 部分忽略；常见码流是 0 偏移，故未做亚像素。
7. **输出缓冲 pitch 的退化路径**：无 `IMF2DBuffer` 时假定连续缓冲且 `stride = 编码宽度`，并用 `GetCurrentLength()` 反推对齐高度。如果某 MFT 的 pitch 大于编码宽度却又没有 2D 接口，UV 起点会算错；本机走的是 2D 路径，退化分支未在真实 MFT 上验证。
8. **HRESULT 不可外部获取**：同编码器，`last_hresult_` 只在私有成员 + `OutputDebugStringA`，公共 `Status` 不携带 HRESULT。
9. **MF 生命周期**：`decoder_mf.cpp` 与 `encoder_mf.cpp` 各自维护一份进程级 `MFStartup/MFShutdown` 引用计数；`MFStartup` 本身可嵌套，二者同时链接不会互相破坏，但属于重复实现（因为不允许改 `encoder_mf.cpp`）。`CoInitializeEx` 只做一次、不 `CoUninitialize`。
10. **未做外部交叉验证**：未用 ffmpeg/ffplay 解码同一 `out.h264` 对比；本次验收是「MF 编码 → MF 解码 → 与同源参考帧比 PSNR/SSIM」。跨实现一致性（例如 ffmpeg 解出的 Y 与 MF 解出的 Y）未测。
11. **未测分辨率/长时稳定性**：只跑 1920×1080、60 帧；4K、长时间（数千帧）、运行中分辨率切换（STREAM_CHANGE 多次）未覆盖。
12. **探针 `--frames` 语义**：它限制「最多喂入多少个访问单元」，不是严格断言；判据固定为 `frames>=55`。若码流本身帧数少于 55，探针会如实失败。
