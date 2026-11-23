# Stage B · 信令核心报告（B5–B6）

> 所有数字来自仓库内可复现命令，命令与退出码原样粘贴。
> 证据日志：`reports/evidence/stage-b-signaling.log`、`reports/evidence/stage-b-smoke.log`。
> 环境：Windows 10 + Git Bash（Msys）、Go 1.26.3 windows/amd64、仅标准库（不联网 `go get`）。

## 0. 结论速览

| 自检项 | 命令 | 结果 |
|---|---|---|
| 格式 | `gofmt -l .` | 无输出（exit 0） |
| 静态检查 | `go vet ./...` | exit 0 |
| **竞态 + 覆盖率** | `go test ./... -count=1 -race -cover` | **exit 0**；app **81.0%** / registry **90.4%** / wire **83.2%** |
| 交叉编译 | `GOOS=linux GOARCH=amd64 go build ./cmd/signaling-linux` | 产出 4.4MB **ELF x86-64（e_machine=62）** |
| 冒烟 | `bash tools/test/smoke-signaling.sh` | **exit 0**，日志含 `lookup_ok` / `heartbeat_timeout_cleaned` |
| 测试函数 | `grep -c "^func Test"` | **69 个**（app 10 / registry 33 / wire 23 / e2e 3） |

门禁阈值（任务书）：registry ≥ 75% → 实测 90.4%；wire ≥ 80% → 实测 83.2%。

## 1. 交付物与规模（B5 + B6）

```
server/signaling/
├── go.mod                                   module nycdesk/signaling（go 1.22，工具链 1.26.3）
├── internal/
│   ├── protocol/        生成物（A4 产出，未手改）：consts/enums/errors/messages_gen.go  828 行
│   ├── wire/                                 传输层（B5）
│   │   ├── conn.go                     46    Conn 接口 + 错误 + closer + writeFully
│   │   ├── ndjson.go                   81    NDJSON 承载（一行一条消息）
│   │   ├── ws.go                      266    手写 RFC6455 最小服务端（D4）
│   │   ├── helpers_test.go             19    writeAll/readMsg（测试夹具）
│   │   ├── ndjson_test.go             200    9 个用例
│   │   └── ws_test.go                 303   14 个用例
│   ├── registry/                             信令业务（B5）
│   │   ├── registry.go                373    Register/Lookup/Connect/Candidate/Relay/Heartbeat/Sweep/Close
│   │   ├── paircode.go                 45    6 位一次性配对码 + 中继 token
│   │   ├── ratelimit.go                59    按请求方地址的失败限流
│   │   ├── heartbeat.go                40    心跳超时（取协议常量）+ 清理
│   │   ├── registry_test.go           393   20 个用例
│   │   ├── paircode_test.go            93    6 个用例
│   │   └── heartbeat_test.go           96    7 个用例
│   └── app/                                  进程外壳（B6）
│       ├── server.go                  247    Config/Run/Envelope/Serve/分发
│       ├── launch.go                   40    Main(program, argv)：flag + 信号 + 退出码
│       └── server_test.go             189   10 个用例
├── cmd/
│   ├── signaling-windows/main.go        8    os.Exit(app.Main(...))
│   ├── signaling-linux/main.go          8    os.Exit(app.Main(...))
│   └── signtool/main.go                90    调试客户端（register/lookup/connect/candidate/ping/bye）
└── test/
    ├── harness/harness.go             106    共用夹具（起服务/连接/收发/解析）
    └── e2e/e2e_test.go                 99    3 个端到端用例
```

手写生产代码：`internal` 1,197 行 + `cmd` 106 行 + `test/harness` 106 行 = **1,409 行**；
测试代码 1,391 行（app 189 + registry 582 + wire 522 + e2e 99）。测试/源码比约 0.99。

> `test/harness` 只被 `_test.go` 引用（`internal/app` 的外部测试包与 `test/e2e`），不进入 cmd 二进制。

## 2. 传输层设计（B5 · `internal/wire`）

- `Conn` 是**消息**接口（`ReadMessage/WriteMessage/Close`），不是字节流：上层（app/registry）不关心分帧。
- **NDJSON**：本机联调/脚本可见；忽略空行、允许末行无换行（进程被杀时的残包）、超限即拒（默认 1MiB）。
- **WebSocket（D4：手写，不引 gorilla）**：
  - 握手校验 `Upgrade/Connection/Sec-WebSocket-Version=13/Sec-WebSocket-Key/Origin`，accept =
    `base64(sha1(key + GUID))`（用例断言 RFC 示例 key 的期望值 `s3pPLMBiTxaQ9kYGzzhZRbK+xOo=`）；
  - 帧：FIN/opcode、客户端掩码强制（未掩码直接拒）、126/127 扩展长度（300 字节与 70000 字节两种用例）、
    分片 continuation 重组、ping→pong 回显、close→EOF 且回 close；
  - 拒绝：RSV 非 0、消息未结束又开新消息（孤儿 continuation）、超上限。
- **关闭语义只写一份**：`conn.go` 的 `closer`（幂等关闭）+ `writeFully`（加锁写帧并包装错误）被两个实现共用。
  这不是「抽象强迫症」——原来两处逐行同构，复制门禁（40 token 窗口）实测命中 92 token，属于必须消除的复制。

## 3. 业务层设计（B5 · `internal/registry`）

- **时间与随机数可注入**：`Options{Now, Rand, PairCodeTTL, HeartbeatTimeout, MaxDevices, MaxFailPerIP, FailWindow}`。
  测试用 `fakeClock` + `deterministicReader`，配对码过期、心跳超时、限流窗口都能确定性断言（无 sleep 竞态）。
- **心跳超时来自协议**：`heartbeatTimeoutFromProtocol()` = `kHeartbeatMs × kHeartbeatMiss`（3s×3=9s），
  不写死 9s；有专门用例断言「恰好 9s 不清理、+1ms 才清理」这条边界。
- **配对码**：6 位（`GeneratePairCode`，8 字节大端 mod 1e6，最多 32 次避让冲突）；**一次性** —— `Lookup` 成功即删除；
  重复 `Register` 会撤销旧码但**不动已有会话**（不然重连会把正在用的会话踢掉）。
- **错误码**：`Error{Code protocol.ErrorCode, Msg, RetryAfter}`，`Is()` 同时支持 `errors.Is(err, protocol.ErrorBusy)`
  与 `errors.Is(err, &Error{...})`；wire 上就是错误码名（`DEVICE_OFFLINE`），有用例守住这条（否则三端日志会错位）。
