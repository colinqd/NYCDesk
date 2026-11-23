# P1-1 信令侧 TLS 1.3 + 配对码硬化（Go）实施报告

> 任务书：`DOC/plan/P1-implementation-tasks.md` §0 + §P1-1；与本文冲突时以主理人派工说明为准（差异见 §7）。
> 代码位置：`server/signaling`（module `nycdesk/signaling`，Go 1.26.3 工具链 / `go 1.22` 语言级）。
> 交付日期：见 §8 原始输出（同一次执行内采集）。
> **未改动**：`native/**`、`protocol/schema/**`、`protocol/codegen/**`（与并行的协议 codec 任务文件不相交）。

---

## 1. 一句话结论

信令承载从「只能明文 TCP」变成「TLS 1.3 only + 客户端 SPKI 固定」的可选装饰器，默认行为与 P0 完全一致（明文可连、日志显式 `tls=off`），配对码查询路径补上了**单码尝试上限 + 常量时间复核 + 统一错误文案**；4 道门禁与 20 项既有 QA 全绿，覆盖率未回退（app 73.2% → **88.0%**、registry 90.4% → **92.5%**、wire 84.6% → **86.2%**、新增 secure **97.2%**）。

---

## 2. 实现要点

### 2.1 TLS 1.3 only（服务端）

| 项 | 实现 | 位置 |
|---|---|---|
| 配置 | `TLSConfig{CertFile,KeyFile,MinVersion,RequireClientCert,HandshakeTimeout,OnReject}`（冻结签名 + 3 个 additive 字段） | `internal/wire/tls.go` |
| 强制 1.3 | `BuildServerTLSConfig` 在 `MinVersion < tls.VersionTLS13` 时**返回错误**；零值默认 1.3。不存在"警告后降级"的分支 | 同上 |
| 监听包装 | `NewTLSListener(net.Listener, TLSConfig) (net.Listener, error)`：失败（缺证书/版本过低）在**构造期**报错，即启动即失败 | 同上 |
| 明文拒绝 | `firstByteGuard` 在第一次 `Read`（TLS handshake 的自然入口）检查首字节是否为 `0x16`；不是则 `ErrPlaintext` 并关连接 | 同上 |
| 握手 | `Handshake(conn, timeout)`：仅在 `*tls.Conn` 上执行，带 deadline，完成后**清 deadline**；非 TLS 连接是 no-op | 同上 |
| 客户端身份 | `RequireClientCert=false`（P1 不校验客户端证书，身份由配对码 + SRP 承担） | 同上 |

三个"看起来是细节、其实决定可用性"的点：

1. **握手不能放在 `Accept` 里**。`Accept` 是单线程循环，把阻塞握手放进去 = 一条挂起的 TCP 连接堵死整个监听器（slowloris）。现在的结构是：`Accept` 只做「包装 + 返回」，`Handshake` 在 `app` 的 per-connection goroutine 里带 5s 超时执行。
2. **首字节探测不能阻塞 `Accept`**。`firstByteGuard.inspect` 是在**连接的第一次 Read**里跑的，因此探测的等待挂在连接上而不是监听循环上；代价是"明文连接"要等 TLS 层发起读才会被发现（毫秒级，客户端立刻写就会触发）。
3. **握手后必须清 deadline**。否则 `SetDeadline(now+5s)` 会在业务阶段生效，表现是"连上 5 秒后一切正常但下一条消息永远收不到"——这是最难排查的一类故障。

### 2.2 客户端证书固定（SPKI pinning）

| 项 | 决定 | 理由 |
|---|---|---|
| pin 的对象 | **叶子证书的 `RawSubjectPublicKeyInfo` 做 SHA-256** | 续期只换签名/有效期时公钥不变，pin 继续有效；对整张证书 hash 会导致每次续期全网掉线 |
| 格式 | 默认 64 位 hex（小写，大小写不敏感）；`b64:` / `b64url:` 前缀表示 base64 | hex 便于肉眼比对与 grep，base64 便于粘贴；**必须可区分**，否则 64 个字符到底是哪种只能猜 |
| 轮换 | `PinSet` 最多 4 条，`--tls-pin=a,b` 逗号分隔 | 需要「旧+新」同时有效，4 条可容纳连续两次轮换 |
| **禁止** `InsecureSkipVerify` | 客户端配置里显式写 `InsecureSkipVerify: false`，链校验（`RootCAs`）**照做**，再在 `VerifyConnection` 追加 pin 校验 | pin 是**叠加**在链校验之上的第二道约束，不是替代；跳过链校验的"只 pin"配置，一旦有人把回调删掉就退化成"谁都能连" |
| 自签开发证书 | 客户端必须 `--tls-ca <ca.pem>` 显式信任开发 CA | 与上一条同源：不给 CA 就等于要跳过链校验，这里选择直接让握手失败（错误可见） |
| 失败可诊断 | `secure.ErrPinMismatch` → `wire.StatusFromTLSError` → `TLS_PIN_MISMATCH`；错误里只印**对端**指纹前 8 位 | 四种 TLS 失败在运维眼里都是「连不上」，但处置动作不同；日志里印完整 pin 等于给出"该伪造哪个公钥"的清单 |

