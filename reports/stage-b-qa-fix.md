# Stage B 修复轮增量复验（F1–F12 + 10 项定向证伪）

> 验证者：QA（严过关）。立场：**证伪** —— 工程师的"已修"只作为待验假设，每条都自造输入、自己断言、并配一个"关掉修复点必须复现缺陷"的反向验证。
> 报告归属：这是**增量**报告。Stage B 主报告是 `reports/stage-b-qa.md`（42034 bytes，他人产出，本次未改动一个字节）。
> 阶段状态：**Stage B 已冻结**，工程师 F1–F12 交付完毕（F12 = 我提出的 close-frame 并发窗口）；本次验证期间未改任何产品代码/生成物/门禁脚本（哈希对账见 §1.2）。

---

## 0. 结论

```
QA VERDICT: PASS-WITH-ISSUES（可关闭 Stage B）
```

| | |
|---|---|
| 阻断（P0/P1） | **0** |
| 中等（P2） | **0**（原 4 条全部真修好，逐条有反向验证） |
| 轻微（P3） | **2**（`retry_after_ms:0` 语义含混；覆盖率数字 0.1pp 抖动） |
| 原 P1（register/lookup 回包绕过协议事实源） | **已修好**，且我按三语言字段表独立核对（63 条断言） |
| Go 回归套件 | 已入库 `server/signaling/test/qa/`，**22 个测试函数 / 36 个测试项全绿**，对 dup 贡献 **0 token** |
| F12（close-frame 并发窗口） | **已修**：闸门检查挪进 `writeMu`，`appendFrame` 也进锁；我的并发用例 300 轮 ×1MiB 全过 |
| Stage B 能否关闭 | **能**（P3 两条都不阻断，已带进 Stage C 待办） |

一句话：**上一轮我报的 4 条 P2 全部真修好了，不是"改成看起来对"；我自己提的 F12 窗口也已修掉**。剩下的只有两条口径问题。

---

## 1. 冻结基线与范围

### 1.1 验证环境

Windows 10 + Git Bash；g++ 16.1.0 (MinGW-w64 UCRT)；CMake 4.3.1 + Ninja 1.13.2；Go 1.26.3 windows/amd64；Python 3.13。验证时间窗 2026-11-21 18:06–18:35 UTC。

### 1.2 冻结基线（哈希快照）

```
protocol/schema/errors.toml          9185c5089a4a5d2f5c2966e1b4c6f0d027db1af88af715e7e2e038ed14c39a79
protocol/schema/protocol.toml        433a4646a6b8d393c995e285962f01bb739399fd4f3954af86fe0377ba6f4e27
protocol/gen/manifest.json           ee8f58bf3f14dd21504a5732da42af8897674214d4c7873da8359095df1ae558
internal/wire/ws.go                  6faaea34d635164968b5a7c7c198d66df02b6c42a7ef56cd233d018e2ffa501b
internal/wire/ws_frame.go            da8f979280544782da8f87e575a6c4905eed76f095f34117f9c910b1b336a30d
internal/wire/ws_client.go           38bed0e841234817ecb00667a3d8995c74bd6bdaab3279a8194c72e8a74110de
internal/app/server.go               ed292872e4187357c9f5b870c3d903cd4642285b601c036eb2758f8fd5b8c96a
native/.../protocol_gen.hpp          7b4b5002bb4fe353229f5ec022995854d2c97db3518b7542c5f8e57a25bfe76e
```

**验证结束后逐文件复核，8 个哈希全部未变**（`diff baseline-hashes.txt after-hashes.txt` 空输出）——包括我在 F10 做变异时临时改过的 `protocol_gen.hpp` 与 F1 变异时改过的 `protocol.toml`，两者都已按字节还原。证据：`reports/evidence/stage-b-fix/{baseline,after}-hashes.txt`。

### 1.3 我造了什么（都放 `tests/qa/software-qa-engineer/`）

| 文件 | 用途 | 断言数 |
|---|---|---|
| `stage_b_fix_qa.cpp` | F5/F6/F7/F8 独立复验（**不用** `tests/native/mini_test.hpp`，失败收集用 lambda + vector，不同形状） | 62 |
| `ws_e2e.sh` | F4/F9/F11 真子进程 + ws 承载全链路（自己解析回包、自己断言，不复用冒烟脚本） | 7 步 |
| `check_reply_fields.py` | F1 三语言 reply 字段表 vs TOML（**不复用** `protocol/codegen/model.py`，用 `tomllib` + 正则直读） | 63 |
| `server/signaling/test/qa/{qa_test.go,ws_rules_test.go}` | Go 回归套件（入库） | 20 函数 / 34 项 |

