# workbuddy 独立复核：E7 / P1-8 证据 + A4 准备状态

> 复核者：workbuddy team-lead（本会话）。性质：**证据审阅式只读复核**，未重跑、未启动任何 `nycdesk_host/client`、未占端口、未 commit、未改产品代码、未碰 E6 文件、未写 `coord/**`（归 lead）。
> 时间：2026-11-23 16:43–16:48 GMT+8。E6 长稳（`loopback-30min-c`）期间，严守独占锁规则。
> 结论：**E7 本地证据交叉一致、可信；P1-8 echo-only 证据自洽、真实注入正确地留给人工；A4 前置满足、DryRun 通过，待 E6 结束后执行。**

---

## 1. E7 `--via-signaling` 证据复核 — PASS（本地轮）

复核对象：`reports/evidence/p1-e7/{e2e.txt,client-1000.log,client-wrong-code.log,client-tls12-reject.log,signaling.log,host.log,host.err.log}`。

### 1.1 交叉一致性（逐字段核对）

| 项 | e2e.txt 叙述 | 原始日志佐证 | 判定 |
|---|---|---|---|
| 主链路 1000/1000 | `sent=1000 received=1000 ordered=true p50=1352µs` | `client-1000.log:3` 逐字一致；`host.log` `input_stats applied=1001` | ✅ |
| device_id | `nycdesk-host-603953634215400` | `signaling.log` 16:02:51 register / 16:02:52 lookup+connect 同 ID；`host.log` 同 | ✅ |
| session | `nycdesk-sess-603954904301700` | `signaling.log` 16:02:52 connect 同行 | ✅ |
| 配对码 | `448069` | `host.log:1` `pair_code=448069`；`client-1000.log:1` pairing_ok 同 | ✅ |
| 错码反证 exit=1 | `PAIR_CODE_INVALID` | `client-wrong-code.log:8` `pairing_failed code=PAIR_CODE_INVALID ... status=Internal` | ✅ |
| TLS1.2 拒绝 exit=1 | 「TLS 1.3 握手失败」 | `client-tls12-reject.log:1,8` 同文案 + `IoError` | ✅ |

### 1.2 applied=1001 vs sent=1000 的解释（非缺陷）

`host.log` 的 `applied=1001` 比 client `sent=1000` 多 1，源于 `release_all=1`（通道关闭时释放全部注入键计一次 applied）。`host.err.log` 有 `host: 已释放全部注入键（通道关闭）` 佐证。**属正常收尾语义，不是丢/重帧**。

### 1.3 边界（不夸大）

- 本轮证据是**本地 127.0.0.1 loopback** 的 `--via-signaling`。`coord/status.md §11` 中 **E7 LAN（`.92` 交叉编译部署、错误 pin 反证）仍为 🟡 进行中/已派 workbuddy**，那份证据尚未落盘，本复核**不覆盖 E7 LAN**。
- `e2e.txt §6` 自述的 TLS 强制点（`tls_schannel.cpp` 的 `kDisabledProtocols` + `QueryContextAttributes` 校验 `SP_PROT_TLS1_3_CLIENT`）与 session ticket 修复（`wire/tls.go` 关 TLS1.3 ticket 以兼容 Schannel）——属实现声称，本次只读复核**未逐行审源码**，仅确认日志层面 TLS1.3 成立（`ver=1.3`、TLS1.2 被拒）。

**判定：E7 本地轮证据可信，可支撑 G1 的 E7（loopback）格；E7 LAN 格仍需等独立证据。**

---

## 2. P1-8 Android→Win 证据复核 — PASS（echo-only）

复核对象：`reports/evidence/p1-android-input/android-input-e2e.txt`（3 轮）、`reports/stage-p1-android-baseline.md`。

### 2.1 三轮轨迹自洽

| 轮次 | 端口 | 结果 | 说明 |
|---|---|---|---|
| 15:50:08 | 64752 | **FAIL** | `SocketTimeoutException ... failed to connect to /192.168.110.228 (port 64752)`；5 项 checks 全 FAIL，如实保留未删 |
| 15:51:40 | 47777 | **PASS** | 改用已放行的 47777；5 条事件 SENT→ECHO 完整，6/6 checks PASS |
| 15:52:05 | 47777 | **PASS** | 复验，5/5 事件 echo 一致；补记 serial 与 `manual_inject_cmd` |

首轮 FAIL 未被抹去、且给出了换端口的修复依据（47777 是 `coord/README.md §4` 分配给 workbuddy 的入站端口），符合"禁止失败重试到绿"的留痕要求。

### 2.2 事件与协议字段一致

