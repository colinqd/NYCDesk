# Stage C · QA 本机独立验证（`native/win_media` + `black_frame` 采样修复）

> 执行：QA（Edward）｜本机实测：Windows 11 build 26200 / 1920×1080@100% / 单屏
>
> ⚠ **本文已部分过期，以 `reports/stage-c-qa-budget.md` 为准的部分**（2026-11-23 追加）：
> 采样预算契约在本文定稿后变更（`max_samples` → `sample_budget`、默认 4096 → 32768、
> 新增纵向分辨率不变量）。因此本文中：
> - **A7「采样点数 ≤ `max_samples`，175 组」已失效**（4K 需 56,547 点 > 32,768，被改名为「基准档位」）；
>   替换性质见 `stage-c-qa-budget.md` §3.1/§3.2（`inspected ≤ max(预算, 不变量反推)` 且 `≤ 1<<20`，确定性成立）。
> - **P2-D2（有效纵向分辨率 7.2% ≫ 2%）已修**：预算按判据反推后 1080p `row_step=10`（0.93%）、
>   4K `row_step=21`（0.97%）。残余边界改由 `stage-c-qa-budget.md` §3.5 记录（实测量化误差 ±ratio/2，
>   可靠下界 3%，不是本文引用的 7.2%）。
> - §3.4 白带扫掠表（1%~6% 全判黑、7% 起 Content）是**旧 4096 预算**下的数据，仅供对照，不是当前行为。
>
> 其余章节（`native/win_media` 契约、句柄、构建门禁、证据诚实性、Round 2 复验）**仍然有效**。

> 验证方式：**自己造输入、自己算**。工程师自验报告（`reports/stage-c-gcad0-local.md`）只当线索，
> 不作为结论。凡我没跑出结果的，本文件里一律写「未验证」，没有估算值。
>
> 约束（任务书）：我在开始验证时**屏幕已熄屏**（`gdi` 抓帧全黑、`mean_luma=0`，见 §2），
> 且被要求**不得做任何输入注入**（锁屏下注入会唤醒/干扰用户）。所以：
> 整屏真桌面验收、`input()` 实测、`--wake` 相关复现**不在我的结论范围内**。
> 验证程序为一次性产物，已按任务书要求删除；关键输出全部内嵌在本文件，复现配方见 §9。

---

## 0. 结论

**QA VERDICT: PASS-WITH-ISSUES**（Round 1）→ **PASS**（Round 2，P1 已复验关闭；剩余全部为 P3 + 待裁决项）

> **Round 2 更新（工程师修复后，见 §11）**：P1 句柄泄漏**已修复并经我独立复验关闭**
> （wgc-display `Init/Acquire/Shutdown` Δ=0，100 轮分块最小值漂移仅 +2 且非单调）；
> item 复用的两个危险面（换目标 / 目标已销毁）**无正确性回归**；P2-D3 证据改名完成；
> P2-D2 已按我的实测数字写进 `black_frame.hpp`（预算改动待 team-lead 裁决）。
> 当前统计：**P0=0，P1=0（1 已关闭），P2=1（待裁决）+1（已修复），P3=13（其中 6 条已修/已加防线，其余为契约 v2 议题）**。

| 对象 | 结论 | 理由（一句话） |
|---|---|---|
| `black_frame` 全高采样修复 | **可关闭**（带 1 条 P2 限制登记，已写进头文件） | 独立实现 + 真实证据帧双口径证实：同一张锁屏帧 `0.0000 → 0.4383`，全画面真值 `0.4680`；旧实现判别力 0.0000 / 1.0000 均被新用例挡住 |
| `native/win_media` 进 P1 | **放行**（Round 2 更新：原 1×P1 已修复关闭） | 契约/边界/错误传播/stride/DPI/构建/门禁全过；Round 1 发现的「WGC 每轮泄漏 2 句柄」已修并经我复验（§11.2/§11.3），剩 4 条 P3 不影响功能与长稳 |

缺陷统计（Round 1 发现 → Round 2 状态）：**P0 = 0，P1 = 1 → 0（已关闭），P2 = 2（1 已修复 / 1 待裁决），P3 = 9 → 13**（详见 §7 与 §11.7）。

三条最关键证据（都是我自己新造的、工程师报告里没有的）：

1. **同一条真实锁屏帧、两个实现、两个口径**（§3.5）：全画面逐像素 `0.4680`、新实现采样 `0.4383`、旧实现采样 `0.0000`。
   三者互相印证，且与报告/JSON/README 的每个数字对得上 —— 修复是真的，不是把期望值改成实际值。
2. **自建图案窗口逐像素比对**（§4 E6）：240×180 每像素 R 通道编码 x、G 通道编码 y，
   WGC 捕获后 **43200 个像素零失配**。这才是 `RowPitch` 逐行拷贝的硬证据（工程师的激励窗是纯色，
   纯色图**无法**发现按行错位 —— 它只能发现「padding 垃圾被拷进来」）。
3. **句柄泄漏定位曲线**（§4 J1–J7）：失败路径 0 增长、GDI 链 0 增长、`CreateDeviceBundle` 0 增长、
   `EnumerateMonitors` 0 增长，而 WGC `Init/Shutdown` **严格每轮 +2**（286→326→366→406→…），
   其中「设备 + `IsSupported` 后即失败」的早退路径 **每轮 +1**。

---

## 1. 环境（我实测）

| 项 | 值 | 来源 |
|---|---|---|
| OS | **Windows 11 `10.0.26200`**（不是 Windows 10；任务书里的 "Win10" 与本机不符，工程师报告写 Win11 26200 是**对的**） | `platform.platform()` |
| 显示器 | 1 块，1920×1080，`system_dpi=96`，虚拟桌面原点 (0,0) | `--diagnose` + 我的 D1 |
| 会话 | `session_id=1`、`WinSta0\Default`、`remote_session=false` | `--diagnose` |
| 编译器 | cl 19.44.35227（MSVC 14.44.35207） | 构建脚本打印 |
| 实际链接的 SDK | **10.0.26100.0**（`Include/` 下只有这一个）；cmake 打印的 `CMAKE_SYSTEM_VERSION=10.0.26200` 是生成器默认值，不是真正用的 SDK（P3-D8） | `ls "…/Windows Kits/10/Include"` |
| MinGW | g++ 16.1.0（用于 `black_frame` 纯算法验证） | `g++ --version` |
| Python | 3.13（BMP 全画面复核） | — |

---

## 2. 先钉死一个事实：屏幕**熄屏**，不是「锁屏画面」

工程师的 `gcad0-local` 证据（19:27）确实是锁屏界面，我逐像素复核过（§6.1）。
但我开始验证时（20:53）**显示器已进入休眠**：

```
$ ./build/win_media/win_capture_probe.exe --level gdi --frames 2 --out <tmp>
{"level":"gdi","width":1920,"height":1080,...,"non_black_ratio":0.0000,"mean_luma":0.00,"errors":0,...}
```
自己算全画面：`non_black_ratio=0.000000 black_ratio=1.000000 luma_range=[0,0]`（2073600 像素全 0）。
`ViewImage` 确认为纯黑。

**这意味着**：`wgc-display` 的 `frames=1 / timeouts=64` 在**熄屏**下同样成立（DWM 不再为用户桌面合成），
所以它既不是「锁屏导致」也不是「WGC 坏了」——**熄屏和锁屏都会**。工程师在 §2 里把原因只归给「锁屏」
（虽然也提到了休眠与 `--wake`），口径可以更准确：**NoFrame 的根因是「屏幕上没有内容在变」**，
锁屏/熄屏/静态桌面是同一类。

