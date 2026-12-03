# NYCD-119：配对码 8 位字母数字 + 三端统一规范化（P2 · 服务端与宿主）

分支 `feat/pair-code-alnum`（已含 `main@3ae37b51`，可 ff 合入）。**本地提交，未推 origin，未开 PR。**

## 0. 一句话结论

受理侧放宽到「长度 6 或 8、字符 `A-Z0-9`（36 个），忽略空格与连字符」，生成侧仍是「8 位、31 个易认字符」；
新码与旧码都能从**宿主进程 → 信令服务器 → 主控端**整条走通，三种写法在三处被同一套规范化收敛成同一个值。
Go / MinGW / MSVC / 门禁 / e2e 全绿（唯一红的 MSVC 用例是这台机器此刻锁屏，与本批无关，见 §5）。

## 1. 口径（Captain 2026-12-03 定，与 Android `ConnectCode` 同一版）

| | 长度 | 字符集 | 谁受影响 |
|---|---|---|---|
| **受理**（服务端、宿主、客户端解析） | 6 或 8 | `A-Z0-9` 全部 36 个 | 用户手打进来的任何码 |
| **生成/展示** | 8 | 31 个：`23456789ABCDEFGHJKMNPQRSTUVWXYZ`（去掉 0/O/1/I/L） | 只有我们自己生成的码与文档示例 |

为什么受理比生成宽：码靠「与另一端存的值逐字符相等」认证，不是靠字符集算概率；
把「像 O 的 0」判成格式错误，只会让用户看到「我打的就是它，却连不上」。这条与大屏手输的现实一致：
宿主是码的写入方（生成严格），客户端允许手输（受理宽松）。

两张表都写在 `tests/fixtures/paircode_vectors.json`（`generation_alphabet` / `accept_chars`），
Go 与 C++ 的单测都断言各自常量与它逐字节相等 —— 谁改了表，两侧同时红。

## 2. 根因：为什么规范化必须在三处各做一次

配对码在后面三条路径上各被消费一次，**任何一处漏转，症状都是「码明明对、连不上」**：

1. **服务端码表**（`Register` 存键 / `Lookup` 查键）：只在查表时规范化 → 码表里存的是 `ABCD-1234`，
   另一台设备用 `ABCD1234` 注册同一码时**不冲突**（`PAIR_CODE_TAKEN` 不触发），两台在线被控端共用一个码。
2. **服务端节流器**（`codeAttemptGuard`）：键用原始输入 → `ABCD-1234` / `abcd1234` / `ABCD 1234`
   各算一个键，同一张码的 5 次锁定上限被输入写法放大成几十次 —— 放宽格式不能顺手放宽限流。
3. **SRP 口令**：口令就是码的字节。宿主 `--require-code ABCD-1234` 与主控端 `--code abcd 1234`
   只要有一侧没规范化，两边算出的 `x` 不同，表现为 `AUTH_FAILED`。

另外 `--require-code` 过去只查非空：一个手滑的码会让**每个**客户端都走成「SRP 协议错误」，
而真实原因只在宿主侧可见。现在宿主在**解析参数时**就拒并打 `auth mode=refused reason=invalid-code`。

## 3. 改动清单

### 服务端（Go）

| 文件 | 改动 |
|---|---|
| `registry/paircode.go` | 常量拆成两张表：`PairCodeAlphabet`（生成 31）/ `PairCodeAcceptedChars`（受理 36）/ `PairCodeLength=8` / `PairCodeShortLength=6`；`NormalizePairCode` 只判长度 + `A-Z0-9`；`ValidPairCode` = 「规范化之后还是它自己」 |
| `registry/registry.go:351-361` | `Register`：空码 → `PAIR_CODE_REQUIRED`；**规范化 + 格式校验挪到 `bindIdentity` 之前**（`" "` 非空但规范化后为空，被拒的注册不许在 TOFU 库留下绑定）。错误码复用，只换文案 |
| `registry/registry.go:432-455` | `Lookup`：规范化在**节流器之前**，节流/查表/失败计数/成功 reset 全用规范化后的码；无法规范化的输入不键单码维度，但**照常计入 IP 限流**（否则是一条绕过 `ipLimiter` 的旁路） |
| `registry/codeguard.go:1-30` | 威胁模型注释更新到「旧码 10^6 / 新码 2^39.6，按较小的算」，说明节流键是规范化后的码；顺手修掉 rev 19 后已失效的「TTL + 一次性消费」说法 |
| `test/qa/qa_test.go:196-206` | 原断言「回执里的码是 6 位数字」在 rev 19 之后测的是测试自己派的码 → 改成 `ValidPairCode(reply.PairCode)` |

