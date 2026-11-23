# Stage B · 原生核心报告（B1–B4）

> 本文件的每个数字都来自仓库内可复现命令；命令与退出码原样粘贴，未做「预计通过」类表述。
> 证据日志：`reports/evidence/stage-b-native-build.log`、`reports/evidence/stage-b-loc.log`。
> 环境：Windows 10 + Git Bash（Msys）、CMake 4.3.1、Ninja 1.13.2、g++ 16.1.0（MinGW-w64 UCRT）、C++17。

## 0. 结论速览

| 自检项 | 命令 | 结果 |
|---|---|---|
| 全新 configure + 构建 | `cmake -S native -B build/native-verify -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build build/native-verify` | 17/17 目标成功，exit 0 |
| `-DNYCDESK_WERROR=ON` 全新构建 | 同上 + `-DNYCDESK_WERROR=ON` | 17/17 成功，**warning 0 / error 0**，exit 0 |
| CTest | `ctest --output-on-failure`（Debug 与 WERROR 两个构建目录各跑一次） | **8/8 通过，0 失败** |
| 用例总数 | `nycdesk_tests.exe`（无过滤） | **86 个用例，失败 0，断言失败 0** |
| 平台 API 隔离 | `grep -rn "Windows.h\|X11\|d3d11" native/common` | **0 命中** |
| 手写/测试规模 | `boundary_check.count_code_lines` 统一口径 | 手写 1,425 行 / 测试 1,337 行 |

## 1. 交付物与目录结构（B1）

```
native/
├── CMakeLists.txt                     # 33 行：C++17、默认 Debug、NYCDESK_WERROR 开关、测试注册
└── common/
    ├── CMakeLists.txt                 # 16 行：静态库 nycdesk_common（7 个 .cpp）
    ├── include/nycdesk/
    │   ├── protocol_gen.hpp           # 756 行（**生成物**，A4 产出，未手改）
    │   ├── errors_gen.hpp             # 135 行（**生成物**）
    │   ├── profiles_gen.hpp           #  56 行（**生成物**）
    │   ├── media/interfaces.hpp       #  95 行：冻结接口（见 §5）
    │   └── common/
    │       ├── types.hpp              #  32   扫描码/修饰键/坐标/SendInput 归一常量
    │       ├── status.hpp             #  32   Status 枚举 + StatusName/IsOk
    │       ├── bytes.hpp              #  26   ByteSpan/Bytes（零拷贝视图 + 拥有式缓冲）
    │       ├── clock.hpp              #  23   MonotonicUs / Clock / SteadyClock / FakeClock
    │       ├── black_frame.hpp        #  41   B2 黑帧判定
    │       ├── capture_ladder.hpp     #  60   B2 捕获回退阶梯
    │       ├── display_map.hpp        #  42   B3 多屏/DPI/坐标映射
    │       ├── frame_assembler.hpp    #  72   B3 分片重组 + NACK
    │       ├── session_state.hpp      #  61   B4 五态机 + 正交标志位
    │       └── profile_config.hpp     #  26   B4 profile → ProfileConfig
    └── src/
        ├── clock.cpp                  #  14   唯一 include <chrono> 的 TU
        ├── black_frame.cpp            # 113
        ├── capture_ladder.cpp         # 103
        ├── display_map.cpp            # 147
        ├── frame_assembler.cpp        # 190
        ├── session_state.cpp          # 214
        └── profile_config.cpp         # 118
```

测试（**不引入 gtest/catch2**，自造断言）：

```
tests/native/
├── mini_test.hpp          167 行   TEST/CHECK/CHECK_EQ/CHECK_NE/CHECK_NEAR/CHECK_THROWS
├── run_tests.cpp           31 行   --filter= / --list，退出码 = 失败用例数，未知参数 exit 2
├── types_test.cpp         144 行   9 用例
├── black_frame_test.cpp   236 行  13 用例
├── capture_ladder_test.cpp 191 行 13 用例
├── display_map_test.cpp   282 行  14 用例
├── frame_assembler_test.cpp 253 行 15 用例
├── session_state_test.cpp 232 行  14 用例
└── profile_config_test.cpp 142 行  8 用例
```

## 2. 构建与告警（自检项 1）

```
$ cmake -S native -B build/native-verify -G Ninja -DCMAKE_BUILD_TYPE=Debug
configure_exit=0
$ cmake --build build/native-verify
[1/17] Building CXX object common/CMakeFiles/nycdesk_common.dir/src/clock.cpp.obj
... (17/17 全部成功)
build_exit=0
```