---

## 3. 必查项 1：`black_frame` 采样修复（证伪实验）

### 3.1 方法

- 我**没有**读工程师的测试再照抄，而是用独立程序（MinGW g++，直接编译 `native/common/src/black_frame.cpp`）
  构造图像、给出**几何期望**、对比实际。
- 旧实现：仓库无 git 历史，拿不到原始代码，所以我按 `black_frame.hpp` 的注释**忠实重写**为
  「纵向也按 `x_step` 前进、横向双素数、逐行相位、总量受 `max_samples` 限制」，并把它跑在**同一张图**上。
  量级与注释一致（顶部偏置、底部白 30% → ratio 0），但**具体行数与注释不符**（见 P3-D7）。
- 越界检测不用 ASAN（MinGW 下不可用），用 **PAGE_NOACCESS guard page**：图像末尾紧贴 guard，
  多读 1 字节就访问违例炸进程。

### 3.2 结果（原样粘贴，`MAX=4096` 默认配置）

```
PASS A1   1920x1080 底部30%白 → Content, ratio∈[0.25,0.35] | geom=0.3000 new=0.2856(Content,3144 pts) old=0.0000(max_y=162,4096 pts,19 rows)
PASS A1o  旧实现对同一图 → ~0（判别力证据） | old=0.0000（旧实现 UniformBlack，max_y=162/1080 → 覆盖率 15.1%）
PASS A2   1920x1080 顶部30%白 → Content | geom=0.30 new=0.3731(3144 pts) old=1.0000(4096 pts)
PASS A2o  旧实现反向用例 → ~1.0（说明单方向断言抓不住错修） | old=1.0000
PASS A3   底部5%白：实测 ratio 已记录 | geom=0.0500 new=0.0000(UniformBlack) per_row=275 rows_budget=14 row_step=78 → 可分辨带高下限≈78 行(7.2%)
PASS A4a  3840x2160 全黑 → UniformBlack | ratio=0.0000 samples=3242
PASS A4b  3840x2160 底部30%白 → Content | geom=0.30 new=0.2770 old=0.0000(max_y=72)
PASS A5a  641x479  → Content ratio=0.4998 samples=3297（末尾紧贴 guard page，无 AV）
PASS A5b  1x1      → samples=1（无 AV，无除零）
PASS A5c  1x1000   → ratio=0.4957 samples=117
PASS A5d  1000x1   → ratio=1.0000 samples=143
PASS A5e  7x7 / A5f 8x8 / A5g 3x4096 / A5h 4096x3 → 均无崩溃、无越界
PASS A6   stride padding 不影响结论 | stride=7693 基线=0.2856 padding后=0.2856 Δ=0.000000
PASS A6b  内容全黑 + padding 全亮(0xFF) → UniformBlack ratio=0.0000（padding 没被误读）
PASS A7   采样预算恒定成立 | 7 档 max_samples × 5×5 尺寸 = 175 组，samples ≤ max_samples 恒成立（最大 80916/100000）
```

| 场景 | 几何期望 | 新实现 | 旧实现 | 判定 |
|---|---|---|---|---|
| 1920×1080 底部 30% 白 | 0.300 | **0.2856 / Content** | 0.0000 / UniformBlack | 新实现落在 [0.25,0.35]；旧实现方向性错误，**判别力成立** |
| 1920×1080 顶部 30% 白 | 0.300 | **0.3731 / Content** | 1.0000 / Content | 反向用例只有断言比例才有判别力（旧实现照样过） |
| 3840×2160 底部 30% 白 | 0.300 | **0.2770 / Content** | 0.0000（max_y=72，覆盖 3.4%） | 4K 下旧实现更糟（预算被更宽的行吃光） |
| 3840×2160 全黑 | 0 | 0.0000 / UniformBlack | — | 正确 |
| 底部 5% 白（54 行） | 0.050 | **0.0000 / UniformBlack** | — | **与几何 5% 不一致** → 见 §3.4（P2-D2） |

### 3.3 横向分辨率对照：两种实现的**覆盖率**

```
  1280x720  per_row=183  rows_budget=22  row_step=33   | 旧 max_y=241 (33.6%) | 新 末行=693 (96.2%)
  1920x1080 per_row=275  rows_budget=14  row_step=78   | 旧 max_y=162 (15.1%) | 新 末行=1014 (93.9%)
  2560x1440 per_row=366  rows_budget=11  row_step=131  | 旧 max_y=115 (8.1%)  | 新 末行=1310 (91.0%)
  3840x2160 per_row=549  rows_budget=7   row_step=309  | 旧 max_y=72  (3.4%)  | 新 末行=1854 (85.8%)
```

旧实现不是「精度差一点」，而是**只看到了画面最上面 3%～34%**，且每次初始化分辨率一变就变 —— 这就是方向性错误。
新实现覆盖率 86%～96%，剩余缺口恰是 `row_step`（下一节）。

### 3.4 我新发现的限制：**有效纵向分辨率 7.2%，远大于配置阈值 2%**（P2-D2）

底部白带高度扫掠（1920×1080，`max_samples=4096`）：

```
  band%  行数   实测 ratio   verdict
    1%    11    0.0000      UniformBlack
    2%    22    0.0000      UniformBlack
    3%    32    0.0000      UniformBlack
    4%    43    0.0000      UniformBlack
    5%    54    0.0000      UniformBlack
    6%    65    0.0000      UniformBlack
    7%    76    0.0553      Content
    8%    86    0.0553      Content
   10%   108    0.0553      Content
   15%   162    0.1425      Content
   20%   216    0.1425      Content
   25%   270    0.1982      Content
   30%   324    0.2856      Content
```

容差依据（不是「放宽阈值」，是算出来的）：`row_step = 78` → 采样行间距 = 78/1080 = **7.22%**。
短于一个行距的亮带**可能完整落在两行采样之间**（1080 的采样行是 0,78,…,1014，最后 66 行永远不采），
所以 `[2%, 7.2%)` 的亮带被系统性判成黑 —— 而配置的 `min_non_black_ratio=0.02` 声称能分辨到 2%。
**实测 0.0000 vs 几何 0.0500 的偏差正好是一个网格单元，属预期内的量化误差，不是随机采样噪声，不能靠 ±0.05 容差掩盖。**

后果（产品语义）：一张 94%∼98% 黑的桌面（例如黑壁纸 + 底部任务条）会被判 `UniformBlack` →
阶梯按「8 帧黑」降级。这是**可恢复**的（防抖/冷却后能升回来），但会制造虚假降级。
`A9` 证明这限制可由预算消除：`max_samples=16384 → row_step=19（1.8%）→ 5% 白带 ratio=0.0564 / Content`。

### 3.5 真实证据帧交叉验证（最关键的一条）

我把两个实现都跑在**证据目录里那三张 BMP** 上，并与 JSON / README 对账：

| 文件 | 全画面逐像素（我算） | 新实现（采样） | 旧实现（采样） | 探针 JSON | README |
|---|---|---|---|---|---|
| `wgc-display.bmp`（锁屏） | **0.4680 / mean 24.72** | **0.4383 / 23.56 → Content** | **0.0000 → UniformBlack** | 0.4383 / 23.56 | 0.4680 / 24.72 |
| `gdi.bmp`（锁屏） | **0.4679 / mean 24.71** | 0.4383 / 23.56 → Content | 0.0000 → UniformBlack | 0.4383 / 23.56 | 0.4679 / 24.71 |
| `wgc-window.bmp`（纯色激励窗） | **1.0000 / mean 103.00** | 1.0000 / 103.00 → Content | 1.0000 → Content | 1.0000 / 103.00 | 1.0000 / 103.00 |

