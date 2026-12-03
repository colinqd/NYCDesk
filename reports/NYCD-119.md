# NYCD-119：配对码放宽为 8 位字母数字 + 三端统一规范化（P2 · 服务端与宿主）

分支 `feat/pair-code-alnum`，基于 `0489a1d8`。**本地提交，未推 origin，未开 PR**（用户 2026-11-26 的要求）。

## 0. 一句话结论

新码（8 位、32 字符字母数字）与旧码（6 位纯数字）都能从**宿主进程 → 信令服务器 → 主控端**整条走通，
三种写法（`ABCD-1234` / `abcd1234` / `ABCD 1234`）在服务端、宿主设置文件、SRP 口令三处被同一套规范化收敛成同一个值；
旧码一个都没打断。Go / MinGW / MSVC / 门禁全绿，变异验证证明每条新断言都能红。

## 1. 规格冲突：方案 §3 的字符表与共享向量互斥（**需要拍板**）

任务书给了两条互斥的要求：

- 字符集 `23456789ABCDEFGHJKLMNPQRSTUVWXYZ`（31 个，去掉 `0/O/1/I/L`）；
- 共享向量 `ABCD-1234`、`abcd1234`、`ABCD 1234` **通过**（都含 `1`），而 `abc1234` 拒绝的理由写「含 1」。

`1` 不可能既被拒收又被接受。方案文档自己也踩了同一个坑：§3 的展示形式写作 `A1B2-C3D4`（含 `1`），
而同一节的字符表把 `1` 去掉了。

**取舍**：以向量为准（向量是三端共读的那份东西，且方案自己的展示样例也含 `1`），
受理集合 = 31 字符表 **∪ {'1'}** = 32 个字符（`0` / `O` / `I` / `L` 仍然拒收）。
字符表写在 `tests/fixtures/paircode_vectors.json` 的 `alphabet` 字段里，Go 与 C++ 的单测都断言
各自常量与它逐字节相等 —— **谁改了字符表，两侧同时红**。

**合并后复核（2026-12-03 18:10）**：Android 线程 NYCD-116 已经合入 main（`4a5f1d9f`），
`apps/android/app/src/main/java/com/nycdesk/app/net/ConnectCode.kt:26` 的 `ALPHABET` 是 **31 个字符**
（`23456789ABCDEFGHJKMNPQRSTUVWXYZ`，不含 `1`），但它的**解析层是宽松的**：`isValid` 接受长度 6/8 的
任意 `A-Z0-9`（含 `1`/`0`/`O`/`I`/`L`），Captain 当天的口径写在那个文件里——「生成严格、输入宽松」，
并且明确提到共享向量 `ABCD-1234` 含 `1`。

因此三端当前的实际关系是：

| | 生成 | 受理 |
|---|---|---|
| Android（已合 main） | 31 字符 | 长度 6/8 的任意 `A-Z0-9`（36 字符） |
| 本线程（服务端 + 宿主） | 无生成 | 长度 6 的纯数字，或长度 8 的 32 字符（31 ∪ {`1`}） |

- **客户端生成的码一定能过服务端与宿主**（31 ⊂ 32 ⊂ 36），三个给定向量在两侧都通过 —— 没有「码对了却连不上」的路径。
- 差异只在**用户手打**一个含 `0/O/I/L` 的 8 位码时：Android 解析层放行，本线程的宿主会**在启动时拒**并说清格式
  （服务端同样拒）。这条是刻意的错字护栏，不是漏洞：宿主是码的唯一写入方，所以不存在「存了一个服务端不认的码」。
- 若决定彻底对齐（把服务端与宿主的受理集合也放宽到 `A-Z0-9`、长度 6/8），改动只有三处：
  `paircode.go` 的 `NormalizePairCode` 两个分支、`pair_code.hpp` 的同名函数、以及向量里 6 条反例
  （`ABCDI234`/`ABCDO234`/`ABCDL234`/`ABCD0234`/`00000000`/`12345A`）；两侧单测会同时红，不存在漏改。

若决定回到 31 个字符，改 `paircode_vectors.json` + 两处常量 + 向量即可（一处改动，两处红）。

## 2. 根因：为什么规范化必须放在三处，而不是「谁用谁转一次」

配对码在后面三条路径上各被消费一次，**任何一处漏转，症状都是「码明明对、连不上」**：

