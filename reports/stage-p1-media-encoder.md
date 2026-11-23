# P1-5 媒体层：H.264 编码器（Windows / Media Foundation 软件 MFT）

日期：2026-11-23
范围：`native/common` 编码接口 + BGRA→NV12 + `native/win_media` MF 实现 + 离线验收探针 + 单测。
未改动任何 `CMakeLists.txt`、`coord/`、`README.md`、`DOC/`、`native/win_media/media_engine.cpp`、
`win_internal.hpp`、`input_win.cpp`、`native/client|host`、`tools/ci`。

## 1. 交付文件

| 文件 | 类型 |
| --- | --- |
| `d:\MyProg\NYCDesk\native\common\include\nycdesk\media\encoder.hpp` | 新增：EncoderKind / EncoderConfig / EncodedPacket / VideoEncoder / CreateVideoEncoder |
| `d:\MyProg\NYCDesk\native\common\include\nycdesk\media\decoder.hpp` | 新增：仅声明 VideoDecoder / DecoderConfig / DecodedFrame / CreateVideoDecoder（批次 2 实现） |
| `d:\MyProg\NYCDesk\native\common\include\nycdesk\media\color_convert.hpp` | 新增：Nv12Layout / ComputeNv12Layout / BgraToNv12 |
| `d:\MyProg\NYCDesk\native\common\src\media\bgra_to_nv12.cpp` | 新增：纯逻辑 BGRA8→NV12，零分配 |
| `d:\MyProg\NYCDesk\native\win_media\encoder_mf.cpp` | 新增：MFT 枚举/激活/协商/编码，实现 CreateVideoEncoder |
| `d:\MyProg\NYCDesk\tests\hil\gcad0\probe\mf_encode_probe.cpp` | 新增：BMP 生成 + 60 帧编码 + Annex-B 自解析 CLI |
| `d:\MyProg\NYCDesk\tests\native\color_convert_test.cpp` | 新增：suite `color_convert`，5 个用例 |
| `d:\MyProg\NYCDesk\reports\stage-p1-media-encoder.md` | 本报告 |

给 CMake 注册用的最小信息（未改 CMake）：
- common 库加入 `native/common/src/media/bgra_to_nv12.cpp`；
- win_media 库加入 `native/win_media/encoder_mf.cpp`，并链接 `mfplat mfuuid ole32 oleaut32`；
- 单测加入 `tests/native/color_convert_test.cpp`；
- 探针加入 `tests/hil/gcad0/probe/mf_encode_probe.cpp`，同样链接上述库。

## 2. 实测编码参数

| 项 | 值 |
| --- | --- |
| 实现 | Windows MF `MFT_CATEGORY_VIDEO_ENCODER` + `MFVideoFormat_H264` 软件同步 MFT（异步 MFT 用 `MF_TRANSFORM_ASYNC_UNLOCK=FALSE` 解锁） |
| 输出封装 | Annex-B（起始码 00 00 01 / 00 00 00 01），非 AVCC |
| 分辨率 | 1920×1080（奇数宽高向下取偶；本次为偶数） |
| 帧率 | 30fps（`MF_MT_FRAME_RATE = 30/1`） |
| 输入像素 | NV12（`MFVideoFormat_NV12`），由 BGRA8 在 CPU 转换 |
| 目标码率 | 8000 kbps（`MF_MT_AVG_BITRATE = 8,000,000`） |
| 最大码率 | 配置项 12000 kbps，**未映射到 MFT**（见缺口） |
| 关键帧间隔 | 60 帧（`MF_MT_MAX_KEYFRAME_SPACING = 60`）；实测场景变化仍会插入额外 IDR |
| 低延迟 | `MF_LOW_LATENCY=TRUE` + `CODECAPI_AVEncCommonLowLatency` + `AVEncMPVDefaultBPictureCount=0` + `AVEncCommonRealTime` |
| 实测延迟 | 修复前：10 帧输入 0 个输出包、60 帧输入仅 43 个访问单元；修复后：10 帧→10 AU、60 帧→60 AU（1 进 1 出） |
| 实测切片 | 1080p 每帧 11 个 VCL NAL（MFT 自动多 slice），一个 `EncodedPacket` 聚合整帧；640×360 每帧 3 个 VCL NAL |
| 实测关键帧 | 60 帧共 2 个 IDR（第 1 帧 + 后段一个，推测为场景变化触发），均带 SPS/PPS |
| 实测 RequestKeyframe | `Ok`；在第 5 帧后请求，第 6 帧输出 IDR，`frame_id=6`、`nals=6`、`has_sps_pps=1` |

