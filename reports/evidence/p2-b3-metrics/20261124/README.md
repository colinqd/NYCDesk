# B3 指标事件化证据（2026-11-24）

- 批次：P2-B / B3
- 证据目录：`reports/evidence/p2-b3-metrics/20261124/`（原始产物同时保留在 `reports/evidence/p1-longrun/p2-b3-smoke/`）
- 轮次 tag：`p2-b3-smoke`（2 分钟冒烟，用于验证指标读取路径）

## 1. 结论

**B3 PASS。** 长稳 harness 的全部指标只从结构化事件读取（`video.progress` / `video.rx` / `video.tx` / `capture.state` / `input.stats` / `session.done`），自然语言行不再参与断言。2 分钟冒烟：`frames_rx=3595`、`overall_fps=29.95`、`interval_fps_p05=29.91`、`dropped/decode_errors/assemble_errors/reconnects` 全 0、`error_rate_pct=0`。

## 2. 对照：指标 → 事件字段映射

| 指标 | 来源事件 | 字段 | 本次实测 |
|---|---|---|---|
| 帧率（整体） | `video.rx` | `frames` / `elapsed_s` | 29.95 fps |
| 帧率（区间 p05） | `video.progress` | `interval_fps` 序列取 5 分位 | 29.91 |
| 码率 | `video.rx` | `bytes` / `elapsed_s` | 1772.4 kbps |
| RTT | 信令/输入事件 | `rtt_p50_us` / `rtt_p95_us` | `null`（视频模式不测） |
| 发送队列 | `video.progress` | `send_queue_bytes` / `send_queue_frames` | 0 |
| 接收队列 | `video.progress` | `rx_queue_messages` | 0 |
| 丢帧 | `video.progress` / `video.rx` | `dropped` | 0 |
| 解码错误 | `video.progress` / `video.rx` | `decode_errors` | 0 |
| 组装错误 | `video.progress` | `assemble_errors` | 0 |
| 重连 | `video.progress` / `video.rx` | `reconnects` | 0 |
| 接收错误 | `video.rx` | `receive_errors` | 0 |
| 发送被拒 | `video.rx` | `send_rejected` | 0 |
| 捕获降级 | `capture.state` | `capture_level` / `degraded` / `encoder` | `gdi` / 1 / `mf_software` |
| 输入应用/拒绝/过期 | `input.stats` | `applied` / `rejected` / `dropped_stale` | 1 / 0 / 0 |
| 错误率 | 汇总 | `error_rate_pct` | 0 |

## 3. 原始输出

`metrics.json`（harness 计算，2 分钟）：

```json
{
  "tag": "p2-b3-smoke", "minutes": 2, "fps_target": 30,
  "client_exit": 0, "host_exit": 0,
  "frames_rx": 3595, "frames_tx": 3596,
  "overall_fps": 29.953590681475433, "interval_fps_p05": 29.910186126339298,
  "avg_kbps": 1772.4, "dropped": 0, "decode_errors": 0, "assemble_errors": 0,
  "receive_errors": 0, "send_rejected": 0, "reconnects": 0,
  "send_queue_bytes": 0, "rx_queue_messages": 0,
  "rtt_p50_us": null, "rtt_p95_us": null,
  "capture_level": "gdi", "capture_degraded": 1,
  "input_applied": 1, "input_rejected": 0, "input_dropped_stale": 0,
  "error_rate_pct": 0, "host_rss_drift_pct": 0, "client_rss_drift_pct": 0.27,
  "progress_events": 1
}
```

client（`client.out`）：

```text
{"event":"video.progress","timestamp":"2026-11-24T09:08:18.489Z","role":"client","elapsed_s":60.013,"interval_frames":1795,"interval_fps":29.910186126339294,"frames_total":1795,"dropped":0,"decode_errors":0,"assemble_errors":0,"reconnects":0,"receive_errors":0,"send_rejected":0,"send_queue_bytes":0,"send_queue_frames":0,"rx_queue_messages":0}
{"event":"video.rx","timestamp":"2026-11-24T09:09:18.495Z","role":"client","transport":"tls","elapsed_s":120.019,"frames":3595,"bytes":26589620,"fps":29.953590681475433,"keyframes":120,"dropped":0,"decode_errors":0,"assemble_errors":0,"reconnects":0,"receive_errors":0,"send_rejected":0,"timeouts":0}
{"event":"session.done","timestamp":"2026-11-24T09:09:18.804Z","role":"client","transport":"tls","frames":3595,"decode_errors":0}
```

host（`host.out`）：

```text
{"event":"capture.state","timestamp":"2026-11-24T09:07:18.638Z","role":"host","capture_level":"gdi","degraded":1,"encoder":"mf_software"}
{"event":"input.stats","timestamp":"2026-11-24T09:09:18.495Z","role":"host","applied":1,"dropped_stale":0,"merged_moves":0,"rejected":0,"release_all":1}
{"event":"video.tx","timestamp":"2026-11-24T09:09:18.495Z","role":"host","frames":3596,"bytes":26590579,"keyframes":120}
{"event":"session.done","timestamp":"2026-11-24T09:09:18.495Z","role":"host","transport":"tls"}
```

采样（`samples.csv`，30 s 粒度）：

```text
elapsed_s,host_ws_mb,client_ws_mb,frames_total,interval_fps,dropped,decode_errors,assemble_errors,reconnects,send_queue_bytes,rx_queue_messages
0,12.7,10.7,,,,,,,,
60,130.5,37.5,,,,,,,,
90,130.2,37.6,1795,29.910186126339294,0,0,0,0,0,0
120,130.2,37.5,1795,29.910186126339294,0,0,0,0,0,0
```

## 4. 未覆盖 / 已知边界

1. **视频模式没有 RTT**：`rtt_p50_us`/`rtt_p95_us` 为 `null`。RTT 只在信令与输入的 echo 场景测（见 `final-smoke-e2e-srp.log` 中 `rtt_us.p50=307`）；媒体链路不跑 ping 探针。
2. **`avg_kbps` 是整轮均值**：由 `bytes/elapsed_s` 计算，不反映瞬时码率抖动；瞬时队列深度已由 `send_queue_bytes` 反映。
3. **`capture_degraded` 只有 gdi 实测**：本机 WGC/DXGI 均 `NotSupported`，因此只验证了「降级发生后指标仍完整」；未验证 WGC/DXGI 正常路径下的同名字段。
4. **输入指标单侧**：`input.stats` 只在 host 写；client 侧没有「输入已发出/被拒」的对称事件。
5. **`interval_fps` 依赖 `video.progress`**：若客户端在采样间隔内没有产生 progress 事件（如启动前 60 s），采样行对应列留空，属预期；p05 只在有值的样本上计算。

## 5. 复现命令

```powershell
cd d:\MyProg\NYCDesk
# 2 分钟指标冒烟（会启动 host/client，勿并发跑其它同类测试）
powershell -ExecutionPolicy Bypass -File tools/test/longrun-video.ps1 -Minutes 2 -Tag p2-b3-smoke
# 产物落 reports/evidence/p1-longrun/<tag>/
```
