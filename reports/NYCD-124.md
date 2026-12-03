# NYCD-124：用真实证书钉死 Android 会话身份判定

分支 `fix/real-cert-android-identity`（base `d632d311`，本地提交，未 push、未开 PR）。
本文件同时放在仓库 `reports/NYCD-124.md` 与 `~/.capy/drive/captain-captain/reports/NYCD-124.md`。
head sha = 本报告所在提交（`git log -1 --format=%h -- reports/NYCD-124.md`），汇报消息里也给了。

## 结论一句话

`TlsPin.identityOf` 的自签判定现在被**真宿主进程生成的证书**钉住了：三张修好后产出的真证书被接受且
pin 逐字节等于 `SHA-256(SPKI)`，**修前宿主自己产出的那张**（`signatureValue` 被反转）被拒为
`TLS_CHAIN_INCOMPLETE`，把它反转回来又立刻被接受。新增 8 条用例，Android 全量 **679 用例 / 0 失败 / 2 跳过**
（无这 8 条时 671，差额正好 8），门禁 **10/10**。

**并且：任务书里"`openssl verify -CAfile leaf.pem -partial_chain leaf.pem` → OK 就算证书是好的"这条不成立**
（见 §5.1）——那一步对一张签名被反转的证书同样返回 OK。

---

## 1. 改了什么

只动 Android 测试资源 + 一个新测试类，**没有改任何产品代码**（`TlsPin.kt` 一个字节没动，见 §4 的还原核对）。

| 文件 | 性质 |
|---|---|
| `apps/android/app/src/test/java/com/nycdesk/app/net/TlsPinRealCertificateTest.kt`（新，8 例） | 只有测试 |
| `apps/android/app/src/test/resources/tls/host_real_session_a.pem`（新） | 真证书夹具，修好后宿主进程 1 |
| `apps/android/app/src/test/resources/tls/host_real_session_b.pem`（新） | 真证书夹具，修好后宿主进程 2 |
| `apps/android/app/src/test/resources/tls/host_handoff_session.pem`（新） | 真证书夹具，Captain 交接的那张 |
| `apps/android/app/src/test/resources/tls/host_prefix_reversed_session.pem`（新） | **修前**宿主产出的真证书（signatureValue 反转） |
| `reports/stage-b-metrics.md` | 门禁 `metrics` 重新生成（我的改动使总 token 1031629 → 1032741，复用率/重复率数字随之刷新；不是手改） |

夹具怎么来的（**每一张都是一段独立进程的真产物**，不是 openssl 现造、不联网、测试里不需要 openssl）：

| 夹具 | 生成方式 | 自签验签 | `spki_pin`（宿主启动行 = openssl 独立算，两者一致） |
|---|---|---|---|
| `host_real_session_a.pem` | 本 worktree 里重建的 `nycdesk_host.exe`（`bash tools/build/build_win_media.sh`，MSVC `/W4 /WX`，零告警），进程 1：`--profile test --listen 127.0.0.1:17931 --require-code 123695 --echo-only --serve --instance-dir … --identity-dir …`，`openssl s_client -showcerts` 抓链首 | 通过 | `291189275d95df87e970f3d7b41398076987fe70722bfea0cdcbbca61a5621b1` |
| `host_real_session_b.pem` | 同一二进制，**另一段进程**（端口 17932） | 通过 | `3df1dd3bb8b5ab339673c9c2a245c19a729294b09952084680da36cce247f6b2` |
| `host_handoff_session.pem` | Captain 用修好的二进制起的宿主，`handoffs/real-session-cert/leaf.pem` | 通过 | `e29d2669ebbdb96f3bc810330d5d71eaa12e5c99e10296cf79e483bae2171625` |
| `host_prefix_reversed_session.pem` | **修前**的 `D:\MyProg\NYCDesk\build\win_media\nycdesk_host.exe`（2026-12-02 17:26 构建，867840 字节，`grep` 不到 NYCD-123 新串「两种字节序都试过」），进程 1：端口 17933 | **不通过**（反转的签名才是对的） | `3d673001ee74fbba408647e01a23d6b75e74f2a64a0a15558b1323654d7cb2a4` |

判据与磁带落点（`TlsPinRealCertificateTest.kt`）：