---

## 2. 10 项验证总表

| # | 项 | 我的输入（自造） | 实际结果 | 判定 |
|---|---|---|---|---|
| 1 | F1 回包 schema 化 | 真进程 5 类请求 + 三语言生成物直读 + schema 加字段变异 | 5 条 reply(id 108–112) 键集合**逐字相等**、无 PascalCase、DeviceInfo 无 `addr/last_seen`；变异后 `gen --check` exit 1（4 文件漂移）、contract exit 1（go/cpp/dart 均 `3 != 4`） | **真修好** |
| 2 | F2 控制帧 | 200B ping、126B ping、125B ping、FIN=0 的 ping/close、FIN=0 文本首帧 | 200/126/FIN=0 全部断开或 `ErrBadFrame`；**125B 必须放行**且回 pong；FIN=0 文本仍可分片重组 | **真修好**（含"别改过头"的反向断言） |
| 3 | F3 + F12 close 语义 | 正常 Close、并发 Close×3、对端先断、300 轮×1MiB Close∥WriteMessage、阻塞式假连接确定性交错 | 对端收到 `opcode=0x8` + code **1000**；并发 3 次只 1 帧；对端先断两次都非 nil；**close 恒为最后一帧且恰好 1 个**；Close 返回后再写必 `ErrClosed`（确定性）；在途写完成前 Close 不会出队（确定性） | **真修好（双层）** |
| 4 | F4 接线 | `grep` 非测试调用点 + 真 `-transport ws` 子进程 + signtool 全链路 | `internal/app/server.go:160` 有调用点；日志 `transport=ws`；register/lookup/ping/bye 全通 | **真修好** |
| 5 | F5 退避 | switch_fn 恒失败，16/40 帧；再关冷却做反证 | 16 帧 **1 次**、40 帧 **3 次**；冷却=0 时同条件 **9 次** | **真修好**（退避是承重的） |
| 6 | F6 黑帧 | 全黑、纯白、1 字节、周期 7px/20% 亮度**错位**条纹、NV12 Y-only、少 1 字节 | 全黑→UniformBlack、纯白→Content、1B/少1B→NoData、条纹→Content；退化采样(7/7/7)对同帧→UniformBlack（缺陷复现） | **真修好** |
| 7 | F7 漂移 | 1.0/1.25/1.5/2.0 四种 scale：+1−1×1000、+3−3×1000、+1×100；再每帧新建对象做反证 | 净位移恒 0；100×+1 与 `round(100*scale)` 误差 ≤1；每帧重置时 150% 下累计 **200 ≠ 150** | **真修好** |
| 8 | F8 锁屏 | 锁屏 20 帧黑、锁屏 8 帧 NoFrame、重新锁屏、解锁后逐帧推进 | 锁屏黑帧 0 次切换；**NoFrame 不豁免**（第 8 帧降级，符合 header 取舍）；解锁后第 8 帧才降级且 streak=8 | **真修好**（按设计取舍验，不按我原先的猜测） |
| 9 | F9/F11 bye + 冒烟 | 真服务端 + `bye`；不可达地址反证；客户端半关闭 | `{"bye":true,"server_closed":true}`；不可达 exit 1；半关闭后服务端 3s 内关连接（读到 EOF）；冒烟 ndjson+ws 双轮 PASS | **真修好** |
| 10 | F10 包头测试 + 快照 | 读测试 4 点覆盖 + 变异 `WriteLe16` 为大端 + 全量回归 | 4 点全覆盖（含 `static_assert offsetof`）；变异后 **5/8 用例红、11 处断言失败**；还原后 103 用例全绿 | **真修好**（测试有判别力） |

---

## 3. 逐条明细

### F1 回包 schema 化（原 P1：register/lookup 回包绕过协议事实源）

**修好到什么程度**：不只是"加了两个字段"，而是**新增了 5 条 reply 消息**（108–112），请求/应答成对。真进程抓到的原始 JSON：

```
register → {"id":108,"body":{"device_id":"qa-ws-dev","pair_code":"568947","expires_at_ms":...}}
lookup   → {"id":109,"body":{"device":{"device_id":...,"pub_key":...,"profile":"office","capabilities":["h264"]},
                             "candidates":[{"addr":"127.0.0.1","port":5000,"priority":1,"proto":"udp","kind":"host"}],
                             "expires_at_ms":...}}
ping     → {"id":112,"body":{"nonce":7,"sent_at_ms":...,"server_at_ms":...}}
```

