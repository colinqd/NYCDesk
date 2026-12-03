# NYCD-114：帧管线真优化 —— GPU 缩放 + GDI 只读裁剪矩形

分支 `perf/gpu-scale-wgc`，base `12b03d56`；已两次 `git merge main`（`7d5e3cde` → 再 `0b28e509`，NYCD-117）对齐基线。
本文件同时放在仓库 `reports/NYCD-114.md` 与 `~/.capy/drive/captain-captain/reports/NYCD-114.md`。

## Outcome

**结论一句话**：NYCD-113 量到的那两跳（整屏读回 8.3MB、CPU 上 HALFTONE 重采样 9–24ms）里，
贵的那一跳根本没必要在 CPU 上做 —— WGC 的帧本来就在 D3D11 表面上。把「裁哪一块、缩到多大」
下推给捕获层，在 GPU 上做完再读回目标尺寸，**整屏运动从 26.9 fps 到 30.6 fps（顶到 33.3ms 的
节拍上限）、Σ 段耗时 35.2 → 9.4ms**；GDI 兜底路径只 BitBlt 裁剪矩形，**24 → 30 fps**。
节拍规则一条没改，fps 判据一条没改。

### 1. 交错 A/B（同一分钟里交替跑改前/改后二进制，各 3 次重复）

口径：150 帧、`--text-protect`、`--paced`（照 `host_runner.cpp` 的「到点才取、不追帧」），
负载 `drag` = 一块接近全屏的窗来回位移（整屏脏区），`local` = 右下角小窗动画。
探针 `frame_pipeline_probe`，改前 = `12b03d56` 编出的二进制，改后 = 本分支 + `--gpu-scale`。

| 负载 | 后端 | 版本 | 抓屏 p50 | 缩放 p50 | 判脏 | 文字 | 编码 | 发送 | **Σ p50** | **周期 p50** | 等效 fps |
|---|---|---|---|---|---|---|---|---|---|---|---|
| drag | wgc | 改前 | 4.15 | 23.32 | 0.25 | 3.91 | 3.41 | 0.11 | **35.15** | **37.12** | 26.9 |
| drag | wgc | 改前 | 4.13 | 21.27 | 0.23 | 3.32 | 3.06 | 0.10 | **32.11** | **35.20** | 28.4 |
| drag | wgc | 改前 | 5.10 | 24.65 | 0.26 | 3.85 | 3.22 | 0.10 | **37.18** | **39.86** | 25.1 |
| drag | wgc | **改后** | 2.83 | **0** | 0.22 | 3.54 | 3.17 | 0.10 | **9.86** | **31.50** | **31.7** |
| drag | wgc | **改后** | 2.30 | **0** | 0.23 | 3.67 | 3.03 | 0.10 | **9.33** | **32.59** | **30.7** |
| drag | wgc | **改后** | 2.82 | **0** | 0.23 | 3.23 | 3.07 | 0.10 | **9.44** | **32.63** | **30.6** |
| local | wgc | 改前 | 5.96 | 23.44 | 0.24 | 3.66 | 3.15 | 0.10 | **36.55** | **39.49** | 25.3 |
| local | wgc | **改后** | 18.68* | **0** | 0.22 | 3.62 | 2.97 | 0.09 | **25.59** | **39.28** | 25.5 |

单位 ms。`*` local 档的「抓屏」里主要是**等 DWM 出下一帧**（这档激励每秒只变几次，
`Acquire` 会一直等到预算耗尽），不是 CPU 成本 —— 同一轮 `timeouts=19`。所以 local 档的
收益不能读抓屏列，只能读 Σ：36.6 → 25.6ms，且周期受「有没有新帧」支配（改前改后都在 39ms 上下）。

**p95**：周期 p95 改前 47.5–71.0 → 改后 47.7–48.5（drag）。p95 里剩下的是 WGC 等帧 +
节拍循环 `Sleep(1)` 的粒度，与流水线耗时无关（改前改后都在同一条水平线上）。