### 2.3 默认行为与日志（拒绝静默明文）

| 启动方式 | 行为 | 日志 | 退出码 |
|---|---|---|---|
| 无证书 + `--listen 127.0.0.1:…` | 明文（开发兼容） | `listen=… tls=off` | 0 |
| 无证书 + 非 loopback 地址 | **拒绝启动** | 提示 `--insecure-plaintext` | 2 |
| 无证书 + `--insecure-plaintext` | 明文 | `WARN: … 以**明文**监听` + `tls=off` | 0 |
| 有证书 | **只开 TLS**，结构上不存在第二条明文入口 | `tls=on min=1.3 pin=<8hex>`；每条连接再打 `tls_session remote=… ver=1.3` | 0 |
| `--require-tls` 且无证书 | 拒绝启动（`app.ErrRequireTLSWithoutCert`） | — | 2 |
| `--tls-min 1.2` | **拒绝启动** | `只允许 TLS 1.3（不支持降级…）` | 2 |
| 只给 cert 或只给 key | 拒绝启动 | — | 2 |
| 证书路径不可读 | 启动失败（不是第一次握手才炸） | `加载服务端证书失败` | 1 |

`tls=off` / `tls=on` 是**脚本与报告的唯一断言点**（`grep 'tls=off'`），不是"人类可读的备注"。

### 2.4 配对码硬化

| 机制 | 实现 | 位置 |
|---|---|---|
| 常量时间比较 | `secure.ConstantTimeEqualBytes/String/Hex`（`crypto/subtle`），registry 的「索引 vs 存储值」复核与 pin 校验都走它 | `internal/secure/constant.go`、`registry.go:deviceForCodeLocked` |
| 单码尝试上限 | `codeAttemptGuard`：同一码值累计 N 次失败 → 锁定 + **销毁该码** | `internal/registry/codeguard.go` |
| 单 IP 失败率 | 沿用 `ratelimit.go`（**扩展而非重写**：`Lookup` 里串成两道闸，`retry_after` 语义统一） | `internal/registry/ratelimit.go`（未改） |
| 统一错误文案 | 「不存在 / 已使用 / 设备已离线」→ 同一个 `PAIR_CODE_INVALID` + 同一段文案 + `retry_after=0` | `registry.go:invalidPairCodeMessage` |
| TTL / 一次性 / 并发 | **语义未变**（既有 20 项 QA 用例全绿；`TestConcurrentLookupSameCodeExactlyOneWinner` 仍 1 胜 99 负） | — |
| 记忆体上限 | 节流表 `maxEntries=4096` + `Sweep` 清理 + 满时淘汰最久未活动项 | `codeguard.go` |

---

## 3. 参数推导：6 位空间下的爆破节流

### 3.1 参数与取值的理由

| 参数 | 默认值 | 取值范围/可调 | 取值理由 |
|---|---|---|---|
| `MaxAttemptsPerCode` | **5 次** | `--max-attempts-per-code` | 见 3.2：单码 5 次 × 10 分钟锁定，把「猜中某个存活码」的概率压到 5×10⁻⁶ |
| `CodeLock` | **10 分钟** | `--code-lock` | = 默认 `PairCodeTTL`：锁定**覆盖该码的整个剩余生命期**，锁与"码已死"等价，不留"解锁后接着磨"的窗口 |
| `MaxFailPerIP` | 10 次（P0 既有，未改） | `--max-fail-per-ip` | 保持既有验收语义；生产建议收紧到 5 次（见 3.3） |
| `FailWindow` | 1 分钟（P0 既有，未改） | `--fail-window` | 同上；生产建议 10 分钟 |
| 码空间 | 10⁶（6 位十进制） | 协议常量 | `protocol/schema` 冻结 |