1. 服务端**码表**：`Register` 存键、`Lookup` 查键。只在查表时规范化 → 码表里存的是 `ABCD-1234`，
   另一台设备用 `ABCD1234` 注册时**不冲突**（`PAIR_CODE_TAKEN` 不触发），两台在线被控端共用一个码。
2. 服务端**节流器**：`codeAttemptGuard` 按码计数。键用原始输入 → `ABCD-1234` / `abcd1234` / `ABCD 1234`
   各算一个键，同一张码的 5 次锁定上限被输入写法放大成几十次（**放宽格式不能顺手放宽限流**）。
3. **SRP 口令**：口令就是码的字节。宿主 `--require-code ABCD-1234` 与主控端 `--code abcd1234`
   只要有一侧没规范化，两边算出的 `x` 不同，表现为 `AUTH_FAILED`（用户视角是「码对了却配对失败」）。

另外，`--require-code` 过去只查非空：一个手滑的码会让**每一个**客户端都走成「SRP 协议错误」，
而真实原因只在宿主侧可见。现在宿主在**开监听之前**就拒并打审计行。

## 3. 改动清单

### 协议层：**未动**（刻意）

`protocol/schema/protocol.toml` 的 `pair_code` 字段只有 `type`/`doc`，**没有** `pattern`/`minLength`/`maxLength`，
所以格式从来不是 wire 约束，改它只改 doc 文本。而 doc 会生成到 `apps/desktop_ui/lib/protocol/gen/messages_gen.dart`
的注释里 —— 那属于 `apps/`，不在本线程边界，且与客户端线程同改会撞车。**保持 schema_rev 22 不变**
（`gen.py --check`：12 个文件 up to date）。

代价：生成的 Dart 注释仍写「自设的 6 位数字配对码」。这是**已知的文档漂移**，见 §6 待办第 1 条。

### 服务端（Go）

| 文件 | 改动 |
|---|---|
| `server/signaling/internal/registry/paircode.go` | 新增 `PairCodeLength=8` / `LegacyPairCodeDigits=6` / `PairCodeAlphabet` / `NormalizePairCode`；`ValidPairCode` 改为「规范化之后还是它自己」（严格形态）；保留 `relayToken` |
| `server/signaling/internal/registry/registry.go:351-361` | `Register`：空码仍回 `PAIR_CODE_REQUIRED`；**规范化 + 格式校验挪到 `bindIdentity` 之前**（`" "` 这种输入非空但规范化后为空，被拒的注册不许在 TOFU 库里留绑定）。错误码复用（`PAIR_CODE_INVALID`），只换文案 |
| `server/signaling/internal/registry/registry.go:432-448` | `Lookup`：规范化放在**节流器之前**，节流、查表、失败计数、成功 reset 全部用规范化后的码；无法规范化的输入不键单码维度，但**照常计入 IP 限流**（否则这里是一条绕过 `ipLimiter` 的旁路） |
| `server/signaling/internal/registry/codeguard.go:1-40` | 威胁模型注释更新到「旧码 10^6 / 新码 2^40，防护按较小空间算」，并说明节流键是规范化后的码；顺手修掉「TTL + 一次性消费」这两处 rev 19 之后已经失效的说法 |
| `server/signaling/test/qa/qa_test.go:196-206` | 原来断言「回执里的码是 6 位数字」——rev 19 之后服务端不再生成码，这条断言测的是测试自己派的码。改成 `ValidPairCode(reply.PairCode)`（服务端认的码必须是规范形式） |

### 宿主与主控（C++，`native/common`）

| 文件 | 改动 |
|---|---|
| `native/common/include/nycdesk/common/pair_code.hpp`（新） | header-only：`kPairCodeAlphabet` / `kPairCodeLength` / `kLegacyPairCodeLength` / `NormalizePairCode`（去空格与连字符、小写转大写、判 6 位全数字或 8 位字符表）/ `ValidPairCode`。**header-only 是刻意的**：`native/common` 的源清单有两份手写的（common 与 win_media），加一个 `.cpp` 就要同时改两份，否则只有一套构建会漏编（`common_sync` 门禁的存在理由） |
| `native/common/src/host_settings.cpp` | `ValidPresetPairCode` 委托给 `NormalizePairCode`（宽进：接受带分隔符/小写）；`LoadHostSettings` 读进来就规范化，`SaveHostSettings` 落盘写规范形式（文件是用户会拿记事本打开的东西，也只该有一份口径） |
| `native/common/src/session/srp_handshake.cpp:132-152, 250` | 宿主 `Begin` 与主控构造：**先规范化再当口令**。SRP 运算本身与码长无关（口令是任意长字符串），6 位旧码与 8 位新码走同一条路径 |
| `native/common/src/session/host_runner.cpp:147-163` | 开监听**之前**校验 `require_code`：不合法就 `auth mode=refused reason=invalid-code` + 退出（否则每个客户端都看到「SRP 协议错误」）。顺带把拒绝提示里的「6 位配对码」改成新口径 |
| `native/common/src/session/client_runner.cpp:1417-1425` | 主控端同理：`--code` 不合法在本端就拒并说人话 |
| 注释同步 | `host_settings.hpp`、`session/host_runner.hpp`、`session/srp_handshake.hpp`、`crypto/verifier_store.hpp` 里「6 位配对码」的说法全部改到新口径（含一处 rev 19 之后已失效的「每会话一次性」） |