**证据**：`reports/evidence/frame-gpu/ab/`（`r{1,2,3}-{before,after}-*`），
`reports/evidence/frame-gpu/{baseline,before,after}/` 是全矩阵（含不 paced 的格子）。

### 2. GDI 兜底：只 BitBlt 裁剪矩形（S 项）

| 场景（drag, paced） | 抓屏 p50 | 缩放 | Σ p50 | 周期 p50 | 等效 fps |
|---|---|---|---|---|---|
| 整屏读回 + CPU 缩放（改前） | 16.41 / 16.41 / 16.16 | 18.09 / 17.99 / 18.04 | **41.5 / 41.1 / 41.1** | **41.7 / 41.8 / 41.1** | 24.0 |
| 同一二进制**不带开关**（老路径对照） | 16.52 / 15.99 / 17.28 | 17.96 / 18.74 / 17.77 | **41.1 / 41.3 / 42.1** | **41.7 / 41.8 / 42.0** | 23.9 |
| 只 BitBlt 1080×606 裁剪区（改后） | 9.83 / 9.35 / 9.30 | 0 | **15.8 / 15.1 / 15.1** | **33.6 / 31.9 / 33.0** | **30.0** |

判据：像素少到什么程度，BitBlt 就便宜到什么程度 —— 1080×606 是整屏的 31.5%，
实测 16.4 → 9.4ms（不是线性，DIB 表面填 0 与 CAPTUREBLT 合成分摊吃掉了固定成本），
但 Σ 与周期是硬指标：41.7 → 32ms，进 33.3 预算。

WGC 的 1:1 裁剪同口径：`crop-wgc-drag` Σ **8.02 / 7.90 / 8.02**，周期 p50 **32.7 / 32.8 / 32.3**。

### 3. 孤立对照：这一跳本来该多少钱

`--gpu-scale-split`：自造一块 1920×1080 的 D3D11 源纹理，两条路都跑**产品里的实现**
（`StagingReader` + `GdiFrameScaler` / `D3dFrameDownscaler` + `StagingReader`），不依赖 DWM 出帧：

| 路径 | 拆解（p50） | 合计 | p95 |
|---|---|---|---|
| CPU（改前） | 整帧读回 8.3MB **1.34** + HALFTONE 重采样 **8.07** | **9.41** | 10.5 |
| GPU（改后） | 视频处理器 Blt **0.06** + 只读回 2.6MB **1.16** | **1.22** | 1.61 |

内容对不对（没有视觉能力，只能靠与 CPU 路径逐像素比）：
`gpu_vs_cpu mean_abs_diff=0.267/255 max_abs_diff=37 mean_b=125.6 mean_g=126.5 mean_r=75.1 mean_b_cpu=125.4`
—— 均值通道一致说明**没有色彩/范围漂移**，差值集中在边缘（两种滤波器的差异）。
1:1 裁剪的精确性：`crop_exact compared_bytes=2617920 mismatched_bytes=0`。

### 4. 为什么第 3 项（并行化）没做

任务书要求「先回答能不能让抓屏与编码不互相阻塞，**只有在 1、2 的数字证明还需要时才做**」。
现在的数字：整条管线 Σ p50 = 9.4ms（WGC 全屏动，paced），节拍预算 33.3ms，**余量 24ms**；
其中最贵的一跳是文字保护 3.5ms 与编码 3.2ms，抓屏本身只剩 2.3–2.8ms。
把抓屏搬到第二条线程最多再省 2.8ms，却要引入双缓冲的所有权、帧池释放时机、编码器单线程契约
（`encoder.hpp` 明写「同一线程串行」）三类新风险。**结论：不需要，不做。** 什么时候需要再回来做：
当 Σ 的 p95 连续超过 25ms（现在 9.9 的 p95 拿不到，抓屏段 p95 里混着等帧，见 §1 的脚注）。

## 根因

### 为什么会这样