**三个数字全部对上，没有一个是我另算出来的新数**：JSON 的采样值与新实现逐位一致（0.4383/23.56），
README 的全画面值与逐像素重算一致（0.4680/24.72），旧实现的 0.0000 与 `accept.log` 里修复前的
`non_black_ratio=0.0000 / mean_luma=7.25` 一致。残差 0.4383 vs 0.4680 = 14 行网格误差，与 `row_step=78` 一致。

### 3.6 工程师的回归用例是否「伪修复」？

逐条读 `tests/native/black_frame_test.cpp`：

- `black_frame_sampling_covers_full_height`：期望 0.30、容差 ±0.05，**期望值来自几何面积**（30% 纯白），
  不是我所谓的「实测回填」。实测 0.2856 落在窗口内。**不是伪修复**。
- `black_frame_sampling_covers_full_height_reverse`：容差 ±0.10（比正向宽）。我按注释的算法独立复算：
  `rows_budget=14`、`row_step=78`、白行 `y<324` 命中 5 行 → 网格量化期望 **5/14=0.357**，实测 0.3731。
  也就是说容差**先由网格算出来 0.357**，实测偏差 0.016，±0.10 覆盖它是合理的；判别力仍在两端（1.0 / 0.0 都被挡住）。
  **判定：口径可接受，但注释里应把它写成「网格量化期望 0.357 ± [0.0, 1/14]」而不是笼统的 ±0.10。**
- 其余 17 条：**没有任何一条**把期望改成实际值、也没有删断言；`single_noise_pixel` 那条还额外写了
  「别缩小夹具」的护栏并给了采样点数推导。**结论：不是伪修复。**

### 3.7 必查项 1 判定

| 检查 | 结果 |
|---|---|
| 30% 白（下/上）→ Content 且 ratio 合理 | ✅ 0.2856 / 0.3731 |
| 4K 全黑 → UniformBlack；4K 底部 30% 白 → Content | ✅ |
| 奇数/极小尺寸不崩不越界（guard page 零 AV） | ✅ 8 组 |
| stride padding 不影响结论 | ✅ Δ=0，且 padding 全亮也不污染 |
| 采样点数 ≤ `max_samples`；`max_samples=1`/`height=1`/`width=1` 不死循环 | ✅ 175 组 |
| 旧实现判别力 | ✅ 0.0000（下）/1.0000（上），覆盖率 3.4%～33.6% |
| 期望值是否按几何重算 | ✅ 是（容差有推导，非回填） |
| **底部 5% 白与几何 5% 是否一致** | ❌ **不一致（0.0000）**，根因是 7.2% 网格 → P2-D2 |

---

## 4. 必查项 2：`win_media` 代码与契约

方法：代码审查 + 我自己写的 MSVC 契约/行为程序（链接 `build/win_media` 的两个静态库）。
**共 44 项断言（41 PASS / 3 FAIL，3 条 FAIL 全部指向同一个句柄泄漏）+ 1 项 INFO 观测。** 全程**不调用 `input()`**。

### 4.1 边界与 profile（逐条 grep + 门禁）

```
$ grep -rn "black_frame.hpp|capture_ladder.hpp|session_state.hpp|frame_assembler.hpp|display_map.hpp|profiles_gen.hpp" native/win_media/
  只有 README.md 与 win_internal.hpp 的**注释**命中（说明「不许 include」的那两句）→ 无直接 include
$ grep -rniE "yuv444|yuv420|1440|12000" native/win_media/
  只有 display_win.cpp:10 注释里的 "2560×1440" 举例 + README/注释 → 代码里零命中
$ grep -rn "profile" native/win_media/
  全部是注释；`MediaConfig.profile` 无任何读取/比较
$ python tools/ci/runall.py
  PASS boundary files=8 violations=0 platform_loc={'native/win_media': 1687, ...}
```
判定：✅ 无违规。补充一条口径说明：`Relative` 在门禁里是 profile 字面量，
而 `MouseRelative` 是契约方法名，词边界规则正确放过了它（不是漏检）。

### 4.2 错误传播 / Init 失败路径 / 重复 Init

| 检查 | 我的输入 | 实际 | 判定 |
|---|---|---|---|
| `CreateMediaEngine(nullptr)` | nullptr | `InvalidArgument` | ✅ |
| `Init` 参数校验 | `max_width=40000` / `max_fps=241` | 均 `InvalidArgument` | ✅ |
| 连续 `Init` 两次 | 同一 config ×2 | `Ok` / `Ok` | ✅ |
| `Init` 失败（`display_id=99`）后 `Shutdown` | WGC 显示器 | `NotFound` → `Shutdown` 不崩 | ✅ |
| `Init` 失败（wgc-window 无目标 / 目标窗口已销毁） | — | `InvalidArgument`（不崩、不抓错窗口） | ✅ |
| 失败多次后恢复 | 再 `Init(WgcDisplay)` | `Ok` | ✅ |
| 捕获中再次 `Init`（换级语义） | wgc-window → 再 Init | `Ok`，不崩 | ✅ |
| 失败路径资源回收 | 60 轮失败 `Init`+`Shutdown` | 句柄 286→286（Δ0） | ✅ |
| **成功路径资源回收** | 60 轮 WGC `Init`+`Shutdown` | **286→406（+120，严格 +2/轮）** | ❌ **P1-D1** |

代码审查补充：`WgcCapture::Init` 开头就 `Shutdown()`，所以「重复 Init / 失败后再 Init」不会累积对象；
`CreateItem` / 早退（`IsSupported==false`、找不到显示器）这几条**不调用 `Shutdown`** 的路径，
对象归成员所有、下一次 `Init`/`Shutdown` 会回收（不是泄漏，只是「失败后仍持有 GPU 设备」）。
`GdiCapture::RecreateSurface` 与 `Shutdown` 的 DC/DIB 生命周期正确（J3 实测 GDI 对象 Δ0 印证）。

### 4.3 HRESULT 语义 / 超时与真错误的区分

```
PASS A1 StatusFromHr 0x887A0004 (DXGI_ERROR_UNSUPPORTED) | expect=NotSupported got=NotSupported
PASS A1 StatusFromHr 0x80070005 (E_ACCESSDENIED)          | expect=NotSupported got=NotSupported
PASS A1 StatusFromHr 0x887A0027 (DXGI_ERROR_WAIT_TIMEOUT) | expect=Timeout got=Timeout
PASS A1 StatusFromHr 0x887A0026 (DXGI_ERROR_ACCESS_LOST)  | expect=IoError got=IoError
PASS A1 StatusFromHr 0x887A0001 (DXGI_ERROR_INVALID_CALL) | expect=IoError got=IoError
PASS A1 StatusFromHr 0x80070057/0x80070006                | InvalidArgument
PASS A1 StatusFromHr 0x80004002 (E_NOINTERFACE)           | NotSupported
PASS A1 StatusFromHr 0x8007000E / 0x887A0005              | Internal
PASS A1 StatusFromHr 0x887A0002 (DXGI_ERROR_NOT_FOUND)    | NotFound
INFO A1o 0x80070002 (ERROR_FILE_NOT_FOUND)                → Internal（口径不对称，P3-D4）
PASS I1 DXGI 失败被映射成 NotSupported 且原始码可读 | init=NotSupported stage=DuplicateOutput hr=0x887A0004
```

