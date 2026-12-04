# NYCD-136：宿主 `0xc0000005`（故障模块 unknown / 偏移 0x2）真机崩溃

**结论**：根因是 GPU 缩放快路上的**一张纹理被逐帧过度释放**（COM 引用计数被调用方的
`ComPtr` + `GetAddressOf()` 吃掉），第三帧前后输出纹理与输出视图一起被销毁，下一次
`VideoProcessorBlt` 拿着一个已释放的输出视图去调驱动虚函数 —— 表现就是「跳到地址 0x2
取指」的 DEP 访问冲突。分支 `fix/host-crash-av`，两处改动：崩溃取证（新增）+ 所有权修复（一行）。

---

## 1. 现场：事件日志那两行到底在说什么

| 现场事实 | 来源 |
|---|---|
| `2026-12-04 16:46:17`，`nycdesk_host.exe` 异常代码 `0xc0000005`，故障模块 **unknown**，故障偏移 `0x2`，进程 ID `0x6A70`（= 27248） | `Get-WinEvent -FilterHashtable @{LogName='Application'; Id=1000}` |
| 出事二进制：`C:\Users\DHL\.capy\work\NYCDesk-release\nycdesk_host.exe`（16:41 出货，main `54366d0a`，/GL 构建） | 同上「Faulting 应用程序路径」 |
| 该实例崩溃前 1.6 s 的最后一行：`capture_geometry_request region=1088x1080+831+0 dst=1080x1072` | `%LOCALAPPDATA%\NYCDesk\host-20261204-164533.log` 末 3 行 |
| 同一实例日志里 `capture_diag backend=wgc_display stage=gpu_scale status=ready`（GPU 缩放快路在跑），且**没有任何** `capture_fault` / `capture_fallback`（NYCD-134 的降档路径没走到） | 同日志 grep |
| 用户可见现象：「突然断开连接」= 宿主进程死掉，桌面壳重连不上 | 任务书 + 日志 `meta host exited code=-1073741819` |

### 1.1 用既有 dump 做归因（本机没有 cdb/windbg）

用的是自写解析器（`~/.capy/work/nycd136/mdparse.py`、`pdata.py`、`symbolize.py`），
直接读 `C:\Users\DHL\AppData\Local\CrashDumps\nycdesk_host.exe.27248.dmp`（25,312,505 B）：

```
exception: tid=1812 code=0xc0000005 flags=0x0 address=0x2 nparam=2 params=['0x8', '0x2']
  address NOT in any module
modules=96  host base=0x7ff65dce0000 size=0x000e0000
```

两条硬事实：

1. `ExceptionAddress = 0x2`，`ExceptionInformation[0] = 8` → **DEP：CPU 去取指**
   （8 = execute，不是读也不是写）。事件日志的「故障模块 unknown / 偏移 0x2」与这里
   逐字段一致：地址 2 不在任何映像里，所以系统说不出模块名。
   **这不是「某个函数里读到空指针」，是「跳到一个坏地址去执行」** —— 只有一条路能造成它：
   通过一个值已成垃圾的函数指针 / 虚表槽调过去。
2. 故障线程（tid 1812）的栈上压着 `d3d11.dll` 与 `nvwgf2umx.dll`（NVIDIA D3D11 UMD）
   的帧；候选返回地址里最深的 host 帧落在 `RunHost` 的 lambda `0x431b0..0x452d5`
   （8.5 KB，与 `pump_video` 的体量一致）。

**符号化方法**（可复现，不依赖符号服务器）：出货二进制是 `/GL` 构建（`.pdata` 2083 个函数、
`.text` 696 KB；普通 `/O2` 是 5392 个 / 1.27 MB）。原构建树
`~/.capy/work/wtdel/build/win_media` 里 `.obj` 与 `.lib` 都还在，直接用同一套
`link /DEBUG /MAP /OPT:ICF /INCREMENTAL:NO` 重链 → `.text` 与出货件 **93.9% 逐字节相同**、
`.pdata` 按序号 **1862/2083 完全相同**（其后的差异是累计 ±0x10 的位移），据此按序号对齐取符号。

**这份栈只能当方向性证据，不定案**：dump 里没有留下故障那一刻的 machine frame
（CONTEXT 的 `Rsp` 与栈区起点相同、`Rip` 在 ntdll 分发器里），所以无法做 `.pdata` 展开，
栈上的返回地址是**扫描**出来的，会混进上一次调用留下的陈旧值。上面的方向（D3D11/UMD +
`pump_video`）与第 2 节的定案结论一致，但定案用的是可断言的用例，不是它。

---

## 2. 根因：GPU 缩放快路把一张纹理逐帧过度释放

