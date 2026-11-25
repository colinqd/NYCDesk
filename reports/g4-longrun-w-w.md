# G4 长稳 W↔W（30 分钟）验收

- 方向：Windows ↔ Windows（本机唯一可执行方向）
- 窗口：2026-11-25 10:52:34 → 11:22:52（CST）
- 证据：`reports/evidence/p1-longrun/w5-2-w-w-20261125/`、`reports/evidence/w5-2/20261125/w-w-summary.json`、`w-w-run.out`
- 结论：**FAIL**（9 项判据 8 项通过；`host_rss_drift` 5.64% 超过 <5% 门槛）

## 1. 一句话结论

30 分钟连续收帧 53,976 帧、末 5 段 fps 全部 ≈30、零丢帧/零解码错误/零重连、按键全部释放；
唯一失败项是被控端 RSS 漂移 5.64%（上限 5%）。按「不许失败重试到绿、不许调阈值」的要求如实判 FAIL。

## 2. 交付与任务书对照（W5.2）

| 任务卡判据 | 阈值 | 实测 | 结果 |
|---|---|---|---|
| 时长 | ≥1800 s | 1800.02 s | PASS |
| 接收帧 | ≥32400 | 53976 | PASS |
| 末 5 段区间 fps | 每段 ≥18 | 最小 29.9965 | PASS |
| host RSS 漂移 | <5% | **5.64%** | **FAIL** |
| client RSS 漂移 | <5% | 1.83% | PASS |
| 无未释放按键 | `release_all≥1` 且 rejected/dropped_stale=0 | release_all=1 / 0 / 0 | PASS |
| 无重连暴增 | reconnects=0 | 0 | PASS |
| 正常结束 | host/client exit=0 | 0 / 0 | PASS |

交付物：`tools/test/longrun_matrix.ps1`（固定阈值判定，支持 `-EvidenceTag` 复用既有证据复判，不重跑）。

## 3. 验收原始输出

```
== W5.2 分析既有证据（不重跑）tag=w5-2-w-w-20261125
[PASS] client_exit_0: client_exit=0
[PASS] host_exit_0: host_exit=0
[PASS] elapsed_ge_required: elapsed_s=1800.02 required=1800
[PASS] frames_ge_32400: frames_rx=53976 required=32400
[PASS] last5_fps_ge_18: last5_min=29.9965004082857 samples=29.9995,29.9965,30.0102,30,29.9995
[FAIL] host_rss_drift_lt_5pct: drift=5.64%
[PASS] client_rss_drift_lt_5pct: drift=1.83%
[PASS] no_unreleased_keys: release_all=1 rejected=0 dropped_stale=0
[PASS] no_reconnect_storm: reconnects=0
RESULT: 1 FAILED
```

`metrics.json` 关键字段：`frames_rx=53976`、`overall_fps=29.986`、`dropped=0`、`decode_errors=0`、
`assemble_errors=0`、`reconnects=0`、`capture_level=gdi`、`capture_degraded=1`。

## 4. 未覆盖与阻塞

### 4.1 唯一失败项分析（不改变判定）

`host_rss_drift_pct` 的口径是「首分钟后稳态首样本 → 峰值」的相对涨幅：

| 采样点 | host RSS |
|---|---|
| t=60 s（稳态首样本） | 131.3 MB |
| t=240 s / t=540 s（峰值） | 138.7 MB |
| t=780 s 起至结束（末 17 分钟） | 109.7 MB（平坦） |

即内存实际是**下降后走平**（末期比稳态首样本低 16.5%），不是单调增长。结论上更像「早期 GDI
降级路径的瞬时分配尖峰」，而不是泄漏；但按任务卡固定口径仍是 5.64% > 5%，所以判 FAIL。
是否把该口径改成「末段 vs 首段」属于判据定义变更，需由 lead/评审裁定，本卡不自行改判据。

### 4.1b 后续根因排查（2026-11-25，不修改本卡判定）

15 分钟定向诊断（同时采样 `WorkingSet64` 与 `PrivateMemorySize64`）显示：宿主私有字节全程 196.1–196.4 MB（漂移 0.0%），工作集在 t=690 s 被一次性裁剪 21.2 MB；原始长稳也出现同量级裁剪（t=720→780 s，−21.3 MB），且末值比基线低 16.45%。因此本卡 §4.1 的「早期 GDI 降级路径瞬时分配尖峰」推测应修正为「工作集驻留量抖动，私有内存未增长」。诊断运行未复现 t=240/540 的尖峰，进一步说明其非确定性分配行为。**判定仍为 FAIL，阈值与判据未改。**详见 [根因报告](g4-longrun-rss-rootcause.md)。

### 4.2 其他已知限制

- `capture_level=gdi`：本会话桌面捕获从 WGC 降级到 GDI（日志 `捕获失败（IoError），视频降级` → `捕获已恢复`）；
  GDI 路径的内存尖峰与 4.1 的时间点接近，是下一步排查方向。
- 判据实现修正：首版把「无未释放按键」误实现为「未注入输入」，而长稳会先注入 1 条探针输入；
  已改为读 `host.out` 的 `input.stats.release_all`，并用**同一份**证据复判（未重跑）。
- 本方向之外（w-l/l-w/w-a/a-w/l-a/a-l）无对端，见 `reports/g4-longrun-deferred.md`。

## 5. 三条复现命令

```powershell
# 1) 30 分钟长稳（固定阈值；本机为唯一可执行方向）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun_matrix.ps1 -Direction w-w -Minutes 30 -Tag 20261125

# 2) 用同一份证据复判（不重跑）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun_matrix.ps1 -Direction w-w -EvidenceTag w5-2-w-w-20261125

# 3) 看 RSS 原始采样与汇总
Get-Content reports\evidence\p1-longrun\w5-2-w-w-20261125\samples.csv
Get-Content reports\evidence\w5-2\20261125\w-w-summary.json
```