### 3.2 单码：N 次失败后锁定时长的推导

设码空间 `S = 10⁶`、TTL `T = 10 min`、单码上限 `N = 5`、单 IP 速率 `R = 10 次/min`。

- **单码猜中概率**（攻击者已知目标设备在线、盯着一个码值猜）：`N / S = 5 / 10⁶ = 5×10⁻⁶`。
- **单 IP 在 TTL 窗口内的尝试预算**：`R × T = 10 × 10 = 100 次`。命中「任一存活码」的概率上界 ≈ `100 / 10⁶ = 10⁻⁴`（按 1 个存活码计）。
- **期望工作量**：要把「命中一个存活码」的期望尝试数压到 50% 以上，需要 `0.5 × 10⁶ = 5×10⁵` 次成功尝试；按单 IP 100 次/10min 计，需要 **5,000 个 IP × 10 分钟**（或单 IP 连续 3.5 年），而码在 10 分钟后全部失效。
- **锁定为什么取 10 分钟而不是 1 分钟**：锁 1 分钟时，一个 10 分钟 TTL 的码可以被"5 次尝试 / 每分钟"磨 10 轮 = 50 次尝试，概率 5×10⁻⁵，比 `N=5, lock=10min` 差一个数量级。锁到 TTL 结束，攻击者的总预算就严格等于 `N`。
- **为什么达上限要销毁该码**：锁而不销毁时，TTL 一旦被运维调长（常见操作），"慢磨"预算随之线性放大。销毁把风险固定为「这个码废了，用户重新注册拿新码」——注册免费且即时。
- **为什么锁定不被后续失败延长**：`fail()` 在锁定期内直接 return（有用例 `TestCodeGuardLockIsNotExtendedByFurtherAttempts` 钉住）。否则攻击者可以靠持续请求把一个码永久封禁。

### 3.3 生产建议参数（写在部署说明里，而不是偷偷改默认值）

```bash
# 更严的一档（单 IP 预算 5 次 / 整个 TTL 窗口）
--max-fail-per-ip 5 --fail-window 10m --max-attempts-per-code 5 --code-lock 10m
```

此时单 IP 在整个 TTL 内的尝试预算从 100 次降到 **5 次**，命中概率 `5/10⁶ = 5×10⁻⁶`。
默认值保持 P0 的 `10 次/分钟` 是因为它是**已验收**的语义（`TestRateLimitWindow` 等等），改默认值会让既有用例与线上行为同时变。

### 3.4 节流器作用域的诚实说明（容易被误读成"能防住空间扫描"）

- **单码上限**只管「同一个码值被反复尝试」。攻击者每次换一个码值（扫描 10⁶ 空间）**不会**触发它——那种行为由 IP 失败率拦。
- **空来源地址不入节流**（沿用 `ipLimiter` 既有纪律）：`go test`、`test/qa` 的 100-goroutine 用例、冒烟脚本都用空地址，否则单码上限会把「恰好一胜」的用例改成"一半 RATE_LIMITED"。
- **map 的存在性泄漏**（哈希命中 vs 未命中）无法在 Go 里消除；已用**统一文案 + 恒定 `retry_after`** 在语义层抹平（§4.2 有断言）。

---

## 4. 威胁模型边界（写清楚"不防什么"）

### 4.1 本任务防什么

| 威胁 | 机制 | 证据 |
|---|---|---|
| 线缆/同网段窃听信令（配对码、候选地址） | TLS 1.3（AEAD + PFS） | `TestTLSListenerHandshakesSuccessfully` |
| 中间人替换服务端 | 链校验 + SPKI pin（双重） | `TestPinnedHandshakeRequiresTrustedChain`（pin 对但 CA 错 → 仍失败） |
| 降级到 TLS 1.2/1.1/1.0 | `MinVersion` 硬校验 + 启动期拒绝 | `TestBuildServerTLSConfigRefusesDowngrade`、`TestTLSListenerRejectsTLS12Client`、`TestRealProcessRefusesTLS12MinVersion` |
| 在 TLS 端口上跑明文（旧客户端/扫描器） | 首字节探测 + `ErrPlaintext` 分类 | `TestTLSListenerRejectsPlaintextClient`、`TestTLSModePlaintextCannotSpeakSignaling` |
| 配对码在线爆破 | 单码上限（5/10min，含销毁）+ 单 IP 失败率 | `TestLookupPerCodeLimitAppliesToRepeatedSameValue`、`TestLookupExpiredCodeIsDestroyedAndLocked` |
| 用错误文案/时序缩小搜索空间 | 统一文案 + 常量时间比较 | `TestLookupUnusableCodeErrorsAreIndistinguishable`、`TestDeviceForCodeLockedRechecksStoredCode` |
| 半开连接耗尽资源（slowloris） | 握手超时（默认 5s） | `TestTLSListenerRejectsSilentClientAfterTimeout` |

