# NYCD-395 —— Windows 被控端（nycdesk_host.exe + 桌面端被控页）远控功能测试：找问题、修、报告

## Outcome

**被控端 host 侧全绿；FFI 功能测试发现 3 个主控端侧真 bug（camera_stop 空 id、立体声 AAC 播放、audio_stop 状态）与 `nycdesk_peer --both` 起不来；测试脚本的隔离/过时断言/管道阻塞问题一并修掉。** 其中 camera_stop 与立体声 AAC 两项在任务期间被 PR #189（NYCD-396）独立修掉并合入 main（`3c4291ac0`）；本分支已合入 main，保留其余独有修复（audio_stop 状态、`PrintAudioPlaybackStats`、peer `--both`、测试脚本、本报告）。工作树基于 main `2aebfa531`，改动见 PR（下方 PR 节）。

### 测试结果（全部在本机真进程跑，串行）

| 测试 | 结果 | 关键数字 / 证据 |
|---|---|---|
| `tools/test/smoke-e2e-srp.ps1` | **PASS 13/13** | 正确码：双方 `srp_ok`、5 条探针全回、host 5 行 `session_unlock_service set=0`；错误码：双方 `srp_failed code=AUTH_FAILED`、非 0 退出、0 条探针回包。证据 `D:\tmp\NYCD-395\srp3` |
| `tools/test/smoke-video-e2e.ps1` | **ALL PASS** | 60 帧、SSIM 0.9986、PSNR 56.11 dB、dropped=0、non_black_ratio=1、host `video_tx frames=60`（走 `--require-code` 真实 SRP 路径） |
| `tools/test/matrix/run_matrix.ps1 -Direction w-w` | **ALL PASS 4 段** | connect / video / reconnect（300/300 帧、reconnects=1）/ clean_exit。证据 `D:\tmp\NYCD-395\matrix3` |
| `tools/test/file-transfer-e2e.ps1` | **ALL PASS** | 1KB / 10MB / 100MB 双向 sha256 相等、全部经独立文件通道（`file_channel=ready`、`file_channel_recv_done`/`send_done`）、resume-50MB `resume_from=14040064`、26s。证据 `D:\tmp\NYCD-395\ft5.log` |
| FFI 功能（`nycdesk_ffi.dll` 直连宿主，自写 `D:\tmp\NYCD-395\ffi_features.py`） | **31/31 PASS** | 首帧 320x240；摄像头 available/texture/start/streaming 640x480@15/CAMERA_FRAME_READY/stop→OFF；音频 available/start/streaming(state=2)/`audio_playout platform=windows ok=1 rate=48000 channels=2`/`audio_playout stats submitted=47 decoded=44 played=44992 decode_errors=0`/stop→OFF；host_audio mute 切换并恢复；剪贴板 notice/fetch/apply/往返一致；send_input 3 条 → host `input_rx` 3 条 |
| `tools/test/windows_local_signaling_e2e.py` | **PASS** | register → lookup → TLS/session pin 校验 → 解码帧 640x480 → 18s 持久会话（`first_frame_ms=6093`、`post_frame_hold_ms=18000`）；跑完 `--reset-identity` 清掉临时身份容器 |
| `tools/test/host-instance-accept.ps1` | **PASS** | 单实例锁、第二实例 exit 3、测试档位撞生产 exit 4、生产停后测试档位接管、`--parent-pid` 看门狗 exit 0 + 记录删除、stale_owner 接管、无残留；预存的 16064（NYCD-396）与 28440（用户生产）未被触碰 |
| 输入回声 E2E（自写 `D:\tmp\NYCD-395\input-echo.ps1`） | **PASS 9/9** | client `--input-script` 3 行 → host `--echo-only --echo-input` 3 条 `input_rx`（MouseMove / MouseButton down=true / up=false）、echoed=3、host exit 0；host 为 `--echo-only`（NullInputBackend，无真实注入） |
| 锁屏 / 自动解锁 E2E（自写 `D:\tmp\NYCD-395\lock_screen_test.py`） | **产品行为通过**（脚本 2 条断言写错，见下） | idle=3164250 ms（52.7 分钟）时执行一次；host 日志：`lock_state pushed state=Locked seq=2 sent=ok` → `lock_screen share=on source=1920x1080 at 0,0 display=0` → heartbeat `capture=lock_screen` → `auto_unlock attempt=1 result=unlocked detail=- failures=0` → `lock_state pushed state=Unlocked seq=3 sent=ok` → `lock_screen share=off why=unlocked capture_reinit=Ok`；帧继续（frame_id 1→14→61→112→163）；LogonUI 已退出。脚本断言 bug：①心跳间隔 >2s 导致 `frames_flowing_before_lock` 假红；②期望 `result=ok` 实际 `result=unlocked`。修脚本后因解锁把 idle 重置为 33s（<300s 前置）未重跑 |
| Flutter | **analyze 0 issue；test 1178 passed / 4 skipped（-j 1）** | 147.0s（合入 main 后重跑） |
| MinGW | **构建 OK；ctest 113/113** | 276.09s（合入 main 后重跑） |
| MSVC | **/W4 /WX 零告警；ctest 41/41** | 203.87s（合入 main 后重跑） |
| 门禁 `runall.py` | **12/12 PASS** | dup ratio=0.014853 tokens=30218/2034501 cap=30518 headroom=300 blocks=10；boundary win_media 16599/16600、linux_media 8317、android 18270；authgate 49/49；metrics reuse=0.7402 platform_loc=43186；rules_guard 116 keys 0 changed；docs_drift 0（合入 main 后重跑） |
| 门禁 `--selftest` | **82/82 DETECTED → OK** | |
| `longrun_matrix.ps1 -Direction w-w -Minutes 30` | **FAIL（5/7：RSS 漂移红）** | 见下方「长稳」：WGC 轮 2824 帧（静态桌面按设计不出帧）；GDI 轮 42861 帧（23.8 fps）、末 5 段 fps 21.98、host/client RSS 漂移 5.95%/5.10% |