### 宿主与主控（C++）

| 文件 | 改动 |
|---|---|
| `common/include/nycdesk/common/pair_code.hpp`（新，header-only） | `kPairCodeAlphabet`（31）/ `kPairCodeAcceptedChars`（36）/ 两个长度 / `NormalizePairCode` / `ValidPairCode`。header-only 是刻意的：`native/common` 的源清单有两份手写的（common 与 win_media），加 `.cpp` 就要同时改两份，否则只有一套构建会漏编（`common_sync` 门禁的存在理由） |
| `common/src/host_settings.cpp` | `ValidPresetPairCode` 委托 `NormalizePairCode`（宽进）；`LoadHostSettings` 读进来就规范化，`SaveHostSettings` 落盘写规范形式 |
| `common/src/session/srp_handshake.cpp:132-152, 250` | 宿主 `Begin` 与主控构造：**先规范化再当口令**。SRP 与码长无关，6 位旧码与 8 位新码同一条路径 |
| `common/src/session/host_runner.cpp:147-163` | 开监听**之前**校验 `require_code`（FFI/配置来源也走这条路）：不合法 → `auth mode=refused reason=invalid-code` + 退出 |
| `common/src/session/client_runner.cpp:1417-1425` | 主控端同理：`--code` 不合法在本端就拒并说人话 |
| `host/main.cpp` | `--pair-code` / `--require-code` **在参数解析层规范化**（日志与设置文件不再一个带连字符一个不带）；`--help` 与全部格式提示改到新口径；域外 `"6 位配对码"` 注释同步 |
| `client/main.cpp` | `--code` 在解析层规范化 + 判格式（exit 2）；`--help` 与两处提示改到新口径 |

### 协议与共享夹具

| 文件 | 改动 |
|---|---|
| `protocol/schema/protocol.toml:1146-1152` | `pair_code` 的 doc 与上方注释改到新口径（**`schema_rev` 仍是 22**，doc 不是 wire 语义） |
| `apps/desktop_ui/lib/protocol/gen/messages_gen.dart`、`protocol/gen/manifest.json` | `python protocol/codegen/gen.py` 重跑（**只跑生成器，没手改**）；差异只有那行 doc 注释与两个哈希 |
| `tests/fixtures/paircode_vectors.json` | 26 条向量：正例含 `ABCD-1234`/`abcd1234`/`ABCD 1234`/`A1B2-C3D4`/`123695`/`000000`/`ABCD0234`/`ABCDO234`/`12345a` 等；反例只留真正不合法的（长度 5/7/9、下划线、点、空串） |

### 测试

| 文件 | 改动 |
|---|---|
| `registry/paircode_test.go` | 读共享向量钉两张表与每条向量；**「生成侧 = 31 字符」与「受理侧 = A-Z0-9」两条独立断言**；一对一断言「生成表里每个字符构成的码都必须被受理」；节流器把同一张码的每种写法算一次；非法格式注册不留状态；非法格式查询计入 IP 限流。抽了 `expectLookupCode` / `expectRegisterRejected` 两个助手（dup 门禁要求，重复段抽成一份） |
| `registry/pair_code_preset_test.go:168` | 「`12a456` 应被拒」在放宽后不成立 → 反例改成长度 7 与含下划线的输入 |
| `tests/native/pair_code_test.cpp` | 同一份向量 + 同样三条断言（生成 31 / 受理 36 / 生成⊆受理）+ **真 SRP 四次握手**（宿主 `ABCD-1234` / 主控 `abcd 1234`，旧码、展示形式各一组）+ 错码必须 `AuthFailed` + 非码输入两端 `ProtocolError` |
| `tests/native/host_settings_test.cpp` | 格式用例扩到两种码与含 0/O/I/L 的输入；新增「落盘/读回都是规范形式」；`12a456` 从反例挪进正例 |
| `tests/support/fixture_json.hpp`（新） | 从 `coordinate_cases_test.cpp` 与 `pair_code_test.cpp` 各抽一份的取值助手合成一份 |
| `native/CMakeLists.txt` | 注册 `pair_code_test.cpp` + `NYCDESK_PAIR_CODE_FIXTURE` 绝对路径 + `pair_code` ctest 套件（不登记套件的话用例只存在于二进制里） |
| `tools/test/e2e/pair-code-preset-e2e.sh` | 文案断言改到新口径；非法码反例 `abcdef`（**现在是合法码**）→ `abcdefg` |

