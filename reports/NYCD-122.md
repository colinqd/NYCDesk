# NYCD-122：把「空 pin + 只输配对码」接到产品路径（Android / 桌面壳 / transport 真假）

分支 `fix/connect-product-path`，base `059f2e49`（NYCD-120 的 FFI 1.19 提交），
实际起点取 `0c6aa7f6`（main 上紧随其后的只有 dup 基线刷新与 lock 重签，理由见 §3「偏差」）。
本文件同时放在仓库 `reports/NYCD-122.md` 与 `~/.capy/drive/captain-captain/reports/NYCD-122.md`。

## Outcome

**四件事都接通了，判据逐条有红过。但有一件必须让 Captain 看见的事：真机默认宿主那条路
还差一层，根因不在本批的四处，而在 `native/win_media` 的一次性会话证书自签名验不过**
（§5「根因 2」）。桌面壳与 Android 带 pin 的会话都不校验那张证书的自签名，所以从来没暴露。

1. **Android 判定放行**：`SessionTransport.Mode.TlsUnpinned`（`SessionTransport.kt:35`）。
   `decide()` 新增 `pairingCode`（`:84-:90`）：无 pin 但有码 → 放行（`Mode.TlsUnpinned`，
   标签 `TLS · 配对码认证`）；无 pin 也没码 → 仍然 `Refused`（文案同时点名两条路）。
   优先级：手填 > manifest/端点配置 > lookup 下发 > **配对码** > 明文 > Deferred > 拒绝。
2. **Android 产品路径**：建链从 `MainActivity` 搬进 `net/SessionChannel.kt`（`open()`，`:55`）。
   `SessionTransport.decide` 与 `SessionClient` 拿的是**同一个** `pairingCode`
   （`:69` 判定、`:85` 建客户端），SRP 也在里面跑（`:140`）。`MainActivity` 只剩取值与界面字段
   （`MainActivity.kt:4135`），参数必填——漏传是编译错误，不是静默退化。
   预检（`attemptConnect`）同样带上配对码（`MainActivity.kt:3657`），否则「只输码」在预检就被判 Refused。
3. **桌面壳**：`_connectTo` 首次连接**不再先握一次手取指纹**（`pairing_page.dart:309-:335`）：
   没有 pin 就以「TLS + 配对码」拨号，身份由 v1.19 的 `nycdesk_peer_pin` 交回
   （`SessionSummary.peerPin`，`ffi_pairing_gateway.dart:286-:340`）。
   拿不到指纹 → 断开并报 `SESSION_PEER_PIN_MISSING`（`:329`），不静默放行。
   那两次多余握手（首次连接 + 身份变化时）连同 `PeerIdentityProbe` / `TlsPeerIdentityProbe` /
   DER 解析一起删除（`peer_identity.dart` 只剩 `fingerprintPrefix`）；
   身份变化对话框改用**失败那次握手**观测到的指纹（`pairing_page.dart:355`）。
4. **`transport=` 真假**：`FailHandshake` 多一个 `transport` 入参
   （`srp_handshake.cpp:530`，声明 `srp_handshake.hpp:153`），两处调用点按各自的 TLS 开关传
   `"tls"`/`"tcp"`（`client_runner.cpp:1458`、`host_runner.cpp:810`）。

### 判据与红证据（每条都红过）

| 判据 | 绿 | 怎么让它红 |
|---|---|---|
| Android 产品路径：真 `SessionClient` + 空 pin + 正确配对码 | `SessionChannelTest.realHost_requireCode_opensSessionWithCorrectCode`（真宿主进程、真 TLS 1.3、真 SRP）0.375s 通过 | 把 `SessionChannel.kt:85` 的 `pairingCode = pairingCode` 去掉 → 同一条用例红（另两条也红，共 3/4 失败） |
| 空 pin 没码仍然拒绝 | `emptyPinWithoutPairingCode_isRefusedBeforeDialing`（端口 9 无监听，证明**没拨号**） | 删掉 `decide` 的 `srp == null` 分支即回到旧行为的反面；本批由 `blankPairingCodeIsNotACredential` 钉住"空白码不算码" |
| 桌面壳：换钩子后仍能连 | `ffi_pairing_gateway_test`：空 pin + 码 → `tlsConnectCalls==1`、`tlsPins==['']`、`transport==tlsUnpinned`、`peerPin` 如实交出；`pairing_tofu_test`：首次连接不带 pin、用 `peerPin` 记身份 | 把 `ffi_pairing_gateway.dart:325-330` 的"拿不到 peer_pin 就断开"去掉 → `...拿不到 peer_pin → 立刻断开并报错` 红（实际得到 `PairingSuccess`，即一条没有身份判据的加密会话被当成连上了） |
| `transport=`：TLS 会话失败必须报 tls | 真宿主 + 真客户端，错配对码：`{"event":"auth.failed",...,"transport":"tls","error_code":"AUTH_FAILED"}`（2026-12-03T12:54:52.540Z） | 把 `FailHandshake` 改回写死 `"tcp"`（含调用点与声明）→ 同一条命令得到 `{"event":"auth.failed",...,"transport":"tcp",...}`（13:13:26.904Z），然后恢复 |

