# NYCD-123：宿主一次性会话证书「自签验不过」的根因与修复

分支 `fix/host-selfsigned-session-cert`，base `c28b02f1`（NYCD-122 的空 pin 接通提交），
head `3c31b65b`。本文件同时放在仓库 `reports/NYCD-123.md` 与
`~/.capy/drive/captain-captain/reports/NYCD-123.md`。

## Outcome

修好了，判据逐条有红过。一句话：**DER 里的 `signatureValue` 是 CNG 签名结果的字节反转** ——
`CryptEncodeObjectEx(X509_CERT)` 按 CryptoAPI 的老约定（签名在内存里按小端传）把递进去的
签名反转后写盘。所以宿主默认身份是一张"自签却自签验不过"的证书。

改动三处（+ 一处门禁重生成的报告）：

1. `native/win_media/tls_schannel_server_core.cpp:81` 新增 `SignatureVerifies()`：用证书里的
   公钥对 PKCS#1 v1.5 + SHA-256 签名做一次 `BCryptVerifySignature`。
2. `:249-295`：编码完不再"相信递进去的就是写出来的"。两种递法（原样 / 反转）各编一次，
   **从 DER 末尾把 `signatureValue` 取回来验一次**，谁验过用谁；都验不过就让身份创建失败
   （宁可起不来，也不发一张客户端验不过的证书出去）。`:226` 那句"CNG 直接输出大端，
   不需要像 CSP 那样反转"的注释删掉了 —— 那正是这次的错假设。
3. `native/win_media/tests/selfsigned_cert_test.cpp`（新用例，`CMakeLists.txt:499`）：
   `EphemeralIdentity::Create` 出来的 DER 落盘，交给**真 openssl** 取 `tbsCertificate` 与
   `signatureValue`，`openssl dgst -sha256 -verify` 验一次。
4. `reports/stage-b-metrics.md`：门禁 `metrics` 重生成（新增用例使 `native/win_media` 58→59 文件、
   13747→13896 行，复用率 69.5%→69.4%）。

### 判据与红证据（每条都红过）

| 判据 | 绿 | 怎么让它红 |
|---|---|---|
| openssl 验签（`selfsigned_cert`） | `selfsigned_cert: 全部断言通过`（`ctest -R selfsigned_cert`，0.28s） | 把 `tls_schannel_server_core.cpp` 退回 `c28b02f1` 版本（只留新用例），重新构建 → `FAIL line 131: verified == 0` + `RSA_padding_check_PKCS1_type_1: invalid padding`（见下） |
| Android 的自签判定（等价 JVM 实现，真 TLS 对真宿主） | `IDENTITY_ACCEPTED protocol=TLSv1.3 spki=dd703c5d…c071` | 同一个探针打 `c28b02f1` 构建的宿主 → `IDENTITY_REJECTED … TLS_CHAIN_INCOMPLETE … SignatureException: Signature does not match.` |
| 默认宿主（不带 `--tls-cert-pfx`）仍能正常建 TLS 会话 | `session_tls`、`tls_loopback` 全绿（MSVC ctest 28/28） | 未经改动，构不成对照；它钉的是"这条链路没被我改坏" |
| 三端与门禁 | 见 §验证 | — |

改动前的红（完整输出）：

```
=== RED RUN (c28b02f1 的 tls_schannel_server_core.cpp + 新用例) ===
  openssl: OpenSSL 3.5.6 7 Apr 2026 (Library: OpenSSL 3.5.6 7 Apr 2026)
  openssl 验签失败（客户端看到的就是这一类失败）:
685A0000:error:0200008A:rsa routines:RSA_padding_check_PKCS1_type_1:invalid padding:../openssl-3.5.6/crypto/rsa/rsa_pk1.c:78:
685A0000:error:02000072:rsa routines:rsa_ossl_public_decrypt:padding check failed:../openssl-3.5.6/crypto/rsa/rsa_ossl.c:788:
685A0000:error:1C880004:Provider routines:rsa_verify_directly:RSA lib:../openssl-3.5.6/providers/implementations/signature/rsa_sig.c:1035:
Verification failure
  FAIL line 131: verified == 0
selfsigned_cert: 1 处断言失败
exit=1
```

