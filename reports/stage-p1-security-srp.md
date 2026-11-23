# P1-4 SRP-6a 纯算法层（安全评审材料）

日期：2026-11-23　范围：`native/common`（平台无关纯逻辑），不含 TLS / 网络 / IPC。
生产参数：**SRP-6a + RFC 5054 2048 位组 + SHA-256**。

## 1. 交付文件与结论

| 文件 | 内容 |
|---|---|
| `native/common/include/nycdesk/crypto/bignum.hpp`、`src/crypto/bignum_vendor.cpp` | 固定 2048 位大整数；Montgomery 模乘/幂模 |
| `native/common/include/nycdesk/crypto/sha2.hpp`、`src/crypto/sha2.cpp` | SHA-256、SHA-1、HMAC-SHA256/1、常量时间比较 |
| `native/common/include/nycdesk/crypto/kdf.hpp`、`src/crypto/kdf.cpp` | HKDF-SHA256（RFC 5869） |
| `native/common/include/nycdesk/crypto/srp6a.hpp`、`src/crypto/srp6a.cpp` | SRP-6a 客户端/服务端状态机 + KAT 内部量 |
| `native/common/include/nycdesk/crypto/replay_window.hpp`、`src/crypto/replay_window.cpp` | 64 位滑动窗口防重放 |
| `native/common/include/nycdesk/crypto/pin_store.hpp`、`src/crypto/pin_store.cpp` | TOFU 证书 pin |
| `tests/native/srp6a_test.cpp` | suite `srp6a`（6 用例） |
| `tests/native/crypto_kdf_test.cpp` | suite `crypto_kdf`（9 用例） |
| `tests/native/replay_window_test.cpp` | suite `replay_window`（4 用例） |
| `tests/native/pin_store_test.cpp` | suite `pin_store`（3 用例） |

结论：**22 个用例全绿**；RFC 5054 附录 B 的 `k / x / v / A / B / u / premaster` **逐位相等**。
KAT 在开发中确实抓到一个实现错误（`ComputeClientPremaster` 的 `u` 曾误用 `g` 而不是 `A`），
说明断言有判别力，不是「跑绿即完事」。

## 2. 算法选择

* SRP-6a 按 RFC 5054：`k = H(N | PAD(g))`、`x = H(s | H(I ":" P))`、`v = g^x mod N`、
  `A = g^a mod N`、`B = k*v + g^b mod N`、`u = H(PAD(A) | PAD(B))`。
* 组：生产 `Rfc5054_2048`；`Rfc5054_1024` 只用于复现附录 B 的 KAT。
* 哈希：生产 `SrpHash::Sha256`；`SrpHash::Sha1` **只用于 KAT**（附录 B 向量基于 SHA-1）。
* bignum：本地 32 位 limb 实现，模乘/幂模用 Montgomery（R = 2^2048，模数须为奇数）。
  这是「vendored 原语的本地替身」，不是审计实现（见 §8）。
* 密钥派生：HKDF-SHA256 已就绪，供后续把会话密钥派生成 TLS/SecureChannel 密钥材料。

## 3. 与 RFC 5054 的 K 定义差异（评审重点）

RFC 5054 §2.6 允许 `K = SHA1(S)`（或 `SHA_Interleave`），并直接进入 M1/M2。本项目的定义：

```
S = 客户端 (B - k*g^x)^(a + u*x) mod N   或   服务端 (A * v^u)^b mod N
K = H(PAD(S))        // PAD(S) = S 的大端定长表示：1024 组 128B / 2048 组 256B
M1 = H( H(N) xor H(g) | H(I) | s | PAD(A) | PAD(B) | K )
M2 = H( PAD(A) | M1 | K )
```

* `H(N)`、`H(g)` 的输入都按 N 的字节长度左侧补零；`H(I)` 是用户名本身的哈希（不含 `:`）。
* 输出语义：`session_key` 就是 K。SHA-256 时 32 字节；**SHA-1 时只有前 20 字节有效，
  其余 12 字节固定为 0**（KAT/兼容用途，上层不得把 32 字节整体当密钥）。
* RFC 5054 附录 B 的 `<premaster secret>` 是 **S，不是 K**。因此 KAT 断言 S 逐位相等，
  而 M1/M2 只能断言「客户端与服务端自洽」（附录 B 不提供 M1/M2）。