## 3. 可复现的编译与运行命令

PowerShell（MSVC 14.44.35207 + SDK 10.0.26100.0，x64）：

```powershell
$MSVC='C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207'
$SDK='C:\Program Files (x86)\Windows Kits\10'; $VER='10.0.26100.0'
$env:INCLUDE="$MSVC\include;$SDK\Include\$VER\ucrt;$SDK\Include\$VER\shared;$SDK\Include\$VER\um;$SDK\Include\$VER\winrt;$SDK\Include\$VER\cppwinrt"
$env:LIB="$MSVC\lib\x64;$SDK\Lib\$VER\ucrt\x64;$SDK\Lib\$VER\um\x64"
$env:PATH="$MSVC\bin\Hostx64\x64;$env:PATH"
$T="$env:TEMP\nycdesk-enc"
New-Item -ItemType Directory -Force -Path $T | Out-Null
Set-Location 'd:\MyProg\NYCDesk'

# 逐 TU 严格编译（全部 0 告警）
cl /nologo /c /std:c++17 /W4 /WX /permissive- /utf-8 /EHsc /I d:\MyProg\NYCDesk\native\common\include /I d:\MyProg\NYCDesk\native\win_media native\common\src\media\bgra_to_nv12.cpp /Fo"$T\color.obj"
cl /nologo /c /std:c++17 /W4 /WX /permissive- /utf-8 /EHsc /I d:\MyProg\NYCDesk\native\common\include /I d:\MyProg\NYCDesk\native\win_media native\win_media\encoder_mf.cpp /Fo"$T\enc.obj"
cl /nologo /c /std:c++17 /W4 /WX /permissive- /utf-8 /EHsc /I d:\MyProg\NYCDesk\native\common\include /I d:\MyProg\NYCDesk\native\win_media tests\hil\gcad0\probe\mf_encode_probe.cpp /Fo"$T\probe.obj"
cl /nologo /c /std:c++17 /W4 /WX /permissive- /utf-8 /EHsc /I d:\MyProg\NYCDesk\native\common\include /I d:\MyProg\NYCDesk\tests\native tests\native\color_convert_test.cpp /Fo"$T\cctest.obj"
cl /nologo /c /std:c++17 /W4 /WX /permissive- /utf-8 /EHsc /I d:\MyProg\NYCDesk\tests\native tests\native\run_tests.cpp /Fo"$T\runtests.obj"

# 链接（探针最终链接命令；oleaut32 用于 VariantInit/VariantClear）
Set-Location $T
cl /nologo /EHsc probe.obj color.obj enc.obj mfplat.lib mfuuid.lib ole32.lib oleaut32.lib /Fe:mf_encode_probe.exe
cl /nologo /EHsc cctest.obj runtests.obj color.obj /Fe:color_convert_test.exe

# 运行
.\color_convert_test.exe --filter=color_convert
.\mf_encode_probe.exe --make-bmp "$T\pattern.bmp" --width 1920 --height 1080
.\mf_encode_probe.exe --encode "$T\pattern.bmp" --frames 60 --out "$T\out.h264" --bitrate 8000 --json
```

## 4. 探针原始输出

`--make-bmp`：

```json
{"bmp":"C:\\Users\\DHL\\AppData\\Local\\Temp\\nycdesk-enc\\pattern.bmp","width":1920,"height":1080,"bytes":8294400,"ok":true}
```

`--encode --frames 60 --bitrate 8000 --json`（stdout 单行 JSON，stderr 为人类可读行）：

```json
{"frames":60,"bytes":274471,"nals":726,"vcl":660,"keyframes":2,"first_has_sps_pps":true,"avg_bytes_per_frame":4575,"ok":true}
```

同次运行的 stderr：

```
输入=1920×1080 帧=60 码率=8000kbps 关键帧=2 起始码=726 VCL=660 首帧SPS+PPS=是 写出=成功
```

独立用 PowerShell 扫描 `out.h264` 的 NAL 分布（与探针口径一致）：

```
Name Value
---- -----
1     638    # 非 IDR VCL slice
5     22     # IDR slice（2 个关键帧 × 11 slice）
6     2      # SEI
7     2      # SPS（每个关键帧一份，无重复前置）
8     2      # PPS
9     60     # AUD，= 60 个访问单元，确认 60 帧全部出来
总字节 274471
```

