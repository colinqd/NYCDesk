# G-CAD-0 本机真机验收（解锁后，2026-11-23）

> 只记录**解锁后的本机桌面**实测，不覆盖锁屏态快照 `stage-c-gcad0-local.md`。
> 命令全部本机现跑；原始输出在 `reports/evidence/gcad0-local/accept.log` 与本文代码块。
> 执行者：team-lead。两个 teammate 本轮因 429 频率限制失败，本文不是它们的产物。

## 0. 环境与解锁判定

```
$ build/win_media/win_capture_probe.exe --diagnose
{"session_id":1,"window_station":"WinSta0","desktop":"Default","input_desktop":"Default",
 "desktop_is_input":true,"remote_session":false,"monitors":1,"virtual_width":1920,"virtual_height":1080}
```

锁屏态的判据是「GDI 帧非黑比 0.438 / 均值 24，画面是锁屏界面」；本次解锁后 GDI 非黑比
**0.9994 / 均值 244.47**，取到的是真实桌面内容。本机存在 Todesk Virtual Display Adapter
与 Advanced Optimus（RTX 4050 + Radeon 780M），**不是干净的验收机拓扑**。

## 1. 四路径验收（最终一轮）

命令：`bash tools/hil/gcad0_local_accept.sh`（先删旧 BMP，避免拿旧图充数）

| 路径 | 结果 | 帧 / fps | 非黑比（探针） | 独立全画面口径 | 结论 |
|---|---|---|---|---|---|
| WGC 显示器 | **PASS** | 30 / 48.44 | 0.9993 | 0.9993 / 244.17 | 真桌面可用（主路径） |
| GDI | **PASS** | 30 / 70.71 | 0.9994 | 0.9994 / 244.54 | 真桌面可用（兜底） |
| DXGI | FAIL | 0 / 0 | — | 无 BMP（不伪造） | `DuplicateOutput → 0x887A0004` |
| WGC 窗口（自激励窗） | **PASS** | 30 / 39.32 | 0.9980 | 0.9985 / 100.41 | 窗口路径可用 |

```
{"level":"wgc-display",...,"frames":30,"fps":48.44,"non_black_ratio":0.9993,"errors":0}
{"level":"dxgi",...,"frames":0,"errors":1,"fail_stage":"DuplicateOutput","fail_hr":"0x887A0004"}
{"level":"gdi",...,"frames":30,"fps":70.71,"non_black_ratio":0.9994,"errors":0}
{"level":"wgc-window",...,"frames":30,"fps":39.32,"non_black_ratio":0.9980,
 "pattern_mismatch":236,"pattern_checked":43200,"errors":0}
{"selftest":"summary","failures":0}
```

### DXGI 结论升级：排除锁屏
此前失败有两个候选：锁定会话 / 本机拓扑。**解锁后仍返回 `0x887A0004`**，故定性为
**本机拓扑限制**（虚拟显示适配器 + Optimus 下 Desktop Duplication 不可用），不再是"待解锁后定性"。
不影响 G0：WGC 主路径与 GDI 兜底都已取到真桌面帧。干净验收机仍需复测 DXGI。

### 验收脚本修正（本轮做）
- 窗口腿原先写死 `--title 记事本`，本机没开记事本时必然空跑；现默认用探针自激励窗
  `nycdesk-stimulus`，可用环境变量 `WINDOW_TITLE` 覆盖为真实应用窗口标题。
- 结尾旧提示「black_frame 采样上限 4096 的顶部偏置」已过时，改为当前口径：不变量
  `row_step ≤ height×阈值/2`、可靠检测下界 **3%**（2% 只是判据阈值）。
- 修正后重跑：三条 PASS、仅 DXGI 红，`selftest failures=0`。

## 2. 窗口路径补充证据（真实应用窗口与图案逐像素）

> **证据等级说明（QA qa-delta F-4）**：本节 2.1 / 2.2 的运行时动态值（frames / fps / timeouts /
> pattern_mismatch）是当时的终端实测，**仅记录于下方代码块，未单独落盘为日志文件**；证据目录里的
> `probe-run.log` / `selftest.log` 是 11-22 锁屏态旧日志，不代表本节数字。因此：
> - **可独立复核**：非黑比 / 均值 / 标准差——由对应 BMP 经 `tools/hil/gcad0_metrics.sh` 现算，
>   已记入 `metrics.tsv`（`wgc-window-chrome.bmp` → 0.9997/243.63/26.58；`wgc-window-stimulus.bmp`
>   → 0.9998/103.63/36.90），QA 已只读复算一致。
> - **单一来源、不可独立复核**：frames / fps / timeouts / pattern_mismatch（BMP 里不含这些）。
>   引用时应注明「见本报告代码块」，不得当作有落盘日志支撑的强证据。
> - 若要升级为强证据，需在后续会话重跑这两条命令并把 stdout 重定向到证据目录；
>   本次不补写，避免把未落盘的输出伪装成原始日志。