1. **接口形状把优化锁死了**：`FrameScaler::Scale(const std::uint8_t* src, …)`
   （`native/common/include/nycdesk/media/interfaces.hpp:246` 起）只接受 CPU 指针。
   这条契约是 GDI 时代写的 —— 那时帧本来就躺在一块 DIB 里。WGC 上线后帧改在 D3D11 表面上，
   而契约没变，于是**任何缩放都必须在读回之后**：先花 4–5ms 把 8.3MB 搬进内存，再花
   9–24ms 用 GDI 光栅器重采样。这不是某个函数写得慢，是「谁能看见那块表面」上的分工问题：
   捕获层看得见，但它觉得自己只负责抓；缩放层负责缩，但它只拿到字节。
2. **HALFTONE 是质量选择，把成本推到了 9–24ms**：`frame_scaler_gdi.cpp:112` 强制 HALFTONE
   （三倍下采样后文字还能认）。NYCD-113 实测 COLORONCOLOR 只要 0.34ms —— 也就是说这 9ms
   全是**滤波**买的，不是「缩放」这件事本身的价钱。而在 GPU 上做同一件事是 0.06ms 的 Blt。
3. **WGC 的帧池只有 3 个槽位**：任何一条额外的 GPU 引用（比如把输入视图缓存起来跨帧用）
   都会让帧池再也进不了新帧，表现出来是「抓屏永远 Timeout」——**看起来像画面静止，
   实际是我们自己扣着槽位不放**。这是这条优化最容易踩、也最难归因的坑（见 §「我怎么让它红过」①）。
4. **`CaptureRequest.max_width/max_height` 一直在那儿，从来没人填**：
   `interfaces.hpp` 的请求结构里有这两个字段（注释写「0 = 不限制」），Windows 侧一个都没读。
   架构上留了位，实现上是空的 —— 于是「降规格」只能走读回之后再缩这条路。

### 为什么以前没发现

1. **只有编码器有逐帧计时**。宿主的 `encoder_latency` 指向 2.7ms，所有讨论都停在「编码不是瓶颈」；
   抓屏要 `NYCDESK_CAPTURE_TRACE=1` 才打，缩放与发送**一直没有计时**。NYCD-113 补上这两段计时，
   才第一次看见缩放是最大的一跳 —— 在此之前它在这条管路里是**不可见**的。
2. **验收钉死了 GDI**：`tools/test/e2e/android_control_e2e.ps1` 里写死 `--capture gdi`，
   而 GPU 快路的入口在 WGC 那一条。也就是说：验收量的那条路上**根本不存在**这条优化的机会，
   而产品默认走的 WGC 那条从来没进过验收。
3. **`--max-width` 这一档（本机探针的 `--out-width 1080`）是最近才有的**。它出来的时候
   量的就是「CPU 缩 19ms」，于是这个数字被当成了缩放的固有成本，而不是「路径选错了」的成本。

## 改动（file:line）

