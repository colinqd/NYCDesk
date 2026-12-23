# Android 直连（无信令）：从地址到画面

> 状态：**Android 端主控已实现**（2026-12-07，NYCD-163）。真机项标 `DEFERRED`，按 §7 由用户点。
> 关联：`net/ConnectScreen.kt`（能力表）、`net/DirectAddress.kt`、`net/DirectPin.kt`、
> `net/DirectPinStore.kt`、`net/DirectProbe.kt`、`net/DirectLink.kt`、`docs/lan-direct.md`、
> `docs/ui-ia.md` §6。

## 1. 与 `lan-direct.md` 的区别

`docs/lan-direct.md` 讲的「局域网直连」是**信令会话里选到了直连候选**：手机先连信令服务器，
用配对码 lookup 出被控端地址，然后媒体与键鼠直接拨那个地址。

本文讲的是**整条链路都不经过信令服务器**：手机端用户自己填「被控端地址:端口 + 配对码」，
一个包都不发给任何服务器。

```
手机 ──TLS 1.3 握手（只为看清证书）──▶ 被控端 192.168.1.10:7812
     ◀── 指纹与记录比对 / 首次确认 ───
手机 ──TLS 1.3（pin 钉住）+ SRP 配对码 ──▶ 同一台被控端（会话）
```

两者的边界写在这里，因为它决定用户看到什么：直连没有中继、没有打洞、没有 `lookup`，
也不会出现「服务器没起来」这种失败 —— 连不上就是那台被控端的事。

## 2. 建链顺序（安全语义，不是实现细节）

| 步 | 做什么 | 为什么必须在这一步 |
|---|---|---|
| 1 | `DirectAddress.combine/parse` 校验地址与端口 | 一次探测要等 2 秒（拨号）+ 6 秒（等 TLS）；地址写错在拨号前就能判出来 |
| 2 | `DirectProbe.identity`：TLS 握手，取**叶子证书** SPKI | 指纹只能在握手里看到；**不能用真会话去取** —— 那时配对码已经给对方了 |
| 3 | `DirectPin.decide`：无记录 → 首次确认；一致 → 连；变了 → **拒绝** | 见 §3 |
| 4 | `SessionChannel.open(typedPin=指纹, pairingCode=码)` | 复用既有 TLS + SRP（没有第二套实现），并**再钉一次**指纹 |
| 5 | `enterRealSession(...)` 同一段界面收尾 | 两条路摆的是同一块界面，不写第二份 |

第 2 步的探测**不发会话帧、不发 SRP、不发配对码**：对端看到的只是「有人做了个 TLS 握手就断开」。
第 4 步仍然钉住第 2 步看到的那张证书，所以「探测之后被换掉」会以 `TLS_PIN_MISMATCH` 失败，
而不是换一张证书继续聊。

`DirectLink.open` 只通过 `ConnectionFactory` 拿到「探测」与「建会话」两个能力；它的
`signaling(...)` 分支**一次都没有被调用**（单测用一个「一被调用就 fail」的桩钉住，
见 `DirectLinkTest`）。这就是「直连绝不建信令连接」的证据形态：结构上不可能，而不是日志里没看到。

## 3. pin 的存储与处置

- **键**：`host:port`（小写、IPv6 带方括号，`DirectAddress.Target.key`）。一台机器一份。
- **存哪**：应用私有 SharedPreferences（文件 `nycdesk`，键 `direct_pins`），格式与信令侧的
  TOFU 相同（`{"records":[{"addr":…,"pin":…,"first_seen":…}]}`，读写复用 `TofuStore.encode/decode`）。
  与信令侧的 `tofu` **分开存**：两类记录的处置相反，存在一起会被一个「清空信令身份」的动作一起抹掉。
- **首次连接**：弹窗显示指纹**前 8 组、每组 4 位 hex**，并明写「以后这台机器的身份再变，本机会拒绝连接」。
  用户不确认就不落盘、也不建会话。
- **pin 变化**：**拒绝**，错误文案给新旧两段指纹与唯一出路（「详情 → 清除直连身份」→ 重新确认）。
  这里**没有**「继续连接」按钮。
- **怎么清**：连接页「详情 → 清除直连身份」清掉全部；「详情」里同时显示记住了几台、上一次失败卡在哪。

为什么与信令侧（提示 + 一键继续）不同：信令服务器在远端，续期换证书很常见，一次点击继续是
合理的；直连的那台机器就在用户手边 —— 换了证书要么是他自己重装（那就该重新配对），
要么是有人在中间。让一次点击把「谁在这条链上」这个问题抹掉，等于把 TOFU 变成一次说服自己。
`docs/ui-ia.md` §6 原来的口径是「与信令侧同口径（提示 + 显式继续）」，本轮按 Captain 的决定改成硬拒绝，
原文保留在该节。

## 4. 失败：五类各一句人话