| 用例 | 钉的契约 |
|---|---|
| `realHostCertificate_processOne_isItsOwnIssuerAndPinIsSha256OfSpki` | 真证书被 `identityOf` 接受（`assertSame`，返回的就是链首对象）且 pin == SHA-256(SPKI)；pin 同时用 **JDK 自己算的摘要**核对，不复用 `TlsPin.spkiPin`（避免"实现证明实现"）；`pinOf` 与 `identityPinOf` 同一张证书上相同 |
| `realHostCertificate_processTwo_isItsOwnIssuerAndPinDiffersBetweenProcesses` | 第二段进程同样成立，且两段的 pin 必须不同（证明夹具真的来自两个进程，不是同一个文件抄两遍） |
| `realHostCertificate_fromCaptainHandoff_isAccepted` | 交接那张同样成立 |
| `reversedSignatureValue_isRejectedAsChainIncomplete` | 三张真证书各把 `signatureValue` 字节反转（等价构造）→ 必须 `TLS_CHAIN_INCOMPLETE`；先断言 `subjectDN == issuerDN` 仍然成立，说明拒绝的原因**只能**是签名 |
| `preFixHostCertificate_isRejectedExactlyLikeTheFieldFailure` | **修前宿主自己产出的**那张 → 同一错误码；同时断言它的 SPKI 与反转前的相同（NYCD-123 说"身份口径不变"由此可验） |
| `reversingPreFixCertificateSignature_makesItAcceptableUnderTheSamePin` | 把修前那张的签名反转回来 → 立刻被接受、pin 不变。双向证明"唯一缺陷就是字节序" |
| `singleLeafIssuedByAnotherCa_isRejectedAsChainIncomplete` | 隐含前提之一：单张叶子只有"自签验得过"才被当身份；CA 签发却只发叶子 = 缺链，必须报链不完整 |
| `duplicatedSelfSignedLeaf_isRejectedBecauseItHasNoCaBasicConstraints` | 隐含前提之二（**下一次真机失败的首选候选**）：链长 ≥ 2 时走 `issuerOf`，那里要求 `basicConstraints ≥ 0`，而宿主会话证书没有这个扩展 —— 同一张证书被发两遍就变成 `TLS_CHAIN_INCOMPLETE` |

夹具有效期只有 1 天（宿主会话证书就是 `notBefore = 进程启动时刻`、`notAfter = +1 天`），所以本文件**只**断言
`identityOf`（它不看有效期），压在有效期上的行为留给 `tofuTrustManagers`/`pinAnchor` 那两条路径，别处测——
否则这套用例明天就红。

## 2. 红证据怎么造的

三条，各自都跑过并还原。

**(a) 历史真输入（不是等价构造）。** 见上表最后一行的夹具：修前宿主的产物本身就在套件里，断言"必须被拒"。
它的红是**双向前提**：`reversingPreFixCertificateSignature_makesItAcceptableUnderTheSamePin` 证明同一张
证书只要把签名顺序改正就被接受——所以这条夹具"曾经红过"是可证的，不靠我改代码。

**(b) 把验签步骤跳过（任务书要求的那一条）。** 在 `apps/android/app/src/main/java/com/nycdesk/app/net/TlsPin.kt:69`
把

```kotlin
val selfSigned = leaf.subjectDN == leaf.issuerDN &&
    runCatching { leaf.verify(leaf.publicKey) }.isSuccess
```

临时改成 `val selfSigned = leaf.subjectDN == leaf.issuerDN`，跑 `:app:testDebugUnitTest --tests …TlsPinRealCertificateTest --rerun-tasks`：

```
TlsPinRealCertificateTest > preFixHostCertificate_isRejectedExactlyLikeTheFieldFailure FAILED
TlsPinRealCertificateTest > reversedSignatureValue_isRejectedAsChainIncomplete FAILED
8 tests completed, 2 failed
BUILD FAILED in 54s
```

失败信息（XML 里取，终端是 GBK 所以显示为乱码，内容如下）：`必须拒绝（修前宿主产出的 host_prefix_reversed_session.pem），实际接受了 CN=NYCDesk Session`。
**还原核对**：`git status --porcelain -- …/TlsPin.kt` = 0 行。