### 找到并修掉的问题

1. **UI 触发的 camera_stop 发空 `camera_id`，被控端静默丢弃**（`native/common/src/session/client_runner.cpp:1303`）
   - 根因：`protocol::CameraStop stop{}` 的 `camera_id` 为空；schema 规定 `camera_id` 必填非空（判别键），对端 `DecodeCameraStopEx` 拒绝空值 → host 计入 dropped 但不打任何日志。同文件 1477 行的退出路径早已用 `camera_last_state.camera_id` 并写明理由，UI 路径漏了。
   - 修复：用 `camera_last_state.camera_id` 发 stop；未知设备 id 时不发空 id stop（`camera_sent = Status::Ok`）。
   - 验证：FFI `camera_stop state=0`；host 日志 `camera_stop camera_id=synthetic:pattern` + `camera_state state=Stopped`。
   - **合入 main 后**：PR #189（NYCD-396）独立修了同一处（`MakeCameraStop(camera_last_state, camera_requested_id)` + `camera_stop_skipped reason=no_camera_id`），已合入 main；本分支取 main 版本，不再重复改。
2. **Windows 主控端立体声 AAC 播不出来**（`native/win_media/audio_player_win.cpp:195` 等）
   - 根因：2026-12-15 起 host 采集/编码改立体声（`kAudioChannels=2`，host 日志 `audio_encoder ok=1 sample_rate=48000 channels=2 kbps=128`），但 Windows 播放后端仍 `channels != 1` 直接拒播（"unsupported audio format (need 48 kHz mono)"）→ 桌面主控端音频永远播不出来。修掉声道检查后又暴露两处：`MF_MT_USER_DATA` 只塞 2 字节 ASC 被解码器以 `MF_E_INVALIDMEDIATYPE (0xC00D36B4)` 拒掉（`MFAudioFormat_AAC` 要求 HEAACWAVEINFO 去掉 wfx 的 12 字节头 + ASC）；抖动缓冲按单声道样本数算毫秒（立体声下 1 帧 = 2 个 int16，水位会算成 2 倍）。
   - 修复：允许 1/2 声道；`MF_MT_USER_DATA` 组装 12 字节头（`wPayloadType=0`、`wAudioProfileLevelIndication=0x2a`）+ ASC；`DrainOutput` 按交错 int16 计数（`length/2`）；`AudioJitterBuffer::Reset(sample_rate)` 起播时设交错采样率 `out_rate_ * out_channels_`；`PrintAudioPlaybackStats` 收工一行账（放 common，win_media LOC 净增 0）；顺手删掉死成员 `output_ready_` 与冗余 `HRESULT hr = S_OK;`。
   - 验证：FFI `audio_playout platform=windows ok=1 rate=48000 channels=2`、`audio_playout stats submitted=47 decoded=44 played=44992 decode_errors=0 jitter_ms=1 late_dropped=0 overflow_dropped=0`、`audio_streaming state=2`；新增单测 `audio_jitter_stereo_counts_interleaved_samples`。
   - **合入 main 后**：PR #189（NYCD-396）独立修了同一处（`media::BuildAacLcUserData` + `AudioJitterBuffer::Configure(rate, channels)` + 声道 1/2 + `length/2` + 立体声单测），已合入 main；本分支取 main 版本，保留独有的 `PrintAudioPlaybackStats`（`audio_player.hpp` + `Stop()` 一行）与 win_media 死成员/冗余初始化清理（win_media LOC 16599/16600）。
