> **状态（已变更）：探针在本机可编译可运行。**
> 本机已有 MSVC 14.44 + Windows SDK 10.0.26100，`tests/hil/gcad0/probe/win_capture_probe.cpp`
> 链接真实的 `native/win_media` 实现，能跑 WGC 显示器 / DXGI / GDI / WGC 窗口四条路径并输出
> JSON + 32 位 BMP（构建：`bash tools/build/build_win_media.sh`）。
> `probe_skeleton.cpp` 已降级为「去哪找真探针」的指路牌，不再是可编译骨架。
>
> 仍然需要**人类**的两件事（AI 做不到，不是实现问题）：
> 1. **解锁控制台并留出可抓的窗口**（锁屏时三条路径都只能拿到锁屏画面，DXGI 直接失败）；
> 2. **真实 SolidWorks 装配体 + 人工签收**（G0 是生死门，AI 自审不作为依据）。
>
> 本目录的脚本**永不进入 CI**（不在 `tools/ci/runall.py` 的任何门禁里）；本机可执行
> `python tests/hil/gcad0/ssim_compare.py --selftest`（算法自测）。

# G-CAD-0 三条捕获路径可见性验证（C1）

对应 checklist：`DOC/v3-cad-ai/checklist.md` **B. G-CAD-0 可见性（P0 生死门）** 全部 7 条。
对应任务书：`DOC/plan/P0-implementation-tasks.md` §3 C1。

**验收目标（一句话）**：在真实工作站上证明「WGC 显示器 / DXGI 复制 / WGC 窗口」三条路径里
**至少两条**能把 SolidWorks 3D 视口与常见应用（微信/Chrome/Office/视频）抓成**非黑、结构可辨**的画面，
且抓不到时能靠 `native/common` 的回退阶梯自动换路而不是黑屏。

---

## 1. 前置条件（缺一不可，逐项打勾后再开始）

| # | 条件 | 检查命令 | 通过标准 |
|---|---|---|---|
| P1 | Windows 11 22H2 及以上（WGC 稳定版所需） | `winver` / §2 的 `collect_env.ps1` | `CurrentBuild ≥ 22621` |
| P2 | **交互式控制台会话**（不是 RDP、不是 Session 0） | `echo $env:SESSIONNAME` | 输出 `Console`（不能是 `RDP-Tcp#n`） |
| P3 | 会话 ID ≥ 1，且与登录用户一致 | `query user` | 自己的用户名对应 `console`，状态 `Active` |
| P4 | GPU + 驱动（见 §1.1 矩阵） | `Get-CimInstance Win32_VideoController` | 驱动日期 ≥ 2024-01，无「基本显示适配器」 |
| P5 | SolidWorks 已安装且能打开 ≥ 1 个真实装配体 | `collect_env.ps1` 的 `solidworks` 字段 | 版本号非空 |
| P6 | 显示器：单屏 1920×1080 与 4K（或 4K 缩放 150%）各一轮 | `Get-CimInstance Win32_DesktopMonitor` | 分辨率/缩放与矩阵一致 |
| P7 | 双显卡机器（集显 + 独显）各一轮 | `Win32_VideoController` 返回 ≥ 2 个适配器 | 能分别指定 SolidWorks 使用独显 |
| P8 | 能安装/运行探针（`probe_skeleton.cpp` 需 MSVC） | `where cl` | 找到 `cl.exe`（VS Build Tools + Windows SDK 10） |
| P9 | 屏幕截图工具能出 **32 位 BMP**（本仓库比较器只吃 BMP） | `ssim_compare.py --selftest` 先跑通 | `15/15 通过` |

> 为什么必须 32 位 BMP：`ssim_compare.py` 只用标准库，自己解析 BMP（24/32bpp、BI_RGB、不压缩），
> 这样不需要 PIL/numpy，也不会因为截图工具的 PNG 有损压缩污染 SSIM。Windows 上可用
> 「画图 → 另存为 → 24 位位图」，或 PowerShell `System.Drawing` 保存为 `Bmp` 格式。

