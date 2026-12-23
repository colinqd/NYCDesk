# NYCD-367 —— 复审批次 4·Go 信令：S-02 注册先落盘 + S-03 会话/候选/代数表无上界 + S-04 升级下载 5s deadline

## Outcome

**NYCD-355 的 3 条 P1（S-02/S-03/S-04）与 7 条 P2（S-05/S-06/S-07/S-09/S-10/S-11/S-12）已修并合并（#165，merge `9f349cae5`）；未部署到生产信令服务器。**

### 修复内容（行号按合并后 main `9f349cae5`）

- **S-02 匿名注册可写满持久 TOFU 库**：
  - `server/signaling/internal/registry/registry.go:306,456` 新增 `registerMu`，`Register` 串行化「内存预检（设备表满 / 码被占）→ `bindIdentity` 落盘 → 再取锁复核提交」；被拒注册不再留下持久身份绑定。
  - `registry.go:140-145,253-255,349-355,395` 新增 `MaxRegisterPerIP=10`、`MaxRegisterGlobal=60`、`RegisterWindow=1m`；`ratelimit.go:90` 新增 `ipLimiter.hit`（检查+计数同锁）；`RegisterRequest.RemoteAddr` 由 `app/server.go` 的 `remoteSource(conn)` 填入（服务器观测来源，非客户端自报）；`Close()` 先拿 `registerMu`，`Sweep` 同步清扫两张限流表。
- **S-03 会话/候选/中继代数表无上界**：
  - `registry.go:145-152,358-370` 新增 `MaxSessions=4096`、`MaxSessionsPerDevice=64`、`MaxCandidatesPerSession=32`、`SessionTTL=5m`；`peer.go:224-230` 全局/单设备会话上限，`peer.go:288-292` 候选上限，`peer.go:447` `sessionsForDeviceLocked`；`heartbeat.go:93-98` 回收无连接且超 TTL 的会话（`sessionState.updated` 在 connect/candidate/punch/relay/peer 挂摘时刷新）。
  - `relay.go:65-66,89-92,108,134-137,358,551-600` 新增 `MaxGenSessions=4096`、`GenSweepInterval=30s`、`genSweepLoop`、`sweepGenerationsLocked`；表满且清扫后仍满时回 `ERR capacity`（`reasonCapacity`）。
- **S-04 升级下载被 5s 绝对 deadline 截断**：
  - `app/upgradehttp.go:26-28,134-150,159-170` 去掉整连接 `SetDeadline`；`serveUpgradeConn` 用 `writeDeadlineWriter` 在每次 `Write` 前把写 deadline 续到 `now+30s`，`ReadHeaderTimeout` 只管请求头；慢但持续有进展的响应体可完整下载，完全不读的客户端仍被写超时切断。
- **S-05 信令连接无空闲/预注册超时与写 deadline**：
  - `app/server.go:102-106,133-138,179-184,535-540,575-590` 新增 `HandshakeTimeout`、`PreRegisterTimeout=30s`、`IdleTimeout=90s`、`writeTimeout=10s`；`serve` 每轮按是否已注册设读 deadline，`writeMessage` 写前设写 deadline；`wrapConn` 给 WS 握手设/清 deadline。
  - `wire/conn.go:93-109` 抽 `forwardReadDeadline`/`forwardWriteDeadline`，`wire/ndjson.go:50-53` 与 `wire/ws.go:78-81` 转发。
- **S-06/S-07 pending 顶替与配对写失败清理**：
  - `relay.go:181-186` `slot.cancel`；`admitGeneration` 顶掉 pending 时摘槽并 `close(cancel)`（`:551-620`）；`enqueue` 校验 live 归属（`:677-700`）；`handle` 的 `!accepted` 路径 `releaseLive`（`:485-490`）；joiner 写 `PAIRED` 失败时 `close(partner.cancel)` 让先到方自己关连接并 untrack（`:511-518`）；同代重复票按 `role_taken` 拒。
- **S-09 `--allow-downgrade` 假开关**：`upgradecmd/main.go` 删除 flag 与两处提示；`docs/signaling-upgrade.md:245,415` 同步为「降级一律拒绝（`ErrVersionRegression`，退出码 3）」。
- **S-10 升级下载/解包无大小上限**：`upgradeapply/apply.go:515` 下载用 `io.LimitReader(body, Size+1)`；`:539-590` 解包拆出 `unpackVerifiedWithLimits`，默认单成员 `size*4+(64<<20)`、总量 `size*8+(128<<20)`，超限返回 `ErrUnpack`。
- **S-11 `ReadString` 无界**：`relay.go:437-443` 前导用 `io.LimitReader(conn, maxPreludeLine+1)` 并检查行长；`wire/ws.go:117-150` 新增 `readLineLimited`，服务端握手与 `wire/ws_client.go:136` 客户端响应头均限长。
- **S-12 `relay_superseded_total` 未导出**：`relay/http.go:54,67` 输出 `/healthz` 的 `superseded` 与 `/metrics` 的 `relay_superseded_total`；`server/relay/README.md` 更新指标表、`capacity` reason、代数表上限说明与 `role_taken` 含义。