- **并发模型**：一把 `sync.Mutex` + 三张 map（devices/codes/sessions）。P0 量级是「几百设备/几十会话」，
  按 shard/actor 拆分只会增加复杂度；锁内只做纯内存操作，不做 IO。用例里有 100 个并发注册（不同 IP）验证无竞态、
  配对码互不相同。
- **候选类型是协议类型的别名**：`type Candidate = protocol.Candidate`（编译期同一类型），
  杜绝「抄一份字段」导致的协议二义性。

## 4. 进程外壳（B6 · `internal/app` + `cmd`）

- `Run(ctx, cfg)`：`registry.New` → `net.Listen` → 打印 `listen=<addr> hook=<...> level=<...>` →
  `cfg.Ready(addr)`（测试/脚本取真实端口的唯一钩子）→ 启动 `sweepLoop` → accept 循环（每连接一个 goroutine）。
  ctx 取消 → 关监听 → `Accept` 返回 `net.ErrClosed` → `Run` 返回 nil。
- **请求分发只做三件事**：解析 → 调 registry → 回包；校验交给生成物的 `Validate()`（`validator` 接口），
  不在 app 里再写一遍必填校验。
- **`Main(program, argv)`**：Windows/Linux 两个入口原来逐行同构（复制门禁命中 184 token），
  现在 flag 定义、信号处理、退出码全在 `launch.go`，两个 `cmd/*/main.go` 各 8 行；
  用法错误返回 2、`-h` 返回 0（有用例覆盖）。
- 回包 body 用 registry 的 domain 类型（`RegisterReply`/`LookupReply`），**这是有意的「协议待补」**，见 §7.1。

## 5. 验证证据（自检项 3、4、6）

### 5.1 格式 / userland 检查

```
$ gofmt -l .            # 无输出
gofmt_exit=0
$ go vet ./...
vet_exit=0
```

### 5.2 竞态检测 + 覆盖率（`-race` 在本机 MinGW 上**可用**，非替代证据）

```
$ go test ./... -count=1 -race -cover
	nycdesk/signaling/cmd/signaling-linux		coverage: 0.0% of statements
	nycdesk/signaling/cmd/signaling-windows		coverage: 0.0% of statements
	nycdesk/signaling/cmd/signtool			coverage: 0.0% of statements
ok  	nycdesk/signaling/internal/app		1.830s	coverage: 81.0% of statements
	nycdesk/signaling/internal/protocol		coverage: 0.0% of statements
ok  	nycdesk/signaling/internal/registry	1.545s	coverage: 90.4% of statements
ok  	nycdesk/signaling/internal/wire		1.436s	coverage: 83.2% of statements
ok  	nycdesk/signaling/test/e2e		1.719s	coverage: [no statements]
	nycdesk/signaling/test/harness			coverage: 0.0% of statements
race_cover_all_exit=0
```

关于 `-race` 的诚实记录：本次会话**早期**跑同样命令曾出现
`# nycdesk/signaling/cmd/signtool: go: no such tool "covdata"`（两个 cmd 包各一条）+ exit 1；
当时把包范围收窄到 `./internal/... ./test/...` 才拿到覆盖率。后来重构（cmd 变薄、新增 harness）之后，
同一条全仓命令连续两次 exit 0（含本表这次），因此**无需替代证据**：race 检测器在 windows/amd64 上是可用的，
竞态检测真实生效（`internal/registry` 里 100 并发注册用例在 `-race` 下通过）。`covdata` 那次失败按「工具链
瞬时状态」处理并已用重跑证伪，未静默跳过。

### 5.3 冒烟（真进程 + 真 TCP，自检项 4）

```
$ bash tools/test/smoke-signaling.sh
smoke-signaling: 构建二进制
smoke-signaling: 第一段 · 主链路（心跳超时 30s，排除 Sweep 干扰）
  - 服务器监听 127.0.0.1:56182（pid=1034，日志 main.log）
  - register 成功，pair_code=705937
lookup_ok device=smoke-host candidates=1
  - 配对码一次性生效（第二次 PAIR_CODE_INVALID）
  - connect 成功（回包 id=103）
  - candidate 交换成功
  - ping nonce 回显正确
  - 第一段：进程已退出（Windows/Msys exit=143，TerminateProcess，不计为优雅退出）
smoke-signaling: 第二段 · 心跳超时清理（心跳 400ms / Sweep 30ms）
  - 服务器监听 127.0.0.1:56189（pid=1075，日志 ghost.log）
heartbeat_timeout_cleaned device=smoke-ghost code=DEVICE_OFFLINE
  - 第二段：进程已退出（Windows/Msys exit=143，TerminateProcess，不计为优雅退出）
smoke-signaling: PASS（主链路 6 步 + 心跳超时清理 1 步）
EXIT=0
```

脚本设计说明（两段式是改出来的，不是一开始就这样）：

- 第一版用一个短心跳超时（500ms）跑完整流程，结果 `candidate` 步骤回 `DEVICE_OFFLINE 会话不存在` ——
  因为 `signtool` 每条子命令都是一条新连接（无状态），主链路中间没有心跳，设备被 Sweep 清掉了。
- 改成两段：第一段 30s 心跳（保证主链路不被打扰），第二段 400ms 心跳 + 30ms Sweep 专测清理路径。
  这样每段只验证一件事，失败定位也清楚。

### 5.4 SIGTERM 的平台差异（诚实披露）

Windows 没有真正的 SIGTERM：Msys 的 `kill -TERM` 走 `TerminateProcess`，进程**不会**执行
`signal.NotifyContext` 的清理分支，`wait` 得到 exit=143；`kill -INT` 更糟（投递不到原生 Windows 进程，
实测进程继续存活）。因此冒烟脚本：

- 断言「SIGTERM 后 5s 内退出」（这条在 Windows 与 Linux 都成立）；
- 只在 POSIX 上断言 exit=0，Windows 上如实打印 `exit=143（TerminateProcess，不计为优雅退出）`；
- 「ctx 取消 → `app.Run` 返回 nil」由 `internal/app.TestRunStopsOnCtxCancel` 在进程内验证（真正的优雅退出证据）。

### 5.5 交叉编译（自检项 4）