| 文件 | 改动 |
|---|---|
| `native/common/include/nycdesk/media/interfaces.hpp:95-125` | `SourceRegion` 上移到 `CaptureBackend` 之前；新增 `FrameGeometry{region,out_width,out_height}` |
| 同上 `:158` | 新增 `CaptureBackend::SetFrameGeometry`，**默认返回 NotSupported**（与 `cursor_baked` 同一套「加能力不改所有实现」的写法）。返回码是承诺：Ok = 之后每帧就是该几何；做不到的后端什么都不许改 |
| `native/win_media/d3d_scale.hpp` / `.cpp`（新，369 行含注释） | `D3dFrameDownscaler`：`ID3D11VideoDevice`/`VideoProcessor` 把源纹理的 region 缩到目标尺寸；枚举器/处理器/输出纹理按 (输入,输出) 尺寸复用；**输入视图用完立刻释放**（帧池槽位）；色彩空间钉成全范围 RGB |
| `native/win_media/capture_wgc.cpp:246` | `WgcCapture::SetFrameGeometry`：登记请求；判死（NotSupported）后不再试 |
| 同上 `:672` | `WgcCapture::ReadWithGeometry`：三条读回路径 —— 整帧 / `CopySubresourceRegion` 只裁一块（1:1 逐像素精确）/ 视频处理器缩放后只读回目标尺寸。越界的 region 退回整帧且不裁到帧内；GPU 失败退回整帧并如实交出 `frame.width/height` |
| `native/win_media/capture_gdi.cpp:123` | `GdiCapture::SetFrameGeometry`：只在「输出尺寸 == region 尺寸」时接（纯裁剪）。缩放不搬进捕获层 —— 那会把缩放的耗时藏进抓屏计时 |
| `native/win_media/capture_gdi.cpp:169-215` | 裁剪时 DIB 表面就是 region 尺寸，`BitBlt` 只读那一段，光标合成的原点跟着 `origin + region.xy` |
| `native/win_media/media_engine.cpp:419` | `StagingReader::ReadRegion`（`CopySubresourceRegion` + 共用同一份 `CopyOut` 的 Map 循环）；`SwitchableCapture`/`WinMediaEngine` 转发 `SetFrameGeometry` |
| `native/common/src/session/host_runner.cpp:1325-1498` | 计划（`ComputeViewportCrop`/`ComputeScaledSize`）提前到 Acquire **之前**算，先发几何请求再取帧；`capture_delivered` 按帧的实测宽高判定；源几何变了就重算计划并作废请求 |
| 同上 `:1556-1582` | 已交付的帧跳过 CPU 缩放；日志 `video_scale … gpu=1 capture=<level>`；ack 的 `source_*/out_*` 仍按帧的实测值上报 |
| 同上 `:1508` | 几何请求生效时不再拿帧尺寸比显示器尺寸（否则每 5s 重建一次采集） |
| `tests/hil/gcad0/probe/frame_pipeline_probe.cpp` | 新增 `--gpu-scale` / `--region x,y,w,h` / `--dump-bmp` / `--gpu-scale-split`（默认**关**：不加开关时与改前逐字节同路径，同一份二进制能量前后） |
| `native/win_media/CMakeLists.txt:203` | 新源文件登记 |
| `tools/ci/dup_baseline.json` + `rules.lock.json` + `reports/stage-b-metrics.md` | 合并 main 后按 `dupcheck --update-baseline` 的提示刷新棘轮基线，并按 `rules_guard --update-lock --why` 重签（ratio_max=0.03 未改，cap 14998→15186 是总 token 增长的派生值） |

## 我怎么让它红过

1. **帧池饿死（真踩到的 bug，不是构造的）**：第一版把 `ID3D11VideoProcessorInputView` 当成员缓存
   起来跨帧复用。现象：2 帧之后 `Acquire` 永远 Timeout（`timeouts=478`、周期 17.3 秒），
   看起来像「WGC 在这台机器上坏了」。改成局部视图、Blt 后立刻释放 → 150 帧连续无 Timeout。
   **教训**：WGC 给的是 3 个槽位的池，任何跨帧持有的 GPU 引用都会让池饿死，而且**不报错**。
2. **裁剪源点写错**：把 `D3D11_BOX` 的 left/top 写死 0（等价于「忽略 region 原点」）→
   `crop_exact compared_bytes=2617920 mismatched_bytes=1398980`（改前是 0）。这条钉的是
   「1:1 裁剪逐像素精确」。
3. **源矩形错位 8 像素**：`VideoProcessorSetStreamSourceRect` 左移 8 → `gpu_vs_cpu`
   `mean_abs_diff 0.267 → 0.786`、`max_abs_diff 37 → 215`。说明内容比对不是空断言
   （阈值不锋利，但方向明确：8px 就能看出来）。
4. **色彩空间那条红不了 → 写 NOT-PROVABLE**：把 `RGB_Range` 设成 limited（16–235）后
   `mean_abs_diff` 一个字节都没变 —— 这块驱动（NVIDIA RTX 4050 / 32.0.15.6092）对 BGRA→BGRA
   的 Blt 忽略了这个设置。所以「钉全范围」这行代码**无法在本机被证伪**，见 Needs。
5. **探针自己的假绿**：第一版把「整帧原尺寸」也计成「捕获后端交付了目标几何」
   （`geometry_frames=3` 而 `want_resample=0`），会把「什么都没做」报成快路命中。
   修好后 `scale_path` 只有真发生过重采样才报 `capture`。