### 共享夹具与测试

| 文件 | 改动 |
|---|---|
| `tests/fixtures/paircode_vectors.json`（新） | **三端唯一取值来源**：alphabet / 两个长度 / 26 条向量（正例含三种写法、旧码、`A1B2-C3D4`；反例含长度 5/7/9、含 `I`/`O`/`L`/`0`、下划线、点、空串、纯空格） |
| `server/signaling/internal/registry/paircode_test.go` | 读上面那份文件钉常量与每条向量；`ValidPairCode` 拒绝非规范形态；注册/查询三种写法互通 + 冲突判据；**节流器把同一张码的每种写法算一次**；非法格式注册不留状态；非法格式查询计入 IP 限流 |
| `tests/native/pair_code_test.cpp`（新） | 读同一份文件钉常量与向量 + 幂等；**真 SRP 四次握手**：宿主 `ABCD-1234` / 主控 `abcd1234` 都要 Ok（旧码、展示形式各一组）；错码必须 `AuthFailed`；非码输入两侧都必须 `ProtocolError` |
| `tests/native/host_settings_test.cpp` | 格式用例扩到两种码 + 易混字符拒绝；新增「落盘/读回都是规范形式」 |
| `tests/support/fixture_json.hpp`（新） | 从 `coordinate_cases_test.cpp` 与 `pair_code_test.cpp` 各抽一份的 `ReadString/ReadInt/ReadObject` 合成一份（dup 门禁要求；抽出算净增代码，复制不会） |
| `native/CMakeLists.txt` | 注册 `pair_code_test.cpp` + `NYCDESK_PAIR_CODE_FIXTURE` 绝对路径 + `pair_code` ctest 套件（**不登记套件的话用例只存在于二进制里，`ctest` 一条都不会跑**） |
| `reports/stage-b-metrics.md` | 门禁 `metrics.py` 重生成（共享层行数随本批变化） |

## 4. 验证（命令 + 结果）