WERROR（Debug + `-DNYCDESK_WERROR=ON`，全新目录 `build/native-werror-verify`）：

```
cmake ... -DNYCDESK_WERROR=ON     configure_exit=0
cmake --build build/native-werror-verify
build_exit=0
warning_count=0
error_count=0
$ grep -c '\-Werror' build/native-werror-verify/build.ninja
15          # 13 个编译单元 + 链接行里都带上了 -Werror，证明开关不是「写了没生效」
$ grep -o '\-Wall \-Wextra \-Wpedantic \-Werror' build/native-werror-verify/build.ninja | head -1
-Wall -Wextra -Wpedantic -Werror
```

要点：`-Wall -Wextra -Wpedantic` 是**默认**开启的（不是只有 WERROR 才开），WERROR 只在默认基础上追加 `-Werror`；Debug 档下 0 告警，Release 同理（同一组 FLAGS 表达式）。
测试目标（`nycdesk_tests`）与库目标共用同一份告警开关 —— 不给测试代码「免告警」特权。

## 3. CTest 与用例统计（自检项 2）

```
$ cd build/native-verify && ctest --output-on-failure
 1/8 Test #1: types ............... Passed  0.12 sec
 2/8 Test #2: black_frame ......... Passed  0.02 sec
 3/8 Test #3: capture_ladder ...... Passed  0.02 sec
 4/8 Test #4: display_map ......... Passed  0.02 sec
 5/8 Test #5: frame_assembler ..... Passed  0.02 sec
 6/8 Test #6: session_state ....... Passed  0.02 sec
 7/8 Test #7: profile_config ...... Passed  0.02 sec
 8/8 Test #8: all_suites .......... Passed  0.02 sec
100% tests passed, 0 tests failed out of 8
```

WERROR 构建目录同样 8/8 通过。用例数（`nycdesk_tests.exe --filter=<suite>` 与无过滤全量各跑一次）：

| 套件 | 用例数 | 对应任务 |
|---|---|---|
| `types` | 9 | B1 基础类型/Status/Bytes/Clock/媒体头/协议常量 |
| `black_frame` | 13 | B2 黑帧判定 |
| `capture_ladder` | 13 | B2 回退阶梯 |
| `display_map` | 14 | B3 多屏/DPI/SendInput |
| `frame_assembler` | 15 | B3 分片重组/NACK |
| `session_state` | 14 | B4 五态会话机 |
| `profile_config` | 8 | B4 profile → 参数 |
| **合计** | **86** | — |

> 口径说明：`--filter=black_frame` 命中 15 个用例，是因为 `capture_ladder` 里有两条用例名含 `black_frame`
> （`capture_ladder_seven_black_frames_keep_level` 等），过滤是子串匹配。**按源码文件统计的绝对值是 86**
> （`--list` 输出 86 行，无重复），上表按文件名归属统计。

## 4. 各模块实现要点

### 4.1 B1 基础层（`types/status/bytes/clock`）

- `AbsPoint{NormPoint}` 分开物理像素与归一化坐标，避免「0..65535 的整数被当像素」这类经典错；
  `kSendInputMax = 65535` 由 `types.hpp` 唯一定义，`display_map` 只引用不重写。
- `Clamp01()` 把 NaN 收敛到 0（`display_map` 的相对位移倍率要用它，NaN 直接会让鼠标乱飞）。
- `ByteSpan`（不拥有）/`Bytes`（拥有）区分明确：解码路径一律用 `ByteSpan`，避免隐式拷贝整帧。
- `Clock` 接口 + `FakeClock`：**所有**时间相关逻辑（去抖、重组超时、心跳窗口）都吃注入的
  `Clock&`，因此时间语义可在测试里精确到微秒断言，不需要 `sleep`。
  `clock.cpp` 是唯一 include `<chrono>` 的编译单元 —— 其余模块拿不到系统时间，杜绝「顺手 now()」。

### 4.2 B2 黑帧检测（`black_frame`）

判定顺序（每条都有对应用例）：

1. 空 span → `NoData`；2. 宽高为 0 或 `stride < row_bytes` → `BlankSurface`；3. 缓冲不足所需字节 → `BlankSurface`；
4. 按 `sample_stride_px` 采样（默认每 7 像素、上限 4096 采样点）；5. 全 0 → `NoData`（不是黑，是「没画面」）；
6. 非黑占比 ≤ 2% → `UniformBlack`；7. 标准差 < 1.5 且均值 ≤ 2×16 → `UniformBlack`（近黑噪声）；8. 否则 `Content`。