**(c) pin 口径被改（额外一条，证明"pin == SHA-256(SPKI)"不是空断言）。** 把 `identityPinOf` 临时改成
`runCatching { identityOf(chain).encoded }`（对整张证书做摘要，这是最经典的错口径）：

```
TlsPinRealCertificateTest > realHostCertificate_processTwo_isItsOwnIssuerAndPinDiffersBetweenProcesses FAILED
TlsPinRealCertificateTest > realHostCertificate_processOne_isItsOwnIssuerAndPinIsSha256OfSpki FAILED
TlsPinRealCertificateTest > realHostCertificate_fromCaptainHandoff_isAccepted FAILED
8 tests completed, 3 failed
```

还原后同样核对为 0 行改动。

## 3. 绿证据数字

```
$ cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks
BUILD SUCCESSFUL in 1m 9s
```

汇总 `app/build/test-results/testDebugUnitTest/*.xml`（62 个类）：

- 本分支（含新增 8 例）：**tests=679 / failures=0 / errors=0 / skipped=2**（通过 677）
- 同一棵树、把新测试类移开后重跑（`--rerun-tasks`）：**tests=671 / failures=0 / skipped=2**
- 差额 **+8**，正好是新增用例数，没有别的用例被带着变红或变绿。

宿主的真产物（两段进程的重建二进制）：

```
$ bash tools/build/build_win_media.sh
PASS：win_media 构建成功，零告警
```

门禁（`python tools/ci/runall.py`，10 道全 PASS）：

```
PASS dup [pass] ratio=0.014416 threshold=0.03 files=689 tokens=14888/1032741 cap=15491(ratio) headroom=603 blocks=10 ratchet[stale] 与基线不可比：input_digest 变了（基线 569976afa829 → 本次 b70b5e2a4e73，代码变了）
PASS boundary / common_sync / contract / scancode / secret / trustpin / authgate / metrics / rules_guard
```

dup 口径（按 CREW 要求三数 + digest）：**dup 14888 / 总 1032741 = 1.4416%（阈值 3%）/ cap 15491 / headroom 603**，
`input_digest b70b5e2a4e737c02a9a4d38d321e14a3b10891fdcfab2be87fac01625dbbe925`。
相对 main（`d632d311`：14888 / 1031629，cap 15474，余量 586，digest `569976afa829`）：
**重复 token 一分没涨（14888 完全相同）**，总 token +1112（新增用例的行数），所以 cap 涨到 15491、余量 586 → 603。
`ratchet[stale]` 是因为 dup 基线（`dup_baseline.json`）还没刷新——按任务边界我**没有**动基线，留给合并者
（NYCD-123 合并时是单独一个 `chore(ci)` 提交干的）。

## 4. 遗留 / 我不同意的地方

### 4.1 你的"真实证书已验过"这条证据是假绿（最重要）

`openssl verify -CAfile leaf.pem -partial_chain leaf.pem` 返回 OK **不能**证明自签名有效：OpenSSL 把信任锚
直接当可信，默认不校验锚的自签名。实测——**修前**宿主产出的那张（签名是反转的）：

```
$ openssl verify -CAfile cert-prefix-1/leaf.pem -partial_chain cert-prefix-1/leaf.pem
cert-prefix-1/leaf.pem: OK                      # ← 假绿

$ openssl verify -check_ss_sig -CAfile cert-prefix-1/leaf.pem -partial_chain cert-prefix-1/leaf.pem
rsa routines:rsa_ossl_public_decrypt:padding check failed
Provider routines:rsa_verify_directly:RSA lib
                                                 # ← 真话
```

同一条命令对修好产出的证书（`cert-real-1`）带 `-check_ss_sig` 也是 OK。**要验"自签验得过"，要么带
`-check_ss_sig`，要么像 NYCD-123 那样把 `signatureValue`/`tbsCertificate` 拆出来做 `openssl dgst -verify`。**
建议把这条写进 CREW 的"证据硬要求"（`openssl verify` 在锚上是弱判据）。

用 `signatureValue` 逐字节验签的独立核对（PKCS#1 v1.5 + SHA-256，用证书自己的公钥做模幂，不依赖 openssl）：