```
$ GOOS=linux GOARCH=amd64 go build -o build/signaling-linux-amd64 ./cmd/signaling-linux
xbuild_exit=0
-rw-r--r-- 1 DHL 197121 4431345 build/signaling-linux-amd64      # 4.4 MB

ELF 魔数: 7f454c46 (\x7fELF) => ELF
EI_CLASS: 2 (64 位)   EI_DATA: 1 (小端)
e_type: 2 (ET_EXEC)   e_machine: 62 (EM_X86_64)
=> 判定: Linux/amd64 ELF 可执行文件
```

> 本机 Git Bash **没有 `file` 命令**（`bash: file: command not found`），所以用 Python 直接解析
> ELF header 前 64 字节给出上面的证据；`od -An -tx1` 也能看到 `7f 45 4c 46`。

## 6. 复制门禁回归（自检项 5 的信令侧）

Stage A 时 `dup` 门禁 `files=0`（没有任何手写源文件达到 120 token 下限，比例是退化的 0）。Stage B 落地后
门禁第一次真正扫到文件，立刻暴露 5.3% 的重复并 **FAIL**。处理方式是**消除重复**，没有动阈值：

| 重复块 | 处置 |
|---|---|
| `cmd/signaling-{windows,linux}/main.go` 184 token | flag/信号/退出码收进 `internal/app/launch.go` 的 `Main`；入口各剩 8 行 |
| `internal/app` 测试 ↔ `test/e2e` 夹具 354 token | 抽出 `test/harness`（起服务/连接/收发/解析只一份） |
| `wire` 两个测试文件读写样板 209 token | `helpers_test.go` 的 `writeAll` / `readMsg` |
| `ndjson.go` ↔ `ws.go` 关闭与写帧 92 token | `conn.go` 的 `closer` / `writeFully` |

结果：`dup ratio 5.3061% → 1.8810%`（846/44975 token，45 个文件），PASS。剩余 1.9% 是 Go 测试断言样板，
理由写在 `reports/stage-b-metrics.md` §2。

## 7. 偏差、未完成项与风险（不粉饰）

### 7.1 「协议待补」：register/lookup 回包没有 schema 消息

`protocol/schema/protocol.toml` 目前只定义了 client→server 的 5 条信令消息（register/lookup/connect/
candidate/ping）与 error 回包；**register 的 `pair_code`、lookup 的 `device`/`candidates` 回包字段还没有进
schema**（P0 里未冻结）。因此 `app.Serve` 回包 body 用的是 `registry.RegisterReply` / `LookupReply` 这两个
**domain 类型**，而不是生成物。

- 为什么不在 app 里手写一个「协议结构」：那会变成第二份协议定义，正是项目最怕的事。
- 影响：Java/Dart 端如果要解析这两个回包，目前只能按 registry 的字段名（`DeviceID`/`PairCode`/`ExpiresAt`，
  首字母大写）来解，与协议侧 snake_case 风格不一致。**这是已知缺口**，解锁条件：把这些回包补进
  `protocol.toml` 并重新 codegen（属架构决策，不属于 Stage B 范围，已在此登记）。

### 7.2 WebSocket 只实现 P0 需要的最小子集

没有实现：`permessage-deflate` 扩展协商、子协议选择、客户端角色（本服务端只做 server side）、
HTTP 以外的握手路径（不做静态文件服务）。当前 P0 的信令只用 NDJSON 直连与本机联调；WebSocket 实现是
「生产承载」的准备，已用 14 个用例覆盖分片/掩码/超长/ping-pong/close 五条主路径，但**没有做过真实浏览器/客户端互通测试**。

### 7.3 registry 无持久化、单锁

设备/会话都在内存，进程重启即清空。P0 设计如此（信令只做「牵线」，会话状态以两端为准），但需要明确：
**多实例部署不可行**（没有共享状态）。如果 P1 要做多实例，需要外部存储或按会话粘性路由。

### 7.4 relay 是占位值

`Relay()` 生成 32 位 hex token，但 `Port=0`、没有真实 TURN 分配（P2 才接）。回包字段形状已定，避免将来改协议。

### 7.5 e2e 是「同进程两个真 TCP 连接」

不是真正的双进程双机。它能覆盖协议序列与 socket 语义，但覆盖不到：跨机 MTU/丢包、NAT 穿透、
以及跨平台字节序（Go 端全程小端由生成物保证，已在契约门禁里逐字段校验）。

### 7.6 未做的事情（明确列出，避免误解为已完成）

- 没有做 WebSocket over TLS / 鉴权（pubkey 只是随注册透传，没有验签）。
- 没有做指标上报（`MediaStats` 是原生侧结构，信令侧不采集）。
- `signtool` 是调试工具，不做错误重试与退避。

## 8. 复现命令（全部可直接粘贴执行）

```bash
cd server/signaling

# 1) 格式与静态检查
gofmt -l .                 # 期望无输出
go vet ./...               # 期望 exit 0

# 2) 竞态 + 覆盖率（registry ≥75%、wire ≥80%）
go test ./... -count=1 -race -cover

# 3) 交叉编译并验 ELF
GOOS=linux GOARCH=amd64 go build -o ../../build/signaling-linux-amd64 ./cmd/signaling-linux
od -An -tx1 -N4 ../../build/signaling-linux-amd64     # 期望 7f 45 4c 46

# 4) 真进程冒烟（从仓库根执行）
cd ../.. && bash tools/test/smoke-signaling.sh        # 期望 exit 0，日志含 lookup_ok / heartbeat_timeout_cleaned
```

---

# QA 缺陷修复（F1–F4、F9）：信令 + 协议事实源

> 范围：F1（reply 消息进协议事实源）、F2（控制帧校验）、F3（关闭语义）、F4（ws 承载接线）、F9（`signtool bye`）。
> 所有数字来自重跑命令，输出原样粘贴。

## 1. 缺陷清单与根因

### F1（P1，阻塞联调）register/lookup 回包不在协议事实源里

**根因**：`app.Serve` 直接把 `registry.RegisterReply` / `registry.LookupReply` 丢给
`json.Marshal`，回包 id **借用请求 id**（101/102）。三个后果：
1. wire 上是 PascalCase 键（`PairCode` / `ID` / `Profile` / `Capabilities`）——**不在 schema 里**，
   等于协议之外还有第二份定义；