支持 `BGRA8/RGBA8/NV12` 三种格式；NV12 只读 Y 平面（UV 脏不影响黑帧判定 —— 有专门用例把 UV 填成 0xFF 验证）。
亮度用整数近似 `(77R + 150G + 29B) >> 8`，不引入浮点，逐点成本可控。

### 4.3 B2 捕获回退阶梯（`capture_ladder`）

- 四级：`WgcDisplay → DxgiDuplication → WgcWindow → GdiDesktop`；
- `LadderPolicy` 全部参数可注入（`black_frames_to_fallback=8`、`min_ms_between_switches=1500`、
  `max_init_failures_per_level=2`、`allow_gdi_final=true`）；
- 去抖：距上次切换不足 1500ms 时返回 `Keep`，**但不清零连续黑帧计数**（否则 8 帧阈值永远攒不满）；
- `NoFrame` 与 `Black` 同权计数（掉帧也是「拿不到画面」，同样是黑屏风险）；
- `switch_fn` 失败 → `RetrySameLevel` 且**不改状态**（避免状态机与实际后端错位）；
- GDI 兜底也失败 / `allow_gdi_final=false` 走到末级 → `GiveUp`；`Reset()` 回第一级并清计数。
- 用例里有「Content 在 GiveUp 之后恢复」的路径（先饿 8 帧切到 GDI、GDI 也失败 GiveUp、再来 Content 时
  `Reset` 回 WGC），验证「黑屏可恢复」这条 P0 目标。

### 4.4 B3 多屏 / DPI 映射（`display_map`）

- 支持负坐标副屏（用例：`-1920..-1` 的左侧副屏）；
- 混合 100%/125%/150%：相对位移按**当前选中屏**的 scale 换算回 96dpi 基准，再乘速度倍率；
- `ToSendInputNorm`：物理点 → 0..65535（`kSendInputMax`），越界钳位（双屏跨屏时鼠标到边缘必须钳，不能溢出成负数）；
- 布局校验：非空、尺寸/DPI/scale 合法、id 唯一、矩形互不重叠、至多一个 primary（未指定则第一个）；
  **全部校验通过才提交**，失败时保留上一份可用布局（用例覆盖 overlap / 重复 id / 双 primary / 零尺寸）。
- 用 int64 中间量（`Wide`）做乘除，`RoundToPixel` 对 NaN 与溢出都做兜底。

### 4.5 B3 分片重组（`frame_assembler`）

- 输入是媒体头（16 字节）解析后的分片；按 `fragment_index` 排序，重复分片幂等；
- `total_fragments` 不一致 → `TotalMismatch` 丢弃 + 请求关键帧；
- 跨帧 gap（`frame_id` 跳跃 > `frame_gap_drop`）→ 丢弃 + 请求关键帧；小 gap 只丢不请求（避免抖动放大带宽）；
- 已交付帧的迟到分片 → `TooOld`（`last_completed_frame_id_` 记录，不在 `current_` 为空时误判成新帧）；
- 超时（`reassembly_timeout_us=120000`）→ 清空 + 关键帧请求；`PollNack` 给出缺失下标并按 `timeout/4` 限流；
- `max_fragments=64` 上限，超出记 `Overflow`（防恶意/异常分片把内存吃满）。

### 4.6 B4 会话状态机（`session_state`）

- 五态：`Idle → Connecting → Authenticating → Active → Closed`；事件 13 种；
- 三个**正交标志位** `peer_locked / peer_headless / capture_degraded`：任意非 `Closed` 状态都能置位，
  且置位事件会刷新心跳窗口（对端锁屏/无头是「活着但看不到」，不能当成掉线）；
- 心跳超时窗口取 `protocol::kHeartbeatMs × kHeartbeatMiss`（= 3s × 3 = 9s），**不写死 3000/3**；
- `Closed` 状态拒绝除 `Reset` 之外的所有事件；超时只触发一次（用例断言第二次 Tick 不再产生 Close）。

### 4.7 B4 profile 配置（`profile_config`）

- `LoadProfile(ProfileId, ProfileConfig*)` 直接读生成的 `profiles_gen.hpp`（`kProfileOffice`/`kProfileCad`），
  用例逐字段与生成表比对（11 个字段），因此 profile 表改了这里不会漂移；
- 字符串→`protocol::Codec` 用生成的 `CodecName()` 反查，未知值 → `NotSupported`；
- `IsProfileConfigValid`：宽高偶数、非零尺寸/fps/码率/关键帧间隔、后端名非空、codec/chroma/input_mode 合法；
  校验失败时 `reason` 可选（可传 nullptr）。