**断言**（不是"看起来对"）：
- 键集合与 schema **逐字相等**：`register_reply[device_id expires_at_ms pair_code]`、`lookup_reply[candidates device expires_at_ms]`、`DeviceInfo[capabilities device_id profile pub_key]`、`error[code message retry_after_ms]`、`connect_reply[device_id session_id]`、`candidate_reply[session_id]`、`ping_reply[nonce sent_at_ms server_at_ms]` —— 连**可选字段**都输出了，所以是"逐字相等"而不是"required 齐全"。
- 递归断言**任何层级都不许出现 PascalCase 键**（`assertNoPascalCase` 走 map/slice）；`DeviceInfo` 显式断言**不得**出现 `addr / last_seen / LastSeen / Addr / ID / PairCode`。
- 三语言字段表独立核对：**63 条断言**，5 条 reply × (Go struct json tag 顺序 / Go 常量 ID / C++ 成员名顺序 / C++ 枚举值 / Dart toJson 键顺序 / Dart messageId / Dart 构造参数) 全等。

**反向验证（判别力）**：往 schema 的 `ping_reply.fields` 加一个 `qa_probe_field`（不重新生成）：
```
gen.py --check   → exit 1，"codegen drift detected (4 file(s))"
contract_check   → exit 1，go/cpp/dart 三行 FAIL：id=112 字段 数量 3 != schema 4
```
还原后两者均 exit 0（`protocol.toml` sha256 回到 `433a4646…`）。**说明契约门禁真的会因为我这次改动而响，不是摆设。**

**一处观察（不是缺陷）**：普通错误（`PAIR_CODE_INVALID` / `DEVICE_OFFLINE`）也带 `retry_after_ms: 0`。schema 只说"RATE_LIMITED 必填"，0 是合法 u32，所以不算违规；但客户端无法区分"没有重试建议"与"立刻重试"。记为 P3-2。

### F2 控制帧（原 B-P2-1）

| 输入 | 期望 | 实际 |
|---|---|---|
| ping 载荷 200B | 断开 | 读回包 EOF（服务端断开） |
| ping 载荷 **126B** | 断开 | 断开 |
| ping 载荷 **125B** | **放行并回 pong** | `opcode=0xA`，125 字节原样回显 |
| ping FIN=0 | `ErrBadFrame` | `wire: malformed frame: 控制帧不允许分片（opcode 0x9 的 FIN=0）` |
| close FIN=0 | `ErrBadFrame` | 同上（opcode 0x8） |
| text FIN=0 + continuation | 允许（非控制帧可分片） | 重组为 `abcdef` |

关键点：**125 字节必须放行**这条是"别改过头"的守门断言——如果修法写成 `>= 125` 就会红。另：我的客户端帧全部带掩码（`masked=true`），所以长度判断走的是**解掩码路径之后**的逻辑，不是只测未掩码分支。

### F3 + F12 close 语义（原 B-P2-2 `close-frame`）

**第一层（F3，关闭握手）**
- 正常 `Close()`：对端读到 `opcode=0x8`，载荷 `03 E8` = **1000**，不是空载荷。
- 并发 `Close()` ×3：对端只收到 **1 个** close 帧，之后 EOF。
- 对端先断：两次 `Close()` 都返回**非 nil**，且第二次返回同一份错误（`closeErr` 未被覆盖成 nil）。

**第二层（F12，我上一轮提出的并发窗口）**

我提的问题：`beginWrite()` 在 `writeMu` 之外，`appendFrame` 也在锁外，于是"已过闸门、还没拿到锁"的写者可能在 close 帧之后写出一帧数据（违反 RFC6455 §5.5.1）。

工程师的修法我逐行核对过（`internal/wire/ws_frame.go:60-68`、`ws.go:326-344`）：
- `frameWriter.write(dst, gate, opcode, payload, mask)`：`writeMu.Lock()` **之后**才 `gate()`，`appendFrame` 与写出都在锁内；
- `writeFrame` 传 `gate = c.state.beginWrite`（不再自己先查一遍）；
- `Close()` 的关闭序列 `writeFrameClosing` 传 `gate = nil`（关闭动作要能穿过自己刚放下的闸门）。

**为什么这样就对**（我自己的推理，不是抄他的注释）：闸门在锁内 ⇒ 任何通过闸门的写者都持有 `writeMu`；`Close()` 的 close 帧也要拿同一把锁 ⇒ close 帧不可能插到"已通过闸门的写"之前。`markClosed()` 仍在锁外，但它在 close 帧拿锁之前完成，所以 close 帧之后拿锁的写者一律 `ErrClosed`。**结论：帧序不变量成立。**