产物：

| 文件 | 大小 |
| --- | --- |
| `C:\Users\DHL\AppData\Local\Temp\nycdesk-enc\pattern.bmp` | 8,294,454 字节（54 字节头 + 1920×1080×4） |
| `C:\Users\DHL\AppData\Local\Temp\nycdesk-enc\out.h264` | 274,471 字节 |

判据：`frames==60`、`keyframes>=1`（2）、`first_has_sps_pps==true`、`bytes>0` 全部满足，`ok=true`，进程退出码 0。

附带低延迟对照实验（同一探针，640×360）：修复前 `--frames 10` 输出 0 个 NAL；修复后 10 帧 → 10 个 AUD、30 个 VCL（3 slice/帧）、1 个关键帧、首帧带 SPS/PPS。

## 5. `color_convert` 单测原始输出

```
[ RUN      ] color_convert_layout_rounds_odd_size_down
[       OK ] color_convert_layout_rounds_odd_size_down
[ RUN      ] color_convert_solid_red_is_bt601_limited
[       OK ] color_convert_solid_red_is_bt601_limited
[ RUN      ] color_convert_gradient_is_monotonic
[       OK ] color_convert_gradient_is_monotonic
[ RUN      ] color_convert_skips_stride_padding
[       OK ] color_convert_skips_stride_padding
[ RUN      ] color_convert_rejects_bad_arguments
[       OK ] color_convert_rejects_bad_arguments

用例 5 个，失败 0 个，断言失败 0 处
```

覆盖：奇数尺寸取偶布局、纯红 BT.601 limited 落点、R 渐变 Y 单调、stride>width*4 时 padding 不混入、输出容量/空指针/短 stride/短输入行全部 `InvalidArgument`。

## 6. 关键实现说明（与代码注释对应）

1. **枚举与激活**：优先 `MFT_ENUM_FLAG_SYNCMFT|SORTANDFILTER`；若为 0 回退 `MFT_ENUM_FLAG_ALL`（文档禁止 ALL 与 SORTANDFILTER 组合）。逐个 `ActivateObject`，失败继续下一个。
2. **异步 MFT**：若属性里有 `MF_TRANSFORM_ASYNC`，写 `MF_TRANSFORM_ASYNC_UNLOCK=FALSE` 转同步；失败直接判不可用，避免 `ProcessOutput` 永远 `NEED_MORE_INPUT`。
3. **低延迟（实测必需）**：默认配置下 MFT 会积压约 17 帧（60 帧只出 43 个 AU，10 帧一个都不出）。已在 `SetOutputType` 前设 `MF_LOW_LATENCY=TRUE`，并在激活后/类型协商后再设 `ICodecAPI` 的 LowLatency、DefaultBPictureCount=0、RealTime。修复后严格 1 进 1 出。
4. **两条 ProcessOutput 路径**：读 `MFT_OUTPUT_STREAM_PROVIDES_SAMPLES`；MFT 自带 sample 时传 `pSample=nullptr` 并把返回 sample 接管释放；否则自建 `IMFSample+IMFMediaBuffer`（尺寸取 `max(cbSize, 一帧 NV12)`）。
5. **SPS/PPS**：`SetOutputType` 后从 `GetOutputAvailableType(0,0)` 读 `MF_MT_MPEG_SEQUENCE_HEADER` 缓存；首个输出时若仍为空再补读一次。若样本是 IDR 且自身不含 SPS/PPS，则把缓存的序列头前置到包首；若已带内则**不重复前置**。`has_sps_pps` 由最终包内容扫描得出。本机实测 MF 已带内输出 SPS/PPS，前置分支未实际触发（逻辑保留）。
6. **动态码率**：`SetTargetBitrate` 走 `FLUSH → 以新 MF_MT_AVG_BITRATE 重设输出类型 → BEGIN/START_STREAMING → RequestKeyframe`；失败会回滚旧码率并返回具体 Status，不静默。
7. **RequestKeyframe**：`ICodecAPI::IsSupported(CODECAPI_AVEncVideoForceKeyFrame)` 通过才 `SetValue`，否则 `NotFound`。本机实测返回 `Ok` 且下一帧变 IDR（见 §2）。注：26100 SDK 把 `CODECAPI_*` 展开为 `__uuidof(...)` 右值，代码里先按值拷贝到 `const GUID` 再取地址。
8. **错误码**：所有 HRESULT 经 `FromHr` 映射到现有 `Status`；原始值存 `last_hresult_` 并写 `OutputDebugStringA`。
9. **解码器**：`decoder.hpp` 只有声明与语义注释，无实现（批次 2）。

