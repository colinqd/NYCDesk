> **BLOCKED：本表需要真实工作站采集才能填数。**
> 当前所有数据格均为 `未测(BLOCKED)`——**不允许**用猜测值、示意图或「参考同类产品经验」填入。
> 填表方法见 `README.md` §3 第 6 步；判据见 `README.md` §4。

# G-CAD-0 捕获矩阵（3 路径 × 11 场景）

## 0. 列定义与判据

| 列 | 取值 | 说明 |
|---|---|---|
| **可见性** | `可见` / `部分黑` / `黑屏` / `花屏` / `掉帧严重` | 人工看截图的第一层判断 |
| **非黑像素比** | 0.0000 ~ 1.0000 | `ssim_compare.py` 输出的 `shot_non_black_ratio`，阈值 luma>16 |
| **SSIM** | 0.0000 ~ 1.0000（均值 / 最小） | 与同场景本地截图对比；最小值用于抓局部黑块 |
| **备注** | 自由文本 | 必须写清「哪块黑/哪块糊」、驱动版本异常、是否触发回退等 |

判据（与 `README.md` §4 一致）：非黑比 `<0.05` = 黑屏；SSIM 均值 `≥0.90` 可接受、`0.75~0.90` 可读但备注、`<0.75` 不合格。

## 1. 路径 A：WGC 显示器捕获（`GraphicsCaptureItem` for monitor）

| # | 场景 | 可见性 | 非黑像素比 | SSIM(均值/最小) | 备注 |
|---|---|---|---|---|---|
| A1 | SolidWorks 3D 视口 · 静态旋转结束 | 未测(BLOCKED) | — | — | 需 SolidWorks 2023+ 真实装配体 |
| A2 | SolidWorks 旋转/缩放过程中 | 未测(BLOCKED) | — | — | 动作中截图会含运动模糊，需备注是否可读 |
| A3 | SolidWorks 装配体（>100 零件） | 未测(BLOCKED) | — | — | 关注边线是否糊、是否触发降级 |
| A4 | SolidWorks 工程图（线条/标注） | 未测(BLOCKED) | — | — | 高频细节，SSIM 通常最低，重点看文字可读性 |
| A5 | SolidWorks RealView / 材质预览 | 未测(BLOCKED) | — | — | RealView 依赖专业卡驱动，需记录 GPU 型号 |
| A6 | SolidWorks 全屏（F11 独占） | 未测(BLOCKED) | — | — | 全屏独立交换链是 WGC 的经典坑 |
| A7 | 4K 分辨率（缩放 150%） | 未测(BLOCKED) | — | — | 同时验证 B3 的 DPI 映射 |
| A8 | 双显卡（集显输出 + 独显渲染） | 未测(BLOCKED) | — | — | Optimus 机器上 WGC 可能抓到「交叉适配器」空画面 |
| A9 | 微信（聊天窗口 + 打开图片） | 未测(BLOCKED) | — | — | 图片模式与聊天窗口各一张 |
| A10 | Chrome（含硬件加速视频页） | 未测(BLOCKED) | — | — | 需关闭/开启硬件加速各一轮（备注说明） |
| A11 | Office（Word 文档 / Excel 表格） | 未测(BLOCKED) | — | — | 关注文字清晰度 |
| A12 | 视频播放（全屏 + 窗口） | 未测(BLOCKED) | — | — | 全屏独占 overlay 常见黑屏 |

> 任务书列了 7 个 SolidWorks 维度 + 4 类常见应用 = 11 个场景；这里把「微信聊天」「微信图片」
> 拆成一行内的两种证据（同一行填两组截图，取较差的一组），并把「视频」按全屏/窗口拆开备注，
> 故行号为 A1–A12（多出的一行是视频的窗口模式，避免「全屏黑=视频全类黑」的误判）。

## 2. 路径 B：DXGI 桌面复制（`IDXGIOutputDuplication`）

| # | 场景 | 可见性 | 非黑像素比 | SSIM(均值/最小) | 备注 |
|---|---|---|---|---|---|
| B1 | SolidWorks 3D 视口 · 静态 | 未测(BLOCKED) | — | — | |
| B2 | SolidWorks 旋转/缩放过程中 | 未测(BLOCKED) | — | — | DXGI 只给变化区域，需确认「静止画面」是否超时后停止给帧 |
| B3 | SolidWorks 装配体 | 未测(BLOCKED) | — | — | |
| B4 | SolidWorks 工程图 | 未测(BLOCKED) | — | — | |
| B5 | SolidWorks RealView | 未测(BLOCKED) | — | — | |
| B6 | SolidWorks 全屏 | 未测(BLOCKED) | — | — | 独占全屏时 DXGI 可能拿不到（已知限制，需如实记录） |
| B7 | 4K（150% 缩放） | 未测(BLOCKED) | — | — | 关注 `DesktopCoordinates` 与缩放后的坐标是否一致 |
| B8 | 双显卡 | 未测(BLOCKED) | — | — | 交叉适配器复制需 `IDXGIOutput1::DuplicateOutput`，可能返回 `DXGI_ERROR_UNSUPPORTED` |
| B9 | 微信聊天 + 图片 | 未测(BLOCKED) | — | — | |
| B10 | Chrome（硬件加速开/关） | 未测(BLOCKED) | — | — | 硬件加速 overlay 可能整块不进入复制画面 |
| B11 | Office | 未测(BLOCKED) | — | — | |
| B12 | 视频（全屏 + 窗口） | 未测(BLOCKED) | — | — | 受保护内容（DRM）会整块黑，需备注是否 DRM 素材 |