6. **产品接线的回归被现成用例抓住**：第一版只给「捕获路径」算计划，`--stimulus-bmp` 档
   （`InProcessHost`，不建 MediaEngine）的计划直接丢了 —— MinGW ctest 的
   `viewport_ack_truth_crops_for_real_with_scaler` 报 8 处断言失败（`scaled.calls == 0`、
   ack 的 `out_*` 回了 640×360 而期望 320×180、`reason=Geometry` 而期望 `Normal`）。
   修好（激励路径也更新源几何并重算计划）后该用例通过。这条用例正是 NYCD-105 为「ack 不许
   报假几何」立的，我的改动差点把它退回改前。

## 验证

| 项 | 结果 |
|---|---|
| MSVC `/W4 /WX` 全量（合并 main 后） | **零告警**（`build/win_media/build.log`） |
| MSVC `ctest --test-dir build/win_media` | **26/27**。唯一红：`session_control_win` → `FAIL line 115: last_locked.load() == 0`。用例前提是「跑用例的人正坐在这台机器前」，此刻会话报锁屏（显示器进入 Modern Standby 息屏，同一进程里 WGC 也拿不到 DWM 帧）。该用例与 `session_control_win.cpp` 在本分支上相对 main **零差异**（`git diff main --stat` 为空），且今天 09:44 同一份代码 27/27 通过、中间只隔了息屏。**判为环境红，不是回归**（未用「改断言」的方式弄绿） |
| MinGW `ctest`（合并 main 后） | **63/63 Passed**（36s；`build/ci/common-mingw-debug`） |
| `python tools/ci/runall.py`（合并 `0b28e509` 后） | **10/10 PASS**；dup `ratio=0.014455 tokens=14764/1021354 cap=15320 headroom=556 blocks=10 input_digest=b337c413…`（headroom 556，绿但已是黄色线 200 的 2.8 倍余量，下一批新测试仍要先抽夹具，别靠抬 cap） |
| `runall.py --selftest` | **44/44 DETECTED -> OK**（CREW 里统计数已从 36→44） |
| `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=22, messages=49, errors=31)` |

复现命令（仓库根，先 `bash tools/build/build_win_media.sh`）：

```bash
# 这一跳该多少钱（不需要 DWM 出帧，锁屏/息屏也能跑）
build/win_media/frame_pipeline_probe.exe --gpu-scale-split --frames 60

# 整屏运动：改前 / 改后（同一份二进制，只差一个开关）
build/win_media/frame_pipeline_probe.exe --level wgc-display --motion drag --frames 150 --text-protect --paced
build/win_media/frame_pipeline_probe.exe --level wgc-display --motion drag --frames 150 --text-protect --paced --gpu-scale

# GDI 只读裁剪矩形（1:1 视口）
build/win_media/frame_pipeline_probe.exe --level gdi --motion drag --frames 150 --text-protect --paced --region 0,0,1080,606 --gpu-scale

# 内容核对：整帧 vs 裁剪（同一画面，静态激励），BMP 逐字节比
build/win_media/frame_pipeline_probe.exe --level gdi --motion none --frames 3 --no-scale --dump-bmp full.bmp
build/win_media/frame_pipeline_probe.exe --level gdi --motion none --frames 3 --no-scale --region 100,100,1080,606 --gpu-scale --dump-bmp crop.bmp
# → crop.bmp 必须等于 full.bmp(100,100 起) 的那一块：实测 2617920 字节 0 差异
```

## 真机口径（DEFERRED）

本机是 NVIDIA RTX 4050 + AMD 780M 的混合图形笔记本，桌面 1920×1080。**真机没验**，原因与差距：

- **进不了真机**：设备在用户手上，且本机已有生产宿主（PID 22200，端口 7812）常驻，
  `nycdesk_host.exe` 的 `--profile test` 按设计拒绝启动（`host_instance reason=another_instance`），
  所以「真宿主 + 真客户端」这一口径只在探针里复现，不在产品进程里复现。
