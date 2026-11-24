> **BLOCKED：本目录是 C3 直连 + 输入 30 分钟 / 8 小时长稳方案，真实执行不可在本机完成。**
> 阻塞原因：长稳要「真实捕获 + 真实编码 + 真实传输 + 真实输入注入 + 30min/8h 连续窗口」；Windows 侧四项均已单独验证，
> 缺的是长窗口与 Linux 平台（`native/linux_media` 仍未实现）。P1 传输层/输入已收口，本目录脚本**永不进入 CI**。
> 本机可执行的部分：`python tools/hil/longrun_summary.py tests/hil/longrun/sample.log.sample`（对合成样本出表）。

# 直连 + 输入长稳方案（C3）

对应 checklist：`DOC/v3-cad-ai/checklist.md` **B2 的「30 分钟稳定」** 与 **B3 的输入相关条目**（输入无错位/无粘键）。
对应任务书：`DOC/plan/P0-implementation-tasks.md` §3 C3。

**目标（一句话）**：证明「连续 30 分钟（P0）/ 8 小时（P1 前哨）」里，画面不断、帧率不掉到不可用、
回退与重连可观测且可恢复、输入不漂移。

---

## 1. 前置条件

| # | 条件 | 检查 |
|---|---|---|
| 1 | 被控端 + 主控端都能跑（`native` 平台层 + 传输层就绪） | 各自打出 `session=Active` |
| 2 | 两端时间同步（误差 < 1s） | `w32tm /query /status`（Windows）/ `timedatectl`（Linux） |
| 3 | 被控端已关闭息屏/睡眠（或已持有 power request） | `tools/hil/power_request_check.ps1 -ProcessName <进程名>` PASS |
| 4 | 局域网直连（不经中继），网络可控 | 记录 RTT 基线（`ping -n 100`） |
| 5 | 日志目录可写、磁盘余量 > 1GB | 30min 约 2–5MB；8h 约 30–80MB |
| 6 | 会做输入巡检（§4） | 人坐在主控端前，或自动注入脚本 + 截图比对 |

## 2. 步骤

### 2.1 30 分钟（P0 必做）

```
T+0      起被控端（日志：--log-ndjson out/run30.ndjson），确认 session_start 已落
T+0      起主控端，建立直连，确认首帧（远程画面出现）
T+30s    基线检查：fps ≥ 28、SSIM（对照本机截图）≥ 0.90
T+1min   开始输入巡检（§4，每 5 分钟一轮）
T+持续   让被控端跑真实负载：SolidWorks 旋转/缩放、Chrome 视频、Office 滚动（不要静止挂机）
T+15min  中途检查：查看是否发生回退/重连，记录当时的场景（是谁的动作触发的）
T+30min  收尾：停主控端 → 停被控端 → 日志落盘
T+30min  python tools/hil/longrun_summary.py out/run30.ndjson --markdown-out reports/longrun-run30.md
```

### 2.2 8 小时（P1 前哨，P0 可选）

- 与 30 分钟相同，但每 **30 分钟**做一次输入巡检 + 截图对比；
- 额外记录：内存/句柄增长（`Get-Process` / `ps` 每 10 分钟采样一次）、GPU 显存、温度/降频；
- 判定：8 小时里**不允许**出现「必须重启才能恢复」的状态；fps 不得随时间单调下降（趋势判定见 §3）。

## 3. 指标口径（与 `log_schema.md` 一致）

| 指标 | 采集方式 | 判定 |
|---|---|---|
| fps | 每秒一条 `sample.fps` + `sample.frames` | 平均 ≥ 28（有效口径 = Σframes/时长） |
| rtt_ms | 每秒 `sample.rtt_ms` | 均值 ≤ 30ms（局域网）；最大 ≤ 100ms |
| frame_gap_p95 | 每秒 `sample.frame_gap_p95` | 全局 95 分位 ≤ 50ms（近似口径，见 schema §5） |
| ladder_level | 每秒 `sample.ladder_level` | 30min 内切换 ≤ 1 次（且必须能回到首选级） |
| misses | 每秒 `sample.misses` | 累计丢分片率 < 1% |
| 回退次数/耗时 | `ladder_switch` 事件 | 每次切换前的 `dwell_ms` 要能解释（是黑帧还是初始化失败） |
| 重连次数 | `reconnect` 事件 | 30min ≤ 1 次；8h 按比例（报告需写明放宽理由） |
| 采样缺口 | 汇总器自动算 | 0 次 |

## 4. 输入巡检（「输入无错位/无粘键」怎么证明）

不要靠「感觉没问题」。用**可复现的网格法**：

1. 被控端打开一个 100×100 像素网格图（棋盘格，每格 20px）；
2. 主控端依次把鼠标移到网格的 9 个锚点（四角 + 四边中点 + 中心），每点停 1s 并截图；
3. 用 `ssim_compare.py` 对比「主控端期望位置」与「被控端实际落点」的截图：
   - 若落点偏移 > 1 格（20px），记 `错位`；
   - 4K/150% 缩放下偏移会放大 1.5 倍，必须单独一轮；
4. 键盘巡检：输入 `The quick brown fox 1234567890`，检查是否出现**粘键**（某字符重复）或丢字；
5. 相对鼠标（CAD 常用）：连续做 10 次小幅拖动，确认累计位移与手势一致（不漂移）；
6. 每个场景记录：`错位/粘键/丢字` 三项，任一出现即 FAIL 并附截图。

## 5. 本目录文件

| 文件 | 作用 | 本机可执行？ |
|---|---|---|
| `README.md` | 本文件：步骤 / 指标口径 / 输入巡检方法 | 文档 |
| `log_schema.md` | NDJSON 字段定义（类型/单位/必填）+ 示例 + 汇总口径 | 文档 |
| `sample.log.sample` | 215 行合成样本（含 1 次回退、1 次重连、1 次锁屏+解锁、1 个 error） | ✅ 可被汇总器解析 |
| `../../tools/hil/longrun_summary.py` | 解析 NDJSON → markdown 表 + 判定 | ✅ 本机可跑 |

## 6. 解锁条件

| 阻塞项 | 解锁条件 | 责任人 |
|---|---|---|
| 真实 30min/8h | P1 传输层 + 平台媒体实现（`CreateMediaEngine` 有实现） | 工程师（P1） |
| 输入巡检 | 输入注入后端（SendInput/XTest）落地 | 工程师（P1） |
| 结论签收 | 30min 报告达标、输入巡检 0 错位 | 人类 PO |