## 5. 冻结接口（`native/common/include/nycdesk/media/interfaces.hpp`）

按任务书 B4「冻结」要求，本文件只做**声明**、不含任何实现，也不 include 平台头：

- `CaptureRequest` / `FrameBuffer` / `MediaConfig` / `EncoderCaps` / `MediaStats`；
- `CaptureBackend`、`InputBackend`、`MediaEngine` 三个抽象基类；
- `Status CreateMediaEngine(MediaEngine** out);` —— 只有声明，`native/common` 里没有定义，
  由平台层（当前 BLOCKED）实现，链接期才会强制「谁提供实现」。

测试里用 `MockInputBackend`（`display_map_test.cpp`）实现 `InputBackend`，证明这套接口**可被平台层实现**
（接口若冻结得不可实现，这个用例会直接编译失败）。

## 6. 平台 API 隔离证据

```
$ grep -rn "Windows.h\|X11\|d3d11" native/common | wc -l
0
```

补充说明（诚实披露）：如果放宽到 `windows\.h|x11/|d3d11|dxgi|cocoa`，会有 5 行命中，全部是
**捕获阶梯的级别名与注释**：

```
native/common/include/nycdesk/common/black_frame.hpp:3:  // 纯算法：不碰 OS API、不知道 WGC/DXGI 存在……
native/common/include/nycdesk/common/capture_ladder.hpp:1:// 捕获回退阶梯：WGC 显示器 → DXGI 复制 → WGC 窗口 → GDI 兜底。
native/common/include/nycdesk/common/capture_ladder.hpp:20:  DxgiDuplication = 1,
native/common/src/capture_ladder.cpp:20:    case CaptureLevel::DxgiDuplication:
native/common/src/capture_ladder.cpp:21:      return "dxgi_duplication";
```

这些是「阶梯的第 2 级叫什么」这类命名，没有任何平台头 include、没有平台 API 调用；
任务书要求的严格 grep 结果为 0。

## 7. 偏差与未完成项（不粉饰）

1. **平台采集后端仍未落地**（D5 BLOCKED：本机无 MSVC/Windows SDK、无 Linux/X11）。因此
   `win_media/linux_media` 目录下只有 README，`CreateMediaEngine` 没有实现，B2/B3 的算法层**无法在真机上
   端到端验证**——只能验证「给定像素缓冲/分片序列/显示器布局时判定正确」。这是本阶段最大的验证缺口，
   解锁条件：具备 WGC/DXGI 头文件与 GPU 的 Windows 机器 + Linux 侧 X11 环境。
2. `capture_ladder` 的 8 帧 / 1500ms 是**默认策略值**，不是实测调优结果；真实采集后端落地后需要用真机
   黑屏/掉帧数据回归（当前只用参数化用例证明策略行为符合预期）。
3. `black_frame` 的阈值（luma 16 / 非黑占比 2% / 标准差 1.5）同样是先验值，HDR 与广色域屏可能需要按
   profile 调整；参数已做成 `BlackFrameConfig` 可注入，但**没有真实素材做标定**。
4. `frame_assembler` 的 NACK 目前只产出「缺失分片下标列表」，没有实现重传请求的发送侧（属于媒体通道，
   Stage C/BLOCKED 范围）。
5. 本阶段没有引入静态分析器（clang-tidy/cppcheck 不在任务书要求内），质量保证靠 `-Wall -Wextra -Wpedantic -Werror`
   + 86 个用例。

## 8. 复现命令（全部可直接粘贴执行）

```bash
# 1) 全新 configure + 构建（Debug）
rm -rf build/native-verify
cmake -S native -B build/native-verify -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/native-verify

# 2) CTest（8 个套件）
cd build/native-verify && ctest --output-on-failure && cd ../..

# 3) 用例总数
build/native-verify/nycdesk_tests.exe          # 期望「用例 86 个，失败 0 个，断言失败 0 处」

# 4) WERROR 全新构建（0 告警才通过）
rm -rf build/native-werror-verify
cmake -S native -B build/native-werror-verify -G Ninja -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON
cmake --build build/native-werror-verify        # 有任何 warning 就会因 -Werror 失败

# 5) 平台 API 隔离
grep -rn "Windows.h\|X11\|d3d11" native/common   # 期望无输出
```

---

# QA 缺陷修复（F5–F8）：native/common

