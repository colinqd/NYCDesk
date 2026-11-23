# E6（30 分钟长稳）验收协议 — 让失败可归因、让通过可复验

> 制定：lead，2026-11-23 16:20｜适用：`tools/test/longrun-video.ps1`（loopback 与 LAN 各一轮，A4）
> 背景：2026-11-23 的“30min”轮实际只留下 10.5 分钟证据，且没有本轮判定文件（见 `audit/2026-11-23.md` F-12/F-17）。
> 在协议落地前，**任何 E6 结论都不被接受**（含“通过”和“失败”）。

---

## 1. 跑之前（三条硬前置）

1. **桌面可捕获**：`win_capture_probe --diagnose` 记录 `desktop_is_input=true`、`remote_session=false`、`session_id`；跑完再采一次。
   - 任一次为 `false` → 本轮只能记为 `INVALID（锁屏/会话切换）`，不得记 PASS/FAIL。
2. **独占机器**：跑前在 `coord/locks/` 写 `E6.lock`：
   ```
   owner=<workbuddy|trae>
   machine=<DHL 本机 | 192.168.110.92>
   purpose=longrun-video 30min
   start=<HH:mm>
   expected_end=<HH:mm+35>
   ports=<宿主机监听端口 / 信令端口>
   ```
   结束后删除。发现已有锁 → **排队**，不得并行跑 host/client（脚本本身也警告：`taskkill /IM nycdesk_host.exe` 会互杀）。
3. **构建确定**：记录 `build/win_media/nycdesk_{host,client}.exe` 的 sha256 与 mtime，避免“跑到一半换了二进制”。

---

## 2. 怎么跑（一条命令，控制台必须落盘）

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/longrun-video.ps1 `
  -Minutes 30 -Tag loopback-30min-<HHmm> 2>&1 |
  Tee-Object -FilePath reports/evidence/p1-longrun/<tag>/run.log
```

- `run.log` 是**判定唯一来源**（脚本把 PASS/FAIL 打印到控制台，不落盘就等于没跑）。
- 证据目录必须同时含：`run.log`、`samples.csv`、`host.out`、`client.out`、`diagnose-before.json`、`diagnose-after.json`、`E6.lock` 副本。

---

## 3. 判定（12 条断言 + 本轮身份）

**先跑自动核对器**（只读，退出码 0 才算命中本协议）：

```powershell
powershell -NoProfile -File coord/verify_longrun.ps1 -Dir reports/evidence/p1-longrun/<tag> -RunLog reports/evidence/p1-longrun/<tag>/run.log
```

脚本已自测：对 2026-11-23 的 `loopback-30min` 判 5 项失败（elapsed 630s、frames 11199、末段 fps 0、无 `video_tx`、RSS 覆盖率 0.591）；
对构造的合规样本判 PASS。它覆盖下面第 2/3/5 条与 RSS 完整性；脚本之外仍需人工核对 `diagnose` 与并发。

脚本已有的 12 条断言全 PASS，**并且**：

| 额外判据 | 通过标准 | 为什么加 |
|---|---|---|
| 实跑时长 | `samples.csv` 最后一行的 `elapsed_s ≥ 1800` | 防止把 10.5 分钟当 30 分钟（F-12） |
| 帧数 | `video_rx frames ≥ 48600`（30fps×1800s×90%） | 防止中途停摆靠“平均 fps”掩盖 |
| 最后一个区间 | 最后 5 个 `video_progress` 的 `interval_fps ≥ 20` | 抓“前 7 分钟正常、后 23 分钟 0 帧”的假通过 |
| 进程存活 | `host.out` 有 `video_tx frames=` 且 `host_exit=0` | 抓 host 提前退出（F-12） |
| 监控完整性 | `samples.csv` 中 `host_ws_mb` 与 `client_ws_mb` 非空率 ≥ 95% | 抓“采样读不到进程”被误当成正常 |
| 环境未变 | before/after `diagnose` 均 `desktop_is_input=true` | 锁屏会让 GDI 捕获批量失败，属环境而非产品 |

---

## 4. 中止 / 作废条件（照实记录，不重试到绿）

- `host_exited_early`、`client` 被 kill、`run.log` 缺失 → 本轮 `INVALID`。
- 期间出现其它 `nycdesk_host.exe`/`nycdesk_client.exe` 进程 → `INVALID（并发）`，并把并发方写进报告。
- 捕获失败（IoError）在 60s 内超过 10 次 → 先查 `diagnose` 与桌面状态；若桌面正常仍失败，按产品缺陷登记（P1）。

---

## 5. 失败归因的最低要求

报告中必须分开回答：
1. host 是**自然退出**（有 `video_tx`、exit 0）还是**被杀/崩溃**（无 `video_tx`、exit≠0、事件日志）？
2. 视频停摆时 **host 是否还在跑**（RSS 采样 + `video_tx` 计数）？
3. 停摆前 60 秒的 `interval_fps` 序列与 host stderr（IoError 行数、是否锁屏）？
4. 若判定为环境（锁屏/并发），**给出与产品缺陷区分的证据**，不要用“环境问题”一句带过。

> 只有同时满足 §1 前置、§2 证据、§3 判定的轮次，才能写进 G1 报告。