### 2.1 契约与调用点不一致

- `native/win_media/d3d_scale.hpp:36`（改前）：结果纹理交给 `*out`「**本对象持有**，
  下一次 Scale 前有效」→ 语义是**借出**，不转移引用。
- `native/win_media/d3d_scale.cpp`（改前）：`*out = output_.Get();` —— `Get()` 不加引用。
- 调用点 `native/win_media/capture_wgc.cpp:709-711`：

  ```cpp
  ComPtr<ID3D11Texture2D> scaled;
  gpu_status = gpu_->Scale(..., scaled.GetAddressOf());
  ```

  `ComPtr::GetAddressOf()` 的语义是「把所有权交给这个 ComPtr」。于是这个局部 ComPtr
  的析构函数**每帧替别人 `Release()` 一次**。

### 2.2 为什么会崩

引用计数从 2 开始（`output_` + 输出视图），每帧被吃掉 1：

| 帧 | 调用方持有时计数 | 该帧结束 | 结果 |
|---|---|---|---|
| 1 | 2 | 1 | 正常 |
| 2 | 1 | 0 | 纹理与它的输出视图被销毁 |
| 3 | — | — | `VideoProcessorBlt(processor_, output_view_, …)` 用**已释放的输出视图**调驱动虚函数 → 进程死 |

`output_view_` 是我们持有的 `ID3D11VideoProcessorOutputView`，它内部还指着那块已释放的纹理；
驱动（`nvwgf2umx.dll`）顺着失效的 COM 对象走到被复用的堆内存里，取到值 `2` 当函数指针调 ——
这就是 `0xc0000005` + **取指失败** + **地址 0x2** + 栈上全是 d3d11/UMD 帧的全部形状。

### 2.3 为什么以前没发现

1. **这条路只有在「有视口裁剪 **且** 输出尺寸 ≠ 裁剪尺寸」时才走**。它是 NYCD-114
   （`8215a28f`，2026-12-03）新加的：同一次改动里既引入了 `D3dFrameDownscaler`
   （`d3d_scale.cpp` 是该提交新增的文件），也引入了这个错误调用点 ——
   两者同一天进树，中间没有任何一段「只有其中一边」的历史。
2. **过度释放不产生任何错误码**。`video_scale … gpu=1` 每帧都正常打印，Blt 什么时候才炸
   取决于堆内存被谁、被多快地复用 —— 所以是「拖/缩一分钟左右才炸」，而不是一开就炸。
3. **Blt 失败时看起来会自愈**：`Scale` 失败分支里 `Reset()` + 递归重建整条处理链，
   于是大部分时候的表现是「偶尔一帧慢一点」，而不是「崩」。这层自愈把真正的错误
   从日志里抹掉了 —— 与 CREW「安全错误不许被重试逻辑洗掉」是同一类病。

### 2.4 修法（改一处，两个调用点同时被修好）

`native/win_media/d3d_scale.cpp:248`：

```cpp
const HRESULT copied = output_.CopyTo(out);   // 交出去就算数：*out 上是调用方自己的引用
if (FAILED(copied)) { return StatusFromHr(copied); }
```

`native/win_media/d3d_scale.hpp:37-51`：头注释改成「**已 AddRef**，谁接住谁 Release，
`ComPtr` 接住即正确」，并把这次现场写进去（注释里写「归我」挡不住 `GetAddressOf` 的写法，
所以改成交出去就算数）。

`frame_pipeline_probe.cpp:567`（HIL 探针）用的是同一个 `ComPtr` + `GetAddressOf` 写法，
同一个 API 一起被修好 —— 它也是「借出」的受害者，只是探针跑得短没撞上。

没有新增开关、没有 try/catch、没有改协议或阈值。

---

## 3. 崩溃自理（本任务另一半价值）

新增 `native/win_media/crash_handler.hpp` + `crash_handler_win.cpp`，在
`native/host/main.cpp:423` 的**第一行**安装（参数解析期崩了也有归因）。

特点（每条都是刻意选的）：

- **VEX 抄现场、UEF 打印**。只有 first-chance 的 VEH 站在故障帧下方，`CaptureStackBackTrace`
  能穿过 ntdll 的 machine frame 落回真正的调用链；在 UEF 里展开只能拿到分发器自己
  （本任务实测过一次，见第 4 节红证据）。共 48 帧 + 故障那一刻 `[rsp]` 上的返回地址。
- **一行机器可读**（脚本按它 grep）：
  `nycdesk_host_crash fault=0x2 module=unknown offset=0x2 code=0xc0000005 access=execute pid=… tid=… frames=0x…,…`
  外加 `_crash_site`（调用点）、逐帧 `_crash_frame n=<i> addr=… module=… offset=…`、
  `_crash_dump path=…`。
