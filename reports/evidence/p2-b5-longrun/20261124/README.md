# B5 长稳门证据（2026-11-24）

- 批次：P2-B / B5
- 轮次 tag：`p2-b5-30min`
- 原始目录：`reports/evidence/p1-longrun/p2-b5-30min/`（本次产物原样复制到本目录）
- 执行时间：2026-11-24 17:09:26 起跑，17:39:27 结束（实跑 1800.0 s）
- 命令：

```powershell
powershell -ExecutionPolicy Bypass -File tools/test/longrun-video.ps1 -Minutes 30 -Tag p2-b5-30min
```

## 1. 结论

**30 分钟门 PASS（6/6 判据）。8 小时夜间门 DEFERRED，本轮不跑。**

| 判据 | 阈值（未改动） | 实测 | 结果 |
|---|---|---|---|
| 接收帧数 | ≥ 期望帧数 × 90% = 30 × 1800 × 0.9 = **48600** | `frames_rx=53622`（99.3%），`frames_tx=53624` | PASS |
| 帧率下界 | `interval_fps_p05 ≥ 20` | **29.19** | PASS |
| host RSS 漂移 | `< 5%` | **2.61%** | PASS |
| client RSS 漂移 | `< 5%` | **4.35%** | PASS |
| 解码错误 | `= 0` | `decode_errors=0` | PASS |
| 组装错误 | `= 0` | `assemble_errors=0` | PASS |
| 重连次数 | `= 0` | `reconnects=0` | PASS |
| 错误率 | 仅记录，无断言 | `error_rate_pct=0` | 记录 |

其他实测：`dropped=0`、`receive_errors=0`、`send_rejected=0`、`send_queue_bytes=0`、`rx_queue_messages=0`、`client_exit=0`、`host_exit=0`（双端自然退出）、`avg_kbps=1360.1`、`keyframes=1788`、`progress_events=29`。

阈值声明：本轮的 6 条断言阈值与 `tools/test/longrun-video.ps1` 头部注释及计划 §3.1 完全一致，**未做任何调整**。

## 2. 对照（与 B3 2 分钟冒烟、P1 5 分钟轮的差异）

| 项 | B3 2 分钟冒烟 | P1 `p1-5min-b` | 本轮 30 分钟 |
|---|---|---|---|
| 时长 | 120 s | 300 s | 1800 s |
| frames_rx | 3595 | 8908 | 53622 |
| interval_fps_p05 | 29.91 | ≥20 | 29.19 |
| host RSS 漂移 | 0% | 2.83% | 2.61% |
| client RSS 漂移 | 0.27% | 0% | 4.35% |
| 丢弃/解码/组装/重连 | 0/0/0/0 | 0/0/0/0 | 0/0/0/0 |
| 结论 | PASS | PASS | PASS |

client RSS 从 60 s 基线的 36.8 MB 峰值涨到 38.4 MB（+4.35%），仍在 5% 内；这是目前离阈值最近的一项，8 小时门开启前需要在更长时间窗内观察是否继续单调增长（本轮末 3 个采样已回落到 103.7/37.3 MB，未见持续爬升）。

## 3. 原始输出

`metrics.json`（harness 计算）：

```json
{
  "tag": "p2-b5-30min", "minutes": 30, "fps_target": 30,
  "client_exit": 0, "host_exit": 0,
  "frames_rx": 53622, "frames_tx": 53624,
  "overall_fps": 29.789652454054703, "interval_fps_p05": 29.194647647931212,
  "avg_kbps": 1360.1, "dropped": 0, "decode_errors": 0, "assemble_errors": 0,
  "receive_errors": 0, "send_rejected": 0, "reconnects": 0,
  "send_queue_bytes": 0, "rx_queue_messages": 0,
  "rtt_p50_us": null, "rtt_p95_us": null,
  "capture_level": "gdi", "capture_degraded": 1,
  "input_applied": 1, "input_rejected": 0, "input_dropped_stale": 0,
  "error_rate_pct": 0,
  "host_rss_drift_pct": 2.61, "client_rss_drift_pct": 4.35,
  "progress_events": 29
}
```

