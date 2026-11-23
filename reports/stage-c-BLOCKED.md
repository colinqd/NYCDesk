# Stage C 报告：设备侧验证（**BLOCKED：本阶段未执行任何硬件验证**）

> **一句话结论：Stage C 的 C1 / C2 / C3 全部是「BLOCKED 硬件项」，本仓库交付的是
> 可执行清单 + 可跑脚本 + 报告模板；真正的可见性/黑屏/长稳验证一次都没有执行。**
>
> 本文件里的所有数字只有两个来源：
> ① 本机（开发机）跑得起来的脚本的真实输出；② 代码/文档的行数与门禁结果。
> **没有任何一个数字来自 SolidWorks 工作站、dummy plug、真机长稳。**
> 凡涉及硬件的格子一律写 `未测(BLOCKED)`，没有估算值、没有「参考同类产品」的填法。

- 对应任务书：`DOC/plan/P0-implementation-tasks.md` §3（C1/C2/C3）、§7（报告要求）、§8（阻塞说明）
- 对应 checklist：`DOC/v3-cad-ai/checklist.md` **B. G-CAD-0**（7 条）、**B2. G-Screen-0**（5 条）
- 环境：Windows 11 25H2 build 26200（开发机）、Python 3.13.14、PowerShell 5.1、MinGW-w64 g++ 16.1
- 证据日志：`reports/evidence/stage-c-scripts.log`

---

## 1. 交付清单（16 个文件，3,217 行）

| 文件 | 行数 | 类型 | 本机可执行？ | 作用 |
|---|---|---|---|---|
| `tests/hil/gcad0/README.md` | 128 | 清单 | — | 前置条件 / 环境矩阵 / **Session 0 与 RDP 排除** / 执行顺序 / 证据口径 |
| `tests/hil/gcad0/capture_matrix.md` | 107 | 清单 | — | 3 路径 × 12 场景勾选表（可见性/非黑比/SSIM/备注）+ 路径可用性判定 + checklist 对齐 |
| `tests/hil/gcad0/ssim_compare.py` | 468 | **可执行** | ✅ | BMP(24/32bpp) 解析 + 非黑像素比 + 均值/方差 + 8×8 窗口 SSIM + `--selftest` |
| `tests/hil/gcad0/probe_skeleton.cpp` | 280 | 骨架 | ⚠ MinGW 能编出 stub，真探针需 MSVC | WGC 显示器 / DXGI / WGC 窗口三路径探针（含关键 API 与坑位注释），**不在 CMake 里** |
| `tests/hil/gscreen0/README.md` | 100 | 清单 | — | 7 场景 × SessionFlags 语义映射（无悬空场景）/ 执行顺序 / 已知缺口 |
| `tests/hil/gscreen0/lock_matrix.md` | 144 | 清单 | — | 7 场景 × 期望行为 × 判定方法 × 证据 + 锁屏误触发回退的交叉检查 |
| `tests/hil/longrun/README.md` | 89 | 方案 | — | 30min/8h 步骤、指标口径、**输入巡检网格法** |
| `tests/hil/longrun/log_schema.md` | 101 | 契约 | — | NDJSON 字段（类型/单位/必填）+ 示例 + 汇总口径 + 阈值 |
| `tests/hil/longrun/sample.log.sample` | 215 | 样本 | ✅ 可被解析 | 合成样本：208 条 sample + 1 回退 + 1 重连 + 1 锁屏/解锁 + 1 error |
| `tools/hil/collect_env.ps1` | 275 | **可执行** | ✅ | OS/GPU/EDID/会话/DPI/HDR/SolidWorks → JSON + 一句话结论 |
| `tools/hil/power_request_check.ps1` | 225 | **可执行** | ✅（`-SelfTest`；真实检查需管理员） | 解析 `powercfg /requests` 判定 DISPLAY/SYSTEM 请求 |
| `tools/hil/longrun_summary.py` | 477 | **可执行** | ✅ | NDJSON → markdown 表 + 判定（fps/p95/回退/重连/标志位/缺口） |
| `reports/TEMPLATE-stage-c-gcad0.md` | 110 | 模板 | — | G-CAD-0 报告模板（含会话检查、探针结果、SSIM 抽查、证据清单、签收） |
| `reports/TEMPLATE-stage-c-gscreen0.md` | 78 | 模板 | — | G-Screen-0 报告模板（含 power request 证据、7 场景表、安全边界签收） |
| `reports/TEMPLATE-stage-c-longrun.md` | 87 | 模板 | — | 长稳报告模板（汇总表占位、输入巡检、资源趋势） |
| `reports/stage-c-BLOCKED.md` | 333 | 报告 | — | 结论、对齐、解锁条件、责任人 |

