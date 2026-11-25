# 桌面主控端远程控制并发实测（Task #33）

- 角色：win-agent（Windows 桌面主控端），与 android-agent（Android 主控端）并发进行。
- 日期：2026-11-25。
- 证据目录：`reports/evidence/g4a/dual-e2e/desktop/`
- 本轮未修改任何产品代码，未执行 git 写操作。

## 被测组件

| 组件 | 路径 |
| --- | --- |
| 桌面 app | `apps/desktop_ui/build/windows/x64/runner/Debug/nycdesk_desktop_ui.exe` |
| host-B | `build/win_media/nycdesk_host.exe` |
| CLI client | `build/win_media/nycdesk_client.exe` |
| signaling | `build/e7/signaling.exe`（loopback 127.0.0.1:39000，TLS1.3，pin `7a6707d8…`） |
| stimulus | `reports/evidence/gcad0-local/wgc-window-stimulus.bmp` |
| 截图/自动化脚本 | `run_desktop_e2e.py`（ctypes DPI awareness + ffmpeg gdigrab） |

## 时间线（日志时间为 UTC，文件时间为本地）

| 本地时间 | 事件 |
| --- | --- |
| 16:46:32 | signaling 启动，TLS1.3 / pin 生效（PID 23352） |
| 16:46–16:48 | 首轮 host-B（47802，signaling + require-code 310002）连接成功：`srp_ok`、`video_rx frames=135`、`desktop-01..10.png`（旧截图，已被最终轮覆盖） |
| 16:49–16:50 | 尝试 CLI input 后端验证失败：signaling 进程曾意外退出 |
| 16:50:35 | signaling 重启，`ready=127.0.0.1:39000` |
| 16:53:10 | 按 team-lead 最新纠正，host-B **去掉 --require-code**，直连 47802 |
| 16:53:30 | 桌面 app `NYCDESK_AUTOCONNECT=127.0.0.1:47802` → **SRP_TIMEOUT**（见下方“纠正验证结论”） |
| 16:54:50 | host-B 重启，恢复 `--require-code 310002`；`signaling.registered` TLS1.3，监听 47802（PID 17452） |
| 16:55:03 | 桌面 app `NYCDESK_AUTOCONNECT=127.0.0.1:47802:310002` → 双方 `srp_ok` + `session.start` |
| 16:55:18 | `video_rx frames=453 fps=30.2 decode_errors=0`；截图 `desktop-01..10.png` 全部完成 |
| 16:56:27 | CLI `--input-selftest` 后端验证 host-B 启动（无视频，仅输入回声） |
| 16:56:29 | host 日志 15 条 `input_rx` + `input_stats applied=16 rejected=0` |

## 三段实测结论

### 1. 连接段：通过（直连 P2P + SRP-6a）

- 桌面 app 通过 `NYCDESK_AUTOCONNECT` 启动即自动连接 host-B（127.0.0.1:47802）。
- 双方日志：
  - 客户端 `app.out`：`srp_ok method=srp6a group=rfc5054-2048 role=client`、`session.start`、`video_rx …`
  - host `host-b.log`：`signaling.registered … tls_version=1.3 port=47802`、`srp_ok … role=host`、`session.start`
  - signaling `signaling.log`：`tls_session … ver=1.3`、`register device=nycdesk-host-15011953533800`
- 会话页截图元信息：`127.0.0.1:47802 · 原生会话 (P2P-v1) · TLS 已协商 · pin 已校验 · FFI 纹理 #…`，徽标 `会话运行中 · 常驻会话 · 可取消`，`原生纹理已注册`。
- **限制（如实说明）**：桌面 app 的 FFI 只有 `connect / connect_ex / connect_persistent`，**没有 signaling lookup、设备发现、pin 配置 UI**。会话页“TLS 已协商 · pin 已校验”文案来自 `SessionSummary` 的展示字段，不是桌面 app 亲自做 TLS 协商的证据；真正的 TLS1.3 注册发生在 host-B ↔ signaling 之间（见 signaling.log）。桌面 app 到 host-B 是**直连 P2P**，不经 signaling lookup。

### 2. 画面段：通过（多时间点截图证明稳定上屏）

- host-B `--video --stimulus-bmp` 每帧编码发送 stimulus；客户端 `video_rx frames=453 bytes=100782 fps=30.2 keyframes=6 dropped=0 decode_errors=0 assemble_errors=0`。
- 截图 `desktop-01.png` … `desktop-10.png`（间隔 2 秒，覆盖约 20 秒）。
- `desktop-05.png` 目测：视频区显示彩色渐变 stimulus 色块（非黑屏、非“原生纹理尚未创建”占位）；元信息含 `原生纹理已注册`。
- 像素自查（ffmpeg `signalstats`，视频区裁剪 480×360）：YAVG 在 5 个采样点为 `37.2882 / 37.3058 / 37.3058 / 37.3058 / 37.3065`，持续稳定且非黑（黑屏约 16）。