**我的三条用例**（`test/qa/ws_rules_test.go`，不看他的实现细节，只按契约写）：

| 用例 | 形状 | 断言 | 确定性 |
|---|---|---|---|
| `TestWSCloseIsLastFrameUnderConcurrency` | 假连接（**Close 之后仍接受写入并记录**——真连接会用 `ErrClosed` 把违规伪装成一次正常错误）、300 轮 × 1MiB、goroutine 写 ∥ Close | close 恰好 1 个、且是最后一帧 | 统计性 |
| `TestWSWriteAfterCloseRejected` | Close 返回后连写 5 次 | 每次 `errors.Is(err, wire.ErrClosed)`；帧序不再增长；最后一帧是 close | **确定性** |
| `TestWSCloseWaitsForInFlightWrite` | 阻塞式假连接：写者进 `Write` 后卡住，再并发 Close | 300ms 内 Close 不得完成；放行后帧序 = `[binary, close]` | **确定性** |

**强度边界（如实写）**：第一条是统计性检测，不是确定性证明——它的检出能力依赖载荷在组帧拷贝期间把交错窗口放大。本机 300 轮 ×1MiB **未复现**旧行为；工程师把实现改回旧形态时第 0 轮即命中（帧序 `[8 2]`）。

**关于"确定性触发"（team-lead 说的加分项）**：我尝试过，**结论是做不到**，原因不是偷懒——`frameWriter` 与 `state` 都是包内私有，测试在 `qa_test` 包外，无法注入"在 gate 与 Lock 之间阻塞"的钩子；唯一能注入的是 `rwc`，而它只能阻塞"写"本身。用阻塞 `rwc` 构造的任何交错，在旧代码下同样得到 `[data, close]`（旧代码的窗口在 gate 之后、Lock 之前，不经过 `rwc`）。所以旧实现只能靠调度概率复现，这也是工程师那条用例要写"1MiB + 多轮"的原因。**我不编造确定性用例来凑加分。**

### F4 接线（原 B-P2-3）

- `grep -rn NewWebSocketServer --include=*.go | grep -v _test.go` → `internal/app/server.go:160`（`wrapConn` 内）。**非零调用点成立。**
- 真子进程：`signaling-windows.exe -transport ws` 首行日志 `listen=127.0.0.1:61003 transport=ws`；随后 `register device=qa-ws-dev` / `lookup device=qa-ws-dev`。
- `signtool register/lookup/ping/bye -transport ws` 全通（回包 ID 108/109/112）。

### F5 退避

期望算式（我给的）：首个降级点在 `black_frames_to_fallback=8`、帧间隔 33.3ms → t≈266ms；之后每次尝试至少间隔 `min_ms_between_init_attempts=500ms`。
- 16 帧（t≈533ms）→ 允许 1 次 → **实测 1 次**
- 40 帧（t≈1332ms）→ 允许 3 次（266/766/1266ms）→ **实测 3 次**
- 反证：`min_ms_between_init_attempts=0` 时同条件 **9 次**（退化成每帧重试）→ 冷却确实是判据，而不是"恰好没触发"。

### F6 黑帧

我自选的参数（不抄工程师）：**周期 7px、亮度 20%、亮线放在 `x%7==3`（与步长错开）**。
- 默认配置（步长 7/11/5）→ **Content**（正确识别为有内容）
- 退化配置（步长 7/7/7）→ **UniformBlack**（缺陷复现：采样只打到暗列）
- 全黑 `(0,0,0,255)` → UniformBlack；纯白 → Content；1 字节 → NoData；少 1 字节（`w*h*4-1`）→ NoData；NV12 Y 全 16 → UniformBlack、Y 全 200 且 UV 填垃圾 → Content（证明真的只读 Y）。

### F7 漂移

四种 scale（1.0/1.25/1.5/2.0）各跑：`+1/−1 ×1000` 净 0、`+3/−3 ×1000` 净 0、`+1 ×100` 与 `round(100*scale)` 误差 ≤1。
反证：**每次新建 `DisplayMap`**（余量被丢弃）→ 150% 下 100 次 +1 累计 **200**（期望 150），每来回一次漂一格 —— 说明误差扩散机制是承重的。

### F8 锁屏