**门禁隔离**：以上脚本**没有**进入 `tools/ci/runall.py`，也没有任何 CI 引用它们；
`probe_skeleton.cpp` 不在 `native/CMakeLists.txt` / `native/common/CMakeLists.txt` 里；
三个 README 首行均为 `BLOCKED` + 原因。

---

## 2. 本机真实跑通的脚本（贴输出）

### 2.1 `ssim_compare.py --selftest`（算法自测，15 项）

```
$ python tests/hil/gcad0/ssim_compare.py --selftest
[ok] bmp_roundtrip: 64x48 pixels=3072 全 255
[ok] black_self_ssim_is_1: ssim_mean=1.0
[ok] black_non_black_ratio_is_0: ratio=0.0
[ok] black_screen_is_rejected: ['本机截图自身非黑比 0.0000 < 0.0500：参考图无效（可能本机就是黑屏）', '远程画面非黑比 0.0000 < 0.0500：疑似黑屏/空画面']
[ok] white_is_fully_non_black: ratio=1.0 ssim=1.0
[ok] white_screen_passes: reasons=[]
[ok] black_vs_white_ssim_near_0: ssim_mean=0.0001
[ok] noise_ssim_is_between: ssim_mean=0.038208（应严格介于 0.01 与 0.99 之间）
[ok] noise_self_ssim_is_1: ssim_mean=1.0
[ok] local_black_patch_lowers_min: mean=0.916675 min=0.0001
[ok] gradient_self_ssim_is_1: ssim_mean=1.0
[ok] gradient_non_black_tracks_threshold: 阈值16=0.9219 阈值128=0.5000
[ok] size_mismatch_raises: 尺寸不一致：ref 64x48 vs shot 8x8（必须同分辨率才能比 SSIM）
[ok] non_bmp_raises: ...not_bmp.bmp: 缺少 BM 魔数（可能不是 BMP）
[ok] tiny_image_ssim_is_1: ssim_mean=1.0

ssim_compare selftest: 15/15 通过 -> OK
EXIT=0
```

自测覆盖的点与「为什么需要它」：

| 用例 | 证明什么 |
|---|---|
| `black_non_black_ratio_is_0` + `black_screen_is_rejected` | 全黑画面 SSIM 是 1.0（自己跟自己比），**必须靠非黑比判黑屏**——只看 SSIM 会把黑屏判成完美 |
| `noise_ssim_is_between`（0.0382） | 不同噪点图的 SSIM 落在中间值，说明不是「恒等/恒 0」的假实现 |
| `local_black_patch_lowers_min`（mean 0.917 / min 0.0001） | 右下角 16×16 黑块会被 `ssim_min` 抓到，均值会被稀释 |
| `gradient_non_black_tracks_threshold`（0.9219 vs 0.5000） | 阈值参数真的生效，不是摆设 |
| `size_mismatch_raises` / `non_bmp_raises` | 输入不合格时**报错退出**，不静默产出假数字 |

### 2.2 `longrun_summary.py` 对样本出表（关键行）