```
== cert-real-1（修好后，进程 1）  as-is valid=True   reversed valid=False
== cert-real-2（修好后，进程 2）  as-is valid=True   reversed valid=False
== cert-prefix-1（修前）          as-is valid=False  reversed valid=True   ← 反转的才是对的
```

### 4.2 另一个好消息：修前二进制居然还在

`D:\MyProg\NYCDesk\build\win_media\nycdesk_host.exe`（2026-12-02 17:26）就是 NYCD-123 之前的构建，所以
"红输入"不必只是等价构造——我拿到了修前宿主**自己产出的**真证书。它现在在测试资源里，命名就叫
`host_prefix_reversed_session.pem`。**建议不要清掉主工作区 `build/win_media`**（那是唯一一份历史二进制）。

### 4.3 `identityOf` 的其他隐含前提（下一个"真机上另一次失败"的候选）

1. **自签名必须能验过**（NYCD-123 本身）—— 已钉。
2. **单独一张叶子只在 `subjectDN == issuerDN` 时**才被当身份。比较的是 `X500Principal` 的规范化 DER，
   所以 subject 与 issuer 的 RDN 顺序/编码必须完全一致；宿主现在两侧用同一个字符串，安全，但换签发实现就会踩到。
3. **链上 ≥ 2 张时要求候选 CA 的 `basicConstraints >= 0`**（`TlsPin.kt:110`）。宿主会话证书是叶子形态（无此扩展），
   于是**同一张证书被发两遍**（TLS 合法，某些中间件会补链）就从"自签接受"翻成 `TLS_CHAIN_INCOMPLETE`。
   已钉成用例，但钉的是**现状**，不是我认为对的行为。要改就得连 `issuerOf` 的 CA 判据一起改（比如"候选就是链首本身时按自签处理"），这是产品决策，我没动。
4. **有效期只由两个 TrustManager 判**（`TlsPin.kt:156`/`:235` → `checkValidity`），`identityOf` 不看。而宿主会话证书
   `notBefore = 进程启动时刻`、`notAfter = +1 天`：**手机时钟比宿主慢一点就会 `TLS_CERT_NOT_YET_VALID`**，
   表现同样是"连不上"。这条我**没钉**——造不出"未来生效但签名有效"的真产物（宿主时钟由系统给），
   又不能拿 1 天有效期的夹具去跑有效期路径（明天就红）。要钉它得先决定是接受"时钟容差"还是"签发时往回调 notBefore"。
5. **签名算法必须是 JVM provider 认识的**（现在 RSA + SHA-256）。宿主换曲线/摘要时这一层会静默变成"验不过"，
   表现还是 `TLS_CHAIN_INCOMPLETE`。没钉：没有真产物可钉。
6. 明确**不是**前提（读 `TlsPin.kt:64-78` 确认，用例未覆盖）：CN 内容、序列号、SAN、EKU（宿主发的是
   `CN=NYCDesk Session` / serial 1 / 只有 serverAuth EKU / 无 basicConstraints）。

### 4.4 我没做的

- **没动产品代码、没动协议、没动宿主、没动 pin 口径**（任务边界）。`TlsPin.kt` 两次临时改动全部还原，
  `git status` 里它没有出现过。
- **没改** `tools/ci/rules.lock.json` / `dup_baseline.json`（边界）；dup 门的 `ratchet[stale]` 因此留着，合并者用一个
  `chore(ci)` 提交刷基线即可。
- **没改** `DOC/STATUS.md`：行内 Android 数字仍是 `71482b5d` 上的 608 用例（那行本来就标着"结果 XML 未入库，按未验证对待"）。
  本批实测是 679（671 + 8），要刷新请由合并者统一改，避免同一行被两个线程各改一半。
- **没在真机上跑**：本批是 JVM 单测，证明的是"Android 的判定函数对真宿主的真证书给出正确结论"，
  **不冒充**"真机端到端已通"。真机解析器与 JVM 的 `X509Certificate` 实现不同（Android 是 Conscrypt），
  那条要另开一批做。
- **没 push、没开 PR**、没合并（按 CREW 与用户 2026-11-26 的决定，全部本地提交）。
- 三个宿主进程用完立刻收掉（脚本里 `kill` + `wait`），`tasklist` 复查无残留 `nycdesk_host.exe`；端口只用 17931/17932/17933。
