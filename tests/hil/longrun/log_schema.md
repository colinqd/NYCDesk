# 长稳日志字段定义（NDJSON，一行一个事件）

> 本文件是 `tools/hil/longrun_summary.py` 与人类采集脚本之间的**契约**：脚本只认这里的字段。
> 新增字段可以（解析器会忽略未知字段），**改名/删除字段必须同时改解析器**，否则汇总表会静默少算。
> 单位一律写进字段名或本表（`_ms` = 毫秒，`_s` = 秒），时间戳一律 UTC ISO-8601（毫秒精度，`Z` 结尾）。

## 1. 事件类型总表

| `event` | 何时写 | 必填字段 | 说明 |
|---|---|---|---|
| `session_start` | 会话建立（Active）时 | `ts`,`event` | 可选：`profile`,`width`,`height`,`host_os`,`client_os`,`transport` |
| `sample` | 每秒 1 条（推荐 1Hz，可 2Hz） | `ts`,`event`,`fps`,`frame_gap_p95`,`ladder_level` | 长稳的**主力数据**；缺这一条就无法算 fps/gap |
| `ladder_switch` | 回退阶梯换级时 | `ts`,`event`,`from`,`to` | 可选：`reason`,`streak`,`dwell_ms`（切换前在该级停留时长） |
| `reconnect` | 断线重连开始/结束时 | `ts`,`event`,`attempt` | 可选：`reason`,`duration_ms`,`success` |
| `flags` | `peer_locked/peer_headless/capture_degraded` 变化时 | `ts`,`event` | 三个布尔字段至少给一个；**只在变化时写**，不要每秒刷 |
| `error` | 任何错误码出现时 | `ts`,`event`,`code` | 可选：`detail`（自由文本，便于定位） |
| `session_end` | 会话结束/测试结束时 | `ts`,`event` | 可选：`duration_ms`,`reason` |

> 解析器对未知 `event` 不报错，会记入「未识别事件」（汇总表 §6 会列出来提醒同步本文件）。

## 2. `sample` 事件字段

| 字段 | 类型 | 单位 | 必填 | 含义 / 口径 |
|---|---|---|---|---|
| `ts` | string | — | ✅ | UTC ISO-8601，如 `2026-03-01T10:00:01.000Z` |
| `event` | string | — | ✅ | 固定 `"sample"` |
| `seq` | int | — | 建议 | 自增序号，用于发现丢行（缺号 = 日志被截断） |
| `fps` | number | 帧/秒 | ✅ | **该采样区间内的实测帧率**（编码/发送端统计） |
| `frames` | int | 帧 | 建议 | 该区间内实际交付的帧数；**没有它就只能用 fps 近似总帧数** |
| `rtt_ms` | number | ms | 建议 | 端到端往返（信令/媒体通道均可，需在报告里注明测点） |
| `frame_gap_p95` | number | ms | ✅ | **该区间内**帧间隔的 95 分位 |
| `ladder_level` | string | — | ✅ | 当前捕获等级：`wgc_display` / `dxgi_duplication` / `wgc_window` / `gdi_desktop` |
| `misses` | int | 个 | 建议 | 该区间内丢失/未重传成功的分片数 |
| `capture_degraded` | bool | — | 建议 | 与 B4 的 `SessionFlags::capture_degraded` 同义 |
| `peer_locked` | bool | — | 可选 | 若样本行带该字段，解析器会用它覆盖当前状态（否则沿用最近的 `flags` 事件） |
| `peer_headless` | bool | — | 可选 | 同上 |
| `width`,`height` | int | 像素 | 可选 | 物理分辨率（4K/缩放场景必须带） |

## 3. 其它事件字段

### `ladder_switch`

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `from`,`to` | string | ✅ | 与 `ladder_level` 取值一致；`from` 与 `to` 相同视为异常（解析器不拦，报告需人工看） |
| `reason` | string | 建议 | `uniform_black` / `no_frame` / `init_failed` / `give_up` |
| `streak` | int | 建议 | 触发切换时的连续黑帧数（默认策略 8） |
| `dwell_ms` | int | 建议 | 在该级停留了多久；缺省时报告会写「—」 |

### `reconnect`

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `attempt` | int | ✅ | 第几次尝试（从 1 开始） |
| `reason` | string | 建议 | `heartbeat_timeout` / `peer_closed` / `network_error` |
| `duration_ms` | int | 建议 | 中断时长（无法恢复时留空） |
| `success` | bool | 建议 | 本次是否成功恢复 |