2. `registry.Device` 含 `Addr` / `LastSeen`，被一起序列化出去：对端地址和心跳时间戳直接泄漏给对端；
3. `connect`/`candidate` 回包根本没有 body（`send(..., nil)`），而 CONNECT 的 `session_id` 是必填字段
   ——服务器回了一条**不合法**的 CONNECT。

**修复**（自下而上三层）：
1. **事实源**：`protocol/schema/protocol.toml` 新增 `[struct.DeviceInfo]` 与 5 条 reply 消息
   （`register_reply=108` / `lookup_reply=109` / `connect_reply=110` / `candidate_reply=111` / `ping_reply=112`），
   字段全部 snake_case，只暴露对端建连必需的信息。回包字段纪律写进 TOML 注释（禁 `last_seen`/`addr`）。
2. **生成器**：`model.py` 的 `SIGNALING_COUNT` 7 → 12；三个 emit 里写死的「101..107」「17 个消息」改成
   由 schema 推导（`message_span` / `message_count_text`），否则下次加消息又会留下假注释。
3. **app**：回包一律用生成类型；`registry.Device → protocol.DeviceInfo` 的转换只允许经
   `deviceInfo()` 一处（逐字段写，所以 `Addr`/`LastSeen` 在编译期就无法出现在回包里）；
   时间统一走 `unixMilli()`（零值 → 0，不产生负数毫秒）。

### F2（P2）WebSocket 控制帧没有校验

**根因**：`readFrame` 只检查 RSV / 掩码 / 总长度。控制帧（`opcode & 0x08`）的 FIN 与 125 字节上限
完全没校验 → 「200 字节 ping」会被读进缓冲；FIN=0 的 ping（分片控制帧）被当合法帧吞掉。

**修复**：解析长度之后立刻校验 `FIN=1` 且 `length <= 125`（RFC6455 §5.5）；
`opClose` 增加 `validateClosePayload`（空载荷 / 2 字节合法码 / 1 字节一律拒绝；
合法码 = 1000–1003、1007–1014、3000–4999）；ping/pong 载荷原样回显（≤125 由前面的校验保证）。

### F3（P2）`ws.Close()` 静默吞错，而且 close 帧根本没发出去

**根因**：`Close()` 先 `markClosed()` 再 `writeFrame(opClose, nil)` —— 而 `writeFrame` 第一行就是
`state.beginWrite()`，此时必然返回 `ErrClosed`；外层又用 `_ =` 把错误吞掉。净效果：
**close 帧从未发出**，对端只能靠 TCP RST 感知，日志里没有任何线索。`ReadMessage` 的 close 回显也是 `_ =`。

**修复**：拆出 `writeFrameRaw`（不检查关闭态，只组帧 + 写锁 + `writeFully`）；
`Close()` = `markClosed` → `writeFrameRaw(opClose, 1000)` → `rwc.Close()`，两个错误 `errors.Join` 返回；
`ReadMessage` 的 close 回显、`NewWebSocketServer` 的失败清理全部改成返回/合并错误（ws.go 里已无 `_ =`）。

### F4（P2）`ws` 承载没有接线，只有单测

**根因**：`Run()` 的 accept 循环里写死 `wire.NewNDJSON(c)`，`Config` 没有承载字段，`cmd` 没有开关 ——
WebSocket 实现了却接不进去，真实部署根本用不上。

**修复**：`Config.Transport`（`ndjson` 默认 / `ws`）+ `normaliseTransport()`（未知值直接报错，
**不**静默回落）+ `app.Main` 的 `-transport` flag + `wrapConn()` 按承载包装（握手失败只丢这一条连接）。

### F9（P3）`signtool bye` 什么都没做

**根因**：`case "bye": fmt.Println("{\"bye\":true}"); return` —— 连都没连，只打印一行本地 JSON。
「服务端有没有收尾」从来没被验证过。

**修复**：`bye()` 真跑一遍：连上 → 发 ping 确认链路活着 → `CloseWrite()`（半关闭）→
读到 EOF/重置才算成功；5s 内读不到（超时）或还能收到消息都判失败，退出码 1。
输出 `{"bye":true,"server_closed":true,"elapsed_ms":N}` 供脚本断言。

## 2. 变更文件

| 文件 | 变更 |
|---|---|
| `protocol/schema/protocol.toml` | +`[struct.DeviceInfo]`、+5 条 reply 消息（108–112）、请求/应答成对约定与回包字段纪律注释 |
| `protocol/codegen/model.py` | `SIGNALING_COUNT` 7→12；+`message_span()` / `message_count_text()` |
| `protocol/codegen/emit_go.py` | 注释里的 id 区间/数量改为推导；+`message_doc()` 去重前缀 |
| `protocol/codegen/emit_cpp.py` | 同上（`kMessageCount` 注释） |
| `protocol/codegen/emit_dart.py` | docstring 去掉写死的「17 个消息类」 |
| `protocol/gen/manifest.json` | 重新生成（10 个文件 sha256） |
| `server/signaling/internal/{protocol/*_gen.go}`、`native/.../protocol_gen.hpp`、`apps/.../messages_gen.dart` | 重新生成（22 条消息 × 94 字段） |
| `server/signaling/internal/app/server.go` | 回包改生成类型 + `deviceInfo()`/`unixMilli()` 显式映射；+`Transport` 接线；`send()` 写失败留日志 |
| `server/signaling/internal/app/launch.go` | +`-transport` flag |
| `server/signaling/internal/app/server_test.go` | 断言改 reply id + 键集合 |
| `server/signaling/internal/app/helpers_internal_test.go` | **新增**：白盒测 `normaliseTransport`/`unixMilli`/`deviceInfo`/`send` 失败分支/请求-应答配对 |
| `server/signaling/internal/wire/ws.go` | 控制帧校验、close 码校验、`writeFrameRaw`、`Close` 发 1000、错误不再吞 |
| `server/signaling/internal/wire/frame_length.go` | **新增**：`EncodeFrameLength`/`DecodeFrameLength`（帧长编解码唯一实现） |
| `server/signaling/internal/wire/ws_test.go` | +6 个用例（F2×4、F3×2） |
| `server/signaling/test/harness/harness.go` | +`dialTCP`/`HalfClose`/`WriteControlFrame`/`AssertWireKeys` |
| `server/signaling/test/harness/wsclient.go` | **新增**：RFC6455 客户端（握手 + 掩码帧 + ping/pong/close） |
| `server/signaling/test/e2e/e2e_test.go` | 主链路参数化成「两种承载跑同一份断言」；+键集合断言；+bye/超大控制帧回归 |
| `server/signaling/cmd/signtool/main.go` | `bye` 真连接 + 半关闭 + 断言服务端回关 |
| `tools/test/smoke-signaling.sh` | 断言改 snake_case 键；+bye 步骤；+泄漏检查 |