## 4. 验证（命令 + 结果）

| 检查 | 命令 | 结果 |
|---|---|---|
| Go vet / 单测（含 race） | `cd server/signaling && go vet ./... && go test ./... -race -count=1` | 全部 `ok`（14 个包），无 data race |
| MinGW 构建 | `cd native && cmake --build --preset common-mingw-debug` | 成功（`-Wall -Wextra -Wpedantic -Werror`） |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug` | **64/64 通过** |
| MSVC 全量 | `bash tools/build/build_win_media.sh` | **PASS，0 告警**（`/W4 /WX`） |
| MSVC ctest | `ctest --test-dir build/win_media` | **26/27** —— 唯一失败是 `session_control_win`，见下 |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**。dup `14978 / cap 15318 / headroom 340`（digest `ae48d481…`）；boundary 0；common_sync 64/63/4 排除；contract 29 项 schema_rev=22；secret 755 文件 0 泄漏；trustpin 0；authgate 40/40 + 16/16；rules_guard changed=0 |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 个文件 up to date（schema_rev=22） |
| e2e·旧码（原脚本） | `bash tools/test/e2e/pair-code-preset-e2e.sh` | 13 组全过 |
| e2e·8 位码 + 宿主 CLI 给 `a1b2-c3d4` | 变体脚本 | 13 组全过（宿主打印/落盘都是 `A1B2C3D4`，重启沿用它） |
| e2e·上一行 + 查询侧写成 `a1b2 -c3d4` | 变体脚本 | 13 组全过 |
| 跨进程 SRP·新码 | 宿主 `--require-code ABCD-1234`，主控 `--code "abcd 1234"` | client `srp_ok`，`{"sent":5,"received":5,"ordered":true}`；host `srp_ok` + `auth mode=srp` |
| 跨进程 SRP·展示形式 | 宿主 `A1B2-C3D4`，主控 `a1b2 c3d4` | 同上 |
| 跨进程 SRP·旧码 | 宿主 `123695`，主控 `123-695` | 同上 |
| 跨进程 SRP·错码 | 宿主 `ABCD-1234`，主控 `ABCD-1235` | client `srp_failed code=AUTH_FAILED`、exit 1，host 无 `srp_ok` |
| 非法格式（两端） | 宿主/主控都给 `abc1234`（长度 7） | 两端都在**解析参数时** exit 2，宿主不监听 |

**关于 MSVC 的 `session_control_win`**：失败点是
`native/win_media/tests/session_control_test.cpp:115 EXPECT(last_locked.load() == 0)`，
源码注释即前提「跑用例的人正坐在这台机器前」；本机此刻**处于锁屏状态**（`LogonUI` pid 17044 在跑，`Get-Process LogonUI` 计数 = 1）。
本批没有改过 `native/win_media` 下任何文件（`git diff --name-only 3ae37b51..HEAD -- native/win_media` 为空），
今天更早（未锁屏时）同一条用例是过的（27/27）。解锁后重跑即可，不需要改代码。

## 5. 我怎么让它红过（逐条）

| 断言 | 变异 | 观察到的红 |
|---|---|---|
| Go：生成表 = 31 字符 | `PairCodeAlphabet` 加回 `'1'`（变 32） | `paircode_test.go:67 生成字符表漂移…`、`:101 生成字符表应为 31 个字符，实际 32`（两条用例红） |
| Go：受理表 = A-Z0-9 | `PairCodeAcceptedChars` 去掉 `'0'` | `paircode_test.go:126 受理字符表应是 A-Z + 0-9（36 个）` |
| Go：生成 ⊆ 受理（一对一） | 受理表漏掉 `Q`（生成表里有） | `paircode_test.go:158 生成字符 "Q" 不在受理字符表里：Android 能生成、宿主会拒` |
| Go：节流键用规范化后的码 | `codeGuard.allow` 改回 `req.Code` | `paircode_test.go:… 第四种写法错误码 = PAIR_CODE_INVALID，期望 RATE_LIMITED` |
| Go：注册侧规范化 | `Register` 用原值当码 | `… 用写法 "ABCD1234" 查同一个码失败：PAIR_CODE_INVALID` |
| Go：非法格式计入 IP 限流 | 删掉 `limiter.fail` 那段 | `… 第 4 次错误码 = PAIR_CODE_INVALID，期望 RATE_LIMITED` |
| C++：生成表 = 31 字符 | 头文件里加回 `'1'` | `pair_code_test.cpp:152/:196/:197/:201`（常量漂移 / size==31 / 字面量 / `!confusable`） |
| C++：受理表 = A-Z-9 | 去掉 `'0'` | `pair_code_test.cpp:208 kPairCodeAcceptedChars == "…0123456789"` |
| C++：生成 ⊆ 受理 | 漏掉 `Q` | `pair_code_test.cpp:226/:228`（`find(character)`、`NormalizePairCode(eight) == eight`） |
| C++：两侧都规范化（SRP 口令一致） | `SrpClientHandshake` 构造改回 `code_(code)` | `pair_code_srp_accepts_every_spelling_of_the_same_code` 6 处断言红 + `…refuses_input…:228` |
| C++：规范化不判格式 | `NormalizePairCode` 末尾改成 `return text` | 向量（13 处）+ `…refuses_input…:227/228` + `host_settings_pair_code_formats`（7 处） |
| C++：宿主设置落盘/读回规范化 | `Save`/`Load` 都改回原值 | `host_settings_stores_normalized_pair_code:191/:197` |
| 协议 doc 与生成物一致 | 只改 `protocol.toml` 的 doc、不重跑 codegen | `gen.py --check` 报 `changed apps/…/messages_gen.dart` + `changed protocol/gen/manifest.json` 并给 fix 提示 |

每条变异都在同一棵树上做完立刻还原并重跑（还原后 `go test ./internal/registry/` 与
`nycdesk_tests --filter=pair_code|host_settings` 全绿）。

## 6. 没做到的、以及刻意没做的

1. **`tools/deploy/linux-host/install.sh` 里的「6 位数字」**（第 14/49/135 行）没改：那是部署脚本，不在本线程边界。
2. **MSVC 侧不编译 `tests/native/pair_code_test.cpp`**（win_media 工程不含这个 TU），MSVC 只验了产品代码零告警 + 它自己的 27 条 ctest。
3. **`host_runner` 的拒绝分支没有单测**：调用 `RunHost` 需要 TLS/编码器替身，而那套替身只存在于 `viewport_ack_truth_tests` 目标里。用**进程级**验证替代（§4 最后两行）。
4. **`tests/native/coordinate_cases_test.cpp` 被动过**：把我的新测试里复制的 `ReadString` 抽到 `tests/support/fixture_json.hpp`（dup 门禁当场多出一个 67 token 的块）。该文件原有断言一字未改。
5. **`tests/native/send_queue_test.cpp` / `srp_negotiation_test.cpp` 没动**：三份假通道的公共段按你的决定单独开一批抽。本批为了把 dup 余量从 **-100** 拉回 +340，已经做了两件不动别人的事：Go 侧抽 `expectLookupCode` / `expectRegisterRejected`，C++ 侧把 `Mailbox` + `MailboxChannel` 合成一个 `DuplexChannel`、并把 `using` 段换成 `namespace transport = nycdesk::transport`。剩下的 104 token 正好是那三份假通道的公共尾巴，抽取后余量会回到 ~440。
6. **dup 棘轮基线没更新**：`ratchet[stale]`（基线 `dbe09d81b376` 是 main 的 digest，本树是 `ae48d4813bdf`）只提示不报警；合并后按惯例跑 `python tools/ci/dupcheck.py --update-baseline`。
7. **Flutter 桌面壳线程未合入**：它的连接页要用的正是这套判定；本轮证明的是「Android 生成的码宿主一定受理」与两端进程级互通，桌面 UI 侧仍需该线程落地后再验一次真机。

## 7. 下一步建议

1. 合并后跑一次 `--update-baseline`，并把 `tools/deploy/linux-host/install.sh` 的三处文案带上。
2. 三份假通道抽到 `tests/support/`（你已单开）——顺带能把 dup 余量从 340 拉到 ~440。
3. 桌面壳落地后，在真机上跑一次「宿主设 `A1B2-C3D4`、手机输 `a1b2 c3d4`、桌面壳输 `A1B2C3D4`」，三端各截一次 `srp_ok`。