### 4.2 本任务**不**防（明确交接给谁）

| 不防的东西 | 归属 | 说明 |
|---|---|---|
| **PAKE / 口令认证（SRP-6a）** | **P1-4** | 本任务只保证「传输这一跳」的机密性与对端身份。配对码在这个阶段是** rendezvous token**，不是认证凭据——真正的双向身份认证由 P1-4 的 SRP 握手完成。**因此 lookup 阶段被猜中码，攻击者拿到的是候选地址（信息泄漏），不是会话。** |
| 离线字典攻击（长期 verifier 泄漏后爆破 6 位码） | P1-4 + `reports/stage-p1-security.md` | SRP 的 augmented 性质对低熵口令的防护是 P1-4 的论证范围 |
| 应用层消息重放（同连接内重复 `connect/candidate`） | P1-4（消息层 `seq`） | 已实现 `secure.ReplayGuard`（64 位滑动窗口 + TTL，97.2% 覆盖），但**刻意未接线**：见 §7 差异 2 |
| 设备被物理接管 / 服务与凭据 | P3 | — |
| 客户端身份（mTLS） | 不做（有意） | 见 §2.1：开 mTLS = 给每台设备发一个"信令账户"，与"无账号、配对码直连"的产品形态冲突 |
| 配对码空间本身的熵（10⁶） | 产品决策 | 6 位是"人可读 + 手输"的下限；硬化靠 TTL(10min) + 一次性 + 节流三层，而不是加长码 |

### 4.3 已知信息泄漏（必须如实记录）

1. **`PAIR_CODE_EXPIRED` 泄漏"该码曾注册过"**。
   原因是它是 `protocol/schema` 冻结的错误码（`errors.toml`），且既有 QA 用例 `TestPairCodeExpiresExactlyAtTTL` 断言它的语义是「码存在但已过期，请重新注册」。改成 `PAIR_CODE_INVALID` 会造成协议不兼容（三端错误码表 + 既有用例同时失效），**不在 P1-1 的授权范围**（不得改 schema）。
   缓解：过期码在**第一次命中时即被删除**（`Lookup` 的 expired 分支），因此这个泄漏最多被观测一次，且只对"曾注册过的码值"生效。
   → 建议在 **P1-11（契约演进）** 里决定是否把该码并入 `PAIR_CODE_INVALID`（需要 schema 版本 +1）。
2. **map 命中/未命中的微小时序差**（同上，语义层已抹平）。
3. **日志里的 pin 前 8 位**（16 个 bit）：只够人工比对，不足以被离线爆破（完整 pin 256 bit）。

---

## 5. 文件清单

### 5.1 新增

| 文件 | 行数级 | 内容 |
|---|---|---|
| `internal/secure/constant.go` | 55 | 常量时间比较（bytes/string/hex） |
| `internal/secure/spki.go` | 145 | SPKI 指纹、hex/base64 解析、短指纹 |
| `internal/secure/pin.go` | 140 | `PinSet`（≤4 条、轮换）、`Verify`、`ParsePins`、`ErrPinMismatch`/`ErrNoPin` |
| `internal/secure/replay.go` | 185 | `ReplayGuard`（64 位滑动窗口 + TTL + 上限淘汰，零值可用） |
| `internal/secure/client.go` | 100 | 客户端 `tls.Config` 唯一构造点（禁 `InsecureSkipVerify`、pin 必填、只允许 1.3） |
| `internal/secure/devcert/devcert.go` | 265 | 开发证书生成（自签 CA + ECDSA P-256 叶子 + pin） |
| `internal/wire/tls.go` | 355 | `TLSConfig`/`NewTLSListener`/首字节探测/`Handshake`/`DialTLS`/`StatusFromTLSError` |
| `internal/registry/codeguard.go` | 210 | 单码节流（参数推导、锁定、销毁、淘汰、sweep） |
| `cmd/devcert/main.go` | 70 | 证书生成 CLI（开发用；输出 `ca=/cert=/key=/pin=`） |
| `test/harness/tls.go` | 200 | 测试夹具：证书、客户端配置、TLS dial、明文拒绝断言、`LogBuffer` |
| `tools/test/gen_dev_cert.sh` | 75 | 开发证书生成脚本（薄壳，调 `cmd/devcert`） |
| `tools/test/smoke-signaling-tls.sh` | 20 | TLS 冒烟入口（薄壳，调 `smoke-signaling.sh --tls`） |
| 测试 | — | `secure/{constant,spki,pin,replay,client,fixtures}_test.go`、`secure/devcert/devcert_test.go`、`wire/tls_test.go`、`app/tls_test.go`、`app/launch_internal_test.go`、`registry/hardening_test.go`、`e2e/tls_test.go` |
| `reports/p1-1-tls.md` | — | 本文 |