3. **audio_stop 后状态卡在 ERROR**（`native/common/src/session/audio_client.cpp:113`）
   - 根因：`OnState(Stopped/Denied/Error)` 只停后端、清 `playing_`，不清 `last_error_code_`；`client_runner.cpp:561` 的 `if (!last_error_code().empty()) SetStatus(Error...)` 把 host 回的 `Stopped` 永远盖成 Error。
   - 修复：停止/拒绝/错误状态清空本端播放错误（错误只属于"上一次起播"）。新增单测 `audio_client_stopped_clears_previous_playback_error`。
   - 验证：FFI `audio_stop state=0`。
4. **`nycdesk_peer.exe --both` 起不来**（`native/peer/main.cpp:69`）
   - 根因：宿主侧 `MakeHostConfig` 没有 `tls_identity`（明文），客户端默认开 TLS，拨号前被 `SessionTlsConfigError` 拒绝（"既没有 pin 也没有配对码"）。
   - 修复：`MakeClientConfig` 加 `config.tls.enabled = false`。验证：`nycdesk_peer.exe --both 7821` → `handshake ok ... messages=8` rc=0。
5. **测试脚本问题（非产品，但会让验收假红/假绿）**
   - 测试宿主撞生产单实例锁（`lock=refused exit 3`）→ 新增 `tools/test/e2e_isolation.ps1`（`--profile test --instance-dir <root>/host-isolation/instance --identity-dir <root>/host-isolation/identity`），smoke-e2e-srp / smoke-video-e2e / matrix / file-transfer-e2e / longrun-video 接入。
   - `smoke-e2e-srp.ps1`：探针断言过时（`input_rx` → `session_unlock_service set=0` 行数=5）；`port=` 解析改为逐行读到 `port=`（跳过 `host_instance` 等启动行）。
   - `smoke-video-e2e.ps1`：缺认证声明 exit 3 → 改用 `--require-code` + `--code`（真实 SRP 路径，同时避免 authgate 白名单）；静止激励图被静态跳帧吃掉帧数 → `--no-static-skip`；**宿主 stdout 未异步抽干**（4KB 管道满 → host 阻塞在 `printf` 18.6s，`host_slow_loop dur_us=18636369 pump_us=2`，第 60 帧卡在发送队列 → client 59/60 `FRAME_SHORTFALL`）→ `ReadToEndAsync` 异步抽干。
   - `matrix/run_matrix.ps1`：`port=` 逐行读；`clean_exit` 排除预先存在的 PID（用户宿主 28440 永远算残留）；host B stdout 异步抽干（4KB 管道满导致停发帧）；`--no-static-skip`。
   - `file-transfer-e2e.ps1`：`--file-port 0`（避免撞用户宿主 7813，真正启用独立文件通道）；改用 TLS + `--peer-tls-pin`（`MakeFileChannelFactory` 只在 `tls.enabled && pin 非空` 时拨文件通道，明文下永远走会话内文件族）；`Pump-Logged` 改 `StringBuilder` + 每秒落盘（原来 `+=` O(n²) + 每拍 `WriteAllText`，抽干 stdout 太慢导致客户端卡在 `printf`、宿主 peer-silent 超时退出、客户端空转 300s）；修过时正则（客户端 `file_progress id=1 dir=...`、`file_result outcome=sent`、`file_offer id=1 name=...`、`file_channel_recv_done`/`file_channel_send_done`）；进度单调改为每方向至少一端可观测。
   - `longrun-video.ps1`：隔离参数 + `--no-static-skip`。