## 3. 协议层变化（对端必须知道）

```
signaling 101..112（12 条）：
  101 register      102 lookup        103 connect      104 candidate
  105 relay         106 ping          107 error
  108 register_reply 109 lookup_reply 110 connect_reply 111 candidate_reply 112 ping_reply
消息总数 17 → 22，字段总数 66 → 94
```

**为什么没有 `relay_reply`（113）**：任务书建议的 id 列表里有它，但 `relay` 是
`server_to_client` 的**授权推送**，不是请求——它没有应答语义，字段（`addr`/`port`/`token`/`expires_at_ms`）
已经完整定义在 `[signaling.relay]` 里。为它硬造一条 reply 会得到一条**没有任何生产者**的 schema 条目
（e2e 也就无法用「键集合 == schema」去验证它）。所以按「请求/应答成对」的真实语义只加了 5 条，
`ping_reply` 落在 112 而不是 113。等 relay 真的改成请求/应答时再补 113 并顺延。

**另一个已知边界**：`lookup_reply.device` 没有标 `required = true`。生成器的必填校验只覆盖
`string/bytes/enum/list` 四类；struct 字段在 Go 里含切片、不可比较，无法用 `==` 判零值
（三语言各写一套 struct 必填校验属于扩功能面，本轮没做）。存在性改由两处保证：
app 的 `deviceInfo()` 总会填，e2e 的 `AssertWireKeys` 会显式断言 `device` 键必须在、且其内部键集合
== `DeviceInfo` 的字段表。这一条已登记为下轮候选。

## 4. 回归用例（Go 测试函数 69 → 85）

| 用例 | 覆盖点 |
|---|---|
| `e2e/TestSignalingMainPath/{ndjson,ws}` | **F4 主链路 ×2 承载**：register→lookup→connect→candidate→ping，每条回包都过 `AssertWireKeys` |
| `e2e/TestClientCloseMakesServerClose/{ndjson,ws}` | **F9**：半关闭后服务端必须回关（客户端读到 EOF） |
| `e2e/TestServerDropsConnectionOnOversizedControlFrame` | **F2 QA 复现**：200 字节 ping → 服务端判协议错误并断开（`err=EOF`） |
| `wire/TestWebSocketRejectsOversizedPingPayload` | 200 字节 ping → `ErrBadFrame`，错误信息指明控制帧 |
| `wire/TestWebSocketAcceptsMaxSizeControlPayload` | 125 字节 ping 必须放行并原样回显 pong（不能把合规上限也拒掉） |
| `wire/TestWebSocketRejectsFragmentedControlFrame` | FIN=0 的 ping → `ErrBadFrame` |
| `wire/TestWebSocketRejectsInvalidCloseCode` | 1 字节载荷 / 1004 / 1005 / 2999 四种非法 close |
| `wire/TestWebSocketCloseSendsNormalCloseFrame` | **F3**：`Close()` 先发 close 帧，状态码 1000 |
| `wire/TestWebSocketCloseReportsSendFailure` | **F3**：写 close 失败必须返回错误（不再 `_ =`） |
| `app/TestDeviceInfoDropsInternalState` | **F1 核心**：映射后序列化，`addr`/`last_seen`/对端 IP 一个都不能出现；切片深拷贝 |
| `app/TestWireRepliesAreReplyMessages` | 5 组请求/应答 id 配对，reply 的 direction 必须 `server_to_client` |
| `app/TestNormaliseTransport*` / `TestRunRejectsUnknownTransport` | **F4**：未知承载报错，不静默回落 |
| `app/TestUnixMilli*` / `TestSendLogs*Failure` | 时间映射边界；**F3** 的「写失败/编码失败必须留痕」 |

（`F2` 里「非控制 opcode 的 FIN=0 首帧允许」由既有 `TestWebSocketFragmentedMessageIsReassembled` 覆盖：
`binary(FIN=0) + continuation(FIN=0) + continuation(FIN=1)` → 重组成 `hello`；该用例未改。）

## 5. 验证输出（真实粘贴）

```
$ python protocol/codegen/gen.py
codegen: wrote 4, unchanged 7, total 11 (schema_rev=1)
$ python protocol/codegen/gen.py --check
codegen check: 11 file(s) up to date (schema_rev=1, messages=22, errors=13)      ← exit 0

$ python tools/ci/contract_check.py
PASS contract checks=18 files=10 schema_rev=1 messages=22×94字段 enums=11 constants=8 errors=13
  [ok] go_messages:   22 条消息 × 94 字段，名字/顺序/类型全等
  [ok] go_message_meta: 22 条 meta（名/命名空间/方向/编码）全等
  [ok] cpp_messages:  22 条消息 × 94 字段，名字/顺序/类型全等
  [ok] dart_messages: 22 条消息 × 94 字段，wire 名/顺序/类型全等
  [ok] manifest_hashes: 10 个文件 sha256 全部匹配（完整 64 位十六进制，不截断）

$ cd server/signaling && gofmt -l .        # 无输出
$ go vet ./...                             # exit 0
$ go test ./... -count=1 -race -cover
ok  nycdesk/signaling/internal/app        coverage: 82.0% of statements
ok  nycdesk/signaling/internal/registry   coverage: 90.4% of statements
ok  nycdesk/signaling/internal/wire       coverage: 83.5% of statements
ok  nycdesk/signaling/test/e2e            [no statements]

$ go test ./test/e2e/... -count=1 -race -v | grep -E "^(=== RUN|--- PASS)"
=== RUN   TestSignalingMainPath
=== RUN   TestSignalingMainPath/ndjson
=== RUN   TestSignalingMainPath/ws
--- PASS: TestSignalingMainPath (0.01s)
=== RUN   TestClientCloseMakesServerClose
=== RUN   TestClientCloseMakesServerClose/ndjson
=== RUN   TestClientCloseMakesServerClose/ws
--- PASS: TestClientCloseMakesServerClose (0.00s)
=== RUN   TestServerDropsConnectionOnOversizedControlFrame
    e2e_test.go:266: oversized_ping_disconnected err=EOF
--- PASS: TestServerDropsConnectionOnOversizedControlFrame (0.00s)

$ bash tools/test/smoke-signaling.sh
  - register 成功，pair_code=364055
lookup_ok device=smoke-host candidates=1
  - 配对码一次性生效（第二次 PAIR_CODE_INVALID）
  - connect 成功（回包 id=110）
  - candidate 交换成功
  - ping nonce 回显正确
  - bye 成功（服务端已关闭连接）
heartbeat_timeout_cleaned device=smoke-ghost code=DEVICE_OFFLINE
smoke-signaling: PASS（主链路 7 步 + 心跳超时清理 1 步）                        ← exit 0
```