* `proof_m1[32]` / `proof_m2[32]` 同理：SHA-1 时零填充，线上传 20 字节。

## 4. 已实现的安全校验（不静默继续）

| 检查 | 行为 |
|---|---|
| `A` / `B` 长度 0 或 > 256 | InvalidArgument |
| `B = 0`、`B = N`、`B % N == 0`、`B > N` | InvalidArgument |
| `A = 0`、`A % N == 0`、`A > N` | InvalidArgument / `*ok=false` |
| `u == 0` | InvalidArgument（RFC 要求中止） |
| `B - k*g^x == 0`（客户端） | InvalidArgument |
| `A * v^u == 0`（服务端） | InvalidArgument |
| salt 长度 0 或 > 64 | InvalidArgument |
| 用户名空 / >255 / 含 `:`（`I:P` 二义性） | InvalidArgument |
| 密码空 / >1024 | InvalidArgument |
| 偶数模数（Montgomery 不支持） | NotSupported（RFC 组均为奇数） |
| `*Mod` 输入未规约（≥ mod） | InvalidArgument（不做静默取模） |
| 重复调用 Finish / 未 Start 就 Finish | InvalidArgument |
| M1/M2 长度与所选哈希不符 | InvalidArgument |

另外：`SrpFree` 会把 `a/b/A/B/v/k`、密码、M1/M2 期望值用 volatile 写零；`SrpClientFinish`
的 `keep_alive` 与传入 `state` 相同（所有权仍归调用方，**只调用一次 SrpFree**）。
认证失败（M1 不匹配）返回 `Status::Ok` 且 `*ok=false`，与协议错误区分。

## 5. RFC 5054 附录 B KAT 原始输出

导出工具（临时目录，不入仓库）以固定 `a/b/salt` 跑本地实现，输出：

```
k           = 7556aa045aef2cdd07abaf0f665c3e818913186f
x           = 94b7555aabe9127cc58ccf4993db6cf84d16c124
v           = 7e273de8696ffc4f4e337d05b4b375beb0dde1569e8fa00a9886d8129bada1f1822223ca1a605b530e379ba4729fdc59f105b4787e5186f5c671085a1447b52a48cf1970b4fb6f8400bbf4cebfbb168152e08ab5ea53d15c1aff87b2b9da6e04e058ad51cc72bfc9033b564e26480d78e955a5e29e7ab245db2be315e2099afb
A (ours)    = 61d5e490f6f1b79547b0704c436f523dd0e560f0c64115bb72557ec44352e8903211c04692272d8b2d1a5358a2cf1b6e0bfcf99f921530ec8e39356179eae45e42ba92aeaced825171e1e8b9af6d9c03e1327f44be087ef06530e69f66615261eef54073ca11cf5858f0edfdfe15efeab349ef5d76988a3672fac47b0769447b
B (ours)    = bd0c61512c692c0cb6d041fa01bb152d4916a1e77af46ae105393011baf38964dc46a0670dd125b95a981652236f99d9b681cbf87837ec996c6da04453728610d0c6ddb58b318885d7d82c7f8deb75ce7bd4fbaa37089e6f9c6059f388838e7a00030b331eb76840910440b1b27aaeaeeb4012b7d7665238a8e3fb004b117b58
u           = ce38b9593487da98554ed47d70a7ae5f462ef019
S (client)  = b0dc82babcf30674ae450c0287745e7990a3381f63b387aaf271a10d233861e359b48220f7c4693c9ae12b0a6f67809f0876e2d013800d6c41bb59b6d5979b5c00a172b4a2a5903a0bdcaf8a709585eb2afafa8f3499b200210dcc1f10eb33943cd67fc88a2f39a4be5bec4ec0a3212dc346d7e474b29ede8a469ffeca686e5a
S (server)  = b0dc82babcf30674ae450c0287745e7990a3381f63b387aaf271a10d233861e359b48220f7c4693c9ae12b0a6f67809f0876e2d013800d6c41bb59b6d5979b5c00a172b4a2a5903a0bdcaf8a709585eb2afafa8f3499b200210dcc1f10eb33943cd67fc88a2f39a4be5bec4ec0a3212dc346d7e474b29ede8a469ffeca686e5a
```

与 `tests/hil/srp/rfc5054-reference.txt` 逐项对照（大小写无关，均为定长 big-endian）：