### 1.1 环境矩阵（每格都要跑一轮，不要抽样代替）

| 维度 | 取值 | 说明 |
|---|---|---|
| OS | Windows 11 22H2(22621) / 23H2(22631) / 24H2(26100) | 至少覆盖两档；WGC 行为在 24H2 有变化 |
| GPU | NVIDIA 独显 / AMD 独显 / Intel 集显 / 双显卡（Optimus 或 APU+独显） | 双显卡必须单独一轮：SolidWorks 可能跑在另一块 GPU 上 |
| 驱动 | 厂商稳定版（Studio/Pro）/ 游戏版 | 记录到 JSON，不要只写「最新」 |
| 显示器 | 1080p 单屏 / 4K 单屏 / 双屏混合 DPI(100%+150%) | 混合 DPI 是本项目 B3 的主要风险点 |
| 缩放 | 100% / 125% / 150% | 每档都要有截图对比 |
| 会话 | 本地控制台 / 锁屏后解锁 / 显示器物理断电后恢复 | 后两种与 C2 重叠，可复用同一批证据 |
| 应用 | SolidWorks（旋转/装配/工程图/RealView/全屏）、微信（聊天+图片）、Chrome、Office、视频播放器 | 见 `capture_matrix.md` |

---

## 2. Session 0 / RDP 排除步骤（**最容易踩的坑，必须先做**）

WGC 与 DXGI 在 Session 0（服务会话）或 RDP 会话里**可能「成功返回」但产出全黑帧**——
这类「假通过」会直接毁掉 G0 结论，所以每轮开始前都要留证据：

1. **看会话名**：`echo $env:SESSIONNAME`
   - `Console` → ✅ 交互式本地会话，可以继续；
   - `RDP-Tcp#12` / `Services` → ❌ 立刻停止，改到本地控制台重跑。
2. **看会话表**：`query user`（或 `qwinsta`）
   - 自己的用户名那一行必须是 `console` + `Active`；
   - 若出现 `>用户名 ... rdp-tcp#n`，说明当前是 RDP 会话。
3. **看进程的会话 ID**（探针/被控端进程，而不是 shell）：
   `Get-Process -Id <pid> | Select-Object Id, SessionId, ProcessName`
   - `SessionId` 必须等于 §2.1 里登录用户的会话号（通常 1 或 2），**不能是 0**。
4. **确认不是服务启动**：如果被控端是由「Windows 服务」拉起的，服务默认在 Session 0，
   拿到的桌面是「服务桌面」，WGC 抓出来必然是黑的。
   验证：任务管理器 → 详细信息 → 看该进程「会话 ID」列；或用 `Get-Process` 的 `SessionId`。
5. **记录到证据**：把上面 4 条的输出原样贴进 `reports/TEMPLATE-stage-c-gcad0.md` 的
   「§2 会话检查」小节，并在 `collect_env.ps1` 的 JSON 里保留 `session` 字段。
6. **锁屏/RDP 断开后重连**要注意：RDP 断开会让会话变成 `Disc`，此时 DWM 可能停止合成，
   截图会全黑。必须回到物理控制台或重新建立本地会话再测。

> 一句话判据：**`SESSIONNAME=Console` 且进程 `SessionId ≥ 1` 且 `query user` 显示 `console/Active`
> 三条同时成立**，才允许开始采集；任一条不成立，本轮数据作废。

---

## 3. 执行顺序（严格按序，每步留证据）