- 锁屏 20 帧黑（2s，已过 1.5s 防抖）：**0 次切换**，级别停在 WgcDisplay → 不降级只能来自锁屏豁免。
- 锁屏 8 帧 **NoFrame**：第 8 帧**降级一次**。这与 header 明写的取舍一致（"一帧都没有 = 采集链路真挂了，跟锁屏无关"）。我第一版按"锁屏期间一律不降级"写断言，**是我的断言错了**，已按设计意图改正 —— 记在这里，避免下一轮有人把它当缺陷重开。
- 重新锁屏后继续 20 帧黑：不再降级。
- 解锁：streak 清零，前 7 帧不切、第 8 帧切到 WgcWindow，事件里 `streak=8`。

### F9/F11 bye 与冒烟

- `bye` 回包 `{"bye":true,"server_closed":true,"elapsed_ms":0}` —— `server_closed` 是**读到 EOF**（非超时）得出的，不是本地打印。
- 反证：`bye -addr 127.0.0.1:1` → exit 1，`dial tcp ... actively refused`。
- 半关闭语义：客户端 `CloseWrite` 后 3s 内读到 EOF → 服务端真的关了自己那一侧（不是挂到超时）。
- 冒烟脚本（`tools/test/smoke-signaling.sh`）双承载各一轮全过，关键行带 `transport=`：
  `lookup_ok transport=ws`、`heartbeat_timeout_cleaned transport=ws`。

### F10 包头测试 + 回归快照

- 读 `tests/native/protocol_header_test.cpp`（241 行）：4 点全覆盖 —— 逐字节小端（flags/frame_id/timestamp 三种宽度）、越界 15/0/nullptr/out=nullptr 且**哨兵值验证不写 out**、`data()+1` 非对齐、`static_assert sizeof==16` + 7 个 `offsetof`（0/1/2/4/8/10/12）。
- **变异验证**：把 `WriteLe16` 改成大端 → `protocol_header` 套件红：**8 个用例里 5 个失败、11 处断言失败**（`SameHeader` 全崩）。还原后 9 套件全绿、哈希回到 `7b4b5002…`。
- 回归快照：`ctest` **9 套件 / 103 用例 / 0 失败**；Go `app 82.0% / registry 90.4% / wire 84.6%`；`runall.py` 四道 PASS；`--selftest` **7/7**（dup 2 + contract 2 + boundary 3）。

---

## 4. Go 回归套件入库

### 4.1 入库动作

`tests/qa/pending/qa_test.go.pending` → `server/signaling/test/qa/qa_test.go`，头注释裁到 4 行（`Fails => block.` + sha256 前 12 位 + 失败归属 + 独立性声明），包名 `qa_test` 不变。F12 之后又加 `ws_rules_test.go`（7 个用例），合计 **22 个测试函数 / 36 个测试项**。

> ⚠ 入库首跑时我这份套件**把全仓 `go vet ./...` / `go test ./...` 打红过两次**，都是我方缺陷，根因见 §6.1。已修，现在 `gofmt -l` 为空、`go vet ./...` 零输出、`go test ./... -race` 全绿。

**适配 F1/F9 的两处改写（不是"改了断言让它变绿"）**：
1. `TestProcessFullChain`：原来断言回包 id == 请求 id（101/102/103/104/106），现在断言 `MsgSignalingRegisterReply`(108)/`LookupReply`(109)/`ConnectReply`(110)/`CandidateReply`(111)/`PingReply`(112)，并加了 `assertKeys` 逐字比对与 `assertNoPascalCase`。
2. `TestProcessByeSubcommandIsFake` → `TestProcessByeReallyConnects`：断言**反过来**了。旧用例记录"bye 是本地打印"（缺陷），F9 修好后它必然失败；现在断言"对活服务端 exit 0 + 对不可达地址 exit≠0"。

### 4.2 进程级治理（按 team-lead 规则）

- `requireProcessEnv(t)`：`testing.Short()` 下跳过，常规必须真跑（`-short` 实测 3 个进程级用例 SKIP，其余全跑；CI 默认不带 `-short`）。
- 端口 `127.0.0.1:0` 系统分配（服务端从日志回读实际端口）。
- `t.Cleanup` + SIGTERM + 5s 超时后 Kill，`cmd.Process.Wait` 收尸。
- **没有**为"防 flake"删用例或改成永远 Skip。

### 4.3 dup 实测（入库前 / 入库后 / 消重后）

