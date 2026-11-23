# Stage P1 · 真机测试报告（传输闭环 / 媒体捕获 / 输入 / 信令 TLS）

> 范围：P1 现阶段已落地的代码在**本机真机**上实跑，不以单测或 FakeSocket 代替。
> 原则：只写真实跑出来的结果；未跑到、被环境挡住的逐条标明原因。
> 证据目录：`reports/evidence/p1-hil/`。

## 0. 结论摘要

| # | 验收项 | 判据 | 结果 | 证据 |
|---|---|---|---|---|
| 1 | MSVC 构建 | `cmake --build` 成功，`/W4 /WX` 零告警 | ✅ 通过 | §3 |
| 2 | L3 loopback 传输 | 1000 条零丢失、零乱序、零重连、零超时 | ✅ **1000/1000，ordered=true，p50 903µs** | `transport.jsonl` §5 |
| 3 | 超限反证 | 1048577B 被本地拒收（上限 1048576B） | ✅ `{"oversize":"rejected"}` | `transport.jsonl` §5 |
| 4 | 真机缺陷回归 | 修复后 host/client 均自然退出 | ✅ client_rc=0，host 打印 `done handled=1000` | §4 |
| 5 | WGC 整屏捕获 | 30 帧 / fps≥20 / 非黑>0.5 | ✅ 30 帧 / 50.06fps / 0.9998 | `capture-probe.log` §6 |
| 6 | GDI 整屏捕获 | 同上 | ✅ 30 帧 / 71.00fps / 0.9999 | 同上 |
| 7 | DXGI 整屏捕获 | 同上 | ⛔ `DuplicateOutput → 0x887A0004`（环境不支持，非本次改动引入） | 同上 |
| 8 | WGC 窗口捕获 | 30 帧 / fps≥20 / 图案零错配 | ✅ 30 帧 / 28.20fps / `pattern_mismatch=0`（43200 点） | 同上 |
| 9 | 输入注入自检 | 绝对坐标 3 点误差 0；相对位移可用 | ✅ `failures=0` | 同上 |
| 10 | 句柄长稳 | 4 条腿 ×100 轮，句柄不单调增长 | ✅ `failures=0`，drift=0 | 同上 |
| 11 | 信令 TLS 1.3 | ndjson + ws 全链路；错 pin/明文/降级被拒 | ✅ 全通过 | `signaling-tls.log` §7 |
| 12 | Go 测试套 | `go test ./...` 全 PASS | ✅ 7 个含测试包全 ok | `go-test.log` §7 |
| 13 | Android 真机基线 | Redmi K40 Gaming 接通；手机→主机 TCP + TLS 1.3 握手；探针 APK 构建/安装/启动 | ✅ adb 在线，Wi-Fi/reverse 双路径 TLS 1.3；`com.nycdesk.probe` 安装 Success、logcat `RESULT=OK proto=TLSv1.3` | `android-baseline.txt` §8 / `android-apk-install.txt` / [Android 基线](stage-p1-android-baseline.md) |

**一句话**：P1 已落地的传输、媒体、输入、信令四条链路都在真机上跑通；真机测试抓出并修复了 1 个单测无法暴露的 Winsock 死锁（§4）。DXGI 整屏路径仍因本机显示拓扑返回 `0x887A0004`，与 Stage C 报告一致，未伪造通过。Android 端除设备与网络/TLS 基线外，已用无 Gradle 构建链产出探针 APK 并在真机完成安装、启动与 TLS 1.3 自检；产品客户端全链路仍属 P2。

## 1. 环境（本次实测）

| 项 | 值 | 来源 |
|---|---|---|
| OS | Windows 11 企业版 `10.0.26200` | `Win32_OperatingSystem` |
| 会话 | `session_id=1`、`WinSta0\Default`、`desktop_is_input=true`、`remote_session=false`、**未锁屏**（`LogonUI` 计数 0） | `win_capture_probe --diagnose` / `query session` |
| 显示器 | 1 块，1920×1080，`system_dpi=96` | 同上 |
| GPU | NVIDIA RTX 4050 Laptop + AMD Radeon 780M + Todesk 虚拟显示适配器 | `Win32_VideoController` |
| 编译器 | `cl 19.44.35227`（MSVC 14.44.35207） | 构建日志 |
| SDK | Windows SDK `10.0.26100.0` | 构建日志 |

与 `reports/stage-c-gcad0-local.md` 的差异：Stage C 复测时工作站**锁屏**；本次为**解锁的控制台会话**，因此整屏捕获与输入注入首次具备有效判据。

## 2. 方法与执行说明