### 5.2 修改

| 文件 | 改动 |
|---|---|
| `internal/app/server.go` | `Config.TLS`/`Config.RequireTLS`；监听器 TLS 装饰；`tls=off`/`tls=on min=1.3 pin=…` 日志；per-connection 带超时握手 + `tls_session … ver=1.3` 证据行；`ErrRequireTLSWithoutCert` |
| `internal/app/launch.go` | 新增 flag：`-tls-cert/-tls-key/-tls-min/-require-tls/-insecure-plaintext/-tls-handshake-timeout/-max-fail-per-ip/-fail-window/-max-attempts-per-code/-code-lock`；参数校验（成对、只许 1.3、loopback 护栏） |
| `internal/registry/registry.go` | `Options.MaxAttemptsPerCode/CodeLock`；`Lookup` 两道闸 + 统一文案 + `deviceForCodeLocked` 常量时间复核 + `rejectCodeLocked`；`Sweep` 顺带清理节流表 |
| `cmd/signtool/main.go` | `-tls-ca/-tls-pin/-tls-server-name`；TLS 建连；`bye` 支持 `*tls.Conn` 半关闭；退出码 3 + `TLS_PIN_MISMATCH`（映射 `AUTH_FAILED`） |
| `test/harness/harness.go` | `HalfClose` 泛化到 `*tls.Conn`（同一份 bye 断言覆盖明文/TLS） |
| `tools/test/smoke-signaling.sh` | 新增 `--tls` 分支（现场生成证书、`tls=on` 断言、错误 pin/明文两个反例）；明文模式新增 `tls=off` 断言 |
| `test/e2e/e2e_test.go` | 抽出 `assertRegisterThenHalfClose`（明文/ws/TLS 共用） |

---

## 6. 验收原始输出

### 6.1 静态检查

```
$ cd server/signaling && gofmt -l .
（空输出）

$ go vet ./...
（空输出）
```

### 6.2 全量测试（`-race`）+ 覆盖率

```
$ go test ./... -count=1 -race -cover
ok  	nycdesk/signaling/internal/app	        2.428s	coverage: 88.0% of statements
ok  	nycdesk/signaling/internal/registry	  1.414s	coverage: 92.5% of statements
ok  	nycdesk/signaling/internal/secure	    6.558s	coverage: 97.2% of statements
ok  	nycdesk/signaling/internal/secure/devcert	1.557s	coverage: 73.6% of statements
ok  	nycdesk/signaling/internal/wire	        2.753s	coverage: 86.2% of statements
ok  	nycdesk/signaling/test/e2e	            5.953s
ok  	nycdesk/signaling/test/qa	              29.639s
```

覆盖率对照（门槛：app ≥82.0%、registry ≥90%、wire ≥84.6%、secure ≥90%）：

| 包 | 改造前 | 改造后 | 判定 |
|---|---|---|---|
| `internal/app` | 82.0% | **88.0%** | ✅ 未回退 |
| `internal/registry` | 90.4% | **92.5%** | ✅ |
| `internal/wire` | 84.6% | **86.2%** | ✅ 未回退 |
| `internal/secure` | —（新增） | **97.2%** | ✅ ≥90% |
| `internal/secure/devcert` | —（新增） | 73.6% | 无门槛（开发工具） |

### 6.3 五类测试逐条输出

**(1) 握手成功 / (4) 自签证书 + 正确 pin 通过**

```
=== RUN   TestTLSListenerHandshakesSuccessfully
--- PASS: TestTLSListenerHandshakesSuccessfully (0.03s)      # wire/tls_test.go：真套接字 + 断言协商版本=1.3、对端证书 pin 与夹具一致
=== RUN   TestPinnedHandshakeAcceptsCorrectPin
--- PASS: TestPinnedHandshakeAcceptsCorrectPin (0.01s)        # secure/client_test.go：自签 CA + 正确 pin
```