| 时点 | dup tokens | 总 tokens | 比例 | 文件数 | 我的文件贡献 |
|---|---|---|---|---|---|
| 入库前（冻结基线） | 1056 | 61201 | 1.7255% | 54 | — |
| 入库后（首跑） | 1328 | 72247 | 1.8381% | 56 | 2 块（62 + 43 token） |
| 消重后 | 1056 | 72152 | 1.4636% | 56 | **0 块** |
| 加 F12 三条用例后 | 1056 | 73803 | **1.4308%** | 57 | **0 块** |

两块重复的处置（**改形，不删用例**）：
- 62 token（`ws_rules_test.go` ↔ `qa_test.go`）：抽出 `newWSLink` / `pingThenRead` 共享夹具。
- 43 token（`readFrame` 骨架 vs 我另一个用例）：同上收敛到 `pingThenRead`。
- 结论：**入库的净成本是 0 个重复 token**，阈值 3% 与 `exclude_globs` 未动、也不需要动。

---

## 5. 与 `reports/stage-b-qa.md` 的差异

| 原编号（行为键） | 原判定 | 本轮结论 | 依据 |
|---|---|---|---|
| B-P2-1 `ctrl-len` | 控制帧 >125 被接受 | **已修** | 200B/126B 断开；125B 放行 |
| B-P2-2 `close-frame` | Close 后只剩 EOF | **已修（两层）** | 收到 `0x8` + 1000；并发 3 次 1 帧；**F12** 后 close 恒为最后一帧（300 轮×1MiB）+ 两条确定性用例 |
| B-P2-3 `ws-unwired` | WS 未接入生产 | **已修** | `server.go:160` + `-transport ws` 真跑 |
| P1 `lookup-device` | 回包绕过事实源、字段 PascalCase | **已修** | 5 条 reply + 键集合逐字相等 + 三语言 63 断言 |
| — `ctrl-fin` | （原报告未单列） | **已修且验过** | FIN=0 的 ping/close 均拒 |
| B-P2-4 `ladder-backoff` | 阶梯失败无退避 | **已修** | 16→1 次 / 40→3 次 / 冷却=0→9 次 |
| `black-uniform` | 全黑判 NoData（黑屏不可恢复） | **已修** | 全黑→UniformBlack，只有非法 buffer 才 NoData |
| `sample-resonance` | 固定步长漏采条纹 | **已修** | 错位 7px 条纹→Content；退化步长可复现缺陷 |
| `rel-drift` | 150% 下来回漂移 | **已修** | 三种位移模式净 0 / 误差 ≤1 |
| `locked-black` | （新） | **符合取舍** | 锁屏黑帧豁免、NoFrame 不豁免 |
| `bye-fake` | bye 不联网 | **已修** | 真连 + 不可达失败 |
| 新增 | — | **P3-1 TOCTOU 残留窗口**（未复现） | §3 F3 |
| 新增 | — | **P3-2 `retry_after_ms:0` 语义含混** | §3 F1 |

---

## 6. 仍存问题

### 6.1 我方套件自身缺陷（两条，都已修，记录根因）

这两条是我入库时引入的，**不是产品缺陷**，但它们确实一度把全仓构建打红，必须记下来：

| # | 现象 | 根因 | 修法 |
|---|---|---|---|
| S-1 | `go vet ./...` → `test/qa/qa_test.go:1274: undefined: sort`，`go test ./...` build failed | 我先在 `assertKeys` 里写了 `sort.Strings`，**隔了一次编辑才补 import**；中间态被工程师的全量构建看到。教训：新增符号与 import 必须同一次编辑落地 | 补 `"sort"`；同时清掉因删代码而变成未使用的 `"os"`。现在 `gofmt -l` 空、`go vet ./...` 零输出 |
| S-2 | `TestPairCodeFormatAndTTLBoundary` 红：`回包形状 = [dev-ttl 1 24801]` vs `期望 [dev-ttl 1 24801]` —— 两侧 `%v` 打印完全相同 | 我用了 `got[i] != want[i]` 比较异构切片：`Device.ID` 是 `registry.DeviceID`（string 别名）、`Candidate.Port` 是生成物的 `uint16/uint32`，而期望值用 `int` 字面量。**接口比较先比动态类型**，所以打印一样、结果不等。这也是 `%v` 最会骗人的地方 | 不再比较异构 any：`DeviceID` 显式转 `string`，数值统一走 `numericOf(any) int64`；失败信息里带上 `%T`，下次一眼看出是类型问题 |

S-2 的价值：它证明了"打印相同的断言失败"几乎必然是类型问题，而不是"偶发"。已在 `-race` 下复跑确认不是抖动。

### P3-1 `retry_after_ms: 0` 恒存在