```
$ python tools/hil/longrun_summary.py tests/hil/longrun/sample.log.sample
**判定：PASS**（时长 212.0s ≈ 3.53min，采样 208 条）

| 指标 | 实测 |
| 总帧数 | 6093 |
| 平均 fps（有效口径） | 28.74 |
| fps 采样均值 | 29.26 |
| fps 最低 / 最高 | 24.34 / 30.00 |
| p95 frame gap（近似） | 40.28 ms |
| 最差单秒 p95 gap | 68.58 ms |
| RTT 均值 / 最大 | 11.87 / 16.50 ms |
| 丢分片累计 | 16 |
| 采样缺口 | 0 次 |

| 等级 | 停留 | 占比 |
| dxgi_duplication | 119.0s | 56.9% |
| wgc_display | 90.0s | 43.1% |

回退：2026-03-01T10:01:30Z wgc_display → dxgi_duplication（uniform_black, 连续 8 帧, 停留 89250ms）
重连：2026-03-01T10:02:00Z 第 1 次 heartbeat_timeout 1240ms 成功；中断总时长 1.24s
标志位：变化 2 次；peer_locked 为真累计 20.0s；capture_degraded 为真累计 119.0s
错误：FRAME_GAP × 1
EXIT=0
```

> 这份输出证明的是**解析器能用**（能算 fps/p95/回退/重连/标志位/缺口），
> **不是**长稳达标——样本是我按真实日志格式造的合成数据，`longrun_summary.py` 不知道也不关心。

自测过程中真实修掉的 bug：**第一版把标志位累计算成 0.0s**，因为我只读样本行的布尔字段，而
`peer_locked` 只在 `flags` 事件里出现。改成「沿时间轴推进状态」后，锁屏 20s 被正确算出。
这类 bug 不跑样本是发现不了的，所以「本机可跑」这条验收要求是有意义的。

### 2.3 `power_request_check.ps1 -SelfTest`（6 项）

```
$ powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -SelfTest
[ok] parse_display_section: DISPLAY 行数=2
[ok] extract_process_name: DISPLAY 进程=nycdesk-host.exe
[ok] system_section_parsed: SYSTEM 进程=nycdesk-host.exe
[ok] pass_case_is_pass: reasons=
[ok] fail_case_is_fail: reasons=DISPLAY 段没有目标进程（当前持有者：svchost.exe ）; SYSTEM 段没有目标进程（当前持有者：无）
[ok] fail_case_mentions_display: ...
power_request_check selftest: 6/6 通过 -> OK
exit=0
```

非管理员直接调用（开发机实测）：

```
$ powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -ProcessName nycdesk
BLOCKED_NEEDS_ADMIN：powercfg /requests 需要管理员权限（当前 is_admin=false）
请用管理员 PowerShell 重跑：...
real_exit=3
```

> 退出码 3 = 「无法判定」，**不是 FAIL**。这一条很重要：非管理员时 `powercfg /requests` 会给空结果，
> 如果脚本直接把「空」判成 FAIL 或 PASS，就会产出错误结论。

### 2.4 `collect_env.ps1` 在开发机真跑（输出的真实片段）

```
$ powershell -ExecutionPolicy Bypass -File tools/hil/collect_env.ps1 -OutFile build/hil/env-dev.json
written: build/hil/env-dev.json
exit=0

os:        Microsoft Windows 11 企业版 10.0.26200 (25H2, UBR 9974)  wgc_stable_expected=true
gpu:       3 个适配器 —— NVIDIA GeForce RTX 4050 Laptop GPU (32.0.15.6092, 2024-08-11)
                          AMD Radeon(TM) 780M (32.0.11024.3003)
                          Todesk Virtual Display Adapter (16.44.2.509, 2023-04-24) ← 虚拟屏
monitors:  1 个（IVO，2023 年，Active）;  scale: per_monitor DpiValue=0xFFFFFFFF → is_recommended=true, scale_percent=null
session:   SESSIONNAME=Console, process_session_id=1, is_rdp=false, is_session0=false, usable_for_capture=true
solidworks: 17 个卸载项；主程序识别出 SOLIDWORKS 2026 SP0（34.100.5070）
verdict:   ready_for_gcad0=false
           blockers = [检测到多适配器（双显卡/虚拟屏）：需单独一轮,
                       存在虚拟显示适配器（Todesk Virtual Display Adapter）：验收机必须禁用/移除]
```