### `flags`

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `peer_locked` | bool | 至少一个 | 对端锁屏（安全桌面） |
| `peer_headless` | bool | 至少一个 | 对端无可用显示输出 |
| `capture_degraded` | bool | 至少一个 | 画面不可信/已降级 |

## 4. 示例行（可直接对照 `sample.log.sample`）

```json
{"ts": "2026-03-01T10:00:00.000Z", "event": "session_start", "profile": "cad", "width": 1920, "height": 1080, "host_os": "Windows 11 26100", "client_os": "Android 14", "transport": "udp-direct"}
{"ts": "2026-03-01T10:00:01.000Z", "event": "sample", "seq": 1, "fps": 29.44, "frames": 29, "rtt_ms": 12.94, "frame_gap_p95": 36.69, "ladder_level": "wgc_display", "misses": 0, "capture_degraded": false, "width": 1920, "height": 1080}
{"ts": "2026-03-01T10:01:30.000Z", "event": "ladder_switch", "from": "wgc_display", "to": "dxgi_duplication", "reason": "uniform_black", "streak": 8, "dwell_ms": 89250}
{"ts": "2026-03-01T10:02:00.000Z", "event": "reconnect", "attempt": 1, "reason": "heartbeat_timeout", "duration_ms": 1240, "success": true}
{"ts": "2026-03-01T10:02:30.000Z", "event": "flags", "peer_locked": true, "peer_headless": false, "capture_degraded": false}
{"ts": "2026-03-01T10:02:50.000Z", "event": "flags", "peer_locked": false, "peer_headless": false, "capture_degraded": false}
{"ts": "2026-03-01T10:03:31.000Z", "event": "error", "code": "FRAME_GAP", "detail": "sec=45,46 p95>48ms"}
{"ts": "2026-03-01T10:03:32.000Z", "event": "session_end", "duration_ms": 212000, "reason": "test_complete"}
```

## 5. 汇总口径（解析器怎么算的，避免「同一份日志两个数」）

| 指标 | 口径 | 为什么这样定 |
|---|---|---|
| 平均 fps | **Σ`frames` / 时长**（有效口径），另附「各秒 fps 算术平均」仅供参考 | 采样缺口/断线时段不该被平均掉；算术平均会让「中断 30s 后重启」看起来仍然 30fps |
| p95 frame gap | 各秒 `frame_gap_p95` 的 95 分位（**近似**） | 真正的全局 p95 需要每帧间隔原始序列；日志只落每秒 p95。缺口少时误差 < 1 帧，报告里必须写「近似」 |
| 最差单秒 gap | `max(frame_gap_p95)` | 抓「偶发卡顿」，均值会掩盖它 |
| 等级停留 | 每个样本的区间记到该样本的 `ladder_level`；单区间上限 5s | 防止把采样缺口（进程卡住）算成稳定运行 |
| 回退次数 | `ladder_switch` 事件数 | 与 `capture_ladder` 的状态机一一对应 |
| 重连次数 / 中断总时长 | `reconnect` 事件数 / Σ`duration_ms` | |
| 标志位累计时长 | 沿时间轴推进当前状态后累加（`flags` 事件改状态，样本区间按当前状态计） | **只看样本字段会漏掉 `peer_locked`**（样本行不一定带它），第一版就踩过这个坑 |
| 采样缺口 | 相邻样本间隔 > 2.5× 中位间隔 | 长稳里「进程被挂起/系统休眠」的间接信号 |

## 6. 判定阈值（`longrun_summary.py` 的默认值，可在命令行覆盖）

| 指标 | 默认阈值 | 依据 |
|---|---|---|
| 平均 fps | ≥ 28 | P0 目标 1080p30，留 2fps 余量给瞬时抖动 |
| p95 frame gap | ≤ 50 ms | 30fps 下帧间隔 33.3ms；50ms 相当于偶发掉 1 帧，超过就会「看得出卡」 |
| 重连次数 | ≤ 1（30 分钟） | P0 允许偶发一次网络抖动；8 小时按比例放宽需在报告里写明理由 |
| 采样缺口 | 0 | 出现即说明监控本身不可信，必须先修日志再谈长稳 |
| 无法解析的行 | 0 | 日志被截断/写坏时直接判 FAIL，不允许「忽略坏行」 |