- 5 条事件：`MouseMove ×2`（x=2000/8000, y=3000/6000）、`Key scan_code=30 down/up`（set-1 A 键 = 0x1E = 30，与 `docs/contracts.md §4` 一致）、`ReleaseAll`。
- 帧结构：`payload=46 → frame=50`（+4 字节 u32 LE 长度前缀），与 P1-3 framing 契约一致。
- ECHO 中 `button:"None"`：正是 `schema_rev 2` 引入的 `MouseButton.None` 零值经 Go `MarshalJSON` 补出，证明 C++ codec 用的是 schema_rev 2 而非旧值 `""`。
- APK 三轮 sha256 一致（`AF56C81D…B64B3`，16853 bytes），排除"换包凑绿"。

### 2.3 真实注入边界（关键，未越界）

- 三轮 `inject=False`，host 均带 `--echo-only`——**只验证控制面/回显，不劫持真机键鼠**。
- 第 3 轮证据第 97 行明确记 `manual_inject_cmd=powershell -File tools\hil\android_input_probe.ps1 -Inject -InjectHumanConfirmed 【待人工执行，必须由人在场】`。
- 本复核**未执行该注入命令**，与用户"真实注入留人工确认"的裁决一致。

**判定：P1-8 的 echo-only 证据自洽可信，可支撑"控制面可达"；真实系统级注入仍为人工项，未被伪记为 PASS。**

---

## 3. A4 `.92` LAN 轮 — 准备就绪，待 E6 结束后执行

### 3.1 前置条件（只读检查，全满足）

| 项 | 结果 |
|---|---|
| `.92` 主机可达 | ping 2/2，0% 丢包，平均 4ms |
| SMB 445 | `Test-NetConnection 192.168.110.92:445` → `Tcp445=True` |
| 方向 | `local-host`：本机 host `0.0.0.0:47777` ← `.92` client 回连；只需本机 47777 入站（P1-8 已验证放行） |
| runner | `tools/lan-test/a4-cross-runner.ps1` 默认 `-DryRun:$true` |

### 3.2 DryRun 预演（已执行，未写文件/未起进程/未跑 schtasks）

- 三轮编排命令正确：
  - media：本机 host `--video --frames 300` → `.92` client 收 300 帧存 BMP 取回，判据 `capture_degraded=1 / frames=300 / dropped=0 / BMP 1920x1080`。
  - input：本机 host `--echo-input --echo-only --max-messages 0` → `.92` client `--input-selftest`，判据 `received=15 expected=15 / rejected=0`。
  - longrun：本机 host `--video --frames 0` → `.92` client `--receive-sec 300`，判据 `fps p05>=20 / dropped/decode/assemble/reconnect=0`。
- 证据目录规划：`reports/evidence/p1-lan-a4-cross/<stamp>`。
- **注意**：longrun 300s 只是跨机 smoke，**不等于 A4-E6 的 1800s**（`lan-protocol.md` 脚注已写明）。

### 3.3 执行阻塞（硬约束）

- E6 长稳仍在跑：`nycdesk_host.exe`(36664) / `nycdesk_client.exe`(5360) 在，`coord/locks/E6-DHL.lock` 在，`loopback-30min-c` 目录 16:42 刚建（新一轮刚启动）。
- `a4-cross-runner.ps1` 头部明确"执行时本机与 .92 都不得有其它 host/client 在跑"，且独占锁规则禁止并行（两测试的 `taskkill /IM` 会互杀，已造成过 E6 假失败）。
- 真实执行还需 `-RemotePassword`（`.92` 的 `chome` 账户）。
- **本复核未执行 A4 真轮**，待用户确认 E6 结束后再动手。

---

## 4. 本轮改了什么 / 没改什么

- **写入**：仅本报告 `reports/wb-review-e7-p18-a4.md`。
- **未改**：产品代码、`coord/**`、任何测试/门禁配置、`abs_max_tokens`、E6 相关文件；未 git commit；未启动/停止任何进程；未操作真机注入。
- **只读检查涉及**：tasklist / netstat / ping / Test-NetConnection / 原始证据文件 / DryRun 脚本。

## 5. 待办（明确移交）

1. E6 `loopback-30min-c` 结果出来后（预计 ~17:15），由用户确认，再执行 A4 三轮真实跨机（需 `-RemotePassword`）。
2. E7 LAN（`.92` 部署 + 错误 pin 反证）证据落盘后，再做一次同口径复核。
3. E8 的 ctest 23/23、selftest 10/10 口径与本次基线 14/14、7/7 的差异，建议由 E8 owner 在报告中注明统计范围（本次未核对，属另一项待办）。