- **WGC 不是每条会话都拿得到**：NYCD-115 已把 `capture_level=` 打进了每条判据行。agent 会话里
  WGC 会拿 `E_ACCESSDENIED` 并降级到 GDI —— 那种环境下这条快路**不生效**（会诚实打
  `capture_geometry_request available=0 level=gdi`），GDI 的 1:1 裁剪仍然生效。
- **可能差在哪**：① 真机若只有 GDI（企业策略禁用 WGC / 容器会话），收益只剩 S 项那 9ms；
  ② 独显/集显的帧在别的适配器时，WGC 会跨适配器（`media_engine.cpp:315` 的注释），
  GPU 缩放的成本会跟着涨；③ 真机桌面内容比激励窗复杂，文字保护的 3.5ms 会变（那是既有的另一跳）；
  ④ 4K/150% 缩放下源是 3840×2160，读回成本翻四倍（但 GPU 缩放的成本仍然是 Blt + 目标尺寸读回）。
- **驱动差异**：色彩空间设置在**这块驱动上**被忽略（见「我怎么让它红过」④），另一块驱动上是否
  会真的做 limited-range 转换，本机无法回答。

## Needs

1. **拍板**：`native/win_media/d3d_scale.cpp` 走的是 `ID3D11VideoProcessor`（不引入 D3DCompile、
   不引入 cppwinrt）。要换成自写像素着色器以拿到更好的三倍下采样质量（现在与 HALFTONE 的
   `mean_abs_diff=0.267`，肉眼未验），需要新增 `d3dcompiler_47.dll` 依赖或预编译 DXBC 二进制 ——
   这是打包面的事，不在本线程权限内。
2. **一个生产宿主停掉的时间窗**（10 分钟）：跑真宿主 + 真客户端的回环会话，验证产品路径真的
   打了 `video_scale … gpu=1`、且 ack 的 `out_*` 与实际编码尺寸一致（本机被 PID 22200 挡住）。
3. **一次人工肉眼确认**：把 GPU 缩放后的帧与 CPU HALFTONE 的帧在同一张桌面上并排看一遍
   （文字、细线、渐变的锯齿感）。本组织当前档位无视觉能力，只能给数值。

## Cost

一个线程一轮，约 3 小时墙钟（其中：探针矩阵与 A/B 约 15 分钟、MSVC/MinGW/门禁约 10 分钟，
其余是读码、调试帧池饿死那条坑、以及等设备从息屏恢复）。没有动真机、没有注入输入、
没有 push、没有碰主工作区。

## Lesson

1. **「优化一个函数」和「换一条路径」是两件事**。这里最贵的一跳（HALFTONE 19ms）不是写得慢，
   是**位置错了**：它需要的输入（GPU 表面）在另一层手里。看到「某一步占了一半预算」时，
   先问一句「这一步必须在它现在所在的位置做吗」，再问「它能不能更快」。
2. **不报错的东西最危险**：WGC 帧池被自己的视图扣住时，系统给的是「没有新帧」——
   所有指标正常、CPU 空闲、画面不动，读起来像「桌面静止」。这类故障的判据不是错误码，
   是「同一台机器上老二进制会不会也这样」（我用 `12b03d56` 的二进制做了对照，才发现是我的锅）。
3. **1:1 与「缩一点」必须走两条代码路**：视频处理器的 1:1 不保证恒等（浮点相位 + 色彩空间），
   而 1:1 的验收判据是逐像素相同。用 `CopySubresourceRegion` 做纯裁剪，这条判据才有意义。
4. **产品的 ack 几何只能来自帧本身**。这次把「先要几何再取帧」搬进 `pump_video`，最容易的错法是
   顺手让 ack 报计划值 —— NYCD-105 已经踩过一次；这次是现成的
   `viewport_ack_truth_crops_for_real_with_scaler` 把我自己的回归抓住了（第一版丢了激励路径的计划）。
5. **合 main 后 `rules_guard` 会红**：`dup_baseline.json` 刷新会改 `abs_cap`，必须跟着
   `rules_guard.py --update-lock --why` 重签，否则第 10 道门禁红。这是合并流程的一部分，不是故障。