| 量 | 参考值前缀 | 本地输出前缀 | 结果 |
|---|---|---|---|
| k | `7556AA04…8913186F` | `7556aa04…8913186f` | 相等 |
| x | `94B7555A…4D16C124` | `94b7555a…4d16c124` | 相等 |
| v | `7E273DE8…E2099AFB` | `7e273de8…e2099afb` | 相等（128B） |
| A | `61D5E490…0769447B` | `61d5e490…0769447b` | 相等（128B） |
| B | `BD0C6151…4B117B58` | `bd0c6151…4b117b58` | 相等（128B） |
| u | `CE38B959…462EF019` | `ce38b959…462ef019` | 相等 |
| S | `B0DC82BA…CA686E5A` | `b0dc82ba…ca686e5a` | 相等（128B），客户端/服务端两条公式一致 |

## 6. 编译与测试（原始命令与输出）

编译器：`g++ (MinGW-W64 x86_64-ucrt-posix-seh) 16.1.0`。

编译命令（严格告警，`-Werror`，**不含 -O**，按任务书要求）：

```powershell
$tmp = Join-Path $env:TEMP "nycdesk-srp"
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror `
  -I d:\MyProg\NYCDesk\native\common\include -I d:\MyProg\NYCDesk\tests\native `
  d:\MyProg\NYCDesk\tests\native\run_tests.cpp `
  d:\MyProg\NYCDesk\tests\native\srp6a_test.cpp `
  d:\MyProg\NYCDesk\tests\native\crypto_kdf_test.cpp `
  d:\MyProg\NYCDesk\tests\native\replay_window_test.cpp `
  d:\MyProg\NYCDesk\tests\native\pin_store_test.cpp `
  d:\MyProg\NYCDesk\native\common\src\crypto\bignum_vendor.cpp `
  d:\MyProg\NYCDesk\native\common\src\crypto\sha2.cpp `
  d:\MyProg\NYCDesk\native\common\src\crypto\kdf.cpp `
  d:\MyProg\NYCDesk\native\common\src\crypto\srp6a.cpp `
  d:\MyProg\NYCDesk\native\common\src\crypto\replay_window.cpp `
  d:\MyProg\NYCDesk\native\common\src\crypto\pin_store.cpp `
  -o "$tmp\srp_tests.exe"
```

编译结果：**零告警、零错误，退出码 0**。

### suite `srp6a`

```
[ RUN      ] srp6a_rfc5054_appendix_b_kat
[       OK ] srp6a_rfc5054_appendix_b_kat
[ RUN      ] srp6a_rfc5054_2048_sha256_handshake
[       OK ] srp6a_rfc5054_2048_sha256_handshake
[ RUN      ] srp6a_wrong_password_is_rejected
[       OK ] srp6a_wrong_password_is_rejected
[ RUN      ] srp6a_tampered_server_B_is_rejected
[       OK ] srp6a_tampered_server_B_is_rejected
[ RUN      ] srp6a_rejects_zero_and_oversized_peers
[       OK ] srp6a_rejects_zero_and_oversized_peers
[ RUN      ] srp6a_fixed_ephemeral_is_reproducible
[       OK ] srp6a_fixed_ephemeral_is_reproducible

用例 6 个，失败 0 个，断言失败 0 处
elapsed_ms=1587
```

### suite `crypto_kdf`

```
[ RUN      ] crypto_kdf_sha256_nist_vectors
[       OK ] crypto_kdf_sha256_nist_vectors
[ RUN      ] crypto_kdf_sha1_abc
[       OK ] crypto_kdf_sha1_abc
[ RUN      ] crypto_kdf_hmac_sha256_rfc4231_case2
[       OK ] crypto_kdf_hmac_sha256_rfc4231_case2
[ RUN      ] crypto_kdf_hmac_sha1_rfc2202_case2
[       OK ] crypto_kdf_hmac_sha1_rfc2202_case2
[ RUN      ] crypto_kdf_constant_time_equal
[       OK ] crypto_kdf_constant_time_equal
[ RUN      ] crypto_kdf_hkdf_rfc5869_case1
[       OK ] crypto_kdf_hkdf_rfc5869_case1
[ RUN      ] crypto_kdf_hkdf_rfc5869_case2
[       OK ] crypto_kdf_hkdf_rfc5869_case2
[ RUN      ] crypto_kdf_hkdf_rfc5869_case3
[       OK ] crypto_kdf_hkdf_rfc5869_case3
[ RUN      ] crypto_kdf_hkdf_rejects_bad_arguments
[       OK ] crypto_kdf_hkdf_rejects_bad_arguments

