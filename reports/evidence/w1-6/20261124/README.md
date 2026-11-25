# W1.6 信令补齐 —— 证据（2026-11-24）

## 1. 一句话结论

W1.6 允许写面内的 5 项全部落地并用测试固定：候选(104)真正转推到同 session 对端、relay(105) 分支可达、connect 请求方公钥 TOFU 不符即 `AUTH_FAILED`、`--log-level` 真实过滤、`--hook-addr` 真实监听 `/healthz`；`Run` 关闭时会关闭并等待所有在飞连接。`go test ./... -race -count=1` **连跑两遍全绿**，明文冒烟 `smoke-signaling.sh`（ndjson + ws）仍 PASS。

**一处必须上报的协议漂移**：schema rev=3 的 connect(103) 没有 `pub_key` 字段、relay(105) 方向是 `server_to_client`。本卡允许写面不含 `protocol/**`，因此 TOFU 校验通过 app 侧**可选 wire 字段** `pub_key` 实现（不改生成物、不改 schema），relay 入站只读 `session_id`。正式收编需要 schema v4，已写 [w1-6-request.md](../../w1-6-request.md)。

## 2. 交付与任务书对照

| 任务书条目 | 结果 | 落点 |
|---|---|---|
| ① candidate(104) 向同 session 对端转推（原来只回执） | ✅ | `internal/registry/peer.go`（`ExchangeCandidateFrom`）、`internal/app/server.go` candidate 分支 |
| ② `app.Serve` 增 relay(105) 分支（原实现不可达） | ✅ | `internal/app/server.go` `case protocol.MsgSignalingRelay` + `registry.RelayTo` |
| ③ connect(103) 请求方 `pub_key` TOFU；不符 → `AUTH_FAILED` | ✅（wire 字段待 v4 收编） | `internal/app/server.go` `connectRequest`、`registry.ConnectWithPeer` |
| ④ `--log-level` 真正生效；`--hook-addr` 真监听 | ✅ | `internal/app/log.go`、`internal/app/health.go` |
| ⑤ `Run` 关闭时 `sync.WaitGroup` + ctx 等待在飞连接 | ✅ | `internal/app/server.go`（`connSet` + `connWG`） |

任务书「必测 5 项」与用例的对应（`w16-focused-tests.out`）：

| 必测 | 用例 |
|---|---|
| 候选转推到达对端 | `TestCandidateForwardsToPeerAndNotToSender`（registry）、`TestCandidateForwardReachesPeerWithoutEcho`（真 socket）、e2e `driveMainPath` 4b（ndjson/ws/子进程/TLS 四轮） |
| relay 分支可达 | `TestRelayToDeliversGrantToAllPeers`、`TestRelayBranchIsReachable`、e2e 4c |
| 公钥不符被拒 | `TestConnectWithPeerPubKeyTOFU`、`TestConnectPubKeyMismatchIsRejected` |
| 关闭无 goroutine 泄漏 | `TestRunWaitsForInflightConnections` |
| 进程重启后旧 session 失效且重新 lookup 可达 | `TestRestartInvalidatesOldSessionAndLookupStillWorks` |

额外（④ 的反证）：`TestLogLevelFiltersInfoOutput`（info 有 `register device=...`，error 级缓冲区为空）、`TestHookAddrServesHealthz`（GET `/healthz` → 200 + `status=ok`）。

## 3. 验收原始输出

- [go-vet.out](go-vet.out)：`go vet ./...` 无输出，exit 0
- [go-test-race-run1.out](go-test-race-run1.out)、[go-test-race-run2.out](go-test-race-run2.out)：`go test ./... -race -count=1` 两遍全绿（含 `internal/app`、`internal/registry`、`test/e2e`、`test/qa`）
- [w16-focused-tests.out](w16-focused-tests.out)：10 个 W1.6 用例逐条 PASS
- [smoke-signaling.out](smoke-signaling.out)：真二进制 + 真 TCP，ndjson/ws 各一轮，`smoke-signaling: PASS`，exit 0
- [git-meta.txt](git-meta.txt)：HEAD=`1f1183b`，本卡改动统计与新增文件清单

未提交文件（`git-meta.txt` 的 `??` 段）：`internal/app/{health.go,log.go,w16_test.go}`、`internal/registry/{peer.go,w16_test.go}`。

## 4. 未覆盖与阻塞

- **`BLOCKED-SCHEMA`（需 schema v4）**：`connect.pub_key` 与 `relay` 方向。当前实现是 wire 兼容的可选字段 + app 侧单点解码，**不是**协议事实源的一部分；`protocol/gen/*` 与三语言生成物一行未改。解锁条件：schema owner 在 v4 把 `pub_key` 加入 connect、把 relay 方向改为 `both` 并重新生成。
- **未做**：请求方"已注册但未声明公钥"的 connect 仍放行（旧客户端兼容）。这不修复 F-04 的全部情形——F-04 要等客户端真正携带 pub_key 后才闭环；本轮只保证"声明了就必须对得上，不得静默接受"。
- **未做**：现有 C++/Flutter 客户端尚未发送 `pub_key`，因此三端联调时 TOFU 处于"未声明"分支。需要 W2/W3 客户端卡跟进。
- 无 `BLOCKED-EXTERNAL`；未跑 MSVC/ctest（本卡只动 Go 服务端）。

## 5. 三条复现命令

```powershell
cd d:\MyProg\NYCDesk\server\signaling
go vet ./...
go test ./... -race -count=1
```

```powershell
cd d:\MyProg\NYCDesk\server\signaling
go test ./internal/app ./internal/registry -race -count=1 -v -run 'TestCandidate|TestRelay|TestConnectPubKey|TestConnectWithPeerPubKey|TestRestart|TestRunWaits|TestLogLevel|TestHookAddr'
```

```bash
cd /d/MyProg/NYCDesk && bash tools/test/smoke-signaling.sh
```