- 仓库的验收入口是 `tools/test/smoke-transport.sh` / `smoke-signaling-tls.sh`。本执行环境的 Git Bash **脚本模式**无法正常启动（`bash script.sh` 静默退出、无输出；`bash -c 'echo hi'` 可用），因此改用等价 PowerShell 编排，**驱动的是同一批真机产物**：
  - `build/win_media/nycdesk_host.exe` / `nycdesk_client.exe` / `win_capture_probe.exe`
  - `build/p1-hil/signaling-windows.exe` / `signtool.exe` / `devcert.exe`
- 未修改任何验收脚本，也没有用 mock 替换真实 socket/GPU/证书。
- 证据均为进程原始 JSON/日志，未手抄。

## 3. 构建门禁

```
cmake -S native/win_media -B build/win_media -G Ninja -DNYCDESK_WIN_MEDIA=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/win_media
```

结果：exit 0；构建日志 `warning` 命中 0 行；产出 3 个 exe。

## 4. 真机缺陷 #1：Winsock 阻塞 recv 导致 host/client 首拍死锁

**现象（修复前）**

- 首次 loopback：host 只输出 `port=xxxxx` 后停住；client **超过 120s 无任何输出**，即使 `--timeout-ms 15000`。
- 两个进程 CPU 均为 0，属于阻塞在系统调用，而非忙等。
- 由 `smoke-transport.sh` 触发时表现为脚本挂起，被当作超时任务终止。

**根因**

`socket_win.cpp` 的 `DialTcp` 在连接成功后把 socket 恢复为**阻塞模式**（`FIONBIO=0`）；而 `WinSocket::SetTimeout(0, ...)` 的契约是「0 = 非阻塞轮询」。原 `Recv` 在超时为 0 时**跳过 `select` 直接 `::recv`**，于是阻塞 socket 永久等待。host 在首个 `PollMessage`、client 在首轮 `Tick` 同时卡死。FakeSocket 单测不会阻塞，所以只有真机双进程能暴露。

**修复**