> 本轮只做 QA 指出的 4 条缺陷 + 对应回归用例，不新增功能面。
> 全部命令与输出为修复后重跑的真实结果（环境同前：MinGW-w64 UCRT g++ 16.1.0、CMake 4.3.1、Ninja 1.13.2）。

## 1. 缺陷清单与根因

### F5（P2）切源失败没有退避 —— `capture_ladder.cpp`

**根因**：`TryAdvance` 只在**成功后**更新 `last_switch_us_`；失败分支直接 `return RetrySameLevel`，
既不改级别也不更新时间。于是「目标级别起不来」时，上层每喂一帧都会重新调一次 `switch_fn`
——30fps 就是每秒 30 次真实 `Initialize`（创建 D3D 设备 / WGC 对象），足以把 GPU 驱动拖进重试风暴。

**修复**：
- `LadderPolicy` 新增 `min_ms_between_init_attempts{500}`（只约束「尝试」频率，不影响成功切换的 1.5s 防抖）；
- 新增成员 `last_init_attempt_us_` / `has_init_attempt_`：每次**调用 switch_fn 之前**记账；
- 冷却窗口内 `TryAdvance` 直接返回 `RetrySameLevel`，**不调用** `switch_fn`；
- 「只有成功才更新切换时间」这条语义保持不变（失败绝不能把 1.5s 防抖窗口往前推）。

### F6（P2/P3）真黑屏被判成 NoData + 采样共振 —— `black_frame.cpp`

**根因（两个独立缺陷）**：
1. 第一版把「采样下来全是 0」判成 `NoData`。但 `0` 是**完全合法**的像素值：锁屏、全屏独占、
   深色界面都会给出真正的全黑帧，结果这些场景永远不触发回退 —— 正好踩中 P0「黑屏可恢复」红线。
2. 采样用单一固定步长 7 且从 (0,0) 起跳。当图案周期与步长对齐（7px 条纹）时，每一列都落在
   同一种像素上，整帧被漏采成「全黑」/「全亮」，判定随相位跳变。

**修复**：
- `NoData` 收窄为**缓冲层**问题：`data==nullptr` / `size==0` / 行宽未知 / `stride < 行宽` / 缓冲装不下 height 行；
- `BlankSurface` 保留但只表示「surface 描述为空」（`width==0 || height==0`）；
- 合法全黑像素 → `UniformBlack`（删掉了 `zero == total → NoData` 这条分支）；
- 采样改成**双素数 + 逐行相位**：横竖两个方向都在 7 / 11 之间交替，每行再加 `(row*5) % step` 的相位偏移。
  仍是纯确定性算法（同一帧永远采到同一批点），但把「步长 == 图案周期」的对齐打散。

### F7（P3）相对鼠标 150% 累积漂移 —— `display_map.cpp`

**根因**：`ScaleRelative` 每次独立 `round(dx * scale)`。150% 下 `+1 → 2`、`-1 → -1`，
「+1/-1」一对净位移是 **+1** 而不是 0 —— 鼠标每来回一次就整体漂一格。

**修复**：误差扩散。把舍掉的小数余量留在 `DisplayMap` 内部（`mutable remainder_x_/y_`），
下一次一起结算；`ClampRemainder` 只接受 ±0.5 区间（NaN / 饱和截断产生的天文数字一律丢弃，
避免把错误永久扩散）；换显示器 / 重建布局时清零余量。

### F8（P2/P3）锁屏期间被当成黑屏降级 —— `capture_ladder.cpp`

**根因**：`CaptureLadder` 不知道 `SessionFlags.peer_locked`。锁屏画面本来就是黑的，被判成
`Black` 后照常累计 streak → 8 帧后降级到 DXGI → 继续黑 → 一路到 GDI。解锁后画面回来了，
但阶梯**只降不升**，可见性就永久损失了（Stage C 的 `lock_matrix.md` §2 已登记这个已知缺陷）。

**修复**：新增 `SetPeerLocked(bool)`；锁定期间 `Report(Black)` 直接 `Keep`（不计 streak、不切换）；
解锁时清零 `black_streak_`（否则锁屏攒下的计数会在解锁第一帧触发降级）。

**刻意保留的行为（不是遗漏）**：
- `NoFrame` **不**豁免。锁屏通常仍给帧（黑帧），而「一帧都没有」是采集链路真的挂了，与锁屏无关；
  两者混在一起等于把最严重的故障一起豁免。
- `Reset()` **不**清 `peer_locked_`：锁屏是会话级事实，Reset 只重置阶梯自己的状态机。

