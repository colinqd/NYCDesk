# E6 长稳验收协议（P1：5 分钟 / P2：30 分钟）

> 制定：lead｜2026-11-23 16:20 初版，**16:56 按用户裁决改版**
> 裁决依据：用户 2026-11-23 16:54「尽量避免 30 分钟长稳测试，太浪费时间」；16:56 选择「**P1 只做 5 分钟，30 分钟推迟到 P2**」。
> 适用：`tools/test/longrun-video.ps1`；loopback 与 LAN 各一轮（A4）。
> 在协议落地前，**任何 E6 结论都不被接受**（含“通过”和“失败”）。

---

## 0. 两层口径（本协议的核心）

| 层级 | 时长 | 用途 | 判据 |
|---|---|---|---|
| **L1（P1 签收口径）** | **300s** | 每次修复后的快速稳定性验证 + G1 证据 | 帧数 ≥ **8100**（30fps×300s×90%）、末 5 个 interval fps ≥20、host/client RSS 漂移 <5%、0 丢弃/0 解码错/0 重连、host 自然退出、RSS 采样覆盖 ≥95% |
| **L2（P2/发布前）** | 1800s | 真正的 30 分钟长稳，**不在 P1 跑** | L1 全部判据，帧数门槛 48600 |

- **G1 报告必须显式写**：`30 分钟长稳未验证，推迟 P2（L2）`——不得用 5 分钟轮冒充 30 分钟。
- 已有 `loopback-30min-b`（1800s）数据留作**参考**：53920 帧、0 丢弃/0 重连、host RSS 3.96%，但按 60s 预热窗 client RSS 5.54% → 该轮**不计 P1 证据**，作为 P2 的已知风险点。
- **判据变更受控**：预热窗/漂移公式属于判据，改它必须走用户批准（D-021）。2026-11-23 16:45 有人把预热窗 60s→120s 并改成中位数比较，**未获批准，已还原**。

---

## 1. 跑之前（三条硬前置）

1. **桌面可捕获**：`win_capture_probe --diagnose` 记录 `desktop_is_input=true`、`remote_session=false`、`session_id`；跑完再采一次。
   - 任一次为 `false` → 本轮记为 `INVALID（锁屏/会话切换）`，不得记 PASS/FAIL。
2. **独占机器**：跑前在 `coord/locks/` 写 `E6.lock`（`owner/machine/purpose/start/expected_end/ports`），结束删除；发现他人锁 → 排队。
3. **构建确定**：记录 `nycdesk_{host,client}.exe` 的 sha256 与 mtime。

---

## 2. 怎么跑（控制台必须落盘）

```powershell
# P1（5 分钟）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun-video.ps1 `
  -Minutes 5 -Tag p1-5min-<HHmm> 2>&1 |
  Tee-Object -FilePath reports/evidence/p1-longrun/p1-5min-<HHmm>/run.log
```

- `run.log` 是**判定唯一来源**；不落盘等于没跑。
- 证据目录必须同时含：`run.log`、`samples.csv`、`host.out`、`client.out`、`diagnose-before.json`、`diagnose-after.json`、锁副本。

---

## 3. 判定（自动核对 + 人工核对）

**先跑自动核对器**（只读；P1 默认即 5 分钟口径）：

```powershell
powershell -NoProfile -File coord/verify_longrun.ps1 `
  -Dir reports/evidence/p1-longrun/<tag> -RunLog reports/evidence/p1-longrun/<tag>/run.log
```

它检查 8 项：证据文件、elapsed≥300s（P1）/1800s（P2，用 `-MinElapsed 1800 -MinFrames 48600`）、
帧数≥8100/48600、末 5 个 interval fps≥20、host 含 `video_tx`、host RSS 采样覆盖≥95%、host 与 client 的 RSS 漂移<5%（60s 预热窗、peak-vs-first）。
另有 `INFO capture_failures`（host stderr 的 IoError 行数，必须写进报告，不单独判失败）。
已自测：对 `loopback-30min`（10.5min 无效轮）判 5 项失败；对 30min-b 判 **client drift 5.54% FAIL**；对构造合规样本判 PASS。

人工核对：before/after `diagnose`、并发进程、两端机器名/IP（LAN 轮）。

---

## 4. 中止 / 作废条件（照实记录，不重试到绿）

- 桌面锁屏/会话切换、两端 exe 不一致、未登记锁、其它 `nycdesk_host/client` 并发 → `INVALID`，报告写明原因。
- 用自环冒充 LAN（F-24 教训）→ `INVALID`。
- 5 分钟轮 FAIL 时**不要**直接跑 30 分钟；先定性，再重跑同一档。

---

## 5. 失败归因的最低要求

1. host 是自然退出（有 `video_tx`、exit 0）还是被杀/崩溃？
2. 视频停摆时 host 是否还在跑（RSS 采样 + `video_tx`）？
3. 停摆前 60 秒的 `interval_fps` 序列与 host stderr（IoError 行数、是否锁屏）？
4. 环境问题必须与产品缺陷分开举证，不得用“环境问题”一句带过。