两个真实修正（都是脚本第一次跑就暴露的）：

1. `DpiValue=0xFFFFFFFF` 表示「使用推荐缩放」，直接换算得到 **44 亿 %** —— 现在显式判掉，输出 `null` + `is_recommended=true`；
2. 「SOLIDWORKS」正则一开始匹配到 17 个组件（含 Resources/Visualize/CAM/Electrical…），
   收紧成 `^SOLIDWORKS 20\d\d( SP\d+)?$` 后只剩 2 条主程序记录。

**这次真跑还带出一个有用的发现**：开发机其实已装 **SolidWorks 2026 SP0**、有 **RTX 4050 + Radeon 780M 双显卡**、
且当前是 **Console 会话（SessionId=1）**——也就是说 C1 的「应用矩阵采集」在设备侧并非完全遥不可及；
真正缺的是**捕获实现与编译环境**（见 §4）。这个结论只能靠真跑采集脚本得到，靠猜是猜不出来的。

### 2.5 `probe_skeleton.cpp` 的 stub 行为（诚实性验证）

```
$ g++ -std=c++17 -Wall -Wextra -Wpedantic -fsyntax-only tests/hil/gcad0/probe_skeleton.cpp   → 0 告警
$ g++ -std=c++17 -Wall -Wextra -Wpedantic -o build/hil/probe_skeleton.exe tests/hil/gcad0/probe_skeleton.cpp
$ ./build/hil/probe_skeleton.exe build/hil
path=wgc_display ok=0 attempted=0 detail=BLOCKED: 无 C++/WinRT 头（需要 MSVC + Windows SDK 10）
path=dxgi_duplication ok=0 attempted=0 detail=BLOCKED: 无 DXGI 头（需要 Windows SDK 10）
path=wgc_window ok=0 attempted=0 detail=BLOCKED: 无 C++/WinRT 头（需要 MSVC + Windows SDK 10）
summary: 0/3 路径成功（不足两条，G0 不通过）
EXIT=1
```

**这个「0/3」不是产品结论，只是证明骨架的账目是诚实的**：没有 WinRT 头时它不会假装抓到帧，
而是逐路径打印 BLOCKED 原因并以非 0 退出。等装了 MSVC + SDK，同一份代码只需补齐 TODO 就能出真数据。

---

## 3. 与 checklist 的逐条对齐

### 3.1 B. G-CAD-0 可见性（7 条）

| # | checklist 条目 | 落点 | 状态 |
|---|---|---|---|
| 1 | SolidWorks 3D 视口非黑；模型/边线/RealView 可见 | `capture_matrix.md` A1/A3/A4/A5（B/C 同名行） | 未测(BLOCKED) |
| 2 | 微信聊天/图片可见；Chrome/Office/视频等常见应用可见 | A9–A12 | 未测(BLOCKED) |
| 3 | WGC 显示器/WGC 窗口/DXGI 三路径至少两条可用；默认全桌面捕获 | `probe_skeleton.cpp` 三路径 + `capture_matrix.md` §4 汇总 | 未测(BLOCKED)（骨架就绪） |
| 4 | 捕获在交互用户会话；不在 Session 0/RDP；双显卡/4K/全屏矩阵 | `README.md` §2 排除步骤 + A6/A7/A8 | 步骤就绪，未执行 |
| 5 | 与本地截图对比 SSIM/非黑像素 | `ssim_compare.py`（15/15 自测） | **工具已就绪** |
| 6 | 黑帧检测 + 自动回退（WGC→DXGI→WGC 窗口→GDI）；会话不断 | `native/common/src/capture_ladder.cpp`（B2 已实现，13 用例）+ `capture_matrix.md` 第 7 步 | 代码已就绪，真机未验 |
| 7 | 1080p30 可读可用即可；不要求 4K/60fps | 判据用 SSIM≥0.90 + 非黑比；fps 归 C3 | 已对齐 |

