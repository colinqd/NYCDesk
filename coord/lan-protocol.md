# A4「LAN 双机同项复跑」执行协议

> 制定：lead，2026-11-23 16:21｜适用：G1 出口第 1 条（loopback 全项 + **LAN 双机**同项复跑）
> 为什么单独写：2026-11-23 16:15 那轮是 **`.92` 本机自环**，只证明「目标机能力」，**不算 A4**（见 `audit F-24`）。
> 真正的 A4 必须有**跨机 TCP 流量**，否则暴露不了 MTU / 防火墙 / 时钟 / 丢包差异。

---

## 1. 拓扑与方向（必须写进报告）

| 方向 | host（被控） | client（主控） | 用途 |
|---|---|---|---|
| **LAN-1（必做）** | `192.168.110.92`（Win10 1809） | `192.168.110.228`（DHL） | 证明目标机作为被控端、跨机传视频 |
| **LAN-2（必做，可复用 13:30 证据）** | `192.168.110.228` | `192.168.110.92` | 证明反向可达（回声 1000/1000 + 信令） |
| 目标机自环（**不算 A4**） | `.92` | `.92` | 仅证明目标机捕获/编码能力，已在 16:15 轮做过 |

- `.92` 为 Win10 1809：WGC 显示器捕获 `NotSupported`，host 会落到 **DXGI 或 GDI**，`capture_degraded=1` 是**预期**，不算失败。
- `.92` 是 Intel HD 5500 笔记本：软编 1080p30 可能吃力。若 LAN-1 的编码帧率不达标，**先记 BLOCKED 并给数据**，
  再用 `LAN-1b`（DHL host / .92 client）证明跨机解码与呈现，同时引用 16:15 自环轮证明 `.92` 捕获能力——**不得静默换方向**。

---

## 2. 前置（逐项记录）

1. **独占锁**：`coord/locks/A4-<machine>.lock`，两端都登记；期间禁止其它 host/client 测试（见 `README.md` §4）。
2. **网络与防火墙**：host 端入站端口需放行。先探测再用：
   ```powershell
   Test-NetConnection -ComputerName 192.168.110.92 -Port <port>
   # 若不通且目标机防火墙拦截，可由有管理员权限的一方加一条仅限本网段的规则，并记录命令原文
   netsh advfirewall firewall show rule name=all | findstr /i nycdesk
   ```
   记录：网段、Wi-Fi/有线、RSSI（若无线）、`ping` RTT（ICMP 可能被丢，仅参考）。
3. **时钟偏差**：两端各 `w32tm /stripchart /computer:192.168.110.92 /samples:3` 或记录 `Get-Date` 差值，
   用于解释 RTT/延迟数字。
4. **二进制一致**：两端 `nycdesk_{host,client}.exe` 的 sha256 必须相同；不一致直接作废（先重新部署）。
5. **部署**：`.92` 侧用现有 `C:\nycdesk-lan\`（SMB `C$` + `schtasks` 交互任务）。部署后记录两端的 exe mtime/sha256。

---

## 3. 每项怎么跑（与 loopback 同判据）

| 项 | 命令要点 | 判据 | 证据文件 |
|---|---|---|---|
| E1 | host `--listen 0.0.0.0:0 --print-port` | exit 0、`port=`、响应 Ctrl+C/Bye 后退出 | `e1.host.out.log` |
| E2 | client `--host <远端IP> --port <p> --count 1000` | 1000/1000、ordered=true、reconnects=0 | `e2.client.out.log` |
| E3 | host `--video --fps 30 --frames 60 --stimulus-bmp stim.bmp`；client `--frames 60 --save-frame rx.bmp --reference-bmp stim.bmp` | rx ≥55、`ssim_y ≥ 0.9`、BMP 1920×1080 | `e3.*` + `rx.bmp` |
| E4 | host `--echo-input --echo-only`；client `--input-script <ndjson> --input-echo-wait 1500`（原 `--input-selftest` 2026-12-01 已删除） | `input_echo ok:true`、received=15、mismatches=0 | `e4.*` |
| E5 | host 真实捕获 `--video --frames 90`（不加 `--capture`） | `host_state capture_level=<dxgi|gdi> capture_degraded=1`、有 `video_tx frames=90`、BMP 落盘 | `e5.*` + `bmp` |
| E6 | 见 `e6-protocol.md`；host 在 `.92`、client 在 DHL，**30min** | 6 项硬条件 + `run.log` | `p1-longrun/lan-30min-*` |

> E6 跨机额外要求：`run.log` 里必须有两端机器名/IP；`samples.csv` 的 RSS 采样来自**远端**进程时，
  采样脚本要在 `.92` 上本地跑（不能在 DHL 远程读远端 WorkingSet），并把 `samples.csv` 拉回证据目录。

---

## 4. 作废条件

- 两端 exe 不一致、未登记锁、其它 host/client 并发、`.92` 锁屏（`desktop_is_input=false`）。
- 用 `.92` 自环冒充 LAN（F-24 的教训）——报告必须逐项写明 host/client 各在哪台机器。

---

## 5. 与 G1 的关系

A4 完成后，G1 第 1 条只剩：`E1–E6` 在 **LAN-1/LAN-2** 的结论 + 未验证项（Linux / 硬编 / Flutter）显式缺席。
本文不改变 E1–E6 的判据，只规定「在哪里跑、证据怎么留」。
> **注意（16:30 检查点）**：`tools/lan-test/a4-cross-runner.ps1` 的 longrun 轮默认 `LongrunSeconds=300`（5 分钟）。**该脚本 2026-12-01 已删除（注入型脚本）。**
> 那只是**跨机连通性 smoke**，**不能**作为 A4-E6 证据；A4-E6 必须是 `-Minutes 30`（≥1800s）并按 `e6-protocol.md` 落 `run.log`。
> 若先用 5 分钟验证跨机媒体链路，请在报告中明确写「smoke，不计 E6」。
> **16:56 更新（方向约束）**：`.92` 的入站端口 47778 未放行（需管理员），当前可用方向是 **LAN-2：本机 host（47777 已有 `NYCDeskHost47777` 规则）← `.92` client**。
> A4 报告必须写明这一环境限制与实际方向；若要验证 `.92` 作为 host 的方向，先在 `.92` 放行入站（记录命令与执行者），否则该项记 BLOCKED 而不是跳过。
> 另外 E6 的 LAN 轮按 D-020 走 **5 分钟**（不跑 30 分钟）。