> **状态：产品待确认，Stage C 实测后定。** 「锁屏时 NoFrame 不豁免」是工程判断，不是产品结论：
> 有些机型锁屏后 DWM 会停发帧（表现为 NoFrame 而非黑帧），那时这条规则会把锁屏误判成采集故障。
> Stage C 的 `lock_matrix.md` 要在真机上把「锁屏时的帧到达情况」测出来再定；在那之前不要把它
> 当定论引用，也不要把 `SetPeerLocked` 的语义扩展到 NoFrame（那一改就是产品行为变更）。

## 2. 变更文件

| 文件 | 变更 |
|---|---|
| `native/common/include/nycdesk/common/capture_ladder.hpp` | +`min_ms_between_init_attempts`、+`SetPeerLocked`/`peer_locked()`、+`last_init_attempt_us_`/`has_init_attempt_`/`peer_locked_` |
| `native/common/src/capture_ladder.cpp` | `TryAdvance` 加重试冷却；`Report(Black)` 锁屏短路；+`SetPeerLocked`；`Reset` 清冷却状态 |
| `native/common/include/nycdesk/common/black_frame.hpp` | 判定语义重写（NoData/BlankSurface 边界）；+`sample_stride_alt`/`sample_phase_stride` |
| `native/common/src/black_frame.cpp` | 缓冲校验改判 NoData；删除「全零→NoData」；双素数 + 逐行相位采样 |
| `native/common/include/nycdesk/common/display_map.hpp` | +`remainder_x_/remainder_y_`（误差扩散） |
| `native/common/src/display_map.cpp` | `ScaleRelative` 误差扩散；+`ClampRemainder`；`SetDisplays`/`SelectDisplay` 清余量 |
| `tests/native/capture_ladder_test.cpp` | +5 个用例（F5×2、F8×3） |
| `tests/native/black_frame_test.cpp` | +2 个用例、2 个用例改判（QA 复现转永久回归） |
| `tests/native/display_map_test.cpp` | +2 个用例（125%/150%/200% 全量） |
| `tests/native/types_test.cpp` | `kMessageCount` 17 → 22（协议加了 5 条 reply，见 F1） |

## 3. 新增/改写用例（9 个新用例，86 → 95）

| 用例 | 覆盖点 |
|---|---|
| `capture_ladder_switch_failure_backoff_limits_init_attempts` | **QA F5 复现**：连续 InitFailed 下 switch_fn 只被调 3 次（t=0 / 500ms / 1000ms），冷却内一次都不调 |
| `capture_ladder_switch_failure_does_not_consume_switch_debounce` | 冷却（500ms）后能重试成功，但成功之后 1.5s 防抖仍然挡第二次切换 |
| `black_frame_legal_all_black_is_uniform_black` | **QA F6 复现**：`(0,0,0,255)` → `UniformBlack`；连 alpha=0 的全零帧也判黑 |
| `black_frame_seven_px_stripes_are_content_at_any_phase` | 7px 亮/暗条纹（亮度 14%）在 **14 个相位**下全部判 `Content`（单一固定步长至少有一个相位会漏采） |
| `black_frame_short_buffer_is_no_data` | 少 1 字节 / 少一行 → `NoData`（第一版判 BlankSurface） |
| `black_frame_stride_smaller_than_row_is_no_data` | `stride < 行宽` → `NoData` |
| `capture_ladder_peer_locked_pauses_black_counting` | **QA F8 复现**：锁定期间 20 帧黑不切换；解锁后第 8 帧才切换 |
| `capture_ladder_peer_locked_still_counts_missing_frames` | 锁定期间 NoFrame 仍计数（故障不能被锁屏状态豁免） |
| `capture_ladder_reset_keeps_lock_state` | `Reset()` 不清锁屏状态，重置后黑帧仍不触发降级 |
| `display_map_relative_error_diffusion_nets_zero` | **QA F7 复现**：125%/150%/200% 下 100 次 +1 累计 = round(100×scale)，且 +1/-1 净位移恒为 0 |
| `display_map_relative_remainder_resets_on_display_switch` | 125% → 100% 换屏后余量不串到新屏 |

（表格 11 行；其中 2 行是**改写**既有用例：`black_frame_all_zero_is_no_data` 与
`black_frame_short_buffer_is_blank_surface` 的期望值按 F6 的新语义反向，其余 9 个是新增。）

## 4. 验证输出（真实粘贴）