改动后的绿：`selfsigned_cert: 全部断言通过` / `exit=0`。

## 根因

### 为什么会生成一张验不过的证书

签名链路上有两处各自成立、拼起来就错的假设：

1. `NCryptSignHash` 交给调用方的是 **CNG 口径的大端**签名（用公钥 `BCryptVerifySignature`
   验它，直接过 —— 本次实测 `bigendian_ok=1`）。
2. `CryptEncodeObjectEx(X509_CERT, CERT_SIGNED_CONTENT_INFO)` 把 `Signature.pbData` 当成
   **CryptoAPI 时代的小端签名**，反转后写进 DER（`CryptSignHash` 当年返回的就是小端，
   编码器负责在两者之间转换）。

老代码（`c28b02f1:native/win_media/tls_schannel_server_core.cpp:202` 的注释）写的是
「CNG 直接输出大端，不需要像 CSP 那样反转」，于是把大端签名原样递给了编码器 ——
写出来的是反转过的字节。

铁证（对一个真实生成的证书跑的，`sig.bin` 是从 DER 里取出的 256 字节 `signatureValue`，
`tbs.der` 是从同一张 DER 里取出的 `tbsCertificate`）：

```
$ python: EM = pow(signature, e, n) from 证书里的公钥
as-is    EM head: 92beed045534d6e227b72c44   DigestInfo@ -1
reversed EM head: 0001ffffffffffffffffffff   DigestInfo@ 205
   digest = 63982cf118535645942f9cb35664d3cd00210afc020a0ed418e8aa7ad9b0fe64
sha256(tbs) = 63982cf118535645942f9cb35664d3cd00210afc020a0ed418e8aa7ad9b0fe64
```

即：**反过来的签名才是对的**（PKCS#1 type-1 填充合法，DigestInfo 里的摘要与 TBS 的
SHA-256 逐字节相等）。NYCD-122 报的「反转后 padding 合法但摘要不符」里，那半步"摘要不符"这次**没能复现** ——
按上面这条算式，反转后 DigestInfo 里的摘要与 TBS 的 SHA-256 完全相等（当时的比对口径
我没有证据，只能写"与本次实测不符"）。

这是**编码层的字节序**问题，不是摘要算法、不是 DER 结构、也不是填充方式：
`SHA256withRSA` 的 OID、`DigestInfo` 前缀（`3031300d060960864801650304020105000420`）、
SPKI 的 `RSAPublicKey` 编码（`EncodeRsaPublicKeyDer`）都是对的。

### 为什么以前没发现

- **Schannel 客户端不校验自签名**（`native/win_media/tls_schannel.cpp` 走 SPKI pin / 跳过链校验），
  桌面主控永远看不出这张证书的签名不对；
- **Android 带 pin 的会话**（`TlsPin.pinOnlyTrustManagers`，`TlsPin.kt:188`）只比叶子 SPKI，
  根本不看自签名；
- **既有 TLS 用例两端都是 Schannel**（`tls_loopback_test`、`session_tls_test`），
  没有任何一条拿"独立实现"验过这张证书；
- 唯一会看自签名的是 `TlsPin.identityOf`（`TlsPin.kt:64-78`）：只有**一张证书**时必须
  `subject == issuer` 且 `leaf.verify(leaf.publicKey)` 成功才算"自签" —— 那正是
  「空 pin + 只输配对码」（`SessionClient.kt:376` 传 `knownPin = null`）唯一会走到的判定。
  于是这个缺陷只在"用户不填 pin、只打配对码"时出现，表现为 `TLS_CHAIN_INCOMPLETE`
  （文案还说"它由 X 签发而签发 CA 没随链发出来"，与事实相反 —— 是同一张证书）。