client 收尾事件（`client.out`）：

```text
video_rx frames=53622 bytes=306036348 fps=29.8 keyframes=1788 dropped=0 decode_errors=0 assemble_errors=0 reconnects=0
{"event":"video.rx","timestamp":"2026-11-24T09:39:27.195Z","role":"client","transport":"tls","elapsed_s":1800.021,"frames":53622,...,"reconnects":0,"receive_errors":0,"send_rejected":0,"timeouts":0}
{"event":"session.done","timestamp":"2026-11-24T09:39:27.507Z","role":"client","transport":"tls","frames":53622,"decode_errors":0}
---- stderr ----
client: 到达接收时长上限（已收 53622 帧）
```

host 收尾事件（`host.out`）：

```text
video_tx frames=53624 bytes=306036682 keyframes=1788
{"event":"video.tx","timestamp":"2026-11-24T09:39:27.203Z","role":"host","frames":53624,"bytes":306036682,"keyframes":1788}
{"event":"session.done","timestamp":"2026-11-24T09:39:27.203Z","role":"host","transport":"tls"}
---- stderr ----
host: 捕获级别 wgc 初始化失败（NotSupported）
host: 捕获级别 dxgi 初始化失败（NotSupported）
host: 捕获级别 wgc_window 初始化失败（InvalidArgument）
host: 捕获降级 wgc → gdi
host: 捕获失败（IoError），视频降级
host: 捕获已恢复
host: 已释放全部注入键（收到 Bye）
```

采样首尾（`samples.csv`，30 s 粒度，共 61 行）：

```text
elapsed_s,host_ws_mb,client_ws_mb,frames_total,interval_fps,dropped,decode_errors,assemble_errors,reconnects,send_queue_bytes,rx_queue_messages
0,12.8,6.7,,,,0,0,0,0,0,0
60,130.4,36.8,1793,29.88,0,0,0,0,0,0
1680,109.9,38.3,48349,29.5784,0,0,0,0,0,0
1800,103.7,37.3,51864,29.3799,0,0,0,0,0,0
```

## 4. 未覆盖 / 需注意

1. **8 小时夜间门 DEFERRED**：本轮未跑。解锁条件：30 分钟门连续通过 + 有夜间无人值守窗口。8 小时门若开启，只复用同一 harness（`-Minutes 480`），不得改判据。
2. **RTT 未测**：`rtt_p50_us`/`rtt_p95_us` 为 `null`——视频模式不跑 ping 探针，RTT 只在信令/输入用例里测（见 B3 README 的「未覆盖」）。
3. **捕获降级**：本机 WGC/DXGI 均 `NotSupported`，实跑为 **GDI 捕获 + MF 软件编码**（`capture_level=gdi`、`capture_degraded=1`）。期间出现一次 `捕获失败（IoError），视频降级` 随后 `捕获已恢复`，未导致丢帧/断流，但它是 P3 真实桌面场景的风险点，8 小时门需要单独观察降级次数。
4. **单机 loopback**：本轮是 127.0.0.1 自环，不覆盖 LAN 丢包/抖动；跨机长稳属 P3 矩阵。
5. **薄边界**：client RSS 4.35% 距 5% 仅 0.65 个百分点，30 分钟不足以证明长时不泄漏；结论只能表述为「30 分钟窗内未超阈值」。

## 5. 复现命令

```powershell
# 前置：先构建 build/win_media（nycdesk_host.exe / nycdesk_client.exe）
cd d:\MyProg\NYCDesk
powershell -ExecutionPolicy Bypass -File tools/test/longrun-video.ps1 -Minutes 30 -Tag p2-b5-30min
# 产物落 reports/evidence/p1-longrun/<tag>/
# 注意：运行期间不得同时跑其他会 taskkill nycdesk_host/nycdesk_client 的测试
```