```
第 0 步  环境采集        tools/hil/collect_env.ps1 -OutFile env-<机器>-<日期>.json
第 1 步  §2 会话排除     4 条命令输出截图/文本，确认 Console + SessionId ≥ 1
第 2 步  编译探针        bash tools/build/build_win_media.sh     # MSVC /W4 /WX，产出 build/win_media/win_capture_probe.exe
                         （若无法编译 → 本轮标记 BLOCKED，不得用「猜测」代替）
第 3 步  三条路径单测    probe 依次跑 WGC 显示器 / DXGI / WGC 窗口，各存一张 32 位 BMP
第 4 步  应用矩阵采集    按 capture_matrix.md 逐行：本机截图 ref + 远程侧截图 shot（同分辨率）
第 5 步  指标计算        python tests/hil/gcad0/ssim_compare.py --ref ref.bmp --shot shot.bmp
第 6 步  填表            capture_matrix.md 对应格填「可见性/非黑像素比/SSIM/备注」
第 7 步  回退验证        故意让首选路径失败（用另一账号/另一桌面/最小化窗口制造黑帧），
                         观察 ladder 是否在 8 帧 / 1.5s 内切到下一级，且**会话不断**
第 8 步  结论            「至少两条路径可用」是否成立 → 写进报告 §5
```

---

## 4. 证据采集口径（避免「看起来对但没法复核」）

| 项 | 要求 |
|---|---|
| 格式 | 截图一律 **32 位 BMP、不压缩**；文件名 `ref_<场景>_<路径>.bmp` / `shot_<场景>_<路径>.bmp` |
| 分辨率 | ref 与 shot 必须**同分辨率**（不同分辨率时比较器直接报错，不允许缩放凑数） |
| 区域 | 同一窗口同一位置、同一缩放比例；SolidWorks 窗口大小固定后不要再拖 |
| 时机 | 画面稳定 ≥ 2s 后再截；旋转/缩放类场景在「动作结束、画面静止」时截，避免运动模糊干扰 SSIM |
| 数量 | 每个「路径 × 场景」至少 3 组（不同时间/不同视角），取最差的一组判定 |
| 命名 | `tests/hil/gcad0/evidence/<机器名>/<日期>/`，并在报告里列文件清单（含 sha256 可选） |
| 黑帧判据 | 远程侧 `非黑像素比 < 0.05` → 记 `黑屏`；`0.05~0.6` → 记 `部分黑/大面积缺内容`；`>0.6` → `有内容` |
| SSIM 判据 | `SSIM 均值 ≥ 0.90` → 可接受；`0.75~0.90` → 可读但需备注（文字/边线可能糊）；`< 0.75` → 不合格 |
| 采样 | 每轮至少 30 秒连续观察 + 3 张截图；不要用「一张图定生死」 |
| 日志 | 探针与回退过程的 `ladder_level` / `streak` / 切换耗时写入 `tests/hil/longrun/log_schema.md` 格式的 NDJSON，便于 C3 复用 |

---

## 5. 本目录文件说明

| 文件 | 作用 | 本机可执行？ |
|---|---|---|
| `README.md` | 本文件：前置条件 / 矩阵 / Session0+RDP 排除 / 执行顺序 / 证据口径 | 文档 |
| `capture_matrix.md` | 3 路径 × 11 场景勾选表（每格填可见性/非黑比/SSIM/备注） | 文档（人工填） |
| `ssim_compare.py` | BMP（24/32bpp）解析 + 非黑像素比 + 均值/方差 + 8×8 窗口 SSIM | ✅ 本机可跑（`--selftest`） |
| `probe_skeleton.cpp` | 已降级为指路牌：真正的探针在 `probe/win_capture_probe.cpp` | 文档 |
| `probe/win_capture_probe.cpp` | 四路径捕获探针（链接 `native/win_media`，输出 JSON + 32 位 BMP） | ✅ MSVC（`tools/build/build_win_media.sh`） |

## 6. 解锁条件（谁来解锁）

| 阻塞项 | 解锁条件 | 责任人 |
|---|---|---|
| 真机执行 | 一台装有 SolidWorks 2023+ 的 Windows 11 工作站（GPU 直通、可本地登录） | 人类 PO（采购/借用设备） |
| 探针编译 | 安装 VS 2022 Build Tools + Windows SDK 10（C++/WinRT 组件） | 人类 PO（环境）/ 工程师（安装脚本） |
| 双显卡 / 4K / 混合 DPI | 具备对应显示器与双显卡机器 | 人类 PO |
| 结论签收 | G0 是否放行进入 P1（本项目**生死门**） | 人类 PO + 安全评审 |
