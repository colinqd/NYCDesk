# W1.3 会话双向化 —— 验收证据（2026-11-24）

基线 HEAD `7373cad`；本批改动**未提交**。

## 1. 一句话结论

新增 `InputGrant`（租约状态机 + 审计）与 `PeerSession`（版本校验 / 双向 pump / 媒体按 `stream_id` 分流 / 每方向独立释放），`host_runner`、`client_runner` 改为薄壳；`ctest` **28/28** 通过，三个既有 smoke 脚本零改动全绿。

## 2. 交付与任务书对照

| tasks.md | 交付 | 结果 |
|---|---|---|
| T1 构建接线 | `native/common/CMakeLists.txt` 加 2 个源；`native/CMakeLists.txt` 加 2 个测试源 + `input_grant`/`peer_session`/`peer_media` 套件 | ✅ |
| T2 InputGrant | `input_grant.hpp/.cpp` + `tests/native/input_grant_test.cpp`（6 例） | ✅ |
| T3 PeerSession | `peer_session.hpp/.cpp` + `tests/native/peer_session_test.cpp`（`peer_session_*` 6 例 + `peer_media_*` 3 例） | ✅ |
| T4 host_runner 薄壳 | `PeerSession{local_role=Host, auto_active=true, grant_required=false}`；`input_rx`/`input_stats`/`video_tx`/`host done` 输出保留 | ✅ |
| T5 client_runner 薄壳 | `RunVideoClient` 用 `TakeFrame(kDirectionHostToClient)` + `MediaStats`；回声/Bye drain 未动 | ✅ |
| T6 全量验证 | `gen --check` 0；ctest 28/28；三脚本通过；证据落本目录 | ✅ |
| T7 收尾 | `DOC/STATUS.md` 更新、`coord/status.md` §38、本报告 | ✅ |

**契约清单（对外可见的接口与状态码）**

- `session::InputGrant`：`GrantOutcome{Ok,Busy,GrantDenied,LeaseExpired,Revoked,InvalidArgument}`；`GrantAuditKind{Granted,Denied,InputDenied,LeaseExpired,Revoked}`；`Grant/Accept/Revoke/HasActive/Find/audit`。`expires_at_ms==0` 表示不过期；`Revoke` 幂等。
- `session::PeerSession`：`kDirectionHostToClient`(stream 1/0)、`kDirectionClientToHost`(stream 2)；`SessionPhase{Idle,Negotiating,Active,Closed}`；`ReleaseCause{Bye,ChannelClosed,SilentTimeout,LocalClose}`；`PeerSessionConfig{local_role,local_holder,auto_active=false,grant_required=false,silent_release_ms=3000}`；`Negotiate/Start/ActivateLegacy/Pump/SendInput/SendBye/TakeFrame/MediaStats/grant/phase/last_error_code/peer_bye/input_applied/input_denied/releases/SetInputHandler/SetReleaseHandler/Close`。
- 版本校验：`hello.version != kProtocolVersion` → `last_error_code="VERSION_UNSUPPORTED"`、`phase=Closed`、`channel.Close()`、返回 `Status::NotSupported`（修 F-05）。
- 无协议层变更：未改 `protocol/**`，`gen --check` 仍为 12 文件最新（schema_rev=3、23 消息、17 错误码）。

**改动文件**：见 `git-status.txt` / `git-diff-stat.txt`（5 个已跟踪文件改动 + 6 个新文件；+123/−165 行）。

## 3. 验收原始输出

| 命令 | 结果 | 原始日志 |
|---|---|---|
| `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=3, messages=23, errors=17)` | [gen-check.log](gen-check.log) |
| `cmake --build build/native` | 同源编译通过（win_media `/W4 /WX` 零告警） | [build-win-media.log](build-win-media.log)（`PASS：win_media 构建成功，零告警` / `EXIT=0`） |
| `ctest --test-dir build/native --output-on-failure` | `100% tests passed, 0 tests failed out of 28`，含 `input_grant`(25)、`peer_session`(26)、`peer_media`(27)、`all_suites`(28)；9.28s | [ctest.log](ctest.log) |
| `bash tools/test/smoke-transport.sh` | 超限 1048577 被拒；`sent=1000 received=1000 ordered=true reconnects=0 timeouts=0` | [smoke-transport.log](smoke-transport.log) |
| `powershell -File tools/test/smoke-e2e-srp.ps1` | `smoke-e2e-srp: PASS (13/13)` | [smoke-e2e-srp.log](smoke-e2e-srp.log)、分进程原始输出 [srp/](srp/) |
| `powershell -File tools/test/smoke-video-e2e.ps1` | `RESULT: ALL PASS`（frames=60、psnr_y_db=56.11、ssim_y=0.9986、dropped=0） | [smoke-video-e2e.log](smoke-video-e2e.log) |
| `python tools/gate/runall.py` | 5/5 PASS：dup 0.014933（阈值 0.03）、boundary 0、contract 28、secret 0、metrics reuse 0.8312 | [runall.log](runall.log) |

## 4. 未覆盖与阻塞

- **`grant_required` 在 runner 中为 false**：三个 smoke 脚本的 client 不发 `Grant`，强开会让既有脚本变红。租约拒绝语义仅由单测（`grant_required=true`）证明；三端同批升级 runner 后再翻默认值。
- **未做真实三端跨机互控**：本批只验证 loopback 双进程；跨机/1809 属 E7/A4，仍 `BLOCKED-EXTERNAL`（`.92` 关机、无凭据）。
- **单方向静默释放只按「该方向曾有过入站活动」计时**：从未有过活动的方向不会报 `SilentTimeout`（避免启动即误报），链路死亡继续由 Channel 心跳负责。
- 本机 `flutter` 未参与本批验证（与 W1.3 无关）。
- 无其他阻塞项。

## 5. 三条复现命令

```bash
# 1) 代码生成一致性 + 单测
python protocol/codegen/gen.py --check
cmake --build build/native && ctest --test-dir build/native --output-on-failure

# 2) 传输 smoke（需先有 build/win_media）
"C:\Program Files\Git\bin\bash.exe" tools/test/smoke-transport.sh

# 3) 双进程端到端（SRP + 视频）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/smoke-e2e-srp.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/smoke-video-e2e.ps1
```