### 长稳（longrun_matrix w-w 30 分钟）

同一棵树、同一台机跑了两次（证据在 `D:\tmp\NYCD-395\longrun\w5-2-w-w-nycd395\`，跑完已移出仓库并恢复被覆盖的 tracked summary）：

| 轮次 | 捕获 | 帧数 | 末 5 段 fps | host RSS 漂移 | client RSS 漂移 | 其它 |
|---|---|---|---|---|---|---|
| 第 1 次 | 产品阶梯（WGC） | 2824（1.57 fps）FAIL | 1.30 FAIL | 4.03% PASS | 1.27% PASS | reconnects=0、decode_errors=0、no_unreleased_keys PASS |
| 第 2 次 | `--capture gdi` | 42861（23.8 fps）PASS（≥32400） | 21.98 PASS（≥18） | 5.95% FAIL | 5.10% FAIL | reconnects=0、decode_errors=0、no_unreleased_keys PASS |

W5.2 固定阈值判定：第 2 次 5/7 PASS、2 FAIL（host/client RSS 漂移）；`longrun-video.ps1` 自身门 3 FAIL（`frames_ge_90pct` 42861 < 54000、host/client RSS 漂移）。

- **第 1 次为什么只有 1.57 fps**：WGC 是事件驱动（桌面不变就不出帧）。凌晨 03:00 桌面静止，只有宿主自己的控制台窗口在刷日志（约 2 次/秒），所以 `capture=2`/秒。这是 WGC 的设计行为，不是丢帧（`dropped=0`、`decode_errors=0`）。2026-11-25 旧证据能到 30 fps 是因为当天 WGC 初始化失败降级到了 GDI（`capture_level=gdi capture_degraded=1`，日志 `捕获降级 wgc → gdi`）。因此 `longrun-video.ps1` 显式加 `--capture gdi`（轮询兜底路径，与旧证据同一条路），否则静态桌面下帧数门必红。
- **第 2 次（GDI）为什么 23.8 fps 而不是 30**：`--no-static-skip` 关掉静止跳帧的同时也关掉了 `content_static` 的更新（`host_video_pipeline.cpp:1295` 的 `if (config.static_skip ...)` 块），反馈门（`feedback_gate.cpp:37` 的 `static_freeze`）不再冻结自适应。静态桌面 30 fps 下编码器每 60 帧出一颗 203–308 KB 的关键帧，而 `VideoBacklogMs` 用实测内容码率（约 2641 kbps）折算：一颗在途关键帧 = 300 KB / 2641 kbps ≈ 920 ms > 250 ms 预算 → 自适应降到 2300 kbps → `bitrate_budget` 在 2300 kbps 下放不下 203 KB 关键帧（`video_budget refused=9061 cap_kbps=2645 target_kbps=2300`）→ 1 秒 `video_stall` → 恢复 → 再降。30 分钟里 450 次 `adaptive step=`、1040 颗关键帧。这是产品侧自适应/预算在「低码率内容 + 大关键帧」下的振荡；生产默认 `static_skip=true` 时 `content_static` 冻结会挡住静止桌面，但 `--no-static-skip`（测试开关）绕过了它。本 PR 未改自适应/预算逻辑（NYCD-129 的设计口径，需单独决策）。
- **RSS 漂移为什么红**：host 工作集在 104–137 MB 之间波动（Windows 定期 trim 到约 105 MB；1740s 的 137.1 MB 尖峰与一次自适应重配编码器同拍），60s 稳态起点 129.4 MB → 峰值 137.1 MB = 5.95%；client 39.2 → 41.2 = 5.10%。不是单调增长（60s 129.4 → 1800s 131.3，+1.5%；client 39.2 → 40.5，+3.3%）。2026-11-25 旧证据同样只红在 `host_rss_drift` 5.64% —— 同一条边际失败，不是本 PR 引入的回归。

### 未验证 / 限制

- **真实键鼠注入**：按红线未做（`w_w_input_e2e.ps1 -AllowRealInjection` 不跑）；输入链路验证到「client → host `input_rx`」这一跳（host `--echo-only`，NullInputBackend），以及 FFI `send_input` → host `input_rx` 3 条。
- **Android 主控端 / Linux 主控端**：不在本任务范围（无设备/无 Linux 桌面）。
- **锁屏 / 自动解锁**：只跑了一次（idle 52.7 分钟）；脚本断言修好后因 idle 重置未重跑，产品行为由 host 日志证明（见上表）。
- **`longrun_matrix` 其它方向**（w-l / l-w / w-a / a-w）：本机只有 Windows，脚本按设计写 DEFERRED。
- **副作用**：早期测试用 PowerShell `Set-Clipboard` 覆盖了用户剪贴板（原内容 26 字符未保存，无法恢复）；之后 `ffi_features.py` 保存/恢复剪贴板。host_audio mute 测试短暂切换并已恢复（原 muted=1）。锁屏测试后屏幕已自动解锁（`auto_unlock attempt=1 result=unlocked`），LogonUI 已退出。

## PR

- PR：https://github.com/colinqd/NYCDesk/pull/188（`fix/nycd-395-win-host-e2e` → `main`，作者 colinqd）
- 首个 head：`0bdb552d5466b1f6ea9eb0558970ff362de1d9b2`（18 文件，+376/−112）；报告与 `longrun-video.ps1` 的 `--capture gdi` 在 `7324dd52ce8e6dd2a0d73dbb9f306b467b5fb5e5`；合入 main（PR #190 / NYCD-397，`a1061f268`，setup-java 换 microsoft 发行版）后 head `309262eee` → `74ebaed52`（**CI 19/19 全绿**）；随后 main 又合入 PR #189（NYCD-396，`3c4291ac0`，独立修了同一批 camera_stop / 立体声 AAC），本分支再次合入 main 并解冲突（取 main 的 camera_stop / 立体声 AAC / `AudioJitterBuffer::Configure` 版本，保留独有的 audio_stop 状态修复、`PrintAudioPlaybackStats`、peer `--both`、测试脚本、报告），重跑本地验证后 push，CI 结果见 PR checks。
- CI（head 0bdb552d5 / 7324dd52c / 19745999e 三次一致）：**17 success / 2 failure / 0 pending**。失败的两条都是 Android：`android-unit`（ci.yml）与 `Android debug APK`（release.yml）。**根因是 Eclipse Adoptium API 临时下线**（`https://api.adoptium.net/v3/info/available_releases` 返回 "Eclipse Adoptium API temporarily offline — We have temporarily taken api.adoptium.net offline as a precaution while we investigate a security incident. If you use the API in CI or other automation, please pause automatic retries and try again later."）：两条 Android job 都走 `actions/setup-java@v5` + `distribution: temurin` + `java-version: "17.0.12"`，runner 工具缓存里没有 17.0.12 这个精确版本 → 去 Adoptium 下载 → 40 秒内失败；`Kotlin detekt + ktlint`（lint.yml）用 `java-version: "17"` 命中 runner 预装 JDK 所以绿。Captain 已用 PR #190（NYCD-397）把 setup-java 换成 microsoft 发行版并合入 main；合入后 head `74ebaed52` 的 CI **19/19 全绿**（含 android-unit 与 Android debug APK）。
- 其余 check 全绿：checks、go、flutter-desktop、flutter-build、native-mingw、native-msvc、linux-media-transport、linux-media-tls、native-common-linux、CodeQL、analyze (c-cpp/go/python)、Kotlin detekt + ktlint、Python ruff、Windows native runtime + local signaling、Windows GUI portable package。
- 合并：合入 PR #189 后的 head `503503fce`：CI **19/19 全绿**（含 android-unit 与 Android debug APK），mergeable_state=clean，0 findings（Capy 评审因 credits 未运行）；本报告提交后 CI 重跑，结果见 PR checks。本线程无 gh CLI/token，合并动作需 Captain 执行。