- **`0x887A0004` 确实映射为「不支持」而不是「通用失败」** ✅；并且原始码/阶段可读（`NoteCaptureError` 单槽）。
- **超时 vs 真错误**：`Acquire` `Timeout` 与 `IoError` 分得很清；实测熄屏下
  `frames=1 timeouts=23 errors=0`（G1）—— `timeouts` 不被计成 `errors`，`MediaEngine::Stats` 里
  `Timeout` 也不计入 `dropped_frames` ✅。
- 独立复现了工程师的 DXGI 结论（`DuplicateOutput / 0x887A0004`）——**这不是他一家之言**。

### 4.4 帧语义 / stride 拷贝

| 检查 | 实际 | 判定 |
|---|---|---|
| `FrameBuffer.size == stride*height` | 172800 == 960*180；`capacity` 同值 | ✅ |
| `stride == width*4`（对 240 宽，`RowPitch` 显然 > 960） | 960 | ✅ |
| 格式 | `BGRA8` | ✅ |
| `Release` 只标记不释放 | `size=0`，`data`/`capacity`/`width` 全不变 | ✅ |
| `Acquire` 后不 `Release` 再 `Acquire` | 安全（WGC 每帧 `CloseObject`；DXGI 每次 `Acquire` 后立即 `ReleaseFrame`） | ✅ 代码审查 |
| **`RowPitch` 逐行拷贝** | **自建图案窗 240×180 逐像素比对：失配 0 / 43200** | ✅ 见 §4.5 |

`Acquire` 语义补充（代码审查，非缺陷）：`DxgiCapture::pending_release_` 从来不会被置 `true`
（`Acquire` 里读完立刻 `ReleaseFrame` 并置 false，`Shutdown` 的 `ReleaseFrame` 分支是不可达的）→ P3-D5。

### 4.5 我补的那条证据：图案窗口逐像素比对（E6）

工程师的激励窗是 `FillRect` 纯色，`wgc-window.bmp` 的 `luma_range=[103,103]`（每个像素都一样）。
纯色图**证明不了按行对齐**：整块 `memcpy`（忽略 `RowPitch`）在纯色图上只会暴露「padding 垃圾被拷进来」，
一旦驱动把 padding 清零就完全看不出来。所以我自建窗口，**每像素 `R=40+(x*3)%200`、
`G=40+(y*3)%200`、`B=40+(x*2+y)%200`**，任何 1 px 的行/列错位都会大面积失配：

```
PASS E3 图案窗口取帧 | attempts=0 240x180 stride=960
PASS E4 size=172800 == 960*180，capacity 同值
PASS E6 捕获内容与图案逐像素一致（RowPitch 逐行拷贝证据）| 失配 0 个
PASS E7 Release 只把 size 置 0 | data_same=1 capacity_same=1
```
建议（P3-D9）：把探针自带的激励窗也改成棋盘/渐变并在 `ssim_compare.py` 里加像素断言，
否则「stride 已验证」这句话在纯色图上永远只有一半说服力。

### 4.6 DPI 与显示器数据

```
PASS B1 Init 后 DPI 感知 == PER_MONITOR_AWARE（运行期证明，非 manifest）| before=0 after=2 process=2
PASS D1 显示器 id 连续从 1 开始 | [1]=(0,0 1920x1080 dpi96 scale100% primary)
PASS D2 主屏排在第一 / D3 宽高 DPI 均为正
```
- `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)` **运行期证明成立**（before=0 → after=2），
  不是靠 manifest 蒙对的。`EnumerateMonitors()` 内部也调 `EnsureDpiAwareness()`，所以绕过引擎直接用后端也安全。
- **负坐标副屏：无法实测**（本机单屏）。代码审查结论：`MonitorRecord.rect/info.x/info.y` 直接用
  `rcMonitor`（`LONG`，可为负），排序 `(primary, x, y)` 对负值成立，`FindMonitor(0)` 有「无主屏则退回第一块」兜底。
  GDI 用 `origin_x/y = rect.left/top` 作 `BitBlt` 源坐标、DXGI 用 `SameRect(DesktopCoordinates, rect)` 匹配输出 ——
  逻辑上都对负数成立，但**没有设备可证**。

### 4.7 输入（**只做代码审查 + 算术复算，不做注入**）

任务书禁止我在锁屏下注入，所以 `--selftest` 的输入段**我没有执行**。我能给的证据只有两类：

1. **算术复算工程师的日志**（不是重跑）：`expect_x = vx + lround(u*(vw-1))`
   → `(0,0)→(0,0)`、`(0.5,0.5)→(960,540)`、`(1,1)→(1919,1079)`，与他日志里的 `delta=[0,0]` 完全自洽；
   `dx = (px-vx)*65535/(vw-1)` 在 `vx` 为任意值（含负）时都落在 `[0,65535]`，**原点自动抵消**。
2. **代码审查**：`MOUSEEVENTF_MOVE|ABSOLUTE|VIRTUALDESK` 三个 flag 齐全；相对位移不带 ABSOLUTE；
   键盘用 `KEYEVENTF_SCANCODE`（`wVk=0`）+ E0 扩展位；`ReleaseAll()` 覆盖 `pressed_keys_`（倒序）
   + 5 个鼠标键 + 4 个自按修饰键，且**不碰用户自己按着的键**（只跟踪自己按下的）。
   观察（P3-D12）：`SyncModifier` 用虚拟键码（`VK_LCONTROL`）而 `Key` 用扫描码，同一层两套编码约定，
   目前语义正确（VK_LCONTROL 是标准左 Ctrl），但契约 v2 里应一并写清。

---

## 5. 必查项 3：构建与门禁（我自己跑）

### 5.1 构建（从零目录，证明不是增量侥幸）

```
$ bash tools/build/build_win_media.sh --clean     # 删掉 build/win_media 全量重建
[1/11] Building CXX object ...black_frame.cpp.obj
[2/11] Linking CXX static library nycdesk_common.lib
[3/11] Building CXX object ...win_capture_probe.cpp.obj
[4/11]…[9/11] Building ... media_engine / capture_gdi / capture_dxgi / input_win / capture_wgc / display_win
[10/11] Linking CXX static library nycdesk_win_media.lib
[11/11] Linking CXX executable win_capture_probe.exe
告警行数        : 0
PASS：win_media 构建成功，零告警      → exit 0
```
另在**独立空目录**（`/tmp/qa-wm-pristine`，零历史产物）也重建过一次：同样 11/11、exit 0、零告警。

**真实的 `cl` 命令行**（`ninja -t commands` 原样）：

```
cl.exe /nologo /TP -ID:\MyProg\NYCDesk\native\win_media\..\common\include -ID:\MyProg\NYCDesk\native\win_media
  /DWIN32 /D_WINDOWS /EHsc /O2 /Ob2 /DNDEBUG -std:c++17 -MD
  /W4 /WX /permissive- /utf-8 /EHsc          ← 四个关键开关都在（/EHsc 重复一次，无害）
  /showIncludes /FoCMakeFiles\nycdesk_win_media.dir\capture_wgc.cpp.obj … -c …\capture_wgc.cpp
```
`/U` 检查：日志里 `grep -ci warning build/win_media/build.log` = **0**；`/WX` 真的在（否则 `C4819` 之类不会失败）。
另：`native/CMakeLists.txt`（MinGW 主构建）里 `grep -E "/W4|/WX|MSVC|permissive|utf-8"` **零命中** —— 没有被污染。