### 测试与验证

- 新增 `server/signaling/internal/registry/limits_test.go`（被拒注册不落盘、单来源/全站注册限流、洪泛不填满 TOFU、会话/候选上限与 TTL 回收）；`relay_test.go`（pending 顶替、PAIRED 写失败清理、gens 清扫与上限、前导限长、metrics/healthz 断言）；`app/upgradehttp_internal_test.go`（慢响应体完整下载、慢读客户端被写超时切断）；`app/server_test.go`（预注册/空闲超时、WS 半截握手超时）；`app/helpers_internal_test.go`（send 设写 deadline）；`wire/ws_test.go`/`ws_client_test.go`（超长握手行）；`upgradeapply/apply_test.go`（下载/解包上限）；`upgradecmd/main_test.go`（`--allow-downgrade` 已删）。
- `cd server/signaling && go vet ./... && go test ./... -race -count=1`：全绿（合并 main `898d79314` 后重跑，exit 0，约 38s）。
- `python tools/ci/runall.py`：**11/11 PASS**；`--selftest` **67/67 DETECTED**；`ruff check tools/ci` 通过。
- dup：`dup_tokens=29741 / total=1991878`，`cap=29878`，`headroom=137`（**yellow**，<200），`ratio=0.014931`，`input_digest=2f9c8c4ba972`。对照 main `898d79314`：dup=29741 / headroom=22；**本分支新增 0 个重复 token**，余量因新增非重复代码提升到 137。已刷新 `tools/ci/dup_baseline.json` 与 `tools/ci/rules.lock.json`（why 写明 NYCD-367 刷新基线）。
- CI：PR #165 最终 head `37ec92f12` 的 **19/19 check 全绿**（含 8 必需 check）。
- Capy 自动评审：`insufficient_credits`（0 findings）；已按 `skills/review-pr` 回帖人审：发现 1 条 low（`role_taken` 文档未覆盖同代票重复出示/使用中），已在 `d255c987b` 修正，其余无 finding：https://github.com/colinqd/NYCDesk/pull/165#issuecomment-8006869794 。

### 部署状态

**未部署到生产信令服务器 `100.27.204.28`**。原因：本次改了服务端行为（注册限流 10/min/来源 + 60/min 全站、会话/候选/代数表上限、预注册 30s/空闲 90s/写 10s 超时、升级下载按块写超时与解包上限），上线需按 `docs/signaling-deploy-runbook.md` §4 重新打包并重启 `nycdesk-signaling`（会断开在线会话），且需先备份旧二进制以便按 §7 回滚；当前没有用户/ Captain 给的上线窗口，按任务书「不确定就先不部署，报告写清」处理。生产服务器未做任何改动。

建议上线步骤（待 Captain/用户安排窗口）：
1. 从合并后 main `9f349cae5` 构建 `signaling-linux-amd64`（版本注入 `-X main.version=<sha>-<date>`），按 runbook §4 备份 `/opt/nycdesk/signaling/bin/signaling-linux` 旧二进制与当前 unit/drop-in；
2. 按 runbook §4 更新部署包并执行 `install-signaling.sh`，确认 `systemctl is-active nycdesk-signaling`、`healthcheck.sh` PASS、`journalctl` 出现 `tls_session`/`register` 正常；
3. 冒烟：一台宿主注册/重连、一台主控 lookup/connect/relay、`/healthz` 与 `/metrics` 出现 `superseded`/`relay_superseded_total`；观察注册限流是否误伤（若 NAT 后设备多，可调高 `MaxRegisterPerIP`/`MaxRegisterGlobal` 后重新构建）。

## PR

- **#165** `https://github.com/colinqd/NYCDesk/pull/165`（base `main`，head `fix/NYCD-367-signaling-batch4`）
  - head `37ec92f12f3ccc2ad34c34f2915ac1ef8500a0fa`
  - merge `9f349cae560a6bc704c6d8d884254e5fcc58cb0c`
  - CI 19/19 绿；Capy 自动评审 `insufficient_credits`（0 findings）；人审回帖 https://github.com/colinqd/NYCDesk/pull/165#issuecomment-8006869794