schema 只要求 RATE_LIMITED 必填，0 合法；但客户端无法区分"无建议"与"立刻重试"。建议：非限流错误省略该字段（`omitempty`）或在 schema 里注明 0=无建议。

### P3-2 覆盖率数字 0.1pp 抖动

工程师报 `wire 84.7%`，我实测 `84.6%`（`app 82.0 / registry 90.4` 一字不差）。差 0.1pp 属测量抖动（并发用例计数差异），不影响判定；记在此以免对账时以为谁改了口径。

### （已关闭）原 P3-1 WS Close 的 TOCTOU 残留窗口

我上一轮提的那条已被 F12 修掉，见 §3 F3/F12。**保留这段是为了留痕**：这条从"我复现不出来"到"工程师改回旧形态第 0 轮就红"，说明"我复现不出来"不等于"窗口不存在"——统计性用例的检出概率取决于载荷大小与调度，不能拿"没复现"当"没问题"。

---

## 7. 未覆盖项（如实写）

1. **平台层真实采集路径**：`native/win_media` 仍是 0 行（`boundary: platform_loc 全 0`），F5/F6/F8 全是纯决策器验证，**没有一帧真实 WGC/DXGI 输出**。黑屏可恢复性的端到端只能在 Stage C 上设备后验。
2. **Dart 运行时**：F1 只核对生成物文本与 schema 一致，没跑 `dart test`（本机无 Dart SDK）。
3. **`relay(105)` 的 server→client 推送**：客户端发 105 得到 `VERSION_UNSUPPORTED`（方向正确），但服务端仍然没有任何代码下发 105；这是"未使用消息"，不是缺陷，但也意味着这条通路没有正面用例。
4. **`required` 在结构体字段上仍然只是"注释"**（我把它验准了，结论比工程师的报备更细）：
   - 标量字段：`required` **真的被消费**。把 `register_reply.device_id` 的 `required` 拿掉后 `gen.py --out` 重生成，三语言文件全部变化（Go 的 `omitempty`、Dart 的注释、C++ 的 `// required`）。
   - 结构体字段（`lookup_reply.device`）：拿掉 `required` 后 **Go 生成物一个字节都不变**，C++ 只丢一行 `// required` 注释、Dart 只把"必填"改成"可选"。**没有任何语言生成运行时校验**。
   - 门禁是否"说谎"：**没有，我独立核过两处**——(a) `tools/ci/contract_check.py:114-117` 的 `FieldSpec` 注释明写"`required` 目前只被解析、不参与任何断言（本文件里没有任何地方读它）"，我 `grep -n "required"` 通读全文，确实只有模型定义与赋值（123、236 行），**没有任何断言读它**；(b) `protocol/README.md` §7 的措辞是"**文档属性，没有任何门禁约束**"，并点名 `contract_check.py` 不做断言、兜底在 `test/e2e` 的 `TestSignalingMainPath`。措辞诚实，无"门禁说谎"。
   - 因此现状准确表述是：**行级 `required` 有语义，结构体字段的 `required` 目前是文档属性，靠 e2e 断言"`device` 一定出现且键集合等于 DeviceInfo"兜底**。这与工程师的报备一致，不作为缺陷；但 Stage C 若要生成 Dart/C++ 的反序列化校验，这里是第一个要补的口子。
5. **Windows 特定行为**（`Session 0`、全屏独占、DPI 变更事件）未验。

---

## 8. 放行意见

**Stage B 可以关闭。** 四条 P2 + 一条 P1 全部经我独立反向验证确认真修好；我自己提的 F12 并发窗口也已修掉并加了三条用例（两条确定性 + 一条统计性）；Go 回归套件入库后全绿且零重复成本；四道门禁 + 7 条自测全过；`go vet ./...` 零输出、`go test ./... -race` 全绿（含 `test/qa`）。

**跨语言联调（Stage C 前置）条件**：满足。原 P1 的根因（回包绕过事实源）已消除，5 条 reply 在三语言里字段名/顺序/ID 全等，客户端可以按生成物直接编解码。

**带进 Stage C 的三条尾巴**：
1. **F12 的检测强度**：`close-frame` 现在靠"闸门在锁内"这一结构保证，不靠用例检出来。我的并发用例是统计性的（1MiB 放大窗口），两条确定性用例只覆盖"Close 之后写"与"在途写先完成"这两个不变量。**改这块代码的人必须重跑那三条**，否则"改回去也不会红"（要几百轮才可能命中）。
2. `retry_after_ms: 0`：非限流错误建议省略该字段，避免客户端把"无建议"读成"立刻重试"。
3. `native/win_media` 仍为 0 行：Stage C 一上设备，`capture_ladder` / `black_frame` 的"真实错误语义"就会第一次被检验，建议把 F5/F6/F8 这三组纯决策器用例原样保留作为对照基线。