跨进程证据（宿主那侧）：
```
# 起宿主（测试档位 + 临时实例目录，避免顶掉本机别人的生产宿主）
nycdesk_host.exe --listen 127.0.0.1:0 --print-port --require-code AB23CD45 --echo-only \
                 --profile test --instance-dir <tmp> --tls-cert-pfx <selfsigned.p12> --tls-cert-password nycd-test
port=<N>
session_tls=on spki_pin=<64 hex>      # 与客户端 verifiedPin 逐字节相等（用例两端交叉确认，不打印具体值）
# 错码
nycdesk_client.exe --host 127.0.0.1 --port <N> --code ZZZZ9999 --peer-tls-pin <那 64 位>
→ 宿主 stdout：srp_failed code=AUTH_FAILED ... 与 {"event":"auth.failed",...,"transport":"tls",...}
```

## 根因

**为什么「空 pin + 只输配对码」在产品上连不上（本批修的四条）。**
底下早就支持（NYCD-120 的 `SessionTlsConfig`/`SessionClient`），断的是**接线**：
`MainActivity.connectSessionChannel` 建 `SessionClient` 时只传 `pinHex`，配对码只在随后的
SRP 那一段用到，于是空 pin 的会话在 `SessionClient.connect()` 里落进"没有身份"的明文分支，
被真宿主一句 `session_tls=off` 拒掉。**为什么以前的测试没碰到**：`SessionPinOptionalTest`
自己把码传给了 `SessionClient`（测的是下层能力）；`SessionTransportTest` 只喂 pin/配置/lookup，
压根没有"有码"这个输入；而 Activity 里的那段代码跑不进 JVM 单测。三处各自自洽，
拼起来就是"测试全绿、用户连不上"。

**为什么"再握一次手取指纹"能活这么久。** 它把「拿对端身份」这件事从"会话握手的结果"
变成了"另开一条连接的副作用"，于是本端要先成功握一次才谈得上记身份——错 pin 时恰恰拿不到，
而那正是用户需要知道"对面是谁"的时刻。v1.19 的 `nycdesk_peer_pin` 成功失败都有值，这条权宜之计
连同两条 TCP 一起删掉。

**为什么 `transport` 写成 `tcp` 没人发现。** 审计行只在失败路径出现，而失败路径的断言
一直只盯 `error_code`（`AUTH_FAILED`/`SRP_TIMEOUT` 是排障时真正被 grep 的那两个词），
传输字段没人读——它只在"TLS 会话为什么被断"这种追问里才有用，而那正是它撒谎的地方。

## Needs（要 Captain 拍板 / 转告用户）

1. **【最高】默认宿主的一次性会话证书自签名验不过，Android 的 TOFU 路径会拒它。**
   实测：`nycdesk_host`（不带 `--tls-cert-pfx`）出示的证书 `Issuer==Subject==CN=NYCDesk Session`，
   但
   * Java：`X509Certificate.verify(publicKey)` → `SignatureException: Signature does not match`
     （`TlsPin.identityOf` 的"自签叶子"判定因此失败 → `TLS_CHAIN_INCOMPLETE`）；
   * openssl：`dgst -sha256 -verify` → PKCS#1 padding 非法；把签名**字节反转**后 padding 合法
     但摘要不符（说明既写反了字节序、签的也不是证书里那段 TBS）。
   （`openssl verify -CAfile 自签` 会报 OK —— 那是信任锚语义，不校验自签名，容易骗过取证。）
   * 所以：桌面壳（Schannel 手工校验 + pin）与 Android 带 pin 的会话都不受影响；
     **只有 Android 的空 pin（TOFU）会被拒**。这就是用户看到的"空 pin 连不上"的另一半。
   * 本批的跨进程用例为了不把这个缺陷和接线缺陷搅在一起，让宿主用 `--tls-cert-pfx`
     出示**测试夹具那张**（签名正确）证书，于是「接线是否通」被单独证明。
   * 要动手就得改 `native/win_media/tls_schannel_server_core.cpp`（本批边界外），
     而**换证书等于换每台宿主的叶子 SPKI**：已记录 TOFU 的桌面用户会看到"身份变了"。
     两条路：(a) 修证书生成（推荐，正本清源，但要接受一次身份变更）；(b) 放宽
     `TlsPin.identityOf` 对"单叶"的判定（会同时影响信令 TOFU，我不建议）。请指定。