覆盖率对比（修复前 → 修复后）：app 81.0% → **82.0%**、registry 90.4% → **90.4%**、wire 83.2% → **83.5%**。
（app 中途一度掉到 76.5%：新增的映射/承载/日志分支没有被覆盖。补了
`helpers_internal_test.go` 之后回到 82.0%，不是靠排除统计口径。）

## 6. 一处必须说明的实现取舍

`AssertWireKeys` 的「期望键集合」来自**生成结构体的 json tag**（反射），而不是运行时读 TOML。
理由：Go 标准库没有 TOML 解析器（D1 只在 Python 侧用 `tomllib`），而「结构体 == schema」
这条链已经由 `contract_check.py` 的字段级断言（22×94 字段，三语言）守住。
两条独立断言叠加，等价于「回包键集合 == TOML 字段表」，且不需要给 Go 侧塞一个 TOML 解析器。

---

# 收尾轮：F3 终版（顺序即正解）、F4 真子进程、F11 冒烟双承载

> 本章的结论覆盖 §5 里的旧数字（覆盖率 wire 83.5% → **84.7%**，冒烟 1 轮 → **2 轮**）。
> 所有输出重新跑过、原样粘贴。

## 1. F3 的最终形态：不是「绕过闸门」，而是「把顺序摆正」

第一版缺陷的特征是：`Close()` 里 `markClosed()` 先置位，然后 `writeFrame()` → `beginWrite()`
立刻返回 `ErrClosed`，而这个错误被 `_ =` 吞掉 —— **close 帧一次都没发出去**，对端只能看到 EOF/RST。

有一版中间实现加了个 `writeFrameRaw` 去「绕开 `closed` 判断」。方向是错的：
那等于让关闭动作绕过自己刚放下的并发闸门。**正解是把顺序摆正 + 用 `sync.Once` 保证只发一次**：

```go
// ws.go（服务端） 与 ws_client.go（客户端）同一套语义
func (c *wsConn) Close() error {
	c.closeOnce.Do(func() {
		c.state.markClosed()                                        // 1) 先关闸：此后 WriteMessage 立即 ErrClosed
		sendErr := c.writeFrameClosing(opClose, closePayload(closeNormal)) // 2) 再发 close(1000)
		if sendErr != nil {
			sendErr = fmt.Errorf("wire: ws send close frame: %w", sendErr)
		}
		c.closeErr = errors.Join(sendErr, c.rwc.Close())              // 3) 最后关底层连接；错误全部返回
	})
	return c.closeErr
}
```

为什么这个顺序是对的：

- **先关闸**保证 close 帧之后不会再有数据帧（否则是协议违规：「close 之后还发 data」）；
- close 帧本身必须穿过闸门，所以它走 `writeFrameClosing`——这个函数**照样持 `writeMu`**
  （帧不会交织），跳过的只是「是否已关闭」的一次性判断，而这正是关闭动作需要的；
- `closeOnce` 让序列整体只跑一次；`closeErr` 被缓存，第二次 `Close()` 返回同一份结果，
  「发不出去」这个事实不会被第二次调用抹成 `nil`。

**三个新用例把这个语义钉住**：

| 用例 | 断言 |
|---|---|
| `wire/TestWebSocketCloseSequenceRunsExactlyOnce` | 连调 3 次 `Close()`，对端只应收到 **1 个** close 帧（多帧说明没用 `sync.Once`，0 帧说明又回到老 bug） |
| `wire/TestWebSocketCloseReportsSendFailure` | 对端已断时 `Close()` 必须返回 `io.ErrClosedPipe`，**且第二次调用仍返回同一错误** |
| `wire/TestWebSocketClientCloseSendsNormalCloseFrame` | 客户端侧对称实现：对端读到 opcode 0x8 + 2 字节状态码 1000 + 掩码位 |

## 2. F4 终版：`--transport ws` 走**真实子进程**

`harness.StartServer` 是在测试进程内调 `app.Run`，它证明「代码路径通」，证明不了
「`-transport` 这个 flag 在真二进制里接上了没有」「真 socket 上握手能不能过」。
B-P2-3 之所以能掩盖另外两个缺陷，就是因为没人跑过真实进程。

`test/e2e/subprocess_test.go`（新增）：

- `serverBinary()` 用 `go build -o <tmp> ./cmd/signaling-windows` 构建真二进制（包级 `sync.Once`，两个用例共用）；
- `startRealServer()` 起进程、轮询日志里 `listen=<addr>` 拿到端口，`t.Cleanup` 里 Kill + Wait；
- `TestWebSocketTransportOnRealProcess`：先断言日志含 `transport=ws`（**flag 真的到了 `Run`**，
  这是进程内测试做不到的），再用**同一份** `driveMainPath()` 跑 register→lookup→connect→candidate→ping；
- `TestRealProcessHeartbeatAndBye`：真进程上验心跳超时清理 + 半关闭回关。

主链路断言只有一份（`driveMainPath(t, addr, tr)`），进程内与子进程共用——否则两份断言迟早漂移，
复制门禁也会把几乎相同的用例判成重复块（这是对的）。

**生产调用点取证**（F4 要求「非测试文件里存在 `NewWebSocketServer` 调用点」）：

```
$ grep -rn "NewWebSocketServer" --include=*.go server/signaling | grep -v _test
server/signaling/internal/app/server.go:160:		conn, err := wire.NewWebSocketServer(c, wire.WSOptions{})
server/signaling/internal/wire/ws.go:68:// NewWebSocketServer 完成握手并返回可用的 Conn（失败时连接已关闭）。
server/signaling/internal/wire/ws.go:69:func NewWebSocketServer(rwc io.ReadWriteCloser, cfg WSOptions) (Conn, error) {
```