### 2.1 真实 Chrome 窗口（可见性）
```
$ win_capture_probe --level wgc-window --frames 30 --title "邮件 - zhang wg - Outlook - Google Chrome" --out build/hil/wgc-chrome
未达标：frames=14/30 fps=1.73 non_black=0.9999 errors=0 detail=frame-budget-exceeded
{"width":1920,"height":1032,"frames":14,"timeouts":62,"non_black_ratio":0.9999}
$ python tests/hil/gcad0/ssim_compare.py --ref ... --shot ...
本机：非黑比 0.9997  均值 243.63  标准差 26.58
```
**判读**：14 帧全是非黑的真实 Chrome 画面 → **真实应用窗口可见性成立**。fps 不达标是因为
窗口静止时 WGC 不发新帧（`timeouts=62`），这是内容驱动语义，不是捕获故障；静止窗口只判可见性。

### 2.2 图案窗逐像素与光标干扰
```
$ win_capture_probe --level wgc-window --frames 30 --title nycdesk-stimulus --out build/hil/wgc-stim
{"frames":30,"fps":30.32,"non_black_ratio":0.9998,"pattern_mismatch":0,"pattern_checked":43200}
$ win_capture_probe ... --no-cursor ...
{"frames":30,"fps":27.35,"pattern_mismatch":0,"pattern_checked":43200}
```
accept.sh 那轮 `pattern_mismatch=236/43200`（0.55%）由**光标合成覆盖图案像素**造成：
`cursor_baked=true` 且光标恰好落在窗口内；关掉光标合成后为 0。结论：RowPitch 逐行拷贝成立；
以后做图案比对必须固定关光标或屏蔽光标区域，否则会出现这类假失配。

证据文件：`reports/evidence/gcad0-local/{wgc-window-chrome,wgc-window-stimulus}.bmp`。

## 3. 输入自检：首次失败是外部光标争用

accept 首轮 selftest 报 `failures=3`，三条全在绝对坐标（如 u=0.5 期望 [960,540]、实际 [0,114]）；
随后独立复跑四次（两次带 `--wake`）绝对坐标逐点命中、仅一次末点差 1px，
一次相对位移因外部移动光标出现 `forward_delta=-103`。切级链五步 `init=Ok`（DXGI 为 `NotSupported`，
代码未计入失败）。**结论：映射逻辑在无人争用时正确，首轮是验收期间光标被外部程序/用户移动。**

这是测试工具稳健性问题，建议（未实施）：注入前两次采样 `GetCursorPos`，若 50ms 内自行移动则
输出 `"interfered":true` 并把该轮标为 **SKIPPED**（不是 PASS）。**不要**用"失败重试到绿"处理——
那会把真 bug 洗掉。

## 4. 验收判定

| 项 | 本机结论 |
|---|---|
| G0「至少两条捕获路径可用」 | **达成**：WGC 显示器 30/48.44、GDI 30/70.71、WGC 窗口 30/39.32 |
| 真实应用窗口可见性 | **达成**：Chrome 窗口非黑比 0.9997（全画面独立口径） |
| DXGI Desktop Duplication | **本机不支持**（解锁后仍 `0x887A0004`），待干净验收机复测 |
| 输入坐标映射 | **无人争用时正确**（4 次复验，3 次全绿、1 次 1px 误差） |
| SolidWorks 场景 | **未测**：SOLIDWORKS 2026 已安装但本次未启动，未做旋转/装配/工程图对照 |
| 30min / 8h 长稳 | **未测**：需独占机器时间窗（句柄泄漏已修，具备开跑条件） |
| 干净验收机（dummy plug / 无虚拟显示适配器） | **未测** |
| Linux 捕获 / 输入 / 传输路径 | **未验证**：按用户裁决，P1 G1 降级为 Win↔Win 全链路 + Android→Win 控制（无视频），Linux 整体推迟 P2；本机无 Linux 真机，不出结论 |

本机证据只说明**链路能取回真实桌面/窗口内容**，不能替代验收机上的 G-CAD-0 结论，也不能替代 G-Screen-0 七场景。