| 检查 | 命令 | 结果 |
|---|---|---|
| Go vet / 单测（含 race） | `cd server/signaling && go vet ./... && go test ./... -race -count=1` | 全部 `ok`（registry / qa / e2e / secure 等 14 个包），无 data race |
| MinGW 构建 | `cd native && cmake --build --preset common-mingw-debug` | 成功（`-Wall -Wextra -Wpedantic -Werror`） |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug` | **64/64 通过**（含新增 `pair_code` 套件） |
| MSVC 全量 | `bash tools/build/build_win_media.sh` | **PASS，0 告警**（`/W4 /WX`） |
| MSVC ctest | `ctest --test-dir build/win_media` | **27/27 通过** |
| 门禁 | `python tools/ci/runall.py` | **9/9 PASS**。dup：dup=14679 / cap=15053（ratio 模式）/ **headroom=374** / digest `a97bd275b99ae55b…`/ files=664；boundary 0 违规；common_sync 64/63/4 排除；contract 29 项 schema_rev=22；secret 736 文件 0 泄漏；trustpin 0；authgate 40/40 白名单、16/16 证据 |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **38/38 DETECTED** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 个文件 up to date（schema_rev=22） |
| 自设码端到端（原脚本） | `bash tools/test/e2e/pair-code-preset-e2e.sh` | **13 组场景全过**（旧 6 位码：注册/重复查询/冲突/持久化/改码/坏文件/清除/无码拒绝/默认目录/直连带码/非法格式） |
| 自设码端到端（8 位字母数字变体） | 同脚本换码为 `A1B2C3D4`/`E5F6G7H8`/`J9K2M3N4`/`P5Q6R7S8` | **13 组场景全过**（新格式跨进程可用） |
| 自设码端到端（查询侧换写法） | 同脚本 + `lookup()` 把码写成 `a1b2 c3d4`（小写+空格） | **13 组场景全过** —— 宿主注册 `A1B2C3D4`、客户端用 `a1b2 c3d4` 查得到、改码后旧码仍失效 |
| 跨进程 SRP·新码 | 宿主 `--require-code ABCD-1234`，主控 `--code "abcd 1234"` | client `srp_ok`、`{"client":"done","sent":5,"received":5,"ordered":true}`；host `srp_ok`、`auth mode=srp` |
| 跨进程 SRP·旧码 | 宿主 `310002`/`123695`，主控 `123-695` | 同上，`sent=5 received=5 ordered=true` |
| 跨进程 SRP·错码 | 宿主 `ABCD-1234`，主控 `ABCD-1235` | client `srp_failed code=AUTH_FAILED`、exit 1，host 无 `srp_ok` |
| 宿主拒绝非法码 | `nycdesk_host.exe … --require-code abc1234` | `auth mode=refused reason=invalid-code` + `host: 拒绝启动：--require-code 不是合法的配对码`，exit 1，**不监听** |
| 宿主接受合法码 | `--require-code abcd-1234` / `--require-code 310002` | `port=<N>` + `auth mode=srp`，正常起监听 |

dup 口径：`dup=14679 / cap=15053 / headroom=374`，`input_digest=a97bd275b99ae55b0243f1dd7c792c6740747aac1d38bb603554de4f0c329ade`。
基线（同一份代码在 `0489a1d8` 上、`git archive` 到干净目录量）：`dup=14130 / cap=14998 / headroom=868`。
**headroom 从 868 掉到 374**，其中我自己的新文件约占 220 token（见 §6 的清理建议），其余是「插入行改变了窗口对齐」——
`client_runner.cpp` / `host_runner.cpp` / `srp_handshake.cpp` 之间本来就相似的那几段被重新对齐。

## 5. 我怎么让它红过（逐条）

| 断言 | 变异 | 观察到的红 |
|---|---|---|
| Go 向量（规范化去空格/连字符） | `NormalizePairCode` 删掉 `'-'` 分支 | `paircode_test.go:89: NormalizePairCode("ABCD-1234") 合法性 = false，期望 true（带连字符的新码）` |
| Go 向量（大写） | 删掉小写转大写 | `paircode_test.go:89: NormalizePairCode("abcd1234") 合法性 = false，期望 true（小写）` |
| Go 节流键（同一张码的写法算一次） | `codeGuard.allow` 改回用 `req.Code` | `paircode_test.go:196: 第四种写法错误码 = PAIR_CODE_INVALID，期望 RATE_LIMITED` |
| Go 注册规范化 | `Register` 用 `req.PairCode` 原值当码 | `paircode_test.go:137: 用写法 "ABCD1234" 查同一个码失败：PAIR_CODE_INVALID` |
| Go 非法查询计入 IP 限流 | 删掉 `limiter.fail` 那段 | `paircode_test.go:225: 第 4 次错误码 = PAIR_CODE_INVALID，期望 RATE_LIMITED` |
| C++ 向量 + 幂等 + 常量对齐 | `NormalizePairCode` 删掉小写转大写 | 4 个用例红：`pair_code_test.cpp:190 normalized == expected`（2 处）、`pair_code_srp_accepts…:203/204/213/214`、`host_settings_pair_code_formats:169`、`host_settings_stores_normalized_pair_code:188/190` |
| C++ 主控端也规范化（SRP 口令一致） | `SrpClientHandshake` 构造改回 `code_(code)` | `pair_code_srp_accepts_every_spelling_of_the_same_code` 6 处断言红（新码/旧码/展示形式三组的 host 与 client 全部非 Ok）+ `pair_code_srp_refuses_input_that_is_not_a_code:228` |
| C++ 拒收非码输入 | `NormalizePairCode` 末尾 `return std::string()` 改成 `return text`（任何非空输入都合法） | `pair_code_constants_match_shared_fixture`（13 处）、`pair_code_srp_refuses_input_that_is_not_a_code:227/228`、`host_settings_pair_code_formats`（7 处） |
| C++ 宿主设置落盘/读回规范化 | `Save`/`Load` 都改回原值 | `host_settings_stores_normalized_pair_code:191/:197` + `host_settings_refuses_to_save_malformed_code:154/155` |

每一条变异都在**同一棵树**上做完立刻还原并重跑（还原后 `go test ./internal/registry/` 与 `nycdesk_tests --filter=pair_code|host_settings` 全绿）。
`abc1234` 那条「含 1」的拒绝理由按向量解释为**长度 7**（见 §1）。

## 6. 没做到的、以及刻意没做的

1. **协议 schema 的 doc 仍写「6 位数字」**，并会生成到 `apps/desktop_ui/lib/protocol/gen/messages_gen.dart:2915`。
   改它要动 `apps/` 的生成物（不在本线程边界，且与客户端线程撞车）。建议客户端线程改 schema doc 后跑
   `python protocol/codegen/gen.py`，一次带上；**不需要改 schema_rev**（doc 不是 wire 语义）。
2. **`native/host/main.cpp` / `native/client/main.cpp` 的文案仍是旧口径**（`--help` 的「<6 位配对码>」、
   `--pair-code 需要 6 位十进制数字`、`--pair-code_expired` 一类的提示），而且 `--pair-code` 存的是 CLI 原样，
   所以 `pair_code=` 那行日志可能打出 `ABCD-1234` 而设置文件里是 `ABCD1234`。行为正确（服务端与 SRP 都会规范化），
   只是看起来不一致。这两处不在我的边界内：`native/host/main.cpp:123,136,894-901,1570-1590`、`native/client/main.cpp:136,1013,1160`。
   建议：`preset_pair_code = NormalizePairCode(argv[++index])` 一行 + 文案改口径。
3. **`tools/test/e2e/pair-code-preset-e2e.sh:380-381` 断言的是 `--pair-code 需要 6 位十进制数字`**
   （来自 `native/host/main.cpp`）。因为文案没改，脚本仍然通过；但一旦按第 2 条改文案，这两条断言要同步。
4. **文档/部署脚本里的「6 位数字」**：`docs/signaling-deploy-runbook.md:363`、`tools/deploy/linux-host/install.sh:14,49,135`。
   不在边界内。
5. **`host_runner` 拒绝非法 `require_code` 没有单测**：调用 `RunHost` 需要 TLS/编码器替身，而那套替身只存在于
   `viewport_ack_truth_tests` 目标里（另起一个目标 = 复制第二份替身）。用**进程级**验证替代（见 §4 最后两行）。
6. **`tests/native/coordinate_cases_test.cpp` 被动过**（把 `ReadString/ReadInt/ReadObject` 抽到
   `tests/support/fixture_json.hpp`）：我的新测试复制了它的 `ReadString`，dup 门禁当场多出一个 67 token 的块，
   CREW 的规则是「抽公共段，不许再贴一遍」，所以抽了。行为与该文件原有断言一字未改（`coordinate_cases` 用例仍全绿）。
7. **MSVC 侧不编译 `tests/native/pair_code_test.cpp`**（win_media 工程不含这个 TU），MSVC 只验了产品代码
   `/W4 /WX` 零告警 + 它自己的 27 条 ctest。
8. **`git worktree` / `build/` 产物**：`build/win_media` 与 `build/ci` 在本线程的 worktree 里，删 worktree 时一起清掉。

## 7. 下一步建议

1. **先拍板 §1 的字符表**（当前三端已可互通；剩一条「手打含 0/O/I/L 的 8 位码，Android 放行、宿主拒」要不要对齐），
   再把结论发给桌面壳（Flutter）线程——它还没合入，需要与 Android 用同一套 `ConnectCode` 规则。
2. 客户端线程落地后，再用真机跑一次「宿主设 `A1B2-C3D4`、手机输 `a1b2 c3d4`」——本线程只证明了到 C++/Go 这一侧。
3. 下一批顺手清掉测试里的「假 Channel」三份实现（`srp_negotiation_test.cpp` 的 `ScriptedChannel`、
   `send_queue_test.cpp` 的内嵌通道、`pair_code_test.cpp` 的 `MailboxChannel`），抽成 `tests/support/` 一份——
   它们是本批 dup 涨到 14679 的主要原因之一，也是 headroom 只剩 374 的原因。
4. 按第 6 节第 2、3、4 条把剩余文案改到新口径（一次改完，连 e2e 断言一起）。