用例 9 个，失败 0 个，断言失败 0 处
```

### suite `replay_window`

```
[ RUN      ] replay_window_accepts_in_order
[       OK ] replay_window_accepts_in_order
[ RUN      ] replay_window_rejects_duplicates_and_old
[       OK ] replay_window_rejects_duplicates_and_old
[ RUN      ] replay_window_jump_clears_old_bits
[       OK ] replay_window_jump_clears_old_bits
[ RUN      ] replay_window_reset_clears_state_and_counters
[       OK ] replay_window_reset_clears_state_and_counters

用例 4 个，失败 0 个，断言失败 0 处
```

### suite `pin_store`

```
[ RUN      ] pin_store_load_or_create_then_verify
[       OK ] pin_store_load_or_create_then_verify
[ RUN      ] pin_store_rejects_empty_and_malformed_files
[       OK ] pin_store_rejects_empty_and_malformed_files
[ RUN      ] pin_store_validates_observed_hex
[       OK ] pin_store_validates_observed_hex

用例 3 个，失败 0 个，断言失败 0 处
```

合计：`用例 22 个，失败 0 个，断言失败 0 处`（无过滤器运行）。

## 7. 性能（PowMod 实测）

环境：AMD Ryzen 7 8745H / Windows / MinGW g++ 16.1.0。
基准：2048 位 RFC 5054 组，base 为 2048 位随机数，指数 256/513 位（513 位对应 SRP 的
`a + u*x` 量级）。临时基准程序，不进仓库。

| 编译 | 指数 256 位 | 指数 513 位 |
|---|---|---|
| `-O2` | **2.499 ms** | **4.906 ms** |
| 无优化（默认） | 32.566 ms | 62.119 ms |

一次完整 SRP-6a 握手（客户端 + 服务端）会做约 5 次幂模/模乘，`-O2` 下估算 15–25 ms 量级，
握手期足够；测试二进制按任务书用默认优化级别，`srp6a` 套件 6 个用例共 1.59 s。

## 8. 风险项（不粉饰）

1. **bignum / SHA 是本地未审计实现**（本次交付的交换条件）。上线安全评审前必须替换为
   mbedTLS bignum 等审计库；替换范围限定在 `bignum_vendor.cpp` / `sha2.cpp`，对外 API 不变。
2. **随机数（已修复，D-018）**。初版 `a/b/salt` 来自 `std::random_device` 播种的 `std::mt19937_64`；
   现已统一改走 `crypto::RandomBytes`（Windows `BCryptGenRandom` / Linux `getrandom`），
   防重放 nonce 同步切换。`mt19937_64` / `random_device` 在 `native/common/src` 已零命中。
   `SrpConfig::ephemeral_secret` / `fixed_salt` 仅测试用。取证见 §11。
3. **无 PFS（前向保密）**。SRP 的会话密钥由口令 verifier + 本次 ephemeral 导出；
   verifier 泄露后攻击者可离线字典攻击，历史会话也不具备 TLS 1.3 那种 PFS。
   这是 SRP 协议属性，不是实现 bug；需要 PFS 的流量仍应走 TLS 1.3。
4. **实现不是常数时间**：PowMod 的平方-乘按指数位分支，`BigUint::Mul` 跳过零 limb；
   没有 Montgomery blinding。局域网/受控链路可接受，但不应把本实现直接暴露到高风险侧信道环境。
5. **SHA-1 路径虽仅 KAT 使用，但仍可被误用**。头文件与报告都标注；建议评审时要求
   `SrpHash::Sha1` 在生产配置层被编译期/启动期禁用（本阶段未加，避免越权改配置层）。
6. **pin_store 没有文件锁与平台权限设置**。并发首连存在竞态；`0600`/ACL 待 P1-4 接
   Schannel 时补。空/损坏 pin 文件返回错误而不是静默重建（已测）。
7. **会话密钥长度语义**：SHA-1 时 32 字节缓冲只有前 20 字节有效（后 12 字节为零），
   上层若整体当密钥会引入零字节。生产固定 SHA-256 可规避。
8. **未接 verifier 存储**：当前服务端在 `SrpServerStart` 内部由口令现算 `v`，
   还没有「按用户名查 verifier 数据库」的接口；这是集成阶段的事。

## 9. 未做项

* TLS Schannel 封装、SecureChannel、IPC 接入（本任务明确排除）。
* SRP 消息的线上编码/解码（`protocol/` 未改动，由主控统一注册）。
* 从 verifier 存储加载用户名口令（服务端目前用 `SrpConfig` 明文口令现算 `v`）。
* pin 文件 ACL、并发文件锁（平台 CSPRNG 已完成，见 §11）。
* 恒定时间 bignum / 侧信道加固（计划随换库一并解决）。

## 10. 评审清单（建议逐条确认）

- [ ] 接受「本阶段 vendored bignum/SHA 未审计、换库只改实现文件」的交换条件。
- [ ] 接受 K 的定义与 RFC 5054 §2.6 的差异（K = H(PAD(S))），并确认上层按 32 字节使用。
- [ ] 确认 SHA-1 仅用于 KAT，生产路径为 SHA-256 + 2048 位组。
- [x] 确认随机数已改为平台 CSPRNG（D-018；`crypto/random.hpp` + `random.cpp`，见 §11）。
- [ ] 确认 SRP 无 PFS 的协议属性已被产品/威胁模型接受。
- [ ] 确认 `A/B` 的 `%N==0`、长度超限等拒绝路径以 `InvalidArgument` 上报。
- [ ] 确认 `SrpFree` 只调用一次（`keep_alive` 与 `state` 同址）。

## 11. D-018 落地记录：平台 CSPRNG（2026-11-23 21:41）

**实现文件**
- `native/common/include/nycdesk/crypto/random.hpp` —— `Status crypto::RandomBytes(uint8_t*, size_t)` 门面；
- `native/common/src/crypto/random.cpp` —— Windows `BCryptGenRandom(BCRYPT_USE_SYSTEM_PREFERRED_RNG)`，
  Linux `getrandom(2)`；失败返回非 Ok，调用方必须当致命错误（不回退弱随机）；
- `native/common/src/crypto/srp6a.cpp` —— `a` / `b` / `salt` 移除 `mt19937_64`，改调用 `RandomBytes`；
- `native/common/src/session/srp_handshake.cpp` —— 防重放 nonce 同步改为 `RandomBytes`。

**实测随机性输出**（`reports/evidence/p1-d018-rng/run.log`，MinGW 构建的 `nycdesk_common` 链接探针）

```
sample0=ddf9264e64704bb9adff0d6823f5dc109040d38a59905e8db79df6e4ba4e1932
sample1=77bc3621417ffbdec7897919ea457f823603524ce844dc5e92dde4391df27e62
distinct=1 nonzero=1
```

- 单测 `srp6a_random_source_is_csprng`：连续取样不同/非全零；未注入固定值时两次
  `SrpServerStart` 的 `salt` 与 `B` 均不同（防止某分支漏改回常量）。
- `grep -r "mt19937|random_device" native/common/src` → 0 命中。
- 换源后重跑 `tools/test/smoke-e2e-srp.ps1`：**13/13 PASS**（`reports/evidence/p1-e2-srp/20261123-2141/`），
  `ctest` 24/24，双工具链构建均通过。

## 12. E2 签收补充：schema 变更记录（D-028 第②项）

| 字段 | 消息 | 必填 | 兼容性 |
|---|---|---|---|
| `srp_client_A` | `hello` | 否 | 新增可选字段；旧端不发时服务端按「未开启 SRP」处理，不破坏旧 fixture |
| `srp_nonce` | `hello` | 否 | 同上；用于反重放，旧端缺省为空 |
| `server_B` | `auth_challenge` | 否 | 新增可选字段；仅 SRP 握手路径填充 |
| `group` | `auth_challenge` | 否 | 仅 SRP 路径填充，取值 `rfc5054-2048` |

- `schema_rev` **保持 2**（v2-P1 冻结窗口内只加可选字段，无 `required=true` 破坏性变更）；
  契约门禁仍 **21 项 PASS**、消息数 22，三端生成物零漂移。
- 结论：按「新增可选字段不升 rev」的窗口约定处理；P2 若调整必填性或删除字段，必须升 rev 并附迁移说明。