### 5.2 门禁与回归（删除我的临时验证程序后重跑，数字回到干净状态）

```
$ python tools/ci/runall.py
PASS dup ratio=0.022433 threshold=0.03 files=64 tokens=2041/90983 blocks=10
PASS boundary files=8 violations=0 platform_loc={'native/win_media': 1687, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=10 schema_rev=1
PASS metrics reuse=0.8232 (min 0.6) dup=0.022433 platform_loc=1743

$ python tools/ci/runall.py --selftest
SELFTEST 7/7 DETECTED -> OK

$ ctest --test-dir build/native
100% tests passed, 0 tests failed out of 9
```

注：带我的临时 `.cpp` 一起跑时是 `files=66 tokens=2231/98304`（4 项仍全 PASS）；删掉后回到
`files=64 tokens=2041/90983`，与工程师 §8 的报告数字**逐位一致** —— 说明我的验证程序没有污染交付口径，
也说明他的门禁数字是真实跑出来的。
`black_frame` 单测自己打印的两个值 `ratio=0.2856` / `ratio=0.3731`，与我独立实现**逐位相同** ——
这说明两套独立代码对同一算法给出了同一结果（不是「测试和实现互相抄」）。

---

## 6. 必查项 4：证据诚实性

### 6.1 锁屏标注 / 是否夸大

| 检查 | 结论 | 证据 |
|---|---|---|
| 锁屏 BMP 是否明确标注 `lock-screen` | ✅ 是 | README 表格每行 `<br>⚠ **lock-screen**`，且另有一段「⚠ 免责声明（先读这一段）」 |
| 是否把 stimulus 窗结论写成「应用窗口可见性已验证」 | ✅ **没有** | README：`wgc-window.bmp` 验证的是 `CreateForWindow` 链路，「**不等于**应用窗口的可见性」；报告 §0 第 5 行明确 `⛔ 阻塞（锁屏下没有记事本窗口）` |
| 是否明确写「整屏真桌面验收未完成、需解锁」 | ✅ 是（三处） | §0「一句话」、§9「解锁后要补的清单」、§11 |
| 未拿到 DXGI 帧是否伪造截图 | ✅ 没有 | README 单列「为什么没有 dxgi.bmp」，并写「用一张别的路径的图冒充是伪造证据」 |
| 锁屏 BMP 内容是否真为锁屏 | ✅ 真 | 我用 `ViewImage` 看到 19:27 时钟 / 11月22日 星期日 / 右下角网络与电池 —— 与 README 描述一致 |

这两条（`lock-screen` 标注、不夸大应用窗口）是本次交付**做得最好**的部分，值得保留。

### 6.2 JSON 数字与 BMP 是否对得上

| 项 | JSON | BMP 全画面（我逐像素重算） | README | 判定 |
|---|---|---|---|---|
| `wgc-display` | 1920×1080, ratio 0.4383, mean 23.56 | 1920×1080, **0.4680 / 24.72** | 0.4680 / 24.72 | ✅ 一致（差异=采样口径，§6.5 已解释） |
| `gdi` | 1920×1080, 30 帧, 61.76fps, 0.4383 | 1920×1080, **0.4679 / 24.71** | 0.4679 / 24.71 | ✅ |
| `wgc-window` | 240×180, 30 帧, 1.0000 / 103.00 | 240×180, **1.0000 / 103.00**, 全画面同一 luma=103 | 1.0000 / 103.00 | ✅（但纯色 → 证据弱，P3-D9） |
| 文件尺寸 | 1920×1080×4+54 = 8294454 | 8294454 | — | ✅ |

### 6.3 `frames=1, timeouts=65` 的解释

- JSON 实际是 `frames=1, timeouts=64`（合计 65 次 `Acquire`）。报告 §6.1 写成「之后 65 次 Acquire 全是 Timeout」——
  **数字口径错**（64 次 Timeout + 1 次成功），P3-D7。
- **解释方向正确**：报告没有把它当「通过」，§0 第 2 行标 `⛔ 阻塞`，`detail=frame-budget-exceeded`，
  并说明「WGC 是内容变化驱动 / 锁屏静止 = NoFrame」。**不是隐瞒，也没有把它算成达标。**
- 我的补充：熄屏时同样如此（§2），所以措辞应从「锁屏导致」扩到「屏幕没有内容变化」。

### 6.4 我发现的证据一致性问题

**`accept.log` 是修复前的产物，却与同名 BMP / `probe-run.log` 的数字矛盾，且没有任何版本标注（P2-D3）**：

| 文件 | 时间 | `wgc-display` ratio / mean | `gdi` ratio / mean |
|---|---|---|---|
| `accept.log` | 19:21 | **0.0000 / 7.25** | **0.0000 / 7.25** |
| `probe-run.log` + 现有 BMP | 19:27 | 0.4383 / 23.56 | 0.4383 / 23.56 |

`accept.log` 里写的 BMP 路径就是**现在磁盘上这两张图**（`…/wgc-display.bmp` / `…/gdi.bmp`），
但它们的真实内容是 19:27 重抓的。README 只说 accept.log 是「一键验收输出（锁定状态下会如实列出未达标项）」，
**没说它是修复前跑的**。下一个读者（或 PO）拿 accept.log 与 BMP 对照会直接判「证据造假」。
修复很轻：改名 `accept-prefix.log` 并在首行加时间/口径，或在 §8 注明「本段为修复前」。

---

## 7. 缺陷清单

### P1-D1｜WGC 路径每轮 `Init`/`Shutdown` 泄漏 2 个内核句柄 —— **【Round 2：已修复并关闭，见 §11】**

- **复现**（我的程序，链接 `build/win_media` 的两个静态库；同一进程内顺序执行，句柄数为 `GetProcessHandleCount`）：
  ```
  J2  60 轮 WGC 窗口 Init/Acquire/Shutdown ：base=286  20:326 40:366 60:406 末=406（Δ(20→60)=+80）
  J4  60 轮 WGC 显示器 Init/Shutdown（不取帧）：base=406  20:446 40:486 60:526 末=526（Δ(20→60)=+80）
  J6  60 轮 WGC Init（建设备+IsSupported 后 NotFound 早退）：base=526 20:546 40:566 60:587 末=587（Δ(20→60)=+41）
  J1  60 轮 失败 Init/Shutdown（GDI + 坏 display_id）        ：286→286（Δ0）
  J3  40 轮 GDI Init/Acquire/Shutdown（含 DC+DIB）           ：406→406（Δ0）GDI 对象 0→0（Δ0）
  J5  40 轮 CreateDeviceBundle/Reset                        ：526→526（Δ0）
  J7  120 轮 EnumerateMonitors                              ：587→587（Δ0）
  ```
- **期望**：稳态后句柄数不增长（`Δ(20→60)=0`）。
- **实际**：**严格 +2/轮**；早退路径已 +1/轮 → 泄漏点在 `CreateDeviceBundle` 之后，即
  `ActivationFactory(L"Windows.Graphics.Capture.GraphicsCaptureSession")` + `IsSupported()`（+1）
  与 `CreateItem` / `CreateFreeThreaded` / `CreateCaptureSession` / `StartCapture`（再 +1）。