---

## 附录 A 编号对照（跨人沟通请用行为键）

| 行为键 | 我的编号（stage-b-qa.md） | 工程师编号 | 本轮 F 编号 |
|---|---|---|---|
| `ctrl-len` | B-P2-1 | P2-a | F2 |
| `ctrl-fin` | （未单列） | B-P2-2 | F2 |
| `close-frame` | B-P2-2 | P3-c / "B-P2-3" | F3 |
| `ws-unwired` | B-P2-3 | P2-c | F4 |
| `lookup-device` | P1 | F1 前的缺口 | F1 |
| `ladder-backoff` | B-P2-4 | — | F5 |
| `black-uniform` / `sample-resonance` | B-P3-2 | — | F6 |
| `rel-drift` | B-P3-3 | — | F7 |
| `locked-black` | — | — | F8 |
| `bye-fake` | B-P3-4 | — | F9 |
| `header-cpp` | （C++ 套件丢失后的缺口） | — | F10 |
| `smoke-ws` | — | — | F11 |

## 附录 B 对 `stage-b-qa.md` 两处补丁位置的勘误

> 该文件我未做任何改动（42034 bytes 保持原样），勘误只在此处登记。

1. **B-P2-1（`ctrl-len`）**：原文写 `if opcode&0x08 != 0 && (!fin || len(payload) > 125)` 加在 `readFrame`"读完 length 之后"。`readFrame` 的实际顺序是 `opcode → masked → length（含 126/127 扩展分支）→ if !masked → mask → payload`：此处 `payload` **尚未声明**（函数末尾才 make），编译不过；且长度必须用 `length`。正确写法（工程师最终采用的就是这个）：

```go
// 插在扩展长度 switch 之后、if !masked 之前
if opcode&0x08 != 0 {
    if !fin || length > 125 {
        return false, 0, nil, fmt.Errorf("%w: 控制帧必须 FIN=1 且载荷 ≤125 字节", ErrBadFrame)
    }
}
```

2. **B-P2-2（`close-frame`）**：原文建议"加 `writeFrameRaw` 跳过 `beginWrite` 专供 close 帧"。那是绕开并发保护。正解是**顺序**：先关闸（后续数据帧立即失败）→ 再发 close 帧（走一条只看锁、不看闸门的写入口）→ 最后关底层连接，并用 `sync.Once` 保幂等、把 `sendErr`/`closeErr` 都 Join 返回。工程师的实现（`ws.go` `Close` + `writeFrameClosing`）与这个一致，我验过：并发 3 次 1 帧、对端先断两次都返回非 nil。

## 附录 C 证据与复跑

```
reports/evidence/stage-b-fix/
  baseline-hashes.txt   冻结时 8 个文件哈希
  after-hashes.txt      验证后同 8 个文件哈希（与 baseline 逐字节相同）
  runall.txt            四道门禁（dup 1.4418% / boundary 0 / contract 18 / metrics n/a）
  go-test-race.txt      go test ./... -race（含 test/qa 27.6s）
  ctest.txt             ctest 9 套件 103 用例
  qa-cpp.txt            F5–F8 独立复验 + 4 条反向验证（62 断言 0 失败）
  reply-fields.txt      F1 三语言 reply 字段表（63 断言 0 失败）
  f12-close-frame.txt   F12 的 6 条 close 用例（含 300 轮 ×1MiB 并发、2 条确定性）
```

复跑命令：

```bash
# 1) Go 套件（含进程级）
cd server/signaling && go test ./... -count=1 -race
# 2) C++ 独立复验
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -I native/common/include \
    tests/qa/software-qa-engineer/stage_b_fix_qa.cpp \
    native/common/src/{black_frame,capture_ladder,clock,display_map}.cpp -o build/qa/stage_b_fix_qa.exe \
 && ./build/qa/stage_b_fix_qa.exe
# 3) F1 字段表
python tests/qa/software-qa-engineer/check_reply_fields.py
# 4) ws 端到端（真子进程）
bash tests/qa/software-qa-engineer/ws_e2e.sh
# 5) 门禁与自测
python tools/ci/runall.py && python tools/ci/{dupcheck,contract_check,boundary_check}.py --selftest
```