夹具侧同样是"夹具比实现健康"：Android 单测里的自签叶子是从
`src/test/resources/tls/` 读的正确证书，所以 `SessionPinOptionalTest` 一直是绿的。

## 身份变更：没有

任务书假设「换证书 = 换每台宿主的叶子 SPKI，已记录 TOFU 的客户端会看到身份变了」。
**这条前提不成立，实测与代码都不支持**：

1. 修的是 256 字节的 `signatureValue`，**公钥、SKI/SPKI、subject、有效期、序列号全没动**。
   pin 打的是 `SHA-256(SubjectPublicKeyInfo)`，因此 pin 不变。
   跨进程证据：修复后的宿主打印
   `session_tls=on spki_pin=dd703c5d3dc1d6329fd29339db83574125b0a19a0770b5550445fad821fdc071`，
   JVM 客户端对同一张证书算出的 `spki=dd703c5d…c071` 逐字节相同。
2. 会话通道的 TOFU **不落盘**：`SessionClient.kt:376` 传 `knownPin = null`，
   `TofuStore.decide` 永远给 `FIRST_USE`，`onAccept` 是空实现 —— 没有任何客户端记着
   会话叶子的 pin，也就没有记录可被"身份变了"命中。
3. 默认宿主的一次性证书本来就**每个进程一把新密钥**，若真有按叶子记 TOFU 的客户端，
   每次重启宿主都会变 —— 与本次修复无关。

所以：**不会有任何客户端弹出"身份变了"提示**。行为变化只有一个方向 ——
Android「空 pin + 只输配对码」从"握手即 `TLS_CHAIN_INCOMPLETE`"变成"连接可建立"。
（桌面、带 pin 的 Android、`--tls-cert-pfx` 部署身份的行为都没变。）

## 验证

全部在 `C:\Users\DHL\.capy\worktrees\jam_01M8Y2245PQ3R5CKZEPAFV8ZN6\repo` 里跑，
分支 `fix/host-selfsigned-session-cert` @ `3c31b65b`。

| 项 | 命令 | 结果 |
|---|---|---|
| MSVC `/W4 /WX` 全量构建 | `NYCDESK_WIN_MEDIA_BUILD_DIR=<wt>/build/win_media bash tools/build/build_win_media.sh` | `PASS：win_media 构建成功，零告警`（`告警行数: 0`） |
| MSVC ctest | `ctest --test-dir build/win_media --output-on-failure` | **28/28** passed（含新用例 #13 `selfsigned_cert`） |
| MinGW 构建 + ctest | `cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug && ctest --test-dir build/ci/common-mingw-debug` | **64/64** passed |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS** |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| 协议生成物漂移 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=22, messages=49, errors=31)` |
| Android 单测（net 包，受影响的判定所在包） | `./gradlew :app:testDebugUnitTest --rerun-tasks --tests "com.nycdesk.app.net.*"` | BUILD SUCCESSFUL；XML 汇总 **185 tests / 2 skipped / 0 failures** |

dup（**带 input_digest，别跨树比**）：
`ratio=0.014432（14888/1031629）threshold=0.03 cap=15474 headroom=586 blocks=10 input_digest=569976afa829`，
门禁自己标了 `ratchet[stale] 与基线不可比：input_digest 变了`。
按任务书边界我**没有**动 `tools/ci/`，基线刷新留给合并者（`runall.py --update-baseline` + 重签 lock）。

### 空 pin 对**默认宿主**（不带 `--tls-cert-pfx`）的真 TLS 取证

两个独立进程（宿主 + JVM 客户端），中间没有共享任何状态：

```
# 修复前的宿主（c28b02f1 构建）
nycdesk_host.exe --profile test --instance-dir <tmp> --listen 127.0.0.1:63372 \
                 --echo-only --echo-input --require-code ABCDEF --print-port