- **影响**：阶梯每次换级都要重新 `Init`（8 帧黑/1.5s 防抖/500ms 冷却），`ACCESS_LOST` 也要重 `Init`。
  一次「反复抖动的会话」≈ 2 句柄 / 1.5s ≈ **4800/小时**；`reports/TEMPLATE-stage-c-longrun.md` §5
  把「句柄数」列为 8h 长稳必填趋势 → **长稳之前必须修**。功能演示不受影响，所以不阻塞 P1 接入。
- **修复位置**：`native/win_media/capture_wgc.cpp`
  1. `IsSupported()` 是**常量查询**，结果缓存在进程级静态量里（只查一次）→ 直接消掉 +1；
  2. `Shutdown()` 的 `CloseObject(session/pool/item)` 之后，确认 WinRT 侧 `IDirect3DDevice` 包装
     （`dxgi_device_`）也在 `bundle_.Reset()` **之前**释放完；必要时应显式
     `dxgi_device_.Reset()` → `reader_.Reset()` → `bundle_.Reset()` 并对每一步做句柄差 bisect；
  3. 落地后加一条**回归**：`Init/Shutdown` 30 轮 + `GetProcessHandleCount` 稳态判据（我上面 J4 的判据可复制）。
- **判定依据**：这是「资源回收」而不是「功能」缺陷，故 P1 而非 P0。

### P2-D2｜`black_frame` 有效纵向分辨率（7.2%）远大于配置阈值（2%） —— **【Round 2：已按实测数字写进头文件，预算改动待裁决】**

- 复现：底部白带扫掠（§3.4），1%～6% 全部 `0.0000 / UniformBlack`；5% 的几何期望是 0.0500。
- 期望：`min_non_black_ratio=0.02` 意味着 2% 以上的非黑应当判 `Content`。
- 实际：`row_step=78`（7.2%），短于一个行距的亮带可被完整漏采。
- 影响：94%～98% 黑的桌面被判黑 → 虚假降级（可恢复）。**不阻塞 `black_frame` 关闭**，但必须写清。
- 修复位置（三选一）：`native/common/src/black_frame.cpp` 反算 `row_step` 处 /
  `BlackFrameConfig.max_samples` 默认值 / `black_frame.hpp` 注释。
  我实测 `max_samples=16384` 即可把 5% 白带判成 Content（`row_step=19`，1.8%，采样点仍只有 1.6 万/帧）。

### P2-D3｜`accept.log` 与现有 BMP/JSON 数字矛盾且无版本标注 —— **【Round 2：已修复】**

见 §6.4。修复：改名/加时间戳/在 README 注明「修复前（旧采样口径）」。

### P3 清单（不阻塞）

| # | 位置 | 问题 | 期望 |
|---|---|---|---|
| D4 | `media_engine.cpp` `StatusFromHr` | `0x80070002 ERROR_FILE_NOT_FOUND → Internal`（表里只认 `ERROR_NOT_FOUND=1168`） | 本层无调用会产生它，可补一行映射或注释说明「只认 1168」 |
| D5 | `capture_dxgi.cpp` | `pending_release_` 从未置 `true` → `Shutdown()` 里的 `ReleaseFrame` 分支不可达 | 删掉该字段，或改成「`Acquire` 成功后置 true，`ReleaseFrame` 后置 false」以表达真实语义 |
| D6 ✅已修 | `reports/stage-c-gcad0-local.md` §6.3 | 正文仍写 `non_black_ratio=0.0000`，与上方 JSON 的 0.4383 矛盾（修复后未更新该段） | 改成 0.4383 并保留「修复前 0.0000」作为对照 |
| D7 ✅已修 | 同上 §6.1 / `black_frame.cpp` 注释 | 「65 次 Acquire 全是 Timeout」实为 64 timeouts+1 frame；「只覆盖最上面约 105 行（10%）」实测 **163 行（15.1%）** | 数字按实测改；方向性结论不变 |
| D8 ✅已修 | `native/win_media/CMakeLists.txt` 末行 | `message()` 打印 `SDK ${CMAKE_SYSTEM_VERSION}` = 10.0.26200，实际用的是 10.0.26100 | 打印实际 SDK 目录名，或标注「生成器默认版本」 |
| D9 ✅已修 | 探针 `Stimulus` | 纯色填充 → `wgc-window.bmp` 是单色（luma 恒定 103），对 `RowPitch` 只有「padding 未混入」这一半证据 | 改棋盘/渐变 + 像素断言（我用图案窗已达到该效果） |
| D10 ✅已修 | 报告 §8 / 任务书口径 | `selftest 7/7` 指的是 `runall.py --selftest`（7 个变异体全检出，我复跑确认）；探针 `--selftest` 实际是 **9 项断言 / failures=0**（5 切级 + 3 绝对坐标 + 1 相对位移） | 两个数字分开写，避免被当成同一件事 |
| D11 | `input_win.cpp` | 归一化坐标数学与 `DisplayMap::ToSendInputNorm` 重复实现（边界规则禁止平台层 include `display_map.hpp`，于是 common 的 `ToSendInputNorm` 在生产代码里成了死代码） | 数值差 ≤1 LSB（1/65535 屏），dup 门禁 2.27% 未超阈值；建议契约 v2 里把「归一化→SendInput 坐标」明确划给平台层，并删掉/标注 common 那份 |
| D12 | `input_win.cpp` | `SyncModifier` 用虚拟键码、`Key` 用扫描码 —— 同层两套编码 | 契约 v2 写清；目前语义正确 |

---

## 8. 因环境/约束**无法验证**的项（不做推断）

| # | 项 | 原因 | 需要谁/何时 |
|---|---|---|---|
| 1 | `wgc-display` / `dxgi` / `gdi` 的「真桌面 30 帧、fps≥20、非黑>0.5」 | 我在验证时屏幕**已熄屏**（`gdi` 全黑），且整屏真桌面验收不在我的范围 | 解锁 + 唤醒后由工程师按 §9 重跑 |
| 2 | `--selftest` 的输入绝对/相对坐标实测 | 任务书禁止在锁屏下注入；`--wake` 本身就会做 ±1px 鼠标微动 | 解锁后执行（我未执行 `tools/hil/gcad0_local_accept.sh`，因为它含 `--wake`） |
| 3 | 负坐标副屏的 `DisplayInfo` / WGC / GDI 抓取 | 本机单屏 | 双屏机器 |
| 4 | DXGI `0x887A0004` 的真根因（锁屏 vs Todesk 虚拟显示适配器 vs Optimus） | 熄屏状态下无法区分；我**只能确认失败码与阶段** | 解锁后重跑 + 逐适配器排查 |
| 5 | 光标是否真的被合进画面（`cursor_baked=true`） | 熄屏/锁屏画面里看不到光标，标志位不能替代像素证据 | 解锁后抓一帧含光标的图 |
| 6 | 8h 长稳（句柄/RSS/显存趋势） | 需要长跑窗口；但句柄**泄漏已定位**（P1-D1），修完再跑才有意义 | 修 D1 后 |
| 7 | `wgc-window` 抓真实应用窗口（记事本/SolidWorks） | 锁屏下无用户窗口 | 解锁后 / G-CAD-0 现场 |
| 8 | `MediaEngine` 与 Session/协议层的端到端（含 `SwitchableCapture` 在真实阶梯驱动下的切换） | 本阶段只交付平台层；我测的是「重复 Init = 切级」这一动作 | P1 联调 |

---

## 9. 复现配方（我的验证程序已删除，步骤可重建）