### 3.2 B2. G-Screen-0（5 条）

| # | checklist 条目 | 落点 | 状态 |
|---|---|---|---|
| 1 | 显示器关闭/息屏：会话保持；远程唤醒恢复；无需本地按键 | `lock_matrix.md` 1.1 / 1.2 | 未测(BLOCKED) |
| 2 | Win+L 锁屏：显示"已锁屏"；远程解锁；恢复完整桌面 | 1.6（远程解锁 P0 后置，已注明） | 未测(BLOCKED) |
| 3 | 会话期间阻止显示器/系统睡眠 | 1.2 + `power_request_check.ps1`（6/6 自测） | **工具已就绪** |
| 4 | 30 分钟稳定；不实时抓安全桌面 | 「不抓安全桌面」→ 1.6 标志位；「30 分钟」→ C3 `longrun/` | 跨目录覆盖，已注明 |
| 5 | RDP/会话 0/无显示器场景有明确处理/提示 | 1.3 / 1.4 / 1.7 / 1.8 | 未测(BLOCKED) |

### 3.3 缺项与来源说明（不假装全覆盖）

| 缺项 | 为什么不覆盖 | 来源/归属 |
|---|---|---|
| 「音频=系统音单向」「Linux 无人值守」「Android 主控」 | 属 checklist **A / C 节**，不是 G-CAD-0/G-Screen-0 的验证项 | 任务书 §3 只要求 C1/C2/C3 |
| G-CAD-1 性能（1440p60 / 4K 自适应 / 玻璃到玻璃 ≤80ms） | 属 checklist **B3**，任务书标注 **P2+ 优化，不阻塞 P0**；且性能数据必须来自真实编码链路 | 留给 P2 |
| 「远程解锁（锁屏后恢复控制）」 | 需要向安全桌面注入输入，属安全敏感能力，P0 明确后置 | `lock_matrix.md` 1.6 已注明 |
| 硬件编码画质基线（Sunshine/Parsec 对照） | 需 GPU + 外部软件 | 任务书 §8 已列为 BLOCKED |
| Linux 侧可见性（X11/VAAPI） | 本机无 Linux/X11；C1 只覆盖 Windows | 任务书 §8 |

---

## 4. 为什么仍然 BLOCKED（逐条解锁条件 + 责任人）

