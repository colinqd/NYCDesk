# G4-W↔W（Windows ↔ Windows）方向验收

- 方向：Windows 主控 ↔ Windows 被控（同平台回归，也是本机唯一可实跑方向）
- 执行时间：2026-11-25 10:52（CST）
- 主机：`DHL` / `Microsoft Windows NT 10.0.26200.0`
- 证据目录：`reports/evidence/w5-1/20261125/w-w/`
- 结论：**PASS**（五段全部通过，退出码 0）

## 1. 一句话结论

`W↔W` 五段（连接 → 画面 → 输入 → 断线重连 → 正常结束）全部通过；强杀被控端后控制端自动重连并继续收满 300 帧，无解码错误、无残留进程。

## 2. 交付与任务书对照（W5.1）

| 任务要求 | 交付 | 结果 |
|---|---|---|
| 方向驱动脚本 | `tools/test/matrix/run_matrix.ps1` | 已交付，`-Direction` 驱动；非 w-w 返回 DEFERRED(3) |
| 连接 | `nycdesk_peer --both 3210` | rc=0，日志含 `handshake ok` |
| 画面 | `tools/test/smoke-video-e2e.ps1` | 10/10 PASS（PSNR-Y 56.11 dB，dropped=0，非黑占比=1） |
| 输入 | `tools/test/smoke-input-e2e.ps1` | 16/16 PASS（applied=16，`release_all=1`，无 stale/rejected） |
| 断线重连 | 脚本内置：host 强杀 → 同端口重启，client 自动重连 | client rc=0，frames=300/300，**reconnects=1** |
| 正常结束 | 各段退出码 0 + 无残留进程 | `clean_exit` PASS |
| 六份方向报告 | 本文件 + 另 5 份（DEFERRED） | 已交付 |

## 3. 验收原始输出

`matrix.json` 摘要：

```json
"status": "PASS",
"stages": [
  {"name":"connect","status":"PASS","detail":"peer --both 3210 rc=0 handshake ok"},
  {"name":"video","status":"PASS","detail":"smoke-video-e2e ALL PASS"},
  {"name":"input","status":"PASS","detail":"smoke-input-e2e PASS"},
  {"name":"reconnect","status":"PASS","detail":"client_rc=0 frames=300/300 reconnects=1"},
  {"name":"clean_exit","status":"PASS","detail":"无残留 nycdesk_* 进程"}
]
```

重连段控制端原始摘要（`stage4-reconnect-client.out`）：

```
event=video.rx role=client transport=tcp elapsed_s=13.477000 frames=300 bytes=1221559
fps=22.260147 keyframes=10 dropped=292 decode_errors=0 assemble_errors=0
reconnects=1 receive_errors=1 send_rejected=0 timeouts=0
event=session.done role=client transport=tcp frames=300 decode_errors=0
```

`dropped=292` 的原因：被控端是同端口**重启的新进程**，帧序号从 1 重新开始；控制端的
`FrameAssembler` 丢弃 292 个「序号不大于已完成帧」的重复帧后才继续推进。这不是丢帧缺陷，
而是「重启不携带会话状态」的直接后果，已在第 4 节列为已知限制。

构建产物指纹（`matrix.json.artifacts`）：

| 产物 | SHA-256 |
|---|---|
| `nycdesk_peer.exe` | `bd106eeb86ec451e02a5df23fb9282585556ed7b233148215ba590d272ebe8ac` |
| `nycdesk_host.exe` | `092ddc36486ffd29dea0733cdf44b81a245544f855d2a32c687fafa2dd9b1c52` |
| `nycdesk_client.exe` | `8b6c04447ffb6aff68efada879c19faeb95de69556542aebcd8db45137d73563` |

## 4. 未覆盖与阻塞

- **TLS 未在本段启用**：本段走明文 TCP（`peer --both` 与两个 smoke 脚本的历史口径），
  真实 TLS/pin 路径见 `reports/p1-1-tls.md` 与 `reports/evidence/w1-6b/`，不在矩阵五段内重复。
- **重启后的帧序号不连续**：会触发一次「丢弃重复序号」的追赶期（本次 292 帧，约 13s 预算内消化完）；
  不视为重连失败，但意味着「重启即无缝续流」不成立，需要新会话协商（后续会话层改进项）。
- **同平台回归不是跨平台证明**：`W↔L`、`W↔A` 等方向仍缺可执行对端，见各自报告。
- 系统级 Raw Input 注入在本会话不可用（`REAL_RAW_INPUT=SKIPPED`），输入段走的是脚本注入 + 回声断言，
  与 `W2.2` 记录一致。

## 5. 三条复现命令

```powershell
# 1) 构建（/W4 /WX 零告警）
bash tools/build/build_win_media.sh

# 2) 跑 W↔W 五段矩阵（默认端口 3210，退出码 0 = PASS）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction w-w

# 3) 看证据摘要
Get-Content reports\evidence\w5-1\20261125\w-w\matrix.json
```