## 3. 路径 C：WGC 窗口捕获（`GraphicsCaptureItem` for window）

| # | 场景 | 可见性 | 非黑像素比 | SSIM(均值/最小) | 备注 |
|---|---|---|---|---|---|
| C1 | SolidWorks 3D 视口 · 静态 | 未测(BLOCKED) | — | — | 窗口捕获需 `SetWindowDisplayAffinity` 允许，否则黑 |
| C2 | SolidWorks 旋转/缩放过程中 | 未测(BLOCKED) | — | — | |
| C3 | SolidWorks 装配体 | 未测(BLOCKED) | — | — | |
| C4 | SolidWorks 工程图 | 未测(BLOCKED) | — | — | |
| C5 | SolidWorks RealView | 未测(BLOCKED) | — | — | |
| C6 | SolidWorks 全屏 | 未测(BLOCKED) | — | — | 全屏后窗口句柄/尺寸变化，需重新建 item |
| C7 | 4K（150% 缩放） | 未测(BLOCKED) | — | — | 窗口尺寸是逻辑像素，注意与物理像素换算 |
| C8 | 双显卡 | 未测(BLOCKED) | — | — | |
| C9 | 微信聊天 + 图片 | 未测(BLOCKED) | — | — | 微信窗口最小化时 WGC 可能给黑帧 |
| C10 | Chrome | 未测(BLOCKED) | — | — | |
| C11 | Office | 未测(BLOCKED) | — | — | |
| C12 | 视频 | 未测(BLOCKED) | — | — | |

## 4. 路径可用性汇总（G0 判定：**至少两条路径可用**）

「可用」的定义（三条同时满足）：

1. 该路径下 **≥ 9/12** 场景可见性为 `可见` 或 `部分黑`（黑屏 ≤ 3 个场景）；
2. SolidWorks 核心场景（A1/A3/A4 或对应 B/C 行）**必须全部可见**；
3. 触发黑屏时，回退阶梯能在 **8 帧 / 1.5s** 内切到下一级且会话不断（`ladder_switch` 日志为证）。

| 路径 | 可见场景数 /12 | SW 核心场景是否全可见 | 回退是否生效 | 结论 |
|---|---|---|---|---|
| A. WGC 显示器 | 未测(BLOCKED) | 未测 | 未测 | 待定 |
| B. DXGI 复制 | 未测(BLOCKED) | 未测 | 未测 | 待定 |
| C. WGC 窗口 | 未测(BLOCKED) | 未测 | 未测 | 待定 |

> **G0 结论（由人类 PO 在真实数据填完后签收）**：☐ 通过（≥2 路径可用） ☐ 不通过（需改捕获方案/降级范围）

## 5. 与 checklist B 节逐条对齐

| checklist 条目（原文） | 本表/本目录的落点 | 状态 |
|---|---|---|
| SolidWorks 3D 视口非黑；模型/边线/RealView 可见 | A1/A3/A4/A5（及 B/C 同名行） | 未测(BLOCKED) |
| 微信聊天/图片可见；Chrome/Office/视频等常见应用可见 | A9/A10/A11/A12（及 B/C 同名行） | 未测(BLOCKED) |
| WGC 显示器/WGC 窗口/DXGI 三路径至少两条可用；默认全桌面捕获 | §4 汇总表 + `probe_skeleton.cpp` 三路径函数 | 未测(BLOCKED) |
| 捕获在交互用户会话；不在 Session 0/RDP 会话；双显卡/4K/全屏矩阵 | `README.md` §2（Session0/RDP 排除）+ A7/A8/A6 | 脚本/清单已就绪 |
| 与本地截图对比 SSIM/非黑像素 | `ssim_compare.py`（本机 `--selftest` 15/15 通过） | 工具已就绪 |
| 黑帧检测 + 自动回退（WGC 显示器 → DXGI → WGC 窗口 → GDI 桌面）；会话不断 | `native/common/src/capture_ladder.cpp`（B2 已实现）+ 本目录第 7 步回退验证 | 代码已就绪，真机待验 |
| 1080p30 可读可用即可；不要求 4K/60fps | 判据用 SSIM≥0.90 + 非黑比，不设 fps 门槛（fps 属 C3 长稳） | 已对齐 |

**缺项说明（诚实披露）**：

- checklist B 节没有列「音频=系统音单向」「Linux 侧可见性」——那两条属 checklist A/C 节，不在 C1 范围；
  C1 只覆盖 Windows 捕获可见性。
- checklist B 节的 RealView 依赖专业卡驱动，本矩阵只记录 GPU 型号/驱动，**不承诺跨驱动一致**。
- 「默认全桌面捕获」是产品配置项（`CaptureLevel::WgcDisplay` 为首级），不是本表能证明的，
  由 B2 的 `capture_ladder` 单测 + 本表 A7/A8 推断，报告里要写清这个推断链。