`app.wrapConn()` 是唯一入口：`ws` 走握手（失败就记日志 + 关连接，不静默降级成 ndjson），
`ndjson` 直接包 `NewNDJSON`。`signtool` 侧另有客户端调用点（见 §3）。

## 3. F11：冒烟脚本跑**两轮**（ndjson + ws）

e2e 的 ws 覆盖在测试进程内，冒烟跑的是**真实二进制 + 真实 socket**，两者互补。
脚本改成 `run_round()` 函数，`for TRANSPORT in ndjson ws` 各跑一遍完整链路
（7 步主链路 + 心跳超时清理 + 进程退出），断言行只多一个 `transport=` 字段，方便 CI 直接 grep。

为此 `signtool` 新增 `-transport ndjson|ws`，并把「客户端角色」的实现放进了 `internal/wire`
（`ws_client.go`，`NewWebSocketClient` / `DialWebSocket`）——不可能为了冒烟在 shell 里手搓 ws 握手。

真实输出：

```
$ bash tools/test/smoke-signaling.sh
smoke-signaling: 构建二进制
smoke-signaling: [ndjson] 第一段 · 主链路（心跳超时 30s，排除 Sweep 干扰）
  - 服务器监听 127.0.0.1:54084（pid=1451，日志 main-ndjson.log）
  - register 成功，pair_code=914415
lookup_ok transport=ndjson device=smoke-host candidates=1
  - 配对码一次性生效（第二次 PAIR_CODE_INVALID）
  - connect 成功（回包 id=110）
  - candidate 交换成功
  - ping nonce 回显正确
  - bye 成功（服务端已关闭连接）
  - 第一段（ndjson）：进程已退出（Windows/Msys exit=143，TerminateProcess，不计为优雅退出）
smoke-signaling: [ndjson] 第二段 · 心跳超时清理（心跳 400ms / Sweep 30ms）
heartbeat_timeout_cleaned transport=ndjson device=smoke-ghost code=DEVICE_OFFLINE
smoke-signaling: [ws] 第一段 · 主链路（心跳超时 30s，排除 Sweep 干扰）
  - 服务器监听 127.0.0.1:54097（pid=1525，日志 main-ws.log）
  - register 成功，pair_code=432003
lookup_ok transport=ws device=smoke-host candidates=1
  - 配对码一次性生效（第二次 PAIR_CODE_INVALID）
  - connect 成功（回包 id=110）
  - candidate 交换成功
  - ping nonce 回显正确
  - bye 成功（服务端已关闭连接）
smoke-signaling: [ws] 第二段 · 心跳超时清理（心跳 400ms / Sweep 30ms）
heartbeat_timeout_cleaned transport=ws device=smoke-ghost code=DEVICE_OFFLINE
smoke-signaling: PASS（ndjson + ws 各一轮：主链路 7 步 + 心跳超时清理 1 步）   ← exit 0
```

（`kill -TERM` 在 Msys 上是 `TerminateProcess`，exit=143；「优雅退出」由 `internal/app` 的
`TestRunStopsOnCtxCancel` 在进程内验证。这一点第一轮就写进脚本注释了，不是新出现的偏差。）

## 4. 顺带的去重：新增代码把复制率顶到 2.87%，靠真消除拉回 1.73%

新增 ws 客户端 + 真进程用例后，`runall.py` 的 dup 一度到 `2.87%`（阈值 3%）——离红线只剩 4 个千分点。
处理方式是**真去重**，不是排除文件、也不是调阈值：

| 复制块 | 处理 |
|---|---|
| 三处「关闭幂等 + 关闭后写失败」逐行相同 | 抽出 `helpers_test.go: assertCloseIsIdempotent`，NDJSON / WS 服务端 / WS 客户端三处复用；删掉一个子集用例 |
| 四处「`ErrBadFrame` + 错误文案含关键字」 | 抽出 `assertBadFrameMentions`；顺带删掉 6 行重复的 `errors.Is` + `strings.Contains` 样板 |
| 两处「跳过握手 + 读一帧 + 解掩码」 | 抽出 `skipHandshakeRequest` / `readClientFrame` |
| 126/127 扩展长度在两个测试读取器里各写一遍 | 抽出 `decodeTestFrameLength`（**测试侧独立实现**，故意不复用生产 `DecodeFrameLength`，否则编解码错得对称就发现不了） |
| e2e 与子进程 e2e 的半关闭断言 | 抽出 `assertServerClosedAfterHalfClose`（并补了「不能是 3s 超时」这条更严的判据） |
| registry 三处「配对码已失效」 | 抽出 `assertPairCodeInvalid`（三处文案不同、行为必须相同：消费后 / 清理后 / 过期后） |
| 生产侧帧组装（服务端/客户端） | 抽进 `ws_frame.go`（`appendFrame` + `frameWriter`），掩码与否变成参数 |

结果：`PASS dup ratio=0.017257 threshold=0.03 files=54 tokens=1056/61192 blocks=10`（比修复前的 1.58% 只高 0.15pp）。

**剩下的重复是有意的**：`ws.go` ↔ `ws_client.go` 的 `readFrame` / `ReadMessage` 是**镜像**关系
（掩码校验方向相反、控制帧错误文案不同）。硬合成一份只会引入一个「角色开关」，
比两份 20 行更难读，也更容易在 F2 的校验位置上出错。这一点在代码注释里写明了理由。

## 5. 协议元数据：`lookup_reply.device` 的 required（按裁决「元数据先立」）

- `protocol/schema/protocol.toml` 的该字段标上 `required = true`，上方注明 **generator TODO**：
  `model.required_fields` 目前只覆盖 `string / bytes / list / enum`，**结构体字段不参与生成校验**；
- `protocol/README.md` 新增第 7 节「已知缺口」：记这条缺口的现状与 e2e 兜底位置
  （`TestSignalingMainPath` 断言 `device` 键存在 + `AssertWireKeys` 校验其键集合 == `DeviceInfo`）；
- 同节写明 `relay` **不是缺口**：RELAY 是 server→client 的授权推送，没有请求-应答语义，
  不设 `relay_reply`（为一个没有生产者的消息造 schema 条目 = 死条目，违反「单一事实源 = 可用事实源」）。

改完重跑：`codegen: wrote 3, unchanged 8`（C++/Dart 的字段注释随之变成 `// required` / `必填。`），
`gen.py --check` 仍然 `11 file(s) up to date`，`contract_check` 仍 `checks=18`。