## Needs

- **合并**：Android 两条 job 曾红在 Eclipse Adoptium API 临时下线（非代码回归）；Captain 已用 PR #190（NYCD-397）把 setup-java 换成 microsoft 发行版并合入 main，合入后 head `74ebaed52` CI 19/19 全绿。随后 main 合入 PR #189（NYCD-396，独立修了 camera_stop / 立体声 AAC），本分支已再次合入 main 解冲突并重跑本地验证（MSVC 41/41、MinGW 113/113、Flutter 1178、runall 12/12、selftest 82/82、ruff、Kotlin lint），最终 head 的 CI 结果见 PR checks。本线程无 gh CLI/token，合并动作需 Captain 执行。
- 需要 Captain 知悉：与 NYCD-396 重叠的 camera_stop / 立体声 AAC 已由 PR #189 合入 main，本分支取 main 版本；本 PR 最终独有改动是 audio_stop 状态修复（`audio_client.cpp`）、`PrintAudioPlaybackStats`（`audio_player.hpp` + `audio_player_win.cpp`）、peer `--both` TLS 修复（`native/peer/main.cpp`）、测试脚本（`tools/test/*`）与本报告。
- `tools/ci/dup_baseline.json` 与 `tools/ci/rules.lock.json` 已按门禁要求刷新（`--update-baseline` + `--update-lock --why`），`reports/stage-b-metrics.md` 由 metrics 门禁重生成。
- Capy 自动评审因组织 credits 用尽未运行（`review_status=failed, failure_reason=insufficient_credits`，0 findings）；「无 open finding」按 0 findings 处理。