**(2) pin 错误 → 握手失败且可诊断**

```
=== RUN   TestTLSListenerRejectsWrongPin
--- PASS: TestTLSListenerRejectsWrongPin (0.03s)
=== RUN   TestTLSModeRejectsWrongPin
    tls_test.go:59: pin_mismatch_rejected code=TLS_PIN_MISMATCH detail="TLS_PIN_MISMATCH: secure: TLS SPKI pin 不匹配: 对端 spki=e86555e0…（已固定 1 条，均不匹配）"
--- PASS: TestTLSModeRejectsWrongPin (0.04s)
=== RUN   TestPinnedHandshakeRejectsWrongPin
--- PASS: TestPinnedHandshakeRejectsWrongPin (0.00s)
```

**(3) TLS 1.2 客户端被拒（客户端错误原文）**

```
=== RUN   TestTLSListenerRejectsTLS12Client
    tls_test.go:121: tls12_client_rejected code=TLS_VERSION_REJECTED detail="TLS_VERSION_REJECTED: remote error: tls: protocol version not supported"
--- PASS: TestTLSListenerRejectsTLS12Client (0.03s)

=== RUN   TestRealProcessTLSMode
    tls_test.go:121: real_process_tls12_rejected detail="TLS_VERSION_REJECTED: remote error: tls: protocol version not supported"
--- PASS: TestRealProcessTLSMode (2.83s)                      # 真子进程 + 真证书

=== RUN   TestRealProcessRefusesTLS12MinVersion
    tls_test.go:187: tls_min_1.2_refused exit=exit status 2     # 反证：--tls-min 1.2 启动即失败
--- PASS: TestRealProcessRefusesTLS12MinVersion (0.04s)

=== RUN   TestBuildServerTLSConfigRefusesDowngrade
--- PASS（TLS 1.0 / 1.1 / 1.2 / 缺证书 / 缺私钥 / 证书不存在 六个子用例全过）
```

**(5) `tls=off` 时明文仍可连（回归）**

```
=== RUN   TestPlaintextModeStillWorksAndLogsOff
--- PASS: TestPlaintextModeStillWorksAndLogsOff (0.01s)       # 日志含 tls=off、不含 tls=on、ping 回显正常
=== RUN   TestPlaintextRegressionWithoutCertificate
    tls_test.go:81: plaintext_regression_ok pair_code_len=6
--- PASS: TestPlaintextRegressionWithoutCertificate (0.00s)
```

**配对码硬化（常量时间/统一错误/节流/并发）**

```
=== RUN   TestLookupPerCodeLimitAppliesToRepeatedSameValue
--- PASS: TestLookupPerCodeLimitAppliesToRepeatedSameValue (0.00s)   # 5 次失败→RATE_LIMITED(retry>0)，换码值不受影响
=== RUN   TestLookupExpiredCodeIsDestroyedAndLocked
--- PASS: TestLookupExpiredCodeIsDestroyedAndLocked (0.00s)          # EXPIRED → 码删除 → INVALID → 再探同值 RATE_LIMITED
=== RUN   TestLookupUnusableCodeErrorsAreIndistinguishable
--- PASS: TestLookupUnusableCodeErrorsAreIndistinguishable (0.00s)   # 不存在/已使用/已离线 三元组完全相同
=== RUN   TestDeviceForCodeLockedRechecksStoredCode
--- PASS: TestDeviceForCodeLockedRechecksStoredCode (0.00s)          # 常数时间复核真的在跑（白盒篡改存储值）
=== RUN   TestConcurrentLookupStillExactlyOneWinnerWithThrottle
--- PASS: TestConcurrentLookupStillExactlyOneWinnerWithThrottle (0.00s) # 40 并发（带地址）：恰好 1 胜，余者 INVALID/RATE_LIMITED
=== RUN   TestConcurrentLookupSameCodeExactlyOneWinner                    # 既有 QA 用例，未改动
--- PASS: TestConcurrentLookupSameCodeExactlyOneWinner
=== RUN   TestLookupWithoutRequesterAddrIsNotThrottled
--- PASS: TestLookupWithoutRequesterAddrIsNotThrottled (0.00s)
=== RUN   TestCodeGuardLockIsNotExtendedByFurtherAttempts
--- PASS: TestCodeGuardLockIsNotExtendedByFurtherAttempts (0.00s)
```

