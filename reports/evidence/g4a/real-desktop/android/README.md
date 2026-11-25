# Android 主控端 · 显示【真实桌面图像】真机实测（g4a/real-desktop/android）

- 执行者：android-agent；日期：2026-11-25；设备：Redmi K40（192.168.110.7:5555，adb WiFi）。
- 本轮为**配置切换 + 真机实测**：**未改任何产品代码**（手机端无需改——grep 已确认 apps/android 下无 stimulus/bmp 字样，MediaCodec 解码任意 H.264 帧），未执行 git 写操作，未碰 win-agent 或 lead 的 local-probe 证据目录。
- 用户要求：手机连接被控端后实时显示**真实桌面图像**，并证伪"静态图 / 截图转发"。

## 结论：真实桌面已上屏，且证明为实时流（非静态图 / 非截图转发）

| 项 | 结果 | 硬证据 |
|---|---|---|
| 真实桌面捕获 | ✅ | host-final.log：`capture_level=gdi capture_degraded=0 encoder=mf_software`（非 none） |
| 手机显示真实桌面 | ✅ | final-A/B/C.png：可辨认真实 Windows 桌面——文档/邮件应用窗口（中文正文、工具栏）、任务栏（开始按钮、应用图标、系统托盘），以及 lead 的动态窗口「NYCDesk 安装辅助验证 - LIVE」 |
| 非 stimulus 模拟图 | ✅ | 真实桌面轮 bytes/frame≈22153 B（host-final.log 2909307/136），stimulus 轮仅≈213 B（57976/271），相差约 **104 倍**；画面内容也不是红/绿/蓝色块 NYC 渐变 |
| 动态实时性（强制项） | ✅ | final-A→B→C 三张全在活会话内、无断连：时间戳 17:19:32→34→36（+2s）、动态窗口帧计数 049963→050214→050473（每张+250）、收帧 40→70→100 |

## 真实链路（证伪"截图转发"）

```
host: GDI 连续抓取真实桌面 (capture_level=gdi)
  → MF H.264 编码 (encoder=mf_software)
  → 20B 媒体头分片
  → P2P TCP ([u32 LE][payload] framing，与 JSON echo 混流，首字节 0x02 判别)
  → Android MediaCodec 解码 (video/avc)
  → SurfaceView 上屏
```

手机收到的每一帧都是 host 实时抓取并编码后经 P2P 发来的，不是任何形式的截图转发。lead 落盘的 `real-frame.bmp` 与 ffmpeg gdigrab 截图只是**取证手段**，不参与画面传输。

## 动态实时性证明（核心证据）

lead 在桌面侧启动持续刷新的动态窗口「NYCDesk 安装辅助验证 - LIVE」（秒级时间戳 + 递增帧计数 + 红点）。我在手机连上并确认收到真实桌面帧后通知 lead 保持刷新，随后在该动态内容变化期间连续截取 3 张手机截图（均在同一活会话内、底部无"回环读取中断"）。

| 截图 | 截图时刻(本机) | 动态窗口时间戳 | 动态窗口帧计数 | App 右上角收帧 | 断连提示 |
|---|---|---|---|---|---|
| final-A.png | 17:19:33 | 17:19:32 | 049963 | 40 · 丢弃 0 | 无 |
| final-B.png | 17:19:35 | 17:19:34 | 050214 | 70 · 丢弃 0 | 无 |
| final-C.png | 17:19:36 | 17:19:36 | 050473 | 100 · 丢弃 0 | 无 |

- 三张时间戳逐张 +2 秒、帧计数单调递增（+251/+259）、收帧单调递增（+30/+30）——证明画面在**实时刷新**，绝非一张静态图反复显示。
- 对应 host 日志：`host-final.log` 会话期间 `capture_level=gdi`，会话结束 `video_tx frames=136 bytes=2909307 keyframes=10`（session.done 09:19:38.598Z ≈ 本机 17:19:38，晚于 final-C 的 17:19:36，即三张截图均在会话存活期内）。
- 另一轮 dyn-A/B/C.png（17:18:08/10/12）同样展示递增动态（时间戳 08→10→12、帧计数 037781→038194→038490、收帧 60→100→130），其中 C 恰逢会话结束边界（底部有断连提示）；final 轮为无瑕疵版，全部在活会话内。

## 与 stimulus 轮的对比

| 维度 | stimulus 轮（dual-e2e/android） | 本轮真实桌面 |
|---|---|---|
| 画面源 | `--stimulus-bmp` 固定测试图 | GDI 实时桌面（`--capture gdi`） |
| host capture_level | none | **gdi**（degraded=0） |
| video_tx | frames=271 bytes=57976 | frames=136 bytes=2909307 |
| bytes/frame | ≈213 B（色块压缩极小） | ≈22153 B（真实桌面细节丰富） |
| 画面内容 | 红/绿/蓝色块 + NYC + 渐变 | 真实窗口/文字/任务栏 + 动态时间戳窗口 |
| 动态性 | 静态图反复喂 | 时间戳/帧计数逐秒递增 |

## 连接与会话时间线（final 轮）

- 17:15:55 signaling 就绪（可达版绑 192.168.110.228:39000，TLS1.3，min=1.3，pin=7a6707d8...）
- 17:19:07 host 注册：`pair_code=047632 device_id=nycdesk-host-16469716446600 candidate=192.168.110.228:47777`，`capture_level=gdi`
- 17:19:29 App 连 signaling：`tls_session ... ver=1.3` → `lookup device=nycdesk-host-16469716446600` → P2P 连 47777
- 17:19:33/35/36 活会话内连截 final-A/B/C，动态窗口逐张刷新
- 17:19:38 host `session.done`（单连接模型：一条会话结束 host 即退出）

## 证据路径（均在本目录）

- `final-A.png`/`final-B.png`/`final-C.png`：**主证据**——活会话内动态三连截，证明真实桌面 + 实时刷新
- `host-final.log`：final 轮 host 日志——capture_level=gdi、video_tx frames=136 bytes=2909307、session.done
- `dyn-A.png`/`dyn-B.png`/`dyn-C.png`：补充动态三连截（C 在会话结束边界）
- `host.log`：dyn 轮 host 日志——capture_level=gdi、video_tx frames=136 bytes=3012840
- `01-connected-desktop-A.png`：首次连上真实桌面（17:16:43 动态窗口，收帧 70）
- `signaling.log`：signaling TLS1.3 握手、host register、App lookup
- `logcat-android.txt`：App 端 logcat（无解码错误）
- 过程截图 `00-connect-page.png`/`00b-filled.png`/`00c-addr-filled.png`/`00d-ready.png`/`02-connected-desktop-B.png`/`dyn-01.png`：调试轨迹（含"地址框需真实填入""会话结束画面定格"现象），非主证据

## 环境说明与测试进程清理

- 信令可达版绑 `192.168.110.228:39000`（手机可达），host 绑已放行的 `47777`（未用 47801——防火墙需管理员权限放行）；host 不加 `--require-code`（Android 信令路径配对码只做 lookup）、不加 `--stimulus-bmp`（走真实 GDI 捕获）、`--frames 0`（持续发）。
- 配对码/device_id 由 signaling/host 自动生成（host 无参数指定）。
- 会话为单连接模型，约 9 秒后 `session.done` 是 host 正常退出，非故障；动态三连截已在该窗口内完成。
- host 每轮会话结束自动退出；我启动的 signaling（PID 28808）在收尾时按 PID 精确清理，未使用按名 kill，未触碰 win-agent 进程/端口/证据目录。