| # | BLOCKED 项 | 具体原因（本次采集/核实的事实） | 解锁条件 | 责任人 |
|---|---|---|---|---|
| 1 | 探针编译 + 三路径真实验证 | 开发机只有 MinGW-w64；WGC 需 C++/WinRT，`__has_include(<winrt/...>)` 为假（stub 输出 0/3 已证明） | 安装 **VS 2022 Build Tools + Windows SDK 10（含 C++/WinRT）**；同一套环境也是 `native/win_media` 的编译前提 | 人类 PO（采购/环境）/ 工程师（安装与验证脚本） |
| 2 | 捕获实现本身 | `native/win_media` 仍是占位（只有 README），`CreateMediaEngine` 无实现 → 没有产品级捕获可测 | P1 实现 `native/win_media`（WGC/DXGI/SendInput），并在同一机器上跑通 | 工程师（P1） |
| 3 | G-CAD-0 应用矩阵（SolidWorks/微信/Chrome/Office/视频） | 开发机**已装 SolidWorks 2026 SP0**（17 组件，主程序 34.100.5070），但①没有捕获实现、②探针无法编译，故无法产出截图对 | ①+② 就绪后，按 `capture_matrix.md` 逐格采集 | 工程师执行 / 人类 PO 提供机器与时间 |
| 4 | 双显卡 / 4K / 混合 DPI 矩阵 | 开发机是双显卡（RTX 4050 + Radeon 780M）但**只能算「一台机器的一轮」**，且带虚拟适配器污染 | 需要覆盖「单/双显卡 × 1080p/4K × 100/125/150%」的机器组合 | 人类 PO |
| 5 | 虚拟显示适配器污染 | 采集到 `Todesk Virtual Display Adapter`：虚拟屏会改变捕获结果（WGC 可能抓到虚拟屏而非物理屏） | 验收机**禁用/卸载**所有虚拟显示适配器后再采集（README §1 已列为前置条件） | 人类 PO / 工程师 |
| 6 | G-Screen-0 七场景 | 需物理断电显示器、dummy plug、合盖笔记本、可 Win+L 的交互会话、可切 RDP/Session 0 的环境；本机无 dummy plug，且为远程协作环境 | 物理工作站 + **HDMI/DP dummy plug** + 可切电源策略的权限 | 人类 PO |
| 7 | 30 分钟 / 8 小时长稳 | 依赖真实捕获 + 编码 + 传输（P1）；本机连首帧都没有 | P1 传输层 + 平台媒体实现；两端时间同步；可控网络 | 工程师（P1）/ 人类 PO 提供机器时段 |
| 8 | 输入巡检（无错位/无粘键） | 依赖输入注入后端（SendInput/XTest）落地 | P1 输入层实现后按 `longrun/README.md` §4 网格法执行 | 工程师（P1） |
| 9 | 远程解锁 / 安全桌面注入 | 安全敏感：需要 UIAccess 签名进程或服务态 SendInput | **安全评审**给出允许范围与实现约束 | 安全评审（人类） |
| 10 | G0 / G-Screen-0 签收（放行 P1） | 无真机数据 | 上述 1–7 全部有证据后 | **人类 PO**（G0 生死门，Agent 不得自签） |

### 4.1 要真正跑起来，还缺这些（清单式，便于采购/排期）

- **软件**：VS 2022 Build Tools + Windows SDK 10（C++/WinRT 组件）——一次性解决探针与 `native/win_media` 编译；
- **硬件**：HDMI 或 DP **dummy plug**（1 个，约几十元）；
- **机器**：一台可本地登录（非 RDP）的 Windows 11 工作站，含 SolidWorks 2026（开发机已具备，但需确认可用性与授权）；
- **环境纪律**：验收机禁用虚拟显示适配器（Todesk/Parsec/Dummy 驱动），关闭可能与 WGC 冲突的录屏/串流软件；
- **代码**：P1 的 `CreateMediaEngine` 实现（否则只能测探针，测不到产品链路）；
- **时间**：30 分钟 × 7 场景 + 8 小时长稳各一轮，需要独占机器的时间窗。

---

## 5. 本阶段发现的设计缺口（必须带进 P1，不能当成已解决）

1. **`capture_ladder` 与 `peer_locked` 未联动**：锁屏产生的是「合法黑帧」，但回退阶梯只认黑帧，
   会在 8 帧后开始换级、1.5s 后再换，最后 `GiveUp`。解锁虽能靠 `Content` 恢复（B2 有单测
   `capture_ladder_content_recovers_after_give_up`），但中途的无谓切换与关键帧请求是浪费，且会让
   「锁屏 30s 内发生回退」这一现象被误判成采集故障。
   **建议**：`SessionFlags::peer_locked` 为真期间暂停黑帧计数，解锁后清空 streak（P1 实现平台层时一并做）。
   已在 `tests/hil/gscreen0/README.md` §4.1 与 `lock_matrix.md` §2 登记。
2. **`peer_headless` 判定阈值未定**：Windows 上「0 个活动显示器」与「显示器 DPMS off」在 API 层不易区分
   （`GetSystemMetrics(SM_CMONITORS)` 与 DWM 状态可能不一致），必须真机确认后再写死。
3. **HDR 状态无法稳定采集**：`collect_env.ps1` 只能读到「视频播放 HDR」开关与 EDID 色度坐标，
   面板 HDR 开关需人工在「设置 → 显示」确认（脚本已标 `best_effort: true`，没有假装读到了）。