1. **`black_frame` 双实现对照**（g++）：
   `g++ -std=c++17 -O2 test.cpp native/common/src/black_frame.cpp -I native/common/include`；
   构造 BGRA8 帧（某几行 255、其余 0），`Inspect()` 读 `stats().last_non_black_ratio`；
   旧实现按「`y += x_step`、`x += x_step`、`total < max_samples`」重写；
   越界用 `VirtualAlloc` + `VirtualProtect(PAGE_NOACCESS)` 做尾随 guard page。
   期望值一律用几何面积算（例：1080 的 30% = 324 行 → 0.300；底部 54 行 → 0.050），不要从实现里抄。
2. **真实帧双口径**：同一个程序加 `--bmp` 模式读 32bpp BI_RGB（探针写的是 top-down），
   对 `reports/evidence/gcad0-local/*.bmp` 跑「全画面逐像素 / 新实现 / 旧实现」三组数字（§3.5）。
3. **`win_media` 契约与行为**：用 MSVC 链接 `build/win_media/nycdesk_win_media.lib` + `nycdesk_common.lib`
   （`INCLUDE/LIB/PATH` 手导，见 `tools/build/build_win_media.sh` 的注释；`cl` 需要 `/utf-8`，否则公共头的中文注释会炸）。关键用例：
   `StatusFromHr` 映射表 / 自建图案窗 + `SetWgcWindowTarget` 逐像素比对 / `Release` 语义 /
   失败路径与恢复 / 句柄曲线（`GetProcessHandleCount`，20 轮后看斜率）。
4. **一键复核工程师的数字**：`python tools/ci/runall.py && python tools/ci/runall.py --selftest &&
   ctest --test-dir build/native`；BMP 全画面口径可用 `tests/hil/gcad0/ssim_compare.py`（我另写了一遍独立实现，结论一致）。

---

## 10. 放行意见

| 项 | 意见 |
|---|---|
| `black_frame` 全高采样修复 | **可关闭**。判别力由「独立实现 + 真实证据帧 + 双口径」三方证实；工程师的回归用例是几何期望、无伪修复。附带条件：把 **P2-D2（有效纵向分辨率 7.2%）** 写进 `black_frame.hpp` / 设计文档，并给出「要分辨 N% 需要多少 `max_samples`」的公式（我已实测 16384 → 1.8%）。 |
| `native/win_media` 进 P1 | **有条件放行**。契约、边界、错误传播（含 `0x887A0004`→NotSupported）、`Timeout`/`IoError` 区分、`RowPitch` 逐行拷贝（图案窗零失配）、`Release` 语义、DPI 运行期证明、GDI 资源、构建零告警、四门禁 + ctest 全部通过。**前置条件：P1-D1 句柄泄漏修复 + 回归用例**（长稳的「句柄数趋势」必填项），以及 P2-D3 证据改名/标注。 |
| G0 / G-CAD-0 | **不因为我这份报告而改变**：整屏真桌面、真实 SolidWorks 可见性、8h 长稳仍然未完成，需要解锁后的真机验收 + 人工签收。 |

---

## 11. Round 2 复验（工程师修复 P1 + 采纳建议后）

工程师按我的缺陷报告改了 4 处（`IsSupported` 缓存、item 按目标复用、图案激励窗、口径/证据修正），
我重新起了一份一次性验证程序（MSVC，链接重建后的 `build/win_media`），**不看他给的数字、自己重跑**。

### 11.1 构建

`bash tools/build/build_win_media.sh` → exit 0、告警 0、`MSVC toolset 143 / Release / x64`；
`boundary platform_loc 1687 → 1728`（+41 行，与修复规模一致）。

> ⚠ 第一次跑时 cmake **generate** 失败：`ninja: error: failed recompaction: Permission denied`
> （`.ninja_deps` 重压实撞文件锁），脚本直接 exit 1；**原样重试即成功**。见 P3-R2c。

### 11.2 句柄：P1 确认关闭

| 用例（我的程序） | Round 1 | Round 2 |
|---|---|---|
| `wgc-display` Init → Acquire → Shutdown ×40（暖机 20，采样在 **Init 之后**） | **+2/轮** | **Δ=0**（`409 409 409 409`） |
| `wgc-display` Init → Shutdown ×40 | +2/轮 | Δ=0（本轮 `403`；另一次跑出现 `+4`，见下） |
| `gdi` Init/Acquire/Shutdown ×30（对照） | Δ0 | Δ0 |
| WGC Init 失败路径 ×30 | Δ0 | Δ0 |

**单窗 Δ 不可靠，我换了判据**：同一动作两次跑分别得到 `Δ=0` 和 `Δ=+4`，
按 20 轮分块看最小值才发现那是**驱动侧延迟销毁造成的 ±10 噪声带**，不是泄漏 ——

```
H5  100 轮按 20 轮分块：每块 min=[403 407 407 407 405]  max=[422 422 422 422 422]
    首块→末块 min 漂移 +2，单调上升=否 → 判「噪声/延迟销毁」→ PASS
```
对照 Round 1 的真泄漏曲线是**严格单调**的（286→326→366→406，每 20 轮 +40）。
→ **判据建议**：用「100 轮分块最小值漂移 ≤ 8 且非单调」，不要用单窗 `delta_min`（P3-R2d）。

我自己跑探针的现成回归也通过：
```
$ ./build/win_media/win_capture_probe.exe --handle-test
{"handles":"leg","name":"wgc-display/init-shutdown","warmup_min":416,"final_min":413,"delta_min":-3,"ok":true}
{"handles":"leg","name":"wgc-display/init-acquire-shutdown","warmup_min":403,"final_min":403,"delta_min":+0,"ok":true}
{"handles":"leg","name":"wgc-window/init-acquire-shutdown","warmup_min":404,"final_min":404,"delta_min":+0,"ok":true}
{"handles":"leg","name":"gdi/init-acquire-shutdown","warmup_min":285,"final_min":285,"delta_min":+0,"ok":true}
{"handles":"summary","failures":0}
```

### 11.3 item 复用（本次修复新引入的机制）没有正确性回归

`Shutdown()` 现在**故意保留 item**，所以两个危险面必须测 —— 这是我新加的用例（工程师的清单里没有）：

| 用例 | 输入 | 实际 | 判定 |
|---|---|---|---|
| T1 换目标 | 图案窗 A(240×180) 抓一帧 → `Shutdown` → 销毁 A → 目标改为 B(200×160) → `Init` | 抓到 **200×160**（说明 item 被正确重建，不是沿用 A 的旧 item） | ✅ |
| T1b 换目标后内容 | 对 B 的帧逐像素比对 | 200×160 区域**失配 0**（不是 A 的缓存帧） | ✅ |
| T2 目标已销毁 | 窗口 C → `Init`(Ok) → `Shutdown` → 销毁 C → 再 `Init` | `Init=InvalidArgument`、`Acquire=NotFound` —— **不会静默交出旧内容** | ✅ |
| T3 帧不变式回归 | 取一帧 + `Release` | `size=172800==960×180`、`Release` 后 `size=0` 且 `data` 不变 | ✅ |

### 11.4 图案激励窗（采纳我的建议）已生效

```
$ ./build/win_media/win_capture_probe.exe --level wgc-window --frames 10 --title nycdesk-stimulus
{"level":"wgc-window","width":240,"height":180,"frames":10,"fps":38.88,"non_black_ratio":0.9992,
 "mean_luma":101.85,"errors":0,"timeouts":0,"pattern_mismatch":0,"pattern_checked":43200}
```
`pattern_mismatch: 0 / 43200` —— 与我的自建图案窗结论（§4.5）一致，且现在是探针自己就能证明。