- **minidump** 到 `%LOCALAPPDATA%\NYCDesk\crashes\nycdesk_host.<pid>.dmp`
  （`MiniDumpNormal | WithThreadInfo | WithUnloadedModules`：够回答「哪个模块 + 偏移 + 调用链」，
  不写几百 MB —— 真机 C: 盘只剩几十 GB）。
- **绝不吞崩溃**：UEF 返回 `EXCEPTION_CONTINUE_SEARCH`，进程照原样按 `0xC0000005` 死。
- **快照必须就是致死的那一个**：first-chance 看见的异常有可能被别人的 SEH 接住（本仓库没有
  `__try/__except`，但驱动内部有）。UEF 里先比对 `ExceptionCode` / `ExceptionAddress`，
  对不上就整份作废、只报当前这一条 —— 把下一个人引到一个已经活下来的异常上，比少打一行更糟。
- **没有开关**：可执行文件的固定行为。宿主崩了而日志里没有 `_crash` 行，本身就等于
  「这次没走到取证」。
- 地址不在任何映像里时 `module=unknown offset=<地址本身>`，与事件日志同一口径。

---

## 4. 红/绿证据

### 4.1 GPU 缩放所有权（`ctest -R d3d_scale`，新增用例 `tests/d3d_scale_test.cpp`）

只碰 D3D11（不需要 WGC、不需要桌面），**照着现场那份调用写法**连跑 12 帧，
两组输出尺寸交替（1080x1072 / 1080x1014，就是现场日志里来回切的那两个）。

**红（修前，`d3d_scale.cpp` 仍是 `*out = output_.Get()`）**：

```
scale frame=2 Ok out=1080x1072
scale frame=3 Ok out=1080x1014
Segmentation fault          ← 第 4 帧，退出码 0xC0000005
```

**绿（修后）**：

```
scale frame=2 Ok out=1080x1072 refcount=2
...
scale frame=12 Ok out=1080x1072 refcount=2
PASS: d3d_scale
```

三条断言同时成立才算绿：① 第一帧 `Scale` 成功且输出尺寸 = 目标尺寸（不是整帧）；
② 输出像素与源一致（±8）—— 防止「什么都不做也返回 Ok」的实现蒙混过关；
③ 连续 12 帧全成功、且调用方持有期间的 `refcount` **逐帧恒定**
（少 1 = 有人替别人 Release；多 1 = 谁忘了 Release，两条都被这条钉住）。

### 4.2 崩溃自理（`ctest -R crash_handler`，新增用例 `tests/crash_handler_test.cpp`）

用例 fork 自己（`--crash-child`），装好取证后**真的跳到一个值为 0x2 的函数指针**上去执行，
父进程从外面验四件事：子进程退出码仍是 `0xC0000005`（取证不吞崩溃）、stdout 里有
`fault=0x2 module=unknown offset=0x2 access=execute`、有 `_crash_site` 且落在用例 exe 内、
有调用链且转储真的落盘。

**绿**：

```
crash_probe_crash fault=0x2 module=unknown offset=0x2 code=0xc0000005 access=execute pid=27040 tid=27044 address=0x2 frames=0x7ff6cd15632d,0x7ffa84476df6,0x7ffa84476595,0x7ffa8451a47e,0x2
crash_probe_crash_site addr=0x7ff6cd15318d module=crash_handler_test.exe offset=0x318d
crash_probe_crash_frame n=4 addr=0x2 module=unknown offset=0x2
crash_probe_crash_dump path=…\nycdesk_crash_probe_38188\crash_probe.27040.dmp
PASS: crash_handler
```

注意 `frames=…,0x2`：故障地址本身出现在第 5 帧 —— 展开确实穿过了 ntdll 的 machine frame
落回故障帧，这正是 UEF 里做不到的那一半。

**红（怎么造的）**：把子进程里的 `InstallCrashHandler(...)` 注释掉再编再跑，7 条断言全红：

```
FAIL: 必须打出 fault=0x2 module=unknown offset=0x2
FAIL: 必须打出异常代码 0xc0000005
FAIL: 取指失败必须归类为 access=execute（DEP），不是 read/write
FAIL: 必须打出 crash_site（调用方压进来的返回地址）
FAIL: 必须打出调用链（frames）
FAIL: 调用链里必须有调用方模块的帧
FAIL: 必须打出 crash_dump 行
FAILED: crash_handler 7 check(s)
```

而「子进程退出码仍是 0xC0000005」那一条**照旧通过** —— 崩溃本来就发生了，
缺的只是取证。「没有坏东西」与「好东西必须存在」正好落在两条不同的断言上。