[`socket_win.cpp`](../native/win_media/socket_win.cpp#L118-L123)：`Recv` 一律先 `WaitReadable(handle_, recv_timeout_ms_)`，未就绪立即返回 `Status::Timeout`，与 `SetTimeout` 契约一致。

**回归**

- 修复后 1000 条消息 1020ms 完成，`timeouts=0`、`reconnects=0`；
- 超限反证正常拒收；
- host/client 均自然收尾（client_rc=0，host 输出 `done`）。

**残余风险（未在本次修复）**

`Send` 仍运行在阻塞 socket 上：若对端长时间不读导致发送缓冲区满，`send` 可能不受 `send_timeout` 约束地阻塞。本次 1000 条负载未触发；建议在 P1-10 长稳压测中补「对端不读」注入场景，再决定是否统一改为非阻塞 socket。

## 5. L3 真机 loopback 传输闭环

命令（等价于 `smoke-transport.sh 1000`）：

```
nycdesk_host.exe --listen 127.0.0.1:0 --print-port --echo-input --max-messages 1000
nycdesk_client.exe --host 127.0.0.1 --port <port> --count 1000 --timeout-ms 30000
```

结果：

```json
{"client":"done","sent":1000,"received":1000,"ordered":true,
 "rtt_us":{"p50":903,"p95":1064,"max":1158},"reconnects":0,"timeouts":0}
{"host":"done","handled":1000,"received":1000,"sent":1000,"reconnects":0}
```

- 总耗时 1020ms，吞吐约 980 msg/s；
- 判据（1000/1000、ordered、0 重连、0 超时）全部满足；
- 超限反证：`{"oversize":"rejected","limit":1048576,"probe":1048577}`。

## 6. L4 真机媒体与输入（RTX 4050 工作站，1920×1080）

| 路径 | 帧数 | fps | 非黑比 | 错误/超时 | 结论 |
|---|---|---|---|---|---|
| `wgc-display` | 30 | 50.06 | 0.9998 | 0/0 | ✅ 达标 |
| `gdi` | 30 | 71.00 | 0.9999 | 0/0 | ✅ 达标 |
| `dxgi` | 0 | — | — | `DuplicateOutput 0x887A0004` | ⛔ 环境不支持 |
| `wgc-window`（探针自建动画窗） | 30 | 28.20 | 0.9998 | 0/2 | ✅ 达标，`pattern_mismatch=0` |

补充说明：

- `dxgi` 失败点固定在 `DuplicateOutput`，与 Stage C 结论一致，属于本机显示拓扑（NVIDIA 单一输出 + Todesk 虚拟适配器）限制，不是本次改动引入。
- `wgc-window` 对静态 Notepad 窗口只有内容变化时才出帧（实测 30 帧 / 14.64fps / 非黑 0.9998），低于 20fps 判据；改用探针自建动画窗后 28.20fps 达标，且 43200 个采样点图案零错配。
- 输入自检：`(0,0)`、`(0.5,0.5)`、`(1,1)` 三点映射误差均为 0；相对位移 ±40 方向正确（系统指针加速未关，幅度不作等值断言）；`failures=0`。
- 句柄长稳：`wgc-display/init-shutdown`、`wgc-display/init-acquire-shutdown`、`wgc-window/init-acquire-shutdown`、`gdi/init-acquire-shutdown` 四条腿各 100 轮，5 个 block 的最低值持平（267–395），`drift=0`、`monotonic=false`、`failures=0`。
- BMP 证据：`capture/wgc-display.bmp`、`capture/gdi.bmp`、`capture/wgc-window.bmp`。

## 7. 信令：Go 测试 + TLS 1.3 真实握手

### 7.1 Go 测试套

`go test ./... -count=1`（`server/signaling`）：

```
ok  internal/app 1.231s
ok  internal/registry 0.511s
ok  internal/secure 5.855s
ok  internal/secure/devcert 0.686s
ok  internal/wire 1.359s
ok  test/e2e 3.261s
ok  test/qa 23.508s
```

### 7.2 TLS 1.3 真机握手与业务链

服务端：`signaling-windows.exe -listen 127.0.0.1:0 -tls-cert … -tls-key … -tls-min 1.3 -require-tls`，ndjson 与 ws 两种承载各跑一轮。

| 用例 | 结果 |
|---|---|
| 服务端启动打印 `tls=on min=1.3 pin=61e807d2` | ✅ |
| 每条连接日志 `tls_session … ver=1.3` | ✅ 全部 1.3，无降级 |
| register → lookup（有效配对码） | ✅ 返回设备与候选地址 |
| lookup 重放同一配对码 | ✅ `PAIR_CODE_INVALID`（一次性） |
| lookup 伪造配对码 `000000` | ✅ `PAIR_CODE_INVALID` |
| connect / candidate / ping / bye | ✅ 全部 exit 0 |
| 错误 SPKI pin | ✅ exit 3 + `TLS_PIN_MISMATCH`；服务端 `bad certificate` |
| 明文连接 TLS 端口 | ✅ exit 1 + `TLS_HANDSHAKE_FAILED: EOF`；服务端 `TLS_PLAINTEXT_REJECTED`（首字节 `0x7b`） |
| `-tls-min 1.2` 启动 | ✅ exit 2，明确拒绝降级 |
| ws 承载注册/查询/心跳/bye | ✅ 全部 exit 0，`ver=1.3` |

## 8. 未覆盖 / 明确阻塞

| 项 | 状态 | 原因 |
|---|---|---|
| P1-4 SRP 配对 | 未测 | 代码尚未实现 |
| P1-5 编码管线 | 未测 | 尚无 H.264 编码器，当前只到采集帧 |
| P1-6 会话内真实键鼠注入 | 部分 | 平台层 `SendInput` 已通过 `--selftest`；host/client 尚未暴露 `--input-selftest` 入口 |
| DXGI 整屏 | 阻塞 | 本机 `DuplicateOutput → 0x887A0004`，需换显示拓扑或支持 DXGI 的机器复验 |
| Win↔Win 双机 | 未测 | 本次只有单机 loopback；跨机需第二台已配对主机与网络条件 |
| P1-8 Flutter/Android 真机 | 部分 | 设备已接通（Redmi K40 Gaming / Android 13），USB/adb、手机→主机 TCP、TLS 1.3 基线通过；另用 `tools/hil/build_android_probe.ps1` 构建探针 APK 并在真机完成安装、启动、TLS 1.3 自检。`apps/android` 仍只有 README，**产品 APK 与客户端全链路留待 P2**。详见 [`stage-p1-android-baseline.md`](stage-p1-android-baseline.md) |
| P1-10 长稳压测 | 未测 | 本次为功能/HIL 验收；长稳与「对端不读」反证见 §4 残余风险 |

## 9. 证据索引

| 文件 | 内容 |
|---|---|
| `reports/evidence/p1-hil/transport.jsonl` | 1000 条闭环、超限反证的原始 JSON |
| `reports/evidence/p1-hil/signaling-tls.log` | ndjson/ws 两轮 TLS 1.3、错 pin、明文、降级拒绝、服务端日志 |
| `reports/evidence/p1-hil/capture-probe.log` | diagnose、三路径、窗口、selftest、handle-test 原始 JSON |
| `reports/evidence/p1-hil/go-test.log` | Go 测试套输出 |
| `reports/evidence/p1-hil/capture/*.bmp` | WGC 整屏 / GDI / WGC 窗口 实拍帧 |
| `reports/evidence/p1-hil/android-baseline.txt` | Android 设备基线、USB/adb、TCP 与 TLS 1.3 握手原始输出 |
| `reports/evidence/p1-hil/android-apk-install.txt` | 探针 APK 的 adb install / am start / logcat 与服务端 tls_session 原始记录 |
| `reports/evidence/p1-hil/android_tls_probe.go` | Android 侧 TLS 探针源码与构建说明 |