### 11.5 我提的口径/证据问题逐条核对

| 我提的 | 现在 | 判定 |
|---|---|---|
| `accept.log` 要与现有 BMP 区分 | 已改名 `accept-prefix.log`，首行 5 行头明确写「修复前 / 0.0000 是缺陷本身 / 不要拿它对现在的 BMP」，README 表格同步 | ✅ |
| §6.1「65 次 Acquire 全 Timeout」 | 已改成「`timeouts=64`（共 65 次调用：1 帧 + 64 次 NoFrame）」 | ✅ |
| §6.3 残留 0.0000 | 已改成 `0.4389 / 23.77` 并注明「修复前是 0.0000/7.25」 | ✅ |
| `black_frame` 注释「105 行/10%」 | 已改成「19 行采样点、最远 y=162、覆盖 163 行（15%）」—— 与我实测 `max_y=162` 一致 | ✅ |
| `CMakeLists` 打印错 SDK | 已改为不打印版本（`MSVC toolset 143 / Release / x64`），真实 SDK 由构建脚本扫目录打印 | ✅ |
| 有效纵向分辨率 7.2% 要写进头文件 | `black_frame.hpp` 新增「⚠ 残留限制」段，含 `row_step/height = 1/rows_budget`、7.2%、16384→1.8%、`0.0564/Content` —— 与我的实测数字逐字一致；**默认预算是否提高留给 team-lead 裁决**（我没擅自放大，符合"不放大预算"的原始约束） | ✅ 已登记 |

### 11.6 门禁与回归（我自己跑）

```
$ python tools/ci/runall.py
PASS dup ratio=0.022288 files=65 tokens=2147/96328        ← 65 = 64 + 我的临时 .cpp
PASS boundary files=8 violations=0 platform_loc={'native/win_media': 1728, ...}
PASS contract checks=18 files=10 schema_rev=1
PASS metrics reuse=0.8198 (min 0.6) dup=0.022288 platform_loc=1784
$ python tools/ci/runall.py --selftest   → SELFTEST 7/7 DETECTED -> OK
$ ctest --test-dir build/native           → 9/9 passed
$ ./build/native/nycdesk_tests.exe        → 用例 105 个，失败 0 个，断言失败 0 处
```
（删掉我的临时 `.cpp` 后重跑：`dup ratio=0.022054 files=64 tokens=2041/92545`、`boundary 1728`、`reuse 0.8198` —— 4 PASS。）

### 11.7 Round 2 新发现（全部 P3）

| # | 位置 | 问题 | 期望 |
|---|---|---|---|
| R2a | 探针 `PrintJson` | `pattern_mismatch` 在 **`wgc-display` / `gdi`** 腿也输出（`2073559 / 2073600`）：整屏抓的是锁屏画面，跟图案本来就不可能匹配。任何「`pattern_mismatch == 0`」的自动化断言会把这两条腿直接判失败 | 非图案目标腿输出 `-1 / 0`（`dxgi` 腿已经是 `-1/0`，照它写） |
| R2b（**已修复 + 加自动防线**） | README / §6.5 | 21:10 重抓 BMP 后**派生数字没有重算**：README `wgc-window` 行仍写 `1.0000/103.00`（实际全画面 `0.9998/103.63`，而同一行的描述已改成「图案窗」→ 描述与数字自相矛盾）；锁屏两行 `0.4679/24.71`、`0.4680/24.72`（我重算实际 `0.4681/24.68`、`0.4681/24.69`） | 派生数字改成脚本生成（`ssim_compare.py` 直接输出 README 表格），不要手抄 —— 这是**同一类问题第二次**出现 |
| R2c | `tools/build/build_win_media.sh` | 在已有构建目录上重跑，偶发 cmake generate 失败：`ninja: error: failed recompaction: Permission denied`（`.ninja_deps` 重压实撞文件锁），脚本 exit 1；原样重试即成功 | generate 失败重试一次，或对 `--clean`/`--fresh` 做默认；至少把这条错误信息加进脚本注释（否则会被误判成代码坏了） |
| R2d | `--handle-test` 判据 | 单窗 30 轮 `delta_min` 落在 ±10 噪声带里（我同一动作两次得到 `Δ=0` 与 `Δ=+4`；工程师自己那份 `-6`），只看首末会偶发误报/漏报 | 用「100 轮分块最小值漂移 ≤ 8 且非单调」（§11.2 H5），或对分钟级 sleep 后再采样 |

> **R2a/R2c/R2b/R2d 的复验（修完后的抽验，非新一轮对抗测试）**：
> - R2a ✅ 修好：`wgc-display`/`dxgi`/`gdi` 腿输出 `pattern_mismatch=-1 / pattern_checked=0`（未测量语义），
>   只有 `wgc-window` 腿输出 `0/43200`。
> - R2c ✅ 修好：`build_win_media.sh` 把 configure 包成函数，失败时提示 `failed recompaction: Permission denied`
>   并删 `.ninja_deps` 重试一次。
> - R2d ✅ 已被采纳：`--handle-test` 改用「100 轮切 5 块取块内最小值 + 非单调」判据，
>   并用「临时回退」验证了判别力（真泄漏 blocks 每块 +20、单调 +80；噪声 ±10 游走非单调）。
> - R2b ✅ **第二次修改后复验闭合**：README 文件清单已改成「文件 / 证据性质 / 内容」三列，手抄数字整列删除
>   （我 `grep -E "非黑比 *[0-9]|均值 *[0-9]"` 零命中），并新增「派生指标只有一个来源：`metrics.tsv`」一节写清根因；
>   `stage-c-gcad0-local.md` §6.5 最后一处手抄也改成 `≈0.47 / ≈24.6（见 metrics.tsv）`。
>   更关键的是加了**自动防线**：`tools/hil/gcad0_metrics.sh` 生成 `metrics.tsv` 后扫 README，
>   命中 `非黑比 [0-9]` / `均值 [0-9]` 即 `exit 1`（我核过守卫代码第 55–59 行；正常跑 `guard_exit=0`，
>   `metrics.tsv` 三行与当前 BMP 复算逐位一致，含 `sha256_16`）。
> - 备注（非缺陷）：守卫只扫 README，不扫 `stage-c-gcad0-local.md`；报告里的数字多数是探针 JSON 输出（事实值，
>   不是 BMP 派生值），风险低。将来若报告再引入 BMP 派生数字，建议把守卫扫描范围扩到报告。

### 11.8 Round 2 结论

- **P1-D1 句柄泄漏：关闭**（我的独立曲线 + 探针 `--handle-test` 双通道，Round 1 的单调 +2 已消失）。
- **item 复用无正确性回归**（换目标 / 目标销毁 / 帧不变式三项通过）。
- **`black_frame` 修复维持「可关闭」**；P2-D2 已按实测登记，预算是否放宽待 team-lead 裁决。
- **`native/win_media` 进 P1：放行**（P1 前置条件已满足；剩余 4 条均为 P3，不影响功能与长稳结论，
  但 R2a/R2b 建议在把 JSON 当验收自动化输入之前修掉）。
- 仍未验证的 8 项（§8）不变：整屏真桌面 / `input()` 实测 / 负坐标副屏 / DXGI 根因 / 光标合成 /
  8h 长稳 / 真实应用窗口 / 与 Session 端到端 —— 都需要解锁后的真机验收。