port=63372
session_tls=on spki_pin=4f725d07fb8d8c45744d2c77eebf3b2f41ea81844cd0346e88a7e9dce4a6fb20
$ java IdentityProbe 127.0.0.1 63372 accept
IDENTITY_REJECTED javax.net.ssl.SSLHandshakeException: TLS_CHAIN_INCOMPLETE: 服务端只发了叶子证书
  （CN=NYCDesk Session）；自签判定不成立（SignatureException: Signature does not match.）

# 修复后的宿主（3c31b65b 构建）
nycdesk_host.exe … --listen 127.0.0.1:57901 …
port=57901
session_tls=on spki_pin=dd703c5d3dc1d6329fd29339db83574125b0a19a0770b5550445fad821fdc071
$ java IdentityProbe 127.0.0.1 57901 accept
IDENTITY_ACCEPTED protocol=TLSv1.3 spki=dd703c5d3dc1d6329fd29339db83574125b0a19a0770b5550445fad821fdc071
```

`IdentityProbe` 复刻的是 `TlsPin.identityOf` 的判据原文（`chain.size >= 2 → issuerOf`；
只有一张时 `subject == issuer && runCatching { leaf.verify(leaf.publicKey) }`），
`checkServerTrusted` 抛 `CertificateException`，与 Android 走同一条 JSSE 路径。
两个宿主进程跑完都已 `Stop-Process` 收工（`--echo-only`，全程没有注入过任何输入）。
探针源码留在 `~/.capy/work/nycd123/IdentityProbe.java`（一次性取证程序，不入库；
`javac -encoding UTF-8 IdentityProbe.java && java IdentityProbe 127.0.0.1 <port> accept`）。

## Needs

1. **合并由 Captain 决定**（本线程不推不合）。合的时候顺手 `runall.py --update-baseline`。
2. **真机上的"空 pin + 只输配对码"是 DEFERRED**：本批证明到「TLS 握手完成 + Android 的
   自签判定接受」这一跳，握手之后的 ALPN/SRP/帧交换没有在真机上跑（本次没有动那一段，
   Android 侧 `SessionChannelTest` 的真宿主用例仍是绿的）。要真机证据请另开一条线。
3. 建议（非本批）：Android 的 `identityOf` 现在会把"同一张证书但签名不对"报成
   `TLS_CHAIN_INCOMPLETE` 并说"签发 CA 没随链发出来"，与事实相反。文案可以改成
   「只发了叶子且自签名验不过」——在 `apps/android` 的范围，本线程没动。

## Cost

一次 MSVC 全量构建 + 3 次增量、一次 MinGW 全量构建、两轮 `win_media` ctest（97s/95s）、
一轮 MinGW ctest（37s）、一轮门禁（37s）+ selftest（9s）、一轮 Android net 单测（65s）。
工作树 `build/` 452 MB（`win_media` 133 MB + `ci` 319 MB），**收尾时已 `git worktree remove`**（分支保留）。

## Lesson

1. **"验的是内存里的那份"不等于"发出去的是那份"。** 本次第一版修法验的是 `NCryptSignHash`
   的结果（绿），而坏的是编码之后写进 DER 的字节（红）。断言必须落在**真正交给对端的那份
   字节**上。加这条用例之前，怎么折腾签名代码都是绿的。
2. **一个 API 层能做的字节序转换，另一个 API 层也在做。** CryptoAPI 的
   `CryptEncodeObjectEx` 与 CNG 的 `NCryptSignHash` 对"签名是哪个字节序"的约定不同，
   两边都"没错"，拼起来就错。凡是跨这两个世界传二进制，都要有一次端到端核对。
3. **客户的校验比自家用例严的时候，自家用例就不算数。** 自签名的唯一严格消费者是
   Android 的 `identityOf`，而 Windows 侧所有用例的两端都是 Schannel。跨实现验一次
   （openssl / JVM）才把这条暴露出来。