```
$ cmake -S native -B build/native-werror -G Ninja -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON
-- Configuring done (1.3s)
-- Generating done (0.1s)
$ cmake --build build/native-werror
[17/17] Linking CXX executable nycdesk_tests.exe          ← -Werror 下 0 告警，构建通过

$ ./build/native-werror/nycdesk_tests.exe
用例 95 个，失败 0 个，断言失败 0 处                        ← 修复前 86 个用例

$ cd build/native && ctest --output-on-failure
100% tests passed, 0 tests failed out of 8
Total Test time (real) =   0.24 sec
```

单套件复核（本次改动的四个套件）：

```
$ ./build/native/nycdesk_tests.exe --filter=black_frame     → 用例 17 个，失败 0 个（含 2 个改判 + 2 个新增）
$ ./build/native/nycdesk_tests.exe --filter=capture_ladder   → 用例 18 个，失败 0 个（含 5 个新增）
$ ./build/native/nycdesk_tests.exe --filter=display_map     → 用例 16 个，失败 0 个（含 2 个新增）
$ ./build/native/nycdesk_tests.exe --filter=types           → 用例 9 个，失败 0 个（kMessageCount=22）
```

## 5. 一个必须说明的取舍

`black_frame_single_noise_pixel_does_not_flip_verdict` 的夹具从 64×48 放大到 256×192。
原因不是「调宽容」：双素数采样在 64×48 上只有 ~48 个采样点，1 个噪点就占 2.08%，
而阈值恰好是 2% —— 夹具本身失真了。放大到真实缩略帧尺寸后采样点 ~630 个，
1 个噪点 = 0.16%，断言（判黑 + 占比 ≤2%）恢复了原本的语义。

---

# QA 缺陷修复（F10）：媒体包头字节级契约

> 范围：`tests/native/protocol_header_test.cpp`（新增）。QA 原来的 C++ 套件丢失后，
> 「媒体头 16 字节」这条唯一的三端二进制契约在 C++ 侧裸奔——只剩 `frame_assembler` 的间接用例。
> 验收：`ctest -R protocol_header` 全绿 + `-DNYCDESK_WERROR=ON` 零告警。两个都做到了，输出在 §3。

## 1. 为什么这 16 个字节值得单独一套用例

媒体包头是 Windows 主机、Android 控制端、Dart 侧**唯一共享的二进制格式**：
字节序错一位、字段偏移挪一格，三端会各自「看起来都正常」地互相看不懂——
而这类故障在真机上表现为花屏/黑屏，正好是 P0 最痛的那一类。Go 侧 `mediaHeader` 早有测试，
C++ 侧没有，就是单边契约：出问题时无法判断是「谁先偏离了协议」。

## 2. 覆盖点与用例（8 个，全部新增）

| 用例 | 断言 |
|---|---|
| `protocol_header_layout_is_fixed` | `sizeof == 16`、`kMediaHeaderSize == 16`、七个字段 offset 逐一对齐（0/1/2/4/8/10/12）——运行时对偶，让 ctest 输出里也有这一条 |
| `protocol_header_pack_is_little_endian` | `flags=0xAABB` → `packed[2]==0xBB, packed[3]==0xAA`；`frame_id=0x01020304` → `[4..7]==04 03 02 01`；`frag_index/frag_total` → `[8]=0x22,[9]=0x11,[10]=0x44,[11]=0x33`；`timestamp_ms=0x0A0B0C0D` → `[12..15]==0D 0C 0B 0A` |
| `protocol_header_pack_unpack_round_trip` | 全字段非零样本往返相等；**全 0 头**也要能往返（`version=0` 是合法值，由上层校验，不是格式错误） |
| `protocol_header_unpack_accepts_trailing_payload` | `size > 16`（包头后紧跟载荷）只解析前 16 字节 |
| `protocol_header_unpack_rejects_short_buffer_without_writing_out` | `size=15` / `size=0` → `false`，且 `out` **哨兵值原封不动** |
| `protocol_header_unpack_rejects_null_arguments_without_writing_out` | `data=nullptr` / `out=nullptr` / 两者皆空 → `false`，不崩、不写 `out` |
| `protocol_header_unpack_boundary_size_sixteen_succeeds` | 恰好 16 字节必须**成功**（防「越界校验写成 `size <= 16`」这种反向 bug） |
| `protocol_header_unpack_accepts_misaligned_buffer` | 从 `data()+1`、`data()+3`（让 32 位字段落在奇数地址）解析必须成功 |

**「不得写 out」为什么必须用哨兵验证**：只断言返回值 `false` 是不够的——实现完全可以
「先写 `out->version` 再发现长度不够」，返回值仍是 `false`，调用方拿到的却是半写的 header，
比直接崩溃更难查。哨兵值（全 `0xCC`）把这条隐含要求变成了可执行断言。

