# reports/evidence/gcad0-local —— 开发机桌面证据

## ⚠ 免责声明（先读这一段）

- 这些 BMP 是**本开发机的桌面**（Windows 11 企业版 26200 / RTX 4050 Laptop + Radeon 780M /
  1920×1080 @100%），**不是** SolidWorks 工作站，**也不构成 G-CAD-0 的任何结论**。
  G0 是生死门，必须由人类 Product Owner 在真实工作站上签收（`DOC/v3-cad-ai/checklist.md` B 节）。
- ⚠ **两代证据，别混用**：本目录同名 BMP 于 **2026-11-23 13:09 解锁后重抓**，当前
  `gdi.bmp` / `wgc-display.bmp` 是**真桌面**（派生指标见 `metrics.tsv`），**不是**锁屏界面；
  而 `probe-run.log` / `selftest.log` / `accept-prefix.log` 仍是 **11-22 锁屏态**旧日志
  （画面是 Windows 锁屏界面）。锁屏态结论见 `reports/stage-c-gcad0-local.md`，
  解锁后实测见 `reports/stage-c-gcad0-realtime.md`。两代口径并存时以 `accept.log` + 现存 BMP 为准。
- 无论哪一代：这些图证明的是「捕获链路把屏幕上真实的内容原样取回来了」，**不能**用来论证
  「SolidWorks 视口可见」。
- `wgc-window.bmp` / `wgc-window-stimulus.bmp` 的目标是**探针自己创建的图案小窗**
  （`--title nycdesk-stimulus`，240×180，R 通道编码 x、G 通道编码 y），不是记事本、更不是 SolidWorks。
  用它验证的是 WGC `CreateForWindow` 整条链路 + `StagingReader` 的逐行 stride 拷贝。
  `wgc-window-chrome.bmp` 是真实 Chrome 应用窗口（1920×1032），仅用于窗口可见性，非 G-CAD-0 场景。
- BMP 一律 **32 位、BI_RGB、不压缩、top-down（负 biHeight）**，可直接喂给
  `tests/hil/gcad0/ssim_compare.py`。文件体积大是正常的（1920×1080×4 ≈ 7.9MB）。

## 派生指标只有一个来源：`metrics.tsv`

**本文件刻意不写任何「非黑比 / 均值」数字。** 这些是**派生值**，BMP 是唯一事实源；
数字由 `bash tools/hil/gcad0_metrics.sh`（`gcad0_local_accept.sh` 末尾也会自动调用）现场算出，
写进 `metrics.tsv`（含非黑比 / 均值 / 标准差 / 字节数 / sha256 前 16）。

为什么定这条规矩：本 README 之前手抄过两版数字，每次重抓 BMP 之后都会变成
「同一行里描述与数字互相矛盾」，还出现过 `accept.log` 是修复前口径却与当前 BMP 并列的情况
（QA 连续抓到两次）。**手抄必然漂**，所以从流程上去掉这一列，而不是「这次记得改」。

需要引用数字时请引 `metrics.tsv`（它是生成物，谁算都一样）。

## 文件清单

| 文件 | 证据性质 | 内容 |
|---|---|---|
| `gdi.bmp` | **解锁后真桌面** | GDI `BitBlt` 末帧（1920×1080；派生指标见 `metrics.tsv`） |
| `wgc-display.bmp` | **解锁后真桌面** | WGC 显示器捕获帧（1920×1080；派生指标见 `metrics.tsv`） |
| `wgc-window.bmp` | **stimulus-window** | WGC 窗口末帧（240×180，探针自建图案窗 R=x、G=y、B 每帧变）。`accept.log` 记 `pattern_mismatch=236/43200`（光标合成覆盖图案像素所致）；关光标后复跑为 `0/43200`，见 `stage-c-gcad0-realtime.md` §2.2 |
| `wgc-window-stimulus.bmp` | **stimulus-window** | 关光标复跑的图案窗帧（240×180，`pattern_mismatch=0/43200`） |
| `wgc-window-chrome.bmp` | **真实应用窗口** | 真实 Chrome 窗口 WGC 捕获（1920×1032；派生指标见 `metrics.tsv`），仅证明窗口可见性 |
| `metrics.tsv` | 生成物 | **派生指标的唯一来源**（`tools/hil/gcad0_metrics.sh` 由现存 BMP 现算） |
| `accept.log` | **原始日志（解锁后，权威）** | 11-23 13:09 一键验收：四路径 JSON + selftest `failures=0`；对应当下磁盘 BMP |
| `probe-run.log` | ⚠ **锁屏态旧日志** | 11-22 锁屏态四路径探针 stdout（画面是 Windows 锁屏界面；探针口径数字见该日志原文）。**不要**拿它对现在磁盘上的 BMP |
| `handles.log` | 原始日志 | `win_capture_probe --handle-test`：WGC/GDI 各 100 轮 `Init/Acquire/Shutdown` 的句柄分块最小值（`drift=+0`、`failures=0`） |
| `selftest.log` | ⚠ **锁屏态旧日志** | 11-22 切级链 + 输入自检输出；解锁后的 selftest `failures=0` 见 `accept.log` |
| `diagnose.log` | 原始日志 | `win_capture_probe --diagnose` 的会话/桌面自检 JSON |
| `accept-prefix.log` | ⚠ **修复前** | 采样修复**之前**跑的一键验收输出（当时的 `ratio 0.0000 / mean 7.25`）。**不要**拿它对现在磁盘上的 BMP：那正是 `stage-c-gcad0-local.md` §6.5 的缺陷本身，两口径矛盾就是证据 |

现存 `gdi.bmp` / `wgc-display.bmp` 是解锁后真桌面，证明「捕获链路取回了真实桌面内容」，
但**仍不得**当作「SolidWorks 视口可见」证据。`wgc-window.bmp` / `wgc-window-stimulus.bmp`
验证的是 **WGC `CreateForWindow` 链路 + `StagingReader` 的 stride 逐行拷贝**；
`wgc-window-chrome.bmp` 证明真实 Chrome 窗口可见 —— 但这些都**不等于** G-CAD-0 的 11 场景矩阵，
必须由人类 Product Owner 在工作站上人工签收。

## 为什么没有 `dxgi.bmp`

DXGI Desktop Duplication 在本机 `DuplicateOutput` 直接返回 `0x887A0004`
（`DXGI_ERROR_UNSUPPORTED`），**一帧都没拿到**，所以没有图。
逐适配器单独验证的结论与失败原因分析见 `reports/stage-c-gcad0-local.md` §7。
拿不到帧就不放图 —— 用一张别的路径的图冒充「DXGI 有画面」是伪造证据。
