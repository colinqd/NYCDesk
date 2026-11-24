# B4 故障注入映射证据（2026-11-24）

- 批次：P2-B / B4
- 证据目录：`reports/evidence/p2-b4-fault/20261124/`
- 本目录原始文件：`ctest-mingw-final.log`（C++ 全量 29/29）、`go-test.log`（Go 服务端全量）、`tls_deadline_probe.log`（TLS 握手超时 3/3）

## 1. 结论

**B4 按「不另建测试二进制」口径收口：4 类已覆盖、2 类部分、3 类 `DEFERRED`。9 类全部逐行如实登记，未把 `DEFERRED` 记成通过。**

| # | 场景 | 覆盖方式 | 现状 | 归属 |
|---|---|---|---|---|
| 1 | TLS record 分片 | `tls_deadline_probe` 3/3（静默、立即关闭、逐字节记录头） | **部分**：握手期覆盖；记录层多 record/extra 明文无助记用例 | W1.6b（R-11） |
| 2 | 慢读写 | `channel_half_packets_reassemble`（ctest `channel`） | **自动可测** | 现有 + W1.4 |
| 3 | 对端不读 | `channel_stalled_peer_bounds_queue_and_drops_unsent`、`channel_send_queue_limit_returns_busy`（ctest `channel`） | **已覆盖** | 现有 |
| 4 | 服务重启 | `TestReRegisterReplacesCandidatesKeepsSession`（Go `test/qa`）、`TestHeartbeatTimeoutCleansDevice`（Go `test/e2e`） | **部分**：缺「重启后旧 session 失效 + 重新 lookup 可达」 | W1.6 新增 1 例 |
| 5 | 网络断开 | `channel_declares_dead_after_silence`、`channel_reconnects_after_peer_killed`（ctest `channel`）、`TestClientCloseMakesServerClose`（Go `test/e2e`） | **已覆盖** | 现有 |
| 6 | 证书变化 | `pin_store_concurrent_first_use_conflict_does_not_overwrite`（ctest `pin_store`）、`TestTLSListenerRejectsWrongPin`（Go `internal/wire`） | **已覆盖**（pin 失败路径另由 `transport_contract_test` 在 W1.4 补） | 现有 + W1.4 |
| 7 | 显示器拔出 | `capture_ladder_init_failures_retry_then_switch`（ctest `capture_ladder`） | **`DEFERRED`**：只覆盖初始化失败→降级的逻辑层，真实拔出事件无自动化 | P3 实机 |
| 8 | DPI 变化 | `display_map_mixed_dpi_relative_scaling`、`display_map_switch_display_does_not_rebuild_layout`（ctest `display_map`） | **`DEFERRED`**：只覆盖映射层，运行时 `WM_DPICHANGED` 无自动化 | P3 实机 |
| 9 | 前台窗口切换 | `input_pipeline_handles_release_all_message`、`input_pipeline_focus_lost_keeps_sequence_window`（ctest `input_pipeline`） | **`DEFERRED`**：只覆盖消息层，真实失焦需桌面会话 | P3 实机 |

统计：**已覆盖 3（#3/#5/#6）+ 自动可测 1（#2）+ 部分 2（#1/#4）+ DEFERRED 3（#7/#8/#9）= 9。**

## 2. 对照（计划 §3.4 与实测的差异）

| 计划写法 | 实测修正 |
|---|---|
| `TestReRegisterReplacesCandidatesKeepsSession`、`TestHeartbeatTimeoutCleansDevice` 记为「现有」 | 二者是 **Go** 测试（`server/signaling/test/{qa,e2e}`），不在 ctest 里；`tests/qa/pending/qa_test.go.pending` 是未编译副本，不能当证据 |
| `TestClientCloseMakesServerClose` 记为「现有」 | 同上，Go `test/e2e`；C++ 侧由 `channel_declares_dead_after_silence` 反向覆盖 |
| `TestTLSListenerRejectsWrongPin` 记为「现有」 | Go `internal/wire/tls_test.go`；不在 ctest，CI 的 `go test` 覆盖 |
| `transport_contract_test` 记为「现有 + W1.4」 | 当前仓库无此测试目标，属 **W1.4 待建**；B4 不把它计为已覆盖 |

## 3. 原始输出

C++ 全量（`ctest-mingw-final.log`，MinGW preset）：

```text
13/29 Test #13: channel ..........................   Passed    0.02 sec
19/29 Test #19: pin_store ........................   Passed    0.49 sec
21/29 Test #21: input_pipeline ...................   Passed    0.01 sec
 3/29 Test  #3: capture_ladder ...................   Passed    0.01 sec
 4/29 Test  #4: display_map ......................   Passed    0.01 sec

100% tests passed, 0 tests failed out of 29
```

Go 服务端（`go-test.log`，B1 轮次）：

```text
ok  	nycdesk/signaling/internal/wire	1.332s
ok  	nycdesk/signaling/test/e2e	3.540s
ok  	nycdesk/signaling/test/qa	22.636s
```

TLS record/握手超时（`tls_deadline_probe.log`，P2-0.1 轮次）：

```text
[PASS] silent_server_times_out: status=4 elapsed=809ms
[PASS] closed_server_is_io_error: status=5 elapsed=16ms
[PASS] trickled_record_head_times_out: status=4 elapsed=802ms
summary: 3/3 passed
```

## 4. 未覆盖 / 解锁条件

1. **#7 显示器拔出**：需要真实显示器热插拔（或虚拟显示驱动）。解锁条件：P3 真机矩阵有第二块可断电/拔线的显示器，且 `capture_ladder` 能收到 `WM_DISPLAYCHANGE`。
2. **#8 DPI 变化**：需要跨 DPI 显示器或运行时改缩放。解锁条件：P3 至少一台 125%/150% 缩放的机器，并在会话中切换。
3. **#9 前台窗口切换**：需要真实桌面会话（非 echo-only）与第三方窗口抢焦点。解锁条件：P3 在 1809/1903+ 实机上跑「全屏窗口失焦→释放全部键」场景。
4. **#1 记录层用例**：`tls_deadline_probe` 只覆盖「握手期读记录」，不覆盖「记录被切成多段/附带 extra 明文」。补 7 类用例并入 W1.6b（计划 §4.4 第 1–7 项），关闭前 G1/G4 不得记绿。
5. **#4 服务重启闭环**：现有用例只证明「重注册替换候选」与「心跳超时清理」，缺「进程重启后旧 session 失效、重新 lookup 能连上」的端到端用例；由 W1.6 第 5 例补齐。
6. **未验证的自动化接线**：`tls_deadline_probe` 与 `transport_contract_test` 均不在 ctest/CI 的默认执行集里（D3），本轮只证明程序能跑通，不代表 CI 每次都会跑。

## 5. 复现命令

```powershell
# C++ 全量（含 #2/#3/#5/#6/#7/#8/#9 的现有用例）
cd d:\MyProg\NYCDesk\native
cmake --build --preset common-mingw-debug
ctest --preset common-mingw-debug --output-on-failure

# Go 服务端（含 #4/#5/#6 的服务端侧）
cd d:\MyProg\NYCDesk\server\signaling
go test ./...

# TLS 握手超时（需 MSVC 构建出的 build\win_media\tls_deadline_probe.exe）
cd d:\MyProg\NYCDesk
& .\build\win_media\tls_deadline_probe.exe
```