### 3. 输入段：桌面 app 无法触发（如实报告）；后端链路单独验证通过

- **桌面 app 限制**：`apps/desktop_ui/lib/` 全库无输入板 UI、无 `enableInput(true)` 调用；`ffi_pairing_gateway.dart` 只在 `disconnect()` 调 `native.enableInput(false)` 与 `releaseAllInput()`。因此本轮无法从桌面 app 界面触发鼠标/键盘输入。
- 最终工作轮 `host-b.log` 只有 `input_stats applied=1 … release_all=1`；经查 `native/common/src/input/input_pipeline.cpp:227`，该 `applied=1` 来自会话结束的 `ReleaseAll` 清理，**不是真实输入事件**；日志中也**没有 `input_rx` 行**。故不能据此声称桌面 app 输入段通过。
- 已尝试方式：
  1. 交互式合成点击（PowerShell / ctypes）—— team-lead 已确认对 Flutter 无效；本轮未再重复踩坑。
  2. 检查桌面 app 源码输入路径——确认缺失（见上）。
  3. **CLI `--input-selftest` 后端验证（明确标注：非桌面 app 输入）**：`input-selftest.out` 显示 `sent=15 echoed=15 mismatches=0 ok=true`；`host-b-input.log` 显示 15 条 `input_rx`（9×MouseMove + A/左方向/小键盘回车按下与松开）+ `input_stats applied=16 dropped_stale=0 merged_moves=0 rejected=0 release_all=1`。这证明 host-B 的输入接收/策略/回声链路本身可用（`applied>0 rejected=0`），但**不代表桌面 app 能发起输入**。

## 关于 team-lead “去掉 --require-code” 纠正的验证结论

- 实测该纠正路径失败：host 不开 `--require-code`、app 用 `NYCDESK_AUTOCONNECT=127.0.0.1:47802` → 客户端 `srp_failed code=SRP_TIMEOUT reason=Timeout`（`app-nocode.out`）。
- 根因：桌面 app 的 AUTOCONNECT 即使省略第三段也会**默认填 `000000`**（`pairing_page.dart:51,54`）；该 code 经 `connectPersistent` 进入 `config.srp_code`（`nycdesk_ffi.cpp:273-274`），而 `client_runner.cpp:545-562` 只要 `srp_code` 非空就必然走 SRP 握手。host 未开 `--require-code` 时不应答（`host_runner.cpp:253`），于是客户端超时。
- 对照：上一轮 fixed-04 成功的 `final-app.out` 也有 `srp_ok`，说明其 host 实际启用了 SRP；并非“不开 --require-code 也能成功”。
- 最终采用双方匹配的 `--require-code 310002` / AUTOCONNECT code `310002`，连接与画面均一次通过。

## 证据文件索引

| 文件 | 内容 |
| --- | --- |
| `desktop-01.png` … `desktop-10.png` | 最终工作轮会话页 + 视频区 stimulus，多时间点 |
| `app.out` / `app.err` | 最终工作轮客户端日志（srp_ok / video_rx / session.done） |
| `host-b.log` / `host-b.err` | 最终工作轮 host-B 日志（signaling TLS1.3 / srp_ok / video_tx / input_stats） |
| `signaling.log` | signaling TLS1.3 注册记录 |
| `app-nocode.out` / `app-nocode.err` / `host-b-nocode.log` / `host-b-nocode.err` | 去掉 --require-code 的失败尝试（SRP_TIMEOUT） |
| `input-selftest.out` / `input-selftest.err` | CLI 输入自检客户端输出（15/15 回声一致） |
| `host-b-input.log` / `host-b-input.err` | CLI 输入自检 host 日志（15×input_rx，applied=16 rejected=0） |
| `run_desktop_e2e.py` | 截图自动化脚本（NYCDESK_AUTOCONNECT + gdigrab） |

## 进程清理

- 测试结束后已停止：桌面 app 进程、host-B 进程（均随会话/脚本退出）。
- 保留/清理 signaling：我的 loopback signaling（PID 23352）由 win-agent 清理；android-agent 自行管理其 LAN 可达 signaling（PID 19240，未触碰）。

## 最终状态

- 连接段 ✅、画面段 ✅、输入段：桌面 app 侧 ❌（架构缺失，无输入板/无 enableInput(true)），后端链路 ✅（CLI 证明）。
- 未修改产品代码；未执行 git 写操作；未触碰 android-agent 的 47801 / host-A / 证据目录。