**端到端 TLS 模式（真子进程，register→lookup→connect→candidate→ping→bye）**

```
=== RUN   TestTLSModeRunsFullMainPath
    tls_test.go:41: tls_bye_ok server_closed=true
--- PASS: TestTLSModeRunsFullMainPath (0.03s)
=== RUN   TestRealProcessTLSMode
--- PASS: TestRealProcessTLSMode (2.83s)     # 日志断言 tls=on/min=1.3/pin=xxxxxxxx + 主链路 + TLS1.2 拒 + 明文拒 + 分类码
=== RUN   TestRealProcessRequireTLSWithoutCertFails
--- PASS: TestRealProcessRequireTLSWithoutCertFails (0.03s)
=== RUN   TestRealProcessRefusesPlaintextOnPublicInterface
--- PASS: TestRealProcessRefusesPlaintextOnPublicInterface (0.03s)
```

### 6.4 门禁

```
$ python tools/ci/runall.py
PASS dup ratio=0.020677 threshold=0.03 files=91 tokens=2714/131258 blocks=10
PASS boundary files=8 violations=0 platform_loc={'native/win_media': 1732, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=11 schema_rev=1
PASS metrics reuse=0.8841 (min 0.6) dup=0.020677 platform_loc=1793 report=reports/stage-b-metrics.md

$ python tools/ci/runall.py --selftest
SELFTEST 7/7 DETECTED -> OK
```

对照改造前（dup 2.2004% / reuse 0.8198）：**dup 降到 2.07%（重复 token 2714）**，reuse 升到 0.8841（新增代码几乎全在 `shared_dirs` 里）。
⚠ 给 P1-11 的提醒：任务书里计划的 `[dup] abs_max_tokens = 3000` 是基于旧基线 2041 定的；现在基线已是 **2714**，余量仅 286 token。**建议 P1-11 把绝对上限重定为 ≥4000**，否则该门禁会在 P1 中途因正常代码增长而红（而不是因为真的出现复制块）。

### 6.5 冒烟脚本

```
$ bash tools/test/smoke-signaling.sh          # 明文回归
smoke-signaling: PASS（mode=plaintext，ndjson + ws 各一轮：主链路 7 步 + 心跳超时清理 1 步）
exit=0

$ bash tools/test/smoke-signaling-tls.sh      # TLS 1.3 一轮
  - 开发证书已生成（pin=0828fd3e…，目录 …/build/smoke-signaling-tls/tls，脚本退出即删除）
  - TLS 已启用（tls=on min=1.3 pin=0828fd3e…）
  - register 成功，pair_code=931877
lookup_ok transport=ndjson mode=tls device=smoke-host candidates=1
  - 配对码一次性生效（第二次 PAIR_CODE_INVALID）
  - connect 成功（回包 id=110）
  - candidate 交换成功
  - ping nonce 回显正确
  - bye 成功（服务端已关闭连接）
pin_mismatch_rejected transport=ndjson mode=tls exit=3
plaintext_rejected transport=ndjson mode=tls exit=1
heartbeat_timeout_cleaned transport=ndjson mode=tls device=smoke-ghost code=DEVICE_OFFLINE
…（ws 承载同样一轮）…
smoke-signaling: PASS（mode=tls，ndjson + ws 各一轮：主链路 7 步 + TLS 反例 2 步 + 心跳超时清理 1 步）
exit=0
```

### 6.6 开发证书生成

```
$ bash tools/test/gen_dev_cert.sh
gen_dev_cert: 生成证书到 …/build/dev-tls（hosts=127.0.0.1,localhost）
ca=…/build/dev-tls/ca.pem
cert=…/build/dev-tls/server.pem
key=…/build/dev-tls/server.key
pin=0828fd3e…
hosts=127.0.0.1,localhost
```

私钥只落 `build/`（已 gitignore）或 `reports/evidence/`，**不入库**；`devcert.Write` 给私钥 0600。

---

## 7. 与任务书的差异（全部为主动取舍，逐条说明）

1. **`signtool` 没有 `--insecure`**（任务书 §P1-1 文件清单提到）。
   理由：`--insecure` 的语义必然是 `InsecureSkipVerify`，与本次"不允许 InsecureSkipVerify"的硬约束冲突，而且它迟早会出现在某个运维脚本里。替代方案：`--tls-ca`（信任自签 CA）+ `--tls-pin`（固定公钥），两道校验都过。
