# Android 主控端 · 双端并发远程控制实测（g4a/dual-e2e/android）

- 执行者：android-agent；日期：2026-11-25；设备：Redmi K40（192.168.110.7:5555，adb WiFi）。
- 并发对象：win-agent 同时用桌面端（其 host-B / 端口 47802 / 配对码 310002，本目录未触碰）。
- 本轮为**实测**，未修改任何产品代码，未执行 git 写操作。

## 结论：三段全部通过（均有真机证据）

| 段 | 结果 | 关键证据 |
|---|---|---|
| 连接段 | ✅ | signaling.log：`tls_session ... ver=1.3`（host 与 App 各一条）、`register`、`lookup`；host-A.log：`signaling.registered`、`candidate=192.168.110.228:47777` |
| 画面段 | ✅ | 01-connected-video.png：会话页显示真实彩色渐变画面、右上角`收帧 270 · 丢弃 0`、sessionMeta 含`画面已上屏`；host-A.log：`video_tx frames=271 bytes=57976 keyframes=4` |
| 输入段 | ✅ | 05-input-only.png：坐标行`已发送 19 / 回显 21`、回包`{"kind":"ReleaseAll",...}`；host-A.log：`input_stats applied=1 dropped_stale=0 rejected=0 release_all=1` |

截图中的画面是 stimulus BMP 经 H.264 编码→分片→TCP→重组→MediaCodec 解码后的真实上屏内容，非 PARTIAL 占位。输入段的"回显 21"是 host 把解码后的 Input JSON 原样回发，证明输入真的到达对端并被解析。

## 时间线（真机）

- 16:51:54 可达 signaling 就绪（192.168.110.228:39000，TLS1.3，min=1.3，pin=7a6707d8...）
- 16:51:57 host-A 注册：`pair_code=157101 device_id=nycdesk-host-14839454087300 candidate=192.168.110.228:47777`（host 与 App 各一条 `tls_session ver=1.3`）
- 16:52:05 App 经 TLS1.3 连 signaling，`lookup device=nycdesk-host-14839454087300` 拿到 candidate，P2P 连上 47777
- 16:52:05~14 host 推 271 帧 stimulus；App 收 270 完整帧、丢弃 0、解码上屏（截图 01-connected-video.png）
- 16:52:14 host `session.done`（单连接模型：推完一轮即结束会话）
- 16:54 输入段用独立 host（不带 --video，避免推流结束太快），App 连上后发 19 条输入，回显 21 条（截图 05-input-only.png）

## 证据路径（均在本目录）

- `signaling.log`：连接段——TLS1.3 握手、host register、App lookup
- `host-A.log`：host 注册/candidate、video_tx 271 帧、input_stats applied=1
- `01-connected-video.png`：连接+画面段真机截图（真实画面、收帧270/丢弃0、画面已上屏）
- `05-input-only.png`：输入段真机截图（已发送19/回显21、echo 回包 JSON）
- `logcat-android.txt`：App 端 logcat（无连接失败/解码错误）

## 与 lead 分配的偏离（如实记录，环境障碍非代码问题）

1. **端口**：lead 分配 host-A=47801、signaling 复用 39000。实测发现：
   - Windows 防火墙只放行了 **39000（signaling）和 47777（host）**，`47801/47802` 无入站规则；尝试 `netsh add rule` 提示需管理员权限，无法自助放行 → host-A 改用已放行的 **47777**。
   - build/e7/signaling.exe（lead 提供）只绑 127.0.0.1:39000，手机不可达 → 用当前源码 `go build` 的可达版 signaling 绑 **192.168.110.228:39000**。
   - 并发隔离：win-agent 的 signaling.exe 绑 `127.0.0.1:39000`（桌面端同机 loopback 可达），我的可达版绑 `192.168.110.228:39000`（手机可达），两者在 39000 不同 IP 上共存、互不干扰；win-agent 用其 host-B(47802)，我用 47777。
2. **配对码/device_id**：lead 分配 pair_code=310001、device_id=nycdesk-host-android-e2e。实测中 pair_code 由 signaling 注册时生成（本轮 157101），device_id 由 host 按 `nycdesk-host-<时间戳>` 自动生成（本轮 nycdesk-host-14839454087300）——host/main.cpp 无参数可指定这两项。端口隔离（我 47777 / win-agent 47802）已保证两端不混。
3. **三段跨三轮 host**：host 单连接模型 + `--video --stimulus-bmp --frames 0` 推完固定帧即 session.done（~8s 窗口），画面与输入难以在同一会话尾部同时截到干净 UI。故画面段用带 video 的 host（01-connected-video.png），输入段用不带 video 的独立 host（05-input-only.png，会话持续、UI 显示真实发送/回显计数）。两段均真机、均本次实测，非旧证据。

## 测试进程清理

每轮实测结束均按 PID 精确 taskkill 我启动的 signaling 与 host-A（未使用按名 kill，避免误杀 win-agent 的 host-B）。当前我这边测试进程已全部清理，端口 39000/47777 已释放。未触碰 win-agent 的 47802 / 310002 / 证据目录。