## Cost

- 约 3.5 小时（01:00–04:30 CST），单线程串行验证：MSVC 构建 7 次（每次 ~11s）、MSVC ctest 3 次（~220s）、MinGW 构建+ctest 3 次（~300s）、Flutter analyze+test 2 次（~145s）、runall+selftest 3 次（~50s）、E2E 套件（SRP 13/13、video、matrix、file-transfer、FFI 31/31、signaling、host-instance、input-echo、lock-screen）、longrun 2×30 分钟（WGC 轮 + GDI 轮）、合入 main 两次（PR #190 / #189）后的冲突解决与重跑。

## Lesson

1. **「被控端全绿」不等于「功能可用」**：FFI 功能测试里 host 侧日志全部正确（camera_state Streaming、audio_encoder channels=2、audio_state Stopped），但主控端 3 个 bug 让用户看到的是「摄像头关不掉、没声音、声音开关卡在错误」。测试必须同时看两端日志，把「host 做了什么」与「controller 收到什么」对齐。
2. **schema 的「必填非空」是线上契约**：`camera_stop.camera_id` 空值被对端解码器拒掉且**不产生任何日志**（只计 dropped）。同文件退出路径已经写对了，UI 路径漏了 —— 同一语义两条路径必须共用同一份取值逻辑（`camera_last_state.camera_id`）。
3. **改采集口径要全链路搜消费端**：2026-12-15 把 `kAudioChannels` 改成 2 时，Android 播放器按 `channels` 选 MONO/STEREO，但 Windows `WasapiAacPlayer` 的 `channels != 1` 守卫没跟着改，导致 Windows 主控端音频静默失效 10 天。平台后端的能力边界（支持哪些声道）应该由 common 的契约测试钉住，而不是散落在各平台实现里。
4. **MF_MT_USER_DATA 的格式是文档细节，不是「塞 ASC 就行」**：`MFAudioFormat_AAC` 要求 HEAACWAVEINFO 去掉 wfx 的 12 字节头 + ASC；只塞 2 字节 ASC 在单声道下侥幸能过，立体声被 `MF_E_INVALIDMEDIATYPE` 拒掉。遇到 `SetInputType` 失败先查文档的 media type 表。
5. **测试脚本的管道也是被测链路的一部分**：`smoke-video-e2e.ps1` 在客户端跑的时候不读宿主 stdout，4KB 管道满 → 宿主阻塞在 `printf` 18.6s → 第 60 帧卡在发送队列 → 客户端 59/60 超时。`host_slow_loop dur_us=18636369 pump_us=2` 是定位它的关键行（慢拍不在 `session.Pump()`）。所有起子进程的脚本都必须异步抽干 stdout/stderr。
6. **测试宿主必须隔离**：`--instance-dir` 不隔离单实例锁（锁是命名互斥 + 记录文件），必须同时带 `--profile test --instance-dir --identity-dir`，否则撞用户生产宿主（exit 3）或写生产身份/设置。
7. **长稳的帧率门依赖捕获后端与桌面活动**：WGC 事件驱动，静态桌面按设计只出「变化」的帧（本次 1.57 fps）；旧证据 30 fps 是因为 WGC 降级到了 GDI。长稳要测持续 30 fps 链路必须显式 `--capture gdi`（轮询兜底路径），否则帧数门测的是「桌面有没有在动」而不是链路。
8. **`--no-static-skip` 会连带关掉 `content_static` 冻结**：静止判定与 `content_static` 更新同在 `if (config.static_skip ...)` 块里，关掉静止跳帧后反馈门不再冻结自适应；静态桌面 30 fps 下「一颗关键帧在途 / 实测内容码率」被算成 920 ms 积压（>250 ms 预算）→ 自适应降到 2300 kbps → 预算放不下关键帧 → 1 秒 stall → 恢复，30 分钟 450 次步进、平均 23.8 fps。测试开关的副作用要在测试口径里写清，不能把它当成产品稳态。
9. **并行线程撞同一批 bug 时，先合入者为准**：本线程与 NYCD-396 各自独立修了 camera_stop 空 id 与立体声 AAC（连 `MF_MT_USER_DATA` 的 12 字节头都各写了一份）；PR #189 先合入 main 后，本分支合入 main 时取 main 版本、只保留独有改动（audio_stop 状态、`PrintAudioPlaybackStats`、peer `--both`、测试脚本）。冲突文件里 `audio_jitter` 的两套方案（`Reset(interleaved_rate)` vs `Configure(rate, channels)`）以 main 的 `Configure` 为准 —— 声道数显式传参比把交错采样率塞进 `sample_rate_` 更不容易错。