主界面只放一句（红字那行），技术细节进日志与「详情」的最后一行（`lastDirectDetail`）。

| 失败 | 用户看到 | 出处 |
|---|---|---|
| 地址不可达（`NoRouteToHost`） | 到 `addr` 的地址不可达：确认手机与它在同一个网络 | `DirectLink.refuse` |
| 端口拒连（`ConnectException`） | 被控端 `addr` 没有在监听这个端口（连接被拒绝） | `ConnectProgress.failureHint` |
| TLS 证书不符 / 变了 | `addr` 的证书变了，已拒绝连接（新旧指纹） | `DirectPin.changedMessage` |
| 配对码错 | 配对码不对：被控端 `addr` 拒绝了这个码 | `DirectLink.refuse` |
| 超时 | 被控端 `addr` 没有应答：确认它还在等待、手机和它在同一个 WiFi；被控端一次只服务一条会话 | `ConnectProgress.failureHint` |

主机名解析不了（`UnknownHost`）单独一句「找不到 `addr`：域名解析不出来」。
身份类失败（pin 不符、变了、SRP、配对码）**不重试**：`startDirectConnect` 里没有任何重连循环。

## 5. 界面

`ConnectScreen.Capability.ANDROID` 的 `controllerDirect` 从 `false` 改成 `true`（这是
`plan()` 结论的唯一来源；`plan()` 的逻辑一行未改）。能力表变化的结果：

| 角色 × 方式 | 改前 | 改后 |
|---|---|---|
| 主控端 × 直连 | 本端暂不支持 + 「改用信令服务器」 | **可用**：字段=地址/端口/配对码，主操作「连接」 |
| 主控端 × 信令服务器 | 可用 | 可用（未改） |
| 被控端 × 直连 / 信令 | 本端暂不支持被控端 | 未改（被控端仍未实现） |

直连的三个框从「只读摆样子」改成可编辑（`MainActivity.buildConnectCard`）。状态四词
（未连接 / 连接中 / 已连接 / 失败）不变，主操作仍是一个。连接中那一行按
`PREPARE → IDENTITY（核实被控端身份）→ FIRST_FRAME` 推进；`IDENTITY` 是这一步新增的阶段名。

## 6. 测试与证据

- `DirectAddressTest`：空 / 缺端口 / 越界 / 非法 / IPv6（方括号、写错时的提示）/ 两个框合成。
- `DirectPinTest`：无记录→首次、同 pin→通过、异 pin→拒绝；指纹 8 组；两条文案（首次必须预告「变了就拒绝」，
  变化文案里不许出现「继续」）。
- `DirectPinStoreTest`：按地址记、重开（新实例）还读得到、同 pin 不刷时间戳、单独忘掉、清空、坏 JSON。
- `DirectLinkTest`：首次确认 → 记住 → 建会话；拒绝确认就不建会话也不留记录；二次不再确认；
  pin 变了不建会话、不弹确认、不覆盖记录；五类失败的文案。每条都断言 `signalingCalls == 0`
  （桩一被调用就抛 `AssertionError`）。
- `DirectLinkRealTlsTest`：`127.0.0.1` 上起真 TLS 服务（自签夹具 `selfsigned.pem`），
  探测出的指纹与 `openssl … -pubkey | dgst -sha256` 独立算出的一致；首连确认 → 落盘 → 二次直达
  （真 `SessionClient` 连上后 `verifiedPin` 等于该指纹）；把这个地址的记录换成另一个指纹 → 拒绝且不建会话。
- 造红记录见 `reports/NYCD-163.md`（每条都真的红过一次）。

## 7. 真机三步验法（`DEFERRED`，我不碰手机）

准备：PC 上跑被控端（纯直连模式，不带 `--via-signaling`）：

```
nycdesk_host.exe --serve --listen 0.0.0.0:7812 --require-code ABCD-2345
```

启动行里能看到 `pair_code=<redacted> pair_code_len=N`（码值不进日志）、`session_tls=on spki_pin=<64 hex>`（指纹的前 32 位就是手机上会显示的
前 8 组）。

1. **首次连接**：手机连页切到「直连」，地址填 PC 的局域网 IP（`ipconfig` 里那块），端口 `7812`，
   配对码 `ABCD-2345`，点「连接」。预期：先出现「正在核实被控端身份」，随后弹「首次连接 …
   它的证书指纹（前 8 组）…」；对比 PC 日志里的 `spki_pin` 前缀一致后点「信任并连接」→ 进会话。
2. **二次连接**：断开再连一次。预期：**不再弹确认**，直接进会话；「详情」里显示「已记住 1 台」。
3. **证书变了**：把被控端重启（宿主每次启动生成一张新的会话证书），手机上再连一次。
   预期：**连不上**，红字「…的证书变了，已拒绝连接（上次 …，这次 …）」；进「详情 → 清除直连身份」
   再连一次，重新走第 1 步的确认。第三点亮了才算这条链路验完。