2. **`secure.ReplayGuard` 已实现但未接线**（任务书要求"用于 connect/candidate 的幂等重放"）。
   理由：`connect`/`candidate` 消息**没有 `seq` 字段**（`protocol/schema` 冻结，本任务不得改）。用 session_id 当 key 而没有 seq，等于伪造一个"永远接受"的守卫；若强行按 session_id 去重，会破坏既有语义（冒烟脚本第二段就是"同一个 session_id 反复 connect 直到 DEVICE_OFFLINE"，会立刻变红）。
   现状：`ReplayGuard` 有完整实现 + 10 条单测（包覆盖率 97.2%），等 P1-4/P1-11 给消息加 `seq` 即可接线。
3. **客户端需要 `--tls-ca`**（任务书只提到 `--tls-pin`）。
   理由：pin 不能替代链校验，否则就是"跳过校验只比对哈希"。这一条使「自签证书 + 正确 pin 通过」的验收变成两道校验都过，比任务书的字面要求更严。
4. **加了 `--max-attempts-per-code` / `--code-lock` / `--max-fail-per-ip` / `--fail-window` 四个 flag**（任务书只要求"参数写进报告"）。理由：报告里写死数字而代码里不可调，运维只能改代码；四个 flag 的默认值就是 §3.2 推导的值。
5. **`internal/secure` 下多了一个 `constant.go`**（任务书的文件清单把 `ConstantTimeEqualHex` 放在 `pin.go`）。`ConstantTimeEqualHex` 仍在 `pin.go`（冻结签名不变），另两个比较原语单独成文件，便于 registry 复用而不 import pin 的语义。
6. **`docs/contracts.md` 未改**（任务书文件清单列了它）。
   理由：该文件同时被并行任务（协议 codec / P1-11）引用，避免写入冲突；契约 ④ 需要的"TLS 1.3 + SPKI 固定 + 配对码绑定"小节内容已在本文 §2/§4 完整给出，**建议由 P1-11 统一并入 §6/§7**（那里本来就要写"门禁判据 + v2 状态"）。
7. **`PAIR_CODE_EXPIRED` 保留**（未并入 `PAIR_CODE_INVALID`）。理由与风险见 §4.3-1。

---

## 8. 未做项 / 交接

| 项 | 状态 | 归属 |
|---|---|---|
| 应用层 `seq` 反重放接线 | 组件已交付、**未接线**（无 `seq` 字段） | P1-4 / P1-11 |
| `PAIR_CODE_EXPIRED` 信息泄漏收敛 | 已记录，未改（需 schema 版本 +1） | P1-11 |
| PAKE / SRP-6a（口令认证） | **不在本任务范围** | P1-4 |
| 服务端证书轮换运维流程 | 只提供 4 条 pin 的轮换能力，无自动流程 | P2 / 运维 |
| `docs/contracts.md` §④ 增补 | 未写（见 §7-6） | P1-11 |
| 长稳（30min）下的 TLS 连接复用 | 未测（信令是短连接，无复用需求） | — |
| 客户端证书（mTLS） | 有意不做 | — |
| `internal/secure/devcert` 覆盖率 73.6% | `encodeECKey` 的失败分支在标准库契约下不可达；`Write` 的磁盘错误分支未构造 | 可接受（开发工具） |

---

## 9. 给后续任务的接口提醒（最容易踩的三点）

1. **PAKE 集成点**：`internal/secure/client.go` 的 `NewClientConfig` 是客户端 TLS 的唯一构造点；P1-4 若要加 external PSK（TLS 1.3 PSK）需要在这里加 `PSK []byte` 并保证 `CipherSuites`/`CurvePreferences` 的兼容，**不要**另起一个 `tls.Config`（那会绕开 pin 校验）。
2. **错误码链路**：`wire.StatusFromTLSError` 是唯一把"传输层失败"翻译成可读码的地方；P1-4 的 SRP 失败应加进同一张表（`TLS_*` 与 `AUTH_*` 并列），并复用 `protocol.ErrorAuthFailed` 的映射（signtool 已经这么做了）。
3. **配对码节流与 SRP 节流必须共用预算**：本任务只节流 `lookup`。P1-4 的 SRP 握手如果没有同等的"单码/单 IP 上限"，攻击者可以跳过 lookup 直接用 connect + SRP 爆破同一个 6 位码——那样本次硬化的效果会被整体绕过。