4. **`ssim_compare.py` 只支持 BMP**：工作站截图工具若只能出 PNG/JPG，需要人工转 32 位 BMP
   （README §1 已写明转换方式）。这是有意的取舍：纯 stdlib 解码 PNG 的 filter 不值得为一次性验证实现。

---

## 6. 复现命令（本机能跑的部分）

```bash
# 1) SSIM 算法自测（15 项）
python tests/hil/gcad0/ssim_compare.py --selftest

# 2) 长稳汇总器对合成样本出表
python tools/hil/longrun_summary.py tests/hil/longrun/sample.log.sample

# 3) 真实截图对比（工作站上，需 BMP）
python tests/hil/gcad0/ssim_compare.py --ref ref_A1.bmp --shot shot_A1.bmp --json

# 4) 探针骨架（MinGW 只能跑 stub；真探针需 MSVC）
g++ -std=c++17 -Wall -Wextra -Wpedantic -fsyntax-only tests/hil/gcad0/probe_skeleton.cpp
```

```powershell
# 5) 环境采集（本机可跑，输出的是本机事实）
powershell -ExecutionPolicy Bypass -File tools/hil/collect_env.ps1 -OutFile env-<host>.json

# 6) 阻止睡眠检查（自测可跑；真实检查必须管理员）
powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -SelfTest
powershell -ExecutionPolicy Bypass -File tools/hil/power_request_check.ps1 -ProcessName <进程名>
```

---

## 7. 一句话给 PO

> Stage C 没有「做了一半」：**它一项硬件验证都没做**，做的是「让下一次上机时不再靠回忆和口头描述」——
> 清单能逐格打勾、截图能算成数字、日志能压成表、环境能落成 JSON、非管理员会明确说「判不了」而不是假装。
> 但 **G0 是否放行、G-Screen-0 是否通过，仍然必须由人类在真实工作站上签字**，
> Agent 的产出不能替代这张签字。

---

## 8. 门禁状态（Stage C 不碰门禁，但要证明「没把它弄红」）

Stage C 按要求**没有修改** `tools/ci/*`，脚本也不进 CI。跑一遍确认没被新文件带崩：

```
$ python tools/ci/runall.py
PASS dup ratio=0.020661 threshold=0.03 files=48 tokens=1415/68488 blocks=10
PASS boundary files=0 violations=0 platform_loc={'native/win_media': 0, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=10 schema_rev=1
PASS metrics reuse=n/a(平台层 0 行,不可度量) (min 0.6) dup=0.020661 platform_loc=0 report=reports/stage-b-metrics.md
runall_exit=0

$ python tools/ci/runall.py --selftest
SELFTEST 7/7 DETECTED -> OK
```

关于数字从 1.88% 变成 2.06%（诚实归因，不甩锅也不掩饰）：

- Stage B 收尾时：`45 files / 846 of 44975 token = 1.8810%`；
- 现在：`48 files / 1415 of 68531 token = 2.0648%`；
- 增加的 3 个被扫描文件里，**只有 1 个是 Stage C 的**（`tests/hil/gcad0/probe_skeleton.cpp`，探针骨架，唯一内容，
  未产生任何重复块）；另外 2 个来自 **QA 并行产出的独立验证代码**（`tests/qa/stage_b_qa.cpp`、
  `server/signaling/test/qa/qa_test.go`），它们把 `tests/native` 与 `internal/registry` 的夹具又抄了一份
  （涉及 QA 文件的重复块合计 300 token，×2 侧 ≈ 569 token，正好等于 1415−846）。
- 结论：**Stage C 没有引入重复**；比例上升是 QA 的独立验证代码造成的，且仍在 3% 阈值内（PASS）。
  已直接告知 QA：可复用 `server/signaling/test/harness`、或把他们的独立实现做成**故意不同**的对照，
  而不是复制夹具——否则继续加用例会把门禁顶到 3% 以上。

> 我没有去改 `exclude_globs` 把 `tests/qa` 排除掉：那属于「用排除规则掩盖重复」，
> 是门禁最怕的做法。要降就真降。