---

## 5. 复现

### 5.1 桌面级（按现场造场景）

台子：`~/.capy/work/nycd136/repro.py`（仓库外，一次性脚手架）——
`--profile test` + 独立 `--identity-dir` / `--instance-dir` + 端口 18431/18432（**不碰 7812**），
`--video`，客户端按现场那两组几何来回扫（`--viewport-rect` 10 组 × 2，scale 1.0，
device 1080x1072）。宿主默认不授权注入（日志 `input_authorization=denied`），客户端不发输入。

| 轮次 | 时长 | 几何切换 | `video_static` 进出 | `tx_blocked_us` 峰值 | 是否崩 |
|---|---|---|---|---|---|
| run1 | 61 s | 300 | 76 / 75 | 226,704 µs（≥200 ms 共 12 次） | 否 |
| run2 | 300 s | 1055 | 349 / 349 | 830,554 µs（≥200 ms 共 165 次） | 否 |

**现场量级复现到了**（现场日志 `tx_blocked_us=212295`，同量级），但**没有崩**。原因写在
下面的「未做到」里：CLI 客户端的 `--viewport-interval-ms` 有 200 ms 硬地板，而现场 Android
客户端是 8–31 ms 一次；且这段跑完之前用户的桌面被锁（`LogonUI` 存在，WGC 零帧，run3/run4
`geometry_requests=0`），真机台子到此为止。我没有、也不会去动用户的登录会话。

### 5.2 无桌面级（决定性）

`ctest -R d3d_scale` 三次 `Scale` 就复现同一个崩溃（第 4 帧 `0xC0000005`）。
它把「跑一分钟才炸」的窗口压成 2 帧，不需要 WGC、不需要桌面、锁屏也能跑。

---

## 6. 测试与门禁（本分支实测）

| 项 | 结果 | 命令 |
|---|---|---|
| MSVC `/W4 /WX` 全量构建 | 0 告警 | `bash tools/build/build_win_media.sh`（构建目录 `D:\CapyData\build\nycd136`） |
| MSVC ctest | **29/29**（`-E local_input`；+2 = `d3d_scale`、`crash_handler`，改前 27） | `ctest -E local_input` |
| MinGW ctest | **68/68** | `cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug && ctest --test-dir build/ci/common-mingw-debug` |
| 门禁 | **10/10** | `python tools/ci/runall.py` |
| 门禁自测 | **44/44 DETECTED** | `python tools/ci/runall.py --selftest` |
| 协议生成物 | 一致（schema_rev=22，messages=49，errors=31） | `python protocol/codegen/gen.py --check` |

dup 三数（本轮工作区实测）：**dup 15165 / 总 1053374 = 1.44%**（阈值 3%），
**cap 15801 / headroom 636**，`input_digest abeb7c48fd1e`（基线 d34b4127f490 → 变了，
门禁判 `ratchet[stale]`，不报警）。未改 `dup_baseline.json`、未改 `rules.lock.json`。
门禁跑过之后 `reports/stage-b-metrics.md` 被它按本轮数字重写，一并进提交（那是门禁的输出，
不是手改）。

**未跑**（如实记）：Linux ctest、Flutter（`analyze`/`test`）、Android 单测、Go —— 本分支
只动 Windows 平台层与宿主薄壳，`native/common` 一行未改；MinGW ctest 68/68 已经覆盖
common 的全部用例。

---

## 7. 其它发现（未修，报给 Captain）

1. **`tx_blocked_us` 能到 830 ms**：run2 里 1055 次几何切换下，`fb_rx` 的
   `tx_blocked_us` 峰值 830,554 µs，且 165 个采样 ≥200 ms。现场那台是 212 ms。
   这不是本任务的崩溃，但它说明「几何高频切换 + 发送被链路卡住」时，会话循环的单拍
   仍然能被拉长到接近一秒 —— 属于 NYCD-132 的口径，未在本分支处理。
2. **`host exited code=-1` 与 `code=-1073741819` 是两件事**：`-1073741819` 是真正的
   `0xC0000005`；`-1` 是 Dart `process.exitCode` 拿不到退出码（进程被外部终止）。
   16:48 与 16:50 那两次是后者，**不要**把它们算成同一个崩溃（我一开始差点算错）。
3. `D3dFrameDownscaler::Scale` 的失败分支里 `Reset()` + 递归重建会把「输出视图失效」
   这类错误洗成「这一帧慢一点」。修完之后这条分支不再被引用计数问题触发，
   但如果以后驱动真的回收表面，它仍然会静默重试一次 —— 建议后续给它加一行日志。