**非对齐为什么值得专门测**：`memcpy`/逐字节读在 x86 上永远「能过」，强制 `uint32_t*` 转指针
在部分 ARM 上 SIGBUS。这类缺陷的特征是「本机全绿、端上崩」，只能靠用例提前钉住。

## 3. 验证输出（真实粘贴）

```
$ cmake --build build/native --clean-first
[18/18] Linking CXX executable nycdesk_tests.exe        ← 零告警（grep -icE "warning|error" = 0）

$ ctest --test-dir build/native --output-on-failure
1/9 Test #1: types ............................   Passed
2/9 Test #2: black_frame ......................   Passed
3/9 Test #3: capture_ladder ...................   Passed
4/9 Test #4: display_map ......................   Passed
5/9 Test #5: frame_assembler ..................   Passed
6/9 Test #6: session_state ....................   Passed
7/9 Test #7: profile_config ...................   Passed
8/9 Test #8: protocol_header ..................   Passed
9/9 Test #9: all_suites .......................   Passed
100% tests passed, 0 tests failed out of 9

$ ./build/native/nycdesk_tests.exe --filter=protocol_header
[ RUN      ] protocol_header_layout_is_fixed
[       OK ] protocol_header_layout_is_fixed
[ RUN      ] protocol_header_pack_is_little_endian
[       OK ] protocol_header_pack_is_little_endian
[ RUN      ] protocol_header_pack_unpack_round_trip
[       OK ] protocol_header_pack_unpack_round_trip
[ RUN      ] protocol_header_unpack_accepts_trailing_payload
[       OK ] protocol_header_unpack_accepts_trailing_payload
[ RUN      ] protocol_header_unpack_rejects_short_buffer_without_writing_out
[       OK ] protocol_header_unpack_rejects_short_buffer_without_writing_out
[ RUN      ] protocol_header_unpack_rejects_null_arguments_without_writing_out
[       OK ] protocol_header_unpack_rejects_null_arguments_without_writing_out
[ RUN      ] protocol_header_unpack_boundary_size_sixteen_succeeds
[       OK ] protocol_header_unpack_boundary_size_sixteen_succeeds
[ RUN      ] protocol_header_unpack_accepts_misaligned_buffer
[       OK ] protocol_header_unpack_accepts_misaligned_buffer

用例 8 个，失败 0 个，断言失败 0 处

$ ./build/native/nycdesk_tests.exe
用例 103 个，失败 0 个，断言失败 0 处                  ← 95 → 103（+8）

$ cmake -S native -B build/native-werror -G Ninja -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON
$ cmake --build build/native-werror --clean-first
[11/11] Linking CXX executable nycdesk_tests.exe        ← `grep -icE "warning|error"` = 0
$ ctest --test-dir build/native-werror
100% tests passed, 0 tests failed out of 9
```

## 4. 用例强度自证（不是「跑绿了就算」）

把 `protocol_gen.hpp` 的 `WriteLe16` 临时改成大端（只动 2 行），重跑：

```
  FAIL tests/native/protocol_header_test.cpp:124 CHECK_EQ 失败: packed[3] == 0xAAu，实际 187，期望 170
  FAIL tests/native/protocol_header_test.cpp:133 CHECK_EQ 失败: packed[8] == 0x22u，实际 17，期望 34
  FAIL tests/native/protocol_header_test.cpp:134 CHECK_EQ 失败: packed[9] == 0x11u，实际 34，期望 17
  FAIL tests/native/protocol_header_test.cpp:135 CHECK_EQ 失败: packed[10] == 0x44u，实际 51，期望 68
  FAIL tests/native/protocol_header_test.cpp:136 CHECK_EQ 失败: packed[11] == 0x33u，实际 68，期望 51
[  FAILED  ] protocol_header_pack_is_little_endian（6 处断言失败）
```

改回后重新构建 → 103/0。**说明这些断言确实钉住字节序，不是空跑**。
（`protocol_gen.hpp` 是生成物，改完立刻还原，`gen.py --check` 复验 11 个文件一致。）

## 5. 与 F6 的关系（明确无耦合）

F10 只读媒体头；F6 改的是黑帧判定（采样/全黑语义）。两者唯一交集是 `frame_assembler` 会对
`MediaHeader` 做字段校验，而那里的用例（`frame_assembler_*`，15 个）本轮未改动，
且 ctest 的 `frame_assembler` 套件在改动前后都是 Passed。