2. **dup 基线需要刷新**：本次 `ratio=1.4450%`、`cap=15454`、`headroom=566`，
   但 `ratchet[stale]`（`input_digest 59bc35dd67ba → 466867587bc7`）。门禁本身 PASS，
   合并后按惯例跑 `dupcheck.py --update-baseline` 并重签 `rules.lock.json`（那在 `tools/ci/`，本批不动）。
3. **门禁 `authgate` 的证据锚点钉在 `MainActivity.kt` 里的 `auth mode=…` 字面量**。
   我把建链搬走后，三条审计行仍留在 Activity 里（`MainActivity.kt:4147-4156`），
   数据来自 `SessionChannel.Opened.srp`。所以现在有两处知道"认证方式"：判定在 `SessionChannel`，
   审计行在 Activity。**如果要彻底收拢，就得改 `tools/ci/rules.toml` 的 evidence 路径**——本批按边界没动。

## 验证（本轮实测，全部在这棵树上跑）

| 项 | 命令 | 结果 |
|---|---|---|
| Android 单测 | `./gradlew :app:testDebugUnitTest --rerun-tasks --offline`（带 `NYCDESK_HOST_E2E_EXE`） | **671 用例，0 失败，0 跳过**（`SessionChannelTest` 4/4，其中 2 条真宿主） |
| Android 单测（无宿主二进制） | 同上，不设 `NYCDESK_HOST_E2E_EXE` | 671 用例，0 失败，**2 跳过**（跨进程那两条按约定 skip） |
| Flutter analyze | `flutter analyze` | **No issues found** |
| Flutter test | `flutter test -j 1` | **608 通过 / 2 跳过 / 0 失败**（串行，`-j 1`） |
| MSVC | `cmake --build build/ci/win-media-msvc-release`（`/W4 /WX`） | 0 告警（`/WX` 下编过），`nycdesk_host.exe` / `nycdesk_client.exe` 产出 |
| MSVC ctest | `ctest --test-dir build/ci/win-media-msvc-release` | **27/27 通过** |
| MinGW | `cmake --preset common-mingw-debug && cmake --build --preset … && ctest --test-dir build/ci/common-mingw-debug` | **64/64 通过** |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**；`dup ratio=1.4450% cap=15454 headroom=566 input_digest=466867587bc7`；`boundary violations=0`；`contract 29 checks`；`authgate 16/16`；`trustpin 0`；`secret 0` |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 通过（未改 schema） |

真机验证 **DEFERRED**（设备在用户手上）。复跑步骤：

```bash
# 1) 桌面壳：设置里清空该服务器的会话 pin（或换一台没记录过的服务器），只输配对码
#    期望：连上，状态条写「TLS 1.3 · 身份由配对码认证 · 对端 xxxxxxxx…」，
#          关闭重开后再连 → 请求带的是已记录的 pin（sourceLabel「TOFU（已记录）」）
# 2) Android：高级区会话 pin 留空，只输配对码
#    期望：连上；logcat 有 `auth mode=srp role=client`、`srp_ok role=client`
#    注意：若宿主是**默认一次性证书**，Android 会先报 TLS_CHAIN_INCOMPLETE（见 Needs §1），
#          用 `--tls-cert-pfx` 指一张签名正确的证书可绕过，直到 §1 修掉
# 3) transport 真假：起宿主 --require-code，用错码连一次，看宿主 stdout 的 auth.failed 是 transport=tls
```

## 边界与偏差

* 只改了 `apps/android/`、`apps/desktop_ui/`、`native/common/`（+`reports/`）；`server/`、`protocol/`、
  `tools/ci/` 一行未动。
* **base 偏差**：任务书写 `059f2e49`，实际起点 `0c6aa7f6`（其后只有 `dup_baseline.json` +
  `rules.lock.json` 两个文件的重签）。不这样做，本树会带着一份过期 dup 基线开跑，
  门禁红灯会归因错误。
* 删掉的测试/夹具（随代码一起死）：`identity_probe_test.dart` 整个文件（测的是已删除的
  `TlsPeerIdentityProbe`）、`peer_identity_test.dart` 里的 DER 定位用例、`FakeIdentityProbe`。
  新增/改写的用例见上表，**没有一条是"为了让断言变绿"改弱的**：旧断言里"空 pin 必须拒绝"
  那条被拆成两格（无码仍拒 / 有码放行），原有拒绝文案的断言（`无法建立 TLS`、`不会退回明文`、
  `升级被控端`）全部保留。
* 共享机器：本机此刻有另一个线程的**生产宿主**在跑（`lock=refused owner_pid=22200`，端口 7812）。
  我没有碰它；新用例用 `--profile test` + 临时 `--instance-dir` 与它隔离，收尾删掉自己的临时目录。