## 7. 已知缺口与不确定的地方

1. **不支持缩放**：`Encode` 只接受与 `Configure` 相同（取偶后）尺寸的 BGRA，没有内部 swscale；尺寸变化必须重新 `Configure`（会 FLUSH）。
2. **硬编未启用**：`prefer_hardware` 被忽略；始终选软件 MFT，`caps().hardware=false`。NVENC/AMF/QSV 仅是枚举占位。
3. **动态码率是「重配级」而非无缝**：`SetTargetBitrate` 会 FLUSH，丢弃尚未取出的输出，并插入新关键帧；切换点前应主动取空。`max_bitrate_kbps` 未映射（MF H.264 输出类型没有 max-bitrate 属性；可考虑 `CODECAPI_AVEncCommonMaxBitRate`，本批未做）。
4. **编码器接口没有 Drain/Flush**：探针无法在文件末尾显式排空 MFT。当前依赖低延迟实现 1 进 1 出（本机已验证 60/60）。若某些 MFT 忽略 `MF_LOW_LATENCY`，最后若干帧会滞留在 MFT 内；这是接口契约层面的缺口，建议批次 2 或 P2 增加 `Drain()`。
5. **关键帧间隔只是上限**：`MF_MT_MAX_KEYFRAME_SPACING=60`，但场景变化仍会触发额外 IDR（实测 60 帧 2 个）。若要「严格每 60 帧一次」，需自建计数并在需要时 `RequestKeyframe` + 抑制 MFT 的自动 IDR（后者没有标准属性）。
6. **多 slice 依赖**：一个 `EncodedPacket` = 一个 MFT 输出样本（一个访问单元），`frame_id` 按「1 输入 → 1 输出包」的 `pending_ids_` 队列映射。本机 1080p 每帧 11 个 VCL NAL 仍是一个包；若未来换用会拆分/合并访问单元的 MFT，该映射需复核。`nals` 是起始码总数而非帧数。
7. **HRESULT 原始值不可外部获取**：公共 `Status` 只有 8 个值，没有携带 HRESULT 的通道；`last_hresult_` 是私有成员，仅通过 `OutputDebugString` 暴露。若排障需要，应在接口层增加诊断字段（本次按「不新造错误码体系」纪律没加）。
8. **非线程安全**：同一实例的 `Encode/TakePacket/Configure` 必须单线程串行；已在头文件写明。未加锁（避免热路径开销）。
9. **时间戳**：`pts_us*10` 转 100ns 交给 MFT；要求单调递增。重复/回退时间戳会收到 MFT 错误，本层不做重排或插帧。
10. **色彩**：BT.601 limited 整数近似；未设置/无法确认 SPS VUI 色彩声明。仅适用于 SDR 屏幕内容；HDR/广色域是已知缺口。
11. **SPS/PPS 来源**：依赖 MFT 的 `MF_MT_MPEG_SEQUENCE_HEADER`（本机在 `GetOutputAvailableType` 可取到）。不同厂商/版本的 MFT 若只给 AVCC 长度前缀，`ReadSequenceHeader` 返回 `NotSupported` 而非输出坏流（已做起始码检查）。
12. **低延迟属性的普适性**：只在本次机器（MSVC 14.44 + SDK 26100）验证有效；其他机器的 MF H.264 MFT 是否同样响应 `MF_LOW_LATENCY` 未知。
13. **探针 BMP 范围**：`--make-bmp` 只写 32bpp top-down BI_RGB；`--encode` 的读取器支持 24/32bpp BI_RGB（含 bottom-up），不支持压缩 BMP/调色板。
14. **未验证项**：未用外部解码器（ffplay/ffprobe）交叉验证码流可解性；本次验收只做 Annex-B 结构自检 + SPS/PPS/IDR 判据。未测 4K、未测长时间（>60 帧）码率稳定性。
15. **MF 生命周期**：`MFStartup/MFShutdown` 进程级引用计数；`CoInitializeEx` 只做一次且不 `CoUninitialize`（避免跨线程反初始化的线程亲和陷阱）。