## 6. 终态回归数字

```
$ cd server/signaling && gofmt -l .        # 无输出
$ go vet ./...                             # exit 0
$ go test ./... -count=1 -race -cover
ok  nycdesk/signaling/internal/app        coverage: 82.0% of statements
ok  nycdesk/signaling/internal/registry   coverage: 90.4% of statements
ok  nycdesk/signaling/internal/wire       coverage: 84.7% of statements      ← 83.5% → 84.7%
ok  nycdesk/signaling/test/e2e            [no statements]

$ go test ./test/e2e/... -count=1 -v | grep -E "^(=== RUN|--- PASS)"
=== RUN   TestSignalingMainPath/ndjson            --- PASS
=== RUN   TestSignalingMainPath/ws                --- PASS
=== RUN   TestHeartbeatTimeoutCleansDevice        --- PASS
=== RUN   TestErrorCodesAreWireReadable           --- PASS
=== RUN   TestClientCloseMakesServerClose/ndjson  --- PASS
=== RUN   TestClientCloseMakesServerClose/ws      --- PASS
=== RUN   TestServerDropsConnectionOnOversizedControlFrame --- PASS
=== RUN   TestWebSocketTransportOnRealProcess     --- PASS   ← 真子进程 --transport ws
=== RUN   TestRealProcessHeartbeatAndBye          --- PASS   ← 真子进程 心跳清理 + bye
    subprocess_test.go:144: real_server pid=18412 addr=127.0.0.1:63236
    subprocess_test.go:187: heartbeat_timeout_cleaned device=e2e-real-ghost code=DEVICE_OFFLINE ...
    subprocess_test.go:199: bye_ok transport=ws-real server_closed=true

$ python tools/ci/runall.py
PASS dup ratio=0.017257 threshold=0.03 files=54 tokens=1056/61192 blocks=10
PASS boundary files=0 violations=0 platform_loc={'native/win_media': 0, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=10 schema_rev=1
PASS metrics reuse=n/a(平台层 0 行,不可度量) (min 0.6) dup=0.017257 platform_loc=0
$ python tools/ci/runall.py --selftest
SELFTEST 7/7 DETECTED -> OK
```

Go 用例函数：**85 → 104**（ws 客户端 16 + 子进程 2 + 其余为本轮的拆分与新增）。

## 7. 补丁：`close-frame` 的 TOCTOU（QA 复验提出，冻结点后 15 行）

**QA 的推演成立**：第一版 `writeFrame()` 里 `c.state.beginWrite()` 在**锁外**，
通过之后才进 `frameWriter.write()` 拿 `writeMu`。两步之间有一道缝：

```
WriteMessage: beginWrite() 通过（此刻未关闭）            ← 已「越过闸门」
Close:        markClosed() → 拿锁 → 写 close(1000) → 放锁 → rwc.Close()
WriteMessage: 现在才拿到锁 → 写出 data 帧              ← close 之后还有 data 帧
```

这是 RFC6455 §5.5.1 明令禁止的帧序违规，抓包时表现为「对端莫名断链」，极难归因。

**修法**（把闸门挪进锁内，最小面）：`frameWriter.write(dst, gate, opcode, payload, mask)`
在 `writeMu.Lock()` **之后**才调 `gate()`，随后 `appendFrame` 与写出**一并持锁**；
`wsConn.writeFrame` / `wsClientConn.writeFrame` 把 `c.state.beginWrite` 当 gate 传进去，
`Close()` 的关闭序列传 `gate = nil`（关闭动作必须穿过自己刚放下的闸门）。
顺带把 `appendFrame` 也挪进锁内——1MiB 载荷时组帧拷贝是微秒级，放锁外会把窗口放大若干个数量级。

**回归用例** `wire/TestWebSocketCloseIsLastFrameUnderConcurrency`（`-race`）：
`recordingConn` 假连接**在 Close 之后仍接受写入并记录帧序**（真连接会用 `ErrClosed`
把违规伪装成一次正常错误，而这里要的是「违规是否真的被发出去了」这一事实）；
300 轮 × 1MiB，每轮 goroutine `WriteMessage` 与 `Close()` 并发，断言
「close 帧必须是最后一帧（其后再无帧）+ close 只出现一次 + `WriteMessage` 的错误只能是 `ErrClosed`」，
另加一条**确定性**断言：`Close()` 返回后再 `WriteMessage` 必须 `ErrClosed`（不依赖竞速）。

> 一条写清楚免得后人改错：「写者一定拿到 `ErrClosed`」**不是**可断言的命题。写者先拿到 `writeMu` 时，
数据帧先出去、close 随后，这是完全合法的「写完再关」；强行断言它会让用例随机红。
真正的不变量是**帧序**，不是写者的返回码。

**能抓到旧写法（变异验证）**：把代码改回旧形态（闸门锁外 + `appendFrame` 锁外），300 轮内命中：

```
--- FAIL: TestWebSocketCloseIsLastFrameUnderConcurrency (0.00s)
    ws_test.go:551: 第 134 轮 close 帧之后还有帧：帧序 [8 2]
```

（第几次命中随调度变化；第一次做这个变异时是在第 0 轮就命中。）

诚实说明用例强度：只把闸门挪回锁外、`appendFrame` 留在锁内，跑 600 轮**没触发**
（函数调用 + 加锁的缝太窄）。所以这条用例的检测力依赖「大载荷在缝里拷贝」，
不是确定性证明——它防的是「关闭逻辑被整段重写回旧形态」这类粗回归，注释里写明了这一点。

**镜像漂移的锚点**（QA 提的另一条）：服务端 `TestWebSocketRejectsUnmaskedClientFrame`
（未掩码的客户端帧一律拒绝）；客户端 `readClientFrame` 断言掩码位
+ 新增金丝雀「掩码 key 全 0 即失败」（概率 2^-32，出现即随机源退化）。
任一侧朝「忘了掩码」漂移都会立刻红。

补丁后复测：`wire` 84.6%（新 gate 包装的分支已覆盖）、其余包不变、冒烟双承载 exit 0、
`runall.py` 四道 PASS（dup 数字见 `reports/stage-b-metrics.md`：该比率的分母含 QA 独立套件的 token，
随其演进而变，所以本节不硬编一个会过期的数字；写这条时实测 1.8%，阈值 3%）。