- **关键文件与行号（合并后 main）**：
  - `server/signaling/internal/registry/registry.go:140-152,253-255,306-309,349-370,411-520`（`registerMu`、注册限流、`Register` 预检→落盘→复核）
  - `server/signaling/internal/registry/ratelimit.go:90`（`ipLimiter.hit`）
  - `server/signaling/internal/registry/peer.go:224-230,288-292,447`（会话/候选上限）
  - `server/signaling/internal/registry/heartbeat.go:93-98`（会话 TTL 回收）
  - `server/signaling/internal/relay/relay.go:65-66,89-92,108,134-137,181-186,358,437-443,485-490,498,511-518,551-620,677-700`（`capacity`、`MaxGenSessions`、`genSweepLoop`、`slot.cancel`、前导限长、`admitGeneration`、`enqueue`）
  - `server/signaling/internal/relay/http.go:54,67`（`superseded` / `relay_superseded_total`）
  - `server/signaling/internal/app/server.go:102-106,133-138,179-184,535-540,575-590`（超时与写 deadline）
  - `server/signaling/internal/app/upgradehttp.go:26-28,134-150,159-170`（按块写超时）
  - `server/signaling/internal/wire/conn.go:93-109`、`wire/ndjson.go:50-53`、`wire/ws.go:78-81,117-150`、`wire/ws_client.go:136`（deadline 转发、握手限长）
  - `server/signaling/internal/upgradeapply/apply.go:515,539-590`（下载/解包上限）
  - `server/signaling/internal/upgradecmd/main.go`（删除 `--allow-downgrade`）
  - `server/relay/README.md`、`docs/signaling-upgrade.md`（文档同步）
- **门禁/基线文件**：`tools/ci/dup_baseline.json`、`tools/ci/rules.lock.json`、`reports/stage-b-metrics.md` 随提交更新（未改阈值/未删断言）。

## Needs

- **无阻塞项**（PR 已合并）。
- **部署待安排**：生产信令服务器 `100.27.204.28` 仍是旧二进制；上线会重启服务并断开在线会话，需 Captain/用户给窗口并按 runbook §4/§7 先备份。若 NAT 后设备多，建议上线前确认 `MaxRegisterPerIP=10`/`MaxRegisterGlobal=60` 是否合适（当前为代码默认值，未暴露 CLI flag）。
- **dup 余量黄色**：headroom=137（<200）；本分支新增 0 重复 token，但 main 自身因批次 3 Android 改动已降到 22。下一批开工前建议抽公共段（如 `wire/ws.go` ↔ `ws_client.go` 镜像或测试夹具），不要抬 cap。
- **Capy 评审额度**：组织额度用尽，本 PR 只有人审；后续批次若需自动评审需补额度。
- **报告落盘**：仓库 `reports/NYCD-367.md` 与 Captain drive `~/.capy/drive/captain-captain/reports/NYCD-367.md` 内容一致。
- **收尾清理**：`D:\tmp\NYCD-367\` 已删除；worktree 元数据已 `git worktree remove` 移除，空目录 `.../jam_01MAJ5WF3VRZ0QF9VXSBXMQR2G/nycdesk` 因当前 shell cwd 占用暂留（可删）；分支 `fix/NYCD-367-signaling-batch4` 保留。

## Cost

- 本线程累计约 **4068 万 tokens**（uncached input 115 万 / cache read 3935 万 / output 17.5 万 / reasoning 11.2 万），**198 turns**；模型 `deepseek/deepseek-v4.1-flash-1214-ads`，无计费（$0.00）。
- 主要耗时：Go 全量 `-race` 多轮（约 38s/轮）、门禁 11 道（约 30s/轮）+ selftest 67/67、两次合并 main 后重跑、CI 等待（19 项，约 10 分钟/轮）。

## Lesson

- **门禁误报要按门禁的「语句」口径改代码，不要改门禁**：`secret` 门禁把「含 `log.New` 的整条语句」当扫描单元，`Config{Secret: testSecret, Logger: log.New(...)}` 字面量会被误报成敏感值进日志；拆成逐字段赋值（与 `startRelay` 同写法）即可，既过门禁又更清楚。
- **dup 门禁的「新增重复」要按块定位**：本分支新增的重复块是 `ndjson.go`/`ws.go` 两份 `SetReadDeadline/SetWriteDeadline`、新测试与既有夹具的公共前缀、以及逐行 `Connect` 断言；抽 `forwardReadDeadline`/`forwardWriteDeadline`、`tofuFixture.mustRegister`、表驱动循环后，本分支相对 main 新增 0 重复 token。合并 main 后必须重跑 `--update-baseline` 并重签 `rules.lock.json`，且要连 `input_digest` 一起报。
- **绝对 deadline 不能覆盖整个 HTTP 响应体**：`SetDeadline(now+5s)` 会把「握手超时」变成「下载总时长上限」；按块续写写 deadline（`writeDeadlineWriter`）才能既挡僵死客户端又不截断慢而持续的下载。
- **pending 槽位被新代票顶掉时，光关连接不够**：等待方阻塞在 `select` 上不会因 `conn.Close()` 醒来，必须摘槽并 `close(cancel)`；配对写 `PAIRED` 失败时同理要唤醒先到方让它自己关连接并 untrack，否则泄漏 fd 与 `conns` 表项。
- **PR 期间 main 会继续前进**：本次 PR 开了之后 main 先后合入 #163、#164，必须 `git fetch origin main && git merge origin/main` 后重跑测试/门禁/CI，再按 `--match-head-commit` 合并；不能拿旧 head 的绿 check 直接合。
