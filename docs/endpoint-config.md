# 端点配置（endpoint.json）——信令地址 / 端口 / pin 的唯一事实源

> 目的：换域名、换服务器、换端口时**不重新编译客户端**。三端（Android 主控端、Flutter 桌面端、
> Go 工具链）用**同一份 JSON、同一套校验规则**，字段名与取值域逐字段一致。
>
> 本文是格式的**唯一权威**。三端的实现分别在：
>
> | 端 | 实现 | 单测 |
> |---|---|---|
> | Go（服务端工具链 / `signtool`） | `server/signaling/internal/endpointconfig/` | 同目录 `*_test.go` |
> | Flutter 桌面端 | `apps/desktop_ui/lib/src/endpoint/endpoint_config.dart` | `apps/desktop_ui/test/pairing_page_test.dart` |
> | Android 主控端 | `apps/android/app/src/main/java/com/nycdesk/app/net/EndpointConfig.kt` | `apps/android/app/src/test/java/com/nycdesk/app/net/FramingTest.kt`（内含 `EndpointConfigTest`） |
>
> 本文只规定**解析 + 校验 + 三级来源优先级**。签名字段（`signing_key_id` / `signature`）的
> 语义、规范化签名范围、内置多公钥与作废列表**见 `docs/pin-manifest.md`**（W1.3）：
> 解析层不因签名字段做任何判定，验签在读盘层（`internal/pinmanifest`）完成。

## 1. 为什么 host / port / pins 必须绑在一个对象里

TLS 身份校验是「证书公钥」级：pin 是服务端**中间 CA** 的 SPKI SHA-256（见 §1.1）。换服务器 ⇒ 换证书 ⇒ 换 pin。

如果把 host、port、pin 做成三个独立设置项，就必然存在「只改了 host、pin 还是旧的」这个中间状态，
而它的表现是握手时 `TLS_PIN_MISMATCH` —— 运维看到的是"连不上"，真实原因却是"配置自相矛盾"。
所以本格式里三者是 `endpoints[]` 里的**同一个对象**，整体生效、整体替换，不存在逐字段拼装。

（唯一的例外见 §4：**用户层**可以只覆盖 host/port。此时身份只在配置层列出的正是**这个地址**时才继承
—— pin 是某个地址的属性，跨地址继承等于拿 A 机的身份去校验 B 机，见 §4.2。）

### 1.1 为什么钉中间 CA，不钉叶子（D-053）

生产链是三层：`离线根 CA → 中间 CA → 叶子（服务器证书）`。客户端钉的是**中间 CA**，
服务端必须把中间证书随叶子一起发出来（`cert.pem` = 叶子 + 中间，叶子在前）。

**理由一：续期不再需要推配置。** 叶子 90 天到期、每次都换新私钥。钉叶子时，"续期"这件事
= 给每一台客户端重新下发 `endpoint.json`（桌面 `%PROGRAMDATA%`、Android 应用私有目录、
以及任何离线设备），一年四次，每次都要在一个发布窗口里把全网客户端改一遍。
这种"每次都要动全网"的动作，迟早会在某次赶发布时被简化成「先把校验关掉再说」——
那才是真的把安全属性弄没了。钉中间 CA 之后，换叶子对客户端是**零动作**：
配置里的 pin 不变，新叶子在链首，签发它的还是同一张中间 CA。

**理由二：叶子私钥泄露时校验仍然有效。** 叶子私钥在服务器上，是最容易被拿走的密钥
（实例被拿下、镜像/备份里带着 `server.key`）。钉叶子时，持有该私钥的攻击者可以直接对
所有客户端冒充服务端——他的证书链首正是你钉的那张。钉中间 CA 时，他没有中间 CA 私钥，
签不出任何能过校验的叶子，唯一正确动作是运维换私钥重签（客户端仍然零动作）。

**pin 匹配本身不是身份证据，签发校验才是。** 中间 CA 的证书是**公开**的（谁都能下载到），
所以"SPKI 与 pin 相符"这件事攻击者同样能满足：他把真 CA 证书放进链里、再用一张**自签叶子**
握手，只比 SPKI 的实现会把这次连接判成"pin 匹配"——日志漂亮、连接建立，而信令与会话身份
已经落到攻击者手里（NYCD-254，Linux 侧曾如此）。判据必须是「**对端出示的证书里，真正签发了
叶子的那张，它的 SPKI 等于 pin**」：签名不可伪造，而链序与 issuer/subject 名字都可以随便填。
各端的实现与失败码见 §1.2。

代价是：**服务端必须发链**。少配一行中间证书不是"降级为旧口径"，而是明确失败
（`TLS_CHAIN_INCOMPLETE`）——静默退回校验叶子会让"一半客户端钉叶子、一半钉中间 CA"
的混用状态活下来，而两边日志都写"pin 通过"。

### 1.2 各端钉的对象与失败码

| 端 | 实现 | 钉的对象 | 链不足时 |
|---|---|---|---|
| Go（`signtool` / 服务端工具） | `secure.IssuingCA` + `PinSet.Verify` | 对端**出示**的链里签发叶子的那张 CA | `ErrChainIncomplete` → `TLS_CHAIN_INCOMPLETE` |
| Android（信令） | `TlsPin.issuerOf` + `ChainAndPinTrustManager` | 同上（链上第 2..n 张里能验出叶子签名者） | `CertificateException`，消息前缀 `TLS_CHAIN_INCOMPLETE` |
| Windows native（信令） | `tls_schannel.cpp` 的 `PeerPinSubject::kIssuerCA` | 同上（Schannel 对端证书：优先 `SECPKG_ATTR_REMOTE_CERTIFICATES` 0x5F，实测不可用时退回 `SECPKG_ATTR_SERIALIZED_REMOTE_CERT_CONTEXT` 0x75） | `Status::ChainIncomplete` + stderr `TLS_CHAIN_INCOMPLETE` |
| Linux native（`nycdesk_host` 的信令客户端） | `tls_openssl.cpp` 的 `PeerPinSubject::kIssuerCA` | 同上（OpenSSL `SSL_get_peer_cert_chain` 逐张 `X509_verify` 叶子签名；`chain[0]` 是叶子本身，自签叶子不算自己的签发者） | `Status::ChainIncomplete` + stderr `TLS_CHAIN_INCOMPLETE` |

**会话通道（P2P 媒体/键鼠）不在此表内**：被控端的身份是进程内一次性自签证书或运维部署的
PFX，没有中间 CA 可钉，那里仍然钉叶子（`session_pins`）。两条链路的 pin 对象不同，
但都**不允许**把"跳过校验"当成兜底。

兼容性（切换期，已实测）：

| 客户端 | 服务端 | 客户端的信任池 | 结果（实测输出） |
|---|---|---|---|
| 旧（钉叶子） | 新（发链） | 任意（含 CA 即可） | **能连**，exit=0：叶子仍在链首，旧代码比的正是它 |
| 新（钉中间 CA） | 旧（只发叶子） | **根**（生产形态：客户端只装私有根） | **链校验先断**：`TLS_HANDSHAKE_FAILED: tls: failed to verify certificate: x509: certificate signed by unknown authority`，exit=1 —— 走不到 pin 那一层，**不会打印 `TLS_CHAIN_INCOMPLETE`** |
| 新（钉中间 CA） | 旧（只发叶子） | **中间 CA**（自签联调/演练形态：`--tls-ca` 直接给 ca.pem） | `TLS_CHAIN_INCOMPLETE`（`对端只发了叶子证书（…），钉中间 CA 需要它随链一起发出来`），exit=3 |
| 新 | 新 | 任意（含签发 CA 的根或中间） | 正常，exit=0 |
| 新 | 新但链上 CA 与 `pins` 不符 | 任意 | `TLS_PIN_MISMATCH`（`对端签发 CA 的 spki=… 均不匹配`），exit=3 |

**为什么第 2、3 行必须是两行**：`TLS_CHAIN_INCOMPLETE` 是**自己的代码**在"链够长但没有签发者"
时抛的；而信任池里只有根、对端又没发中间证书时，Go 的**标准链校验**会先失败，我们的回调根本不会执行。
生产下发的正是根，所以排障时**不要 grep `TLS_CHAIN_INCOMPLETE`**——看到
`x509: certificate signed by unknown authority` 就先查服务端有没有把中间证书放进 `cert.pem`。
两行的共同点是"都必须失败、都不退回校验叶子"，区别只在**谁先报错**。

**退出码口径（`signtool`）**：`TLS_PIN_MISMATCH` 与 `TLS_CHAIN_INCOMPLETE` 同级，都是
「被安全策略拒」= **3**；`code=` 各自保留（前者要换客户端 pin，后者要给服务端补链）。
其余握手/连接失败仍是 1（可重试）。按退出码分支的脚本因此不会把"证书链不完整"当网络故障重试。

## 2. 文件格式

```json
{
  "schema": 1,
  "version": 20261126,
  "endpoints": [
    { "host": "signal.aisvr.asia", "port": 3000,
      "pins": ["<64 hex>"], "session_pins": ["<64 hex>"] }
  ],
  "valid_from": "2026-11-26T00:00:00Z",
  "valid_until": "2027-02-26T00:00:00Z",
  "signing_key_id": null,
  "signature": null
}
```

### 2.1 顶层字段

| 字段 | 类型 | 必填 | 规则 | 三端一致的处理 |
|---|---|---|---|---|
| `schema` | integer | 是 | 必须 **1**。不认识的 schema 一律拒绝，不做"尽力而为"的猜测 | `schema != 1` → 报错 |
| `version` | integer | 是 | ≥ 1，单调递增（内容版本，不是协议版本）。本轮只解析、只展示，**不做**回滚保护 | 原样暴露给 UI「配置版本」 |
| `endpoints` | array\<endpoint\> | 是 | ≥ 1 条。**全部条目都要通过校验**，任一条非法即整份配置非法 | 见 §2.2 |
| `valid_from` | string (RFC3339, UTC) | 否 | 存在时：`now < valid_from` → 拒绝（尚未生效） | 见 §3 |
| `valid_until` | string (RFC3339, UTC) | 是 | `now >= valid_until` → 拒绝（已过期） | 见 §3 |
| `signing_key_id` | string \| null | 否 | 解析层不校验内容（格式与语义见 `docs/pin-manifest.md` §1.1） | 原样保留，解析层不参与任何判定 |
| `signature` | string \| null | 否 | 同上（签名范围与算法见 `docs/pin-manifest.md` §2、§5） | 原样保留，解析层不参与任何判定 |

- `valid_until` 必填：一份没有过期时间的配置永远不会被淘汰，也就没法"到点提醒运维换配置"。
- 时间一律按 **UTC** 解析；带非 `Z` 偏移的写法（`+08:00`）也接受，内部换算成 UTC 比较。
- **未知字段忽略**（向前兼容）：W1.3 往根上加 `manifest_rev` 之类字段时，老客户端必须不炸。

### 2.2 endpoint 对象

| 字段 | 类型 | 必填 | 规则 |
|---|---|---|---|
| `host` | string | 是 | 主机名（RFC 1123，含单标签名）或 IPv4 点分十进制。**不许**带 scheme（`https://`）、端口（`host:3000`）、路径、userinfo、空白字符；长度 1..253 |
| `port` | integer | 是 | 1..65535（JSON 里必须是数字，`"3000"` 字符串**不**接受） |
| `pins` | array\<string\> | 是 | 1..`MaxPins`（**4**，沿用 `server/signaling/internal/secure/pin.go:14`，不许另造上限）。每条 64 位 hex，大小写不敏感，内部归一化成小写；重复条目去重后计数。**信令服务器中间 CA** 的 SPKI（不是叶子，见 §1.1） |
| `session_pins` | array\<string\> | 否 | 同上规则。**会话通道**（P2P 媒体/键鼠）对端证书的 SPKI pin——被控端自己那张证书，通常与信令服务器不是同一张。缺省 = 会话身份未配置（见 §4.5），**不会**回退到 `pins` |

> `pins` 上限复用 `secure.MaxPins = 4`：轮换需要"旧+新"同时有效，4 条能容纳 A→B→C 的过渡期，
> 再多就看不清"哪些还被信任"。

### 2.3 多端点

格式允许 `endpoints` 有多个条目（同一服务的多个入口/轮换期的新旧入口）。**每条端点的 `pins` /
`session_pins` 只对**它自己的 `host:port`** 生效**——客户端按**实际要连的那个地址**去取身份，
而不是取文档里第一条（NYCD-143：配置里只要列了一台机器，它的 pin 就会被套到任何地址上）。

本轮不做 failover：默认连哪一台仍是 `endpoints[0]`（内置默认/配置层给的**建议地址**），
其余条目仍然参与校验（不许拿"反正不用"当借口塞非法值），并且当用户填的地址正好是其中一条时，
**那一条的身份照样生效**。failover 语义留给 W1.3。

## 3. 时间窗口

`valid_from` / `valid_until` 用**同一套**判定，三端都在"取值那一刻"按本地时钟（UTC）比较：

```
now < valid_from   → 拒绝：配置尚未生效（valid_from=…）
now >= valid_until → 拒绝：配置已过期（valid_until=…，请更新 endpoint.json）
```

过期**不是**"回退到内置默认"的理由：静默回退会让客户端连到旧服务器，而运维以为自己已经切换完成。
所以任何一层配置只要**存在**且非法（含过期），整次解析就以该层的名字报错。

## 4. 三级来源与优先级

**后者覆盖前者**：

| 优先级 | 来源 | Windows 桌面端 | Android | Go 工具链 |
|---|---|---|---|---|
| 1（最低） | **内置默认**（随包） | `apps/desktop_ui/lib/src/endpoint/endpoint_config.dart` 的 `kBundledEndpointJson` | `EndpointConfig.kt` 的 `BUNDLED_JSON` | `endpointconfig.BundledJSON` |
| 2 | **本地配置文件** | `%PROGRAMDATA%\nycdesk\endpoint.json` | 应用私有目录 `filesDir/endpoint.json` | `--endpoint-config <path>` |
| 3（最高） | **用户界面显式填写** | 连接页表单（持久化到 `%APPDATA%\nycdesk\endpoint-user.json`） | 连接页表单（持久化到 `SharedPreferences`） | `--addr`（+ `--tls-pin`） |

### 4.1 为什么本地配置文件放在这些位置

- **Windows 用 `%PROGRAMDATA%\nycdesk\endpoint.json`**：机器级、管理员可写、随机器存活，
  且**不随程序升级被覆盖**。放在 `%ProgramFiles%` 里则有两个问题：普通用户不可写（运维得提权），
  升级/重装会连配置一起删掉。`%PROGRAMDATA%` 是"服务/程序给本机下发配置"的既定位置。
- **Android 用应用私有目录**：`/data/data/com.nycdesk.app/files/endpoint.json` 不需要任何存储权限，
  `adb push`（debug 包）或运维下发流程都能写进去，且不会被"清理缓存"误删。

  **应用私有 ≠ 设备本地**（NYCD-144）：这个目录装的全是「连哪台、信哪张证书」——本文件、
  `endpoint.last-good.json`、`SharedPreferences` 里的用户地址 / 会话 pin / 服务器列表 / TOFU 记录。
  Android 的 Auto Backup 与**设备间迁移**默认就是把它们按包名搬到另一台物理设备上，
  于是换手机（或换机迁移、覆盖安装后沿用的旧数据）会带着**上一台设备**的地址与 pin 过去。
  旧机的 pin 在新机上看起来完全合法（就是一张正常证书的指纹），运行期分辨不出来，
  所以这条边界钉在清单里：`android:allowBackup="false"` + `res/xml/data_extraction_rules.xml`
  整份排除（`<cloud-backup>` 与 `<device-transfer>` 两份都要，targetSdk ≥ 31 之后
  前者只挡云备份）。验收在 `DeviceLocalTrustStateTest`。

- **Go 用显式 `--endpoint-config`**：调试工具不该去猜路径；脚本里给路径最清楚。

### 4.2 用户层为什么允许"只有 host/port"，以及身份为什么只跟地址走

用户层（表单）覆盖的是**地址**，不是**身份**。身份（`pins` / `session_pins`）是**某个地址的属性**：

- 用户层没写地址，或写的就是配置层**那条端点**的地址 → 身份来自配置层同一条端点对象，整体生效；
- 用户层写了一个配置里没有的地址 → 配置层**不提供任何身份**。这一跳的身份改由**该地址**的
  TOFU 记录决定（没有记录 = 首次信任）；配置层原来那条身份只用于文案与日志（「它属于谁」）。

**旧口径（2026-12-04 之前）是"无条件继承"，它是 NYCD-143 的根因。** 旧实现把配置层第一条端点的
`pins` 不管用户填了什么地址都继承过来，Android 又把它预填进 pin 输入框。于是「只换了地址」=
「拿 A 机的 pin 去校验 B 机」：真实证书必然对不上，界面报 `TLS_PIN_MISMATCH` + 一句
「地址与身份来自不同来源」——而用户从来没有为这台机器填过任何 pin。现场：配置里只有一台局域网机器
`192.168.110.228:39000`（pin `c4086715…`），用户把地址改成 `signal.aisvr.asia:8443`（签发 CA
`b4dda2d5…`，本机 TOFU 里本来就有），连接必失败；服务端日志显示 TLS 会话已建立、之后没有 `lookup`
——客户端在发请求前就被自己拒绝掉了。首装（没有 `endpoint.json`、只有随包内置 manifest）也一样：
内置 manifest 描述的是 `100.27.204.28:8443`，它同样不许套到别的地址上。

`pins` 与 `session_pins` **只在同名字段内继承**：用户层没写 `session_pins` 就沿用同地址那条的；
两者是两张不同的证书，任何一方缺省都不会拿另一方顶替。

反过来，如果让桌面端的表单把"当时的 pin"一起写进用户层，运维后来轮换 pin 时，
这条过期的用户层配置就会**永久压住**新配置（必须人工清空才能恢复）。所以：

> **用户层的 `pins` 可省略 = 继承配置层里同一地址的那一条。** 连接页表单没有 pin 输入框，永远省略；
> 桌面设置页（`docs/desktop-settings.md` §3.1，2026-12-03 NYCD-127）也删掉了 pin 输入框——
> 它的读取方是信任层，而信任层用 manifest 覆盖端点层，所以设置页只写 host/port。
> Android 的信令 pin 框**不再预填配置层的值**（NYCD-143）：端点配置的 `pins` 不是 Android 这一跳的
> 信任源（信任源只有手填 + 验签 manifest），预填只会给用户看一条"会生效的身份"。
> 预填只来自**验签 manifest 里当前地址那一条**，并且**记下它属于哪个地址**：归属不是当前地址的
> 预填值不参与握手，改由该地址的 TOFU 记录决定。
> 清掉一次填错/过期的地址：删用户层（配对页「高级 → 恢复配置默认」，或设置页把地址填回配置层的值）。
>
> 桌面设置页不再做"地址变了而 pin 没动"的确认：pin 入口没了之后它只会在每次改地址时弹一次，
> 而真正的身份证据始终来自 manifest（`desktop_trust.dart` 的 `merged`）。

### 4.3 解析顺序（三端同一套伪代码）

```
resolve(now):
  if 用户层存在:
       user = parseEndpoint(用户层)            # 非法 → 报错，层名 = 用户填写
       base = resolveConfigLayer(now)          # 见下
       same = base.endpoints 里 addr == user.host:user.port 的那一条   # 身份只跟地址走
       return { host: user.host, port: user.port,
                pins:         user.pins         ?? same.pins         ?? [],
                session_pins: user.session_pins ?? same.session_pins ?? [],
                source: user,
                pinSource: 用户写了 pins ? user : same ? base.source : none,
                identityElsewhere: same ? null : base.endpoints[0].addr }
  return resolveConfigLayer(now)

resolveConfigLayer(now):
  if 配置文件存在:
       doc = parse(file)                       # 非法 → 报错，层名 = 配置文件路径
       checkWindow(doc, now)                   # 过期/未生效 → 报错
       return { host/port/pins = doc.endpoints[0], source: file, version: doc.version }
  doc = parse(BUNDLED)                        # 内置默认也必须过同一套校验（含时间窗口）
  checkWindow(doc, now)
  return { ... source: bundled, version: doc.version }
```

**没有"无配置就用某个局域网地址"的兜底。** 三层都没有可用端点时，正确行为是**明确报错**
（`no endpoint`），而不是连一个谁也说不清的地址。

> **W1.5 起：这一节只管地址。** `pins` / `session_pins` 不再从这三层取，
> 而是只来自一份验签通过的 manifest（`docs/pin-manifest.md` §10）。内置默认层
> 因此变成"只有 host/port、没有身份"：它能把表单预填好，但没有任何可信身份可用，
> 客户端会明确报「没有可信的服务端身份」，而不是拿一个编译进来的 pin 连上去。

### 4.4 内置默认的内容与维护约定

三端随包携带的内置默认**逐字段相同**：

```json
{"schema":1,"version":20261126,"endpoints":[{"host":"signal.aisvr.asia","port":3000,"pins":[]}],"valid_from":"2026-11-26T00:00:00Z","valid_until":"2027-02-26T00:00:00Z","signing_key_id":null,"signature":null}
```

- **pin 值**：~~现役 devcert 中间 CA 的 SPKI~~ —— W1.5 起内置层**不再携带任何 pin**。
  身份只能来自签名 manifest（`docs/pin-manifest.md` §10）：运维用
  `tools/pki/issue-leaf.sh` + `manifesttool sign` 产出它，写进
  `%PROGRAMDATA%\nycdesk\endpoint.json`（或 Android 的 `endpoint.json`）。
  没有任何 manifest 时客户端明确报错；开发态要连 devcert 走显式 `devtrust` 开关
  （生产构建里这条路径不存在，见 `docs/pin-manifest.md` §10.3）。
- **valid_until**：内置默认**也**会过期。`2027-02-26` 之后，未收到新配置的客户端会明确报
  「内置默认已过期」——这是刻意的维护闹钟：发版时必须同步刷新 `valid_from/valid_until`
  （三端三处常量，见 §6 的检查清单）。

### 4.5 配置里的 `pins` 现在真正参与三端握手（2026-11-26 更新）

上一版这里写的是「桌面端 pins 只做校验与展示、P2P 通道无 TLS」。那条约束**已经不成立**：
会话通道 TLS（NYCD-32，ABI 1.9）落地后，P2P 媒体与键鼠都在 TLS 1.3 上跑，pin 校验在握手内部。
现在三端都是端到端 pin 校验：

| 链路 | 桌面端 | Android |
|---|---|---|
| 信令（signaling） | 不走（桌面 FFI 直连 P2P） | `SignalingClient`：TLS 1.3 + CA 链 + **中间 CA** 的 SPKI pin（用 `pins`） |
| 会话通道（P2P 媒体/键鼠） | `nycdesk_connect_persistent_tls(…, peer_spki_pin_sha256_hex)`：TLS 1.3 + **仅 pin**（用 `session_pins`；host 身份是进程内自签或运维部署的 PFX，不由 devcert CA 签发，链校验必然失败；pin 本身比链更强） | `SessionClient(…, pinHex)`：同一条口径，`TlsPin.pinOnlyTrustManagers`（用 `session_pins`） |

**两个 pin 字段，互不回退。** `pins` 是信令服务器的证书，`session_pins` 是被控端会话证书；
生产里这是两张证书。任何一方缺省都不拿另一方顶替——拿信令的 pin 去比会话证书，得到的是
「校验过了」的假象，那比明文更糟。`session_pins` 缺省时的正确表现（2026-12-12 对齐代码）：

- **pin 空、配对码在**：TLS 1.3，身份由 SRP-6a 承担（`session_tls.hpp:27-40`），不是明文；
  界面写「TLS · 身份待配对码下发」/「TLS · 未钉身份」。
- **pin 与码都空**：拒绝拨号（`SESSION_PIN_MISSING`），绝不退回明文。
- 明文只剩宿主 CLI 的 `--insecure-plaintext`（开发/回环）与 FFI 旧导出显式设
  `NYCDESK_ALLOW_PLAINTEXT=1` 的闸门；桌面 UI 没有开关（COL-38/COL-40 已删）。

三端解析器都校验这个字段（Go 只解析与校验，它的工具链不开会话通道）。

> **2026-12-04（NYCD-143）：`pins` 按地址取。** Android 的信令身份只来自「验签 manifest 里描述
> **当前地址**的那一条」；配置层（`endpoint.json` / 内置默认）的 `pins` **不参与**这一跳的握手，
> 该地址没有 manifest 身份时走 TOFU（先看本机记录，没有就首次信任）。桌面端
> `desktop_trust.dart` 的 `merged` 仍是"manifest 的第一条覆盖任意地址"，属于同一个病的另一半，
> 尚未改（见 `reports/NYCD-143.md`）。

> **2026-12-03（P0，桌面壳）：`session_pins` 为空不再是"连不上"。** 用户只粘一个连接串
> （`配对码@主机:端口`）也要能连自建服务器，所以桌面端在 `session_pins` 为空时改为
> **TOFU**：连接前先做一次只握手的 TLS 连接，取对端**叶子证书**的 SPKI SHA-256 记进
> 本机服务器簿（`%APPDATA%\nycdesk\servers.json`），再用它**作为显式 pin** 走原有严格校验。
> 指纹变了先提示（旧/新前缀并列）再由人决定是否继续；**显式 pin（manifest 下发的
> `session_pins` 或界面里手填）仍然严格**，变了只报错、不自动更新。
> 实现：`apps/desktop_ui/lib/src/trust/peer_identity.dart`（探针）、
> `lib/src/connect/server_book.dart`（身份记录）、`lib/src/pairing/pairing_page.dart`（判定）。
> 空 pin 直接放行**没有**被打开：会话握手仍是"非空 pin + 握手内部比对"。

- 桌面端配置里的 `pins` 由 `PairingPage` 解析后经 `PairingRequest.pins` 传到网关，网关逐条试
  （轮换期 1..4 条），命中的那条记进会话摘要。
- **pin 不符**在手握内部失败，错误码 `NYCDESK_ERR_TLS_PIN_MISMATCH (-11)`，界面文案是
  「服务器证书不匹配」而不是「连接失败」；Android 侧是 `CertificateException` 消息里的
  `TLS_PIN_MISMATCH`。
- **不存在静默降级**：DLL 早于 v1.9（缺 TLS 导出）→ `SESSION_TLS_UNSUPPORTED`，不拨号；
  pin 与码都空 → `SESSION_PIN_MISSING`，不拨号。会话摘要里的 `transport` 字段由拨号层写入，
  界面没有任何"写死的已协商"。

留白（仍是独立工作项）：桌面端 FFI 不经过信令，所以桌面端配置里的 host/port 指向的是
**被控端的 P2P 端口**，不是信令服务器；等 FFI 支持走信令时再统一这两层语义。

## 5. 校验错误的口径

三端的错误文案不必逐字相同（各端文案语言不同），但**判定必须逐条一致**，且必须带上
"哪一层 / 哪个字段 / 为什么"：

| 场景 | 判定 | 桌面端点（文案示例） |
|---|---|---|
| 文件不存在 | 跳过该层（不是错误） | — |
| 文件存在但 JSON 坏 | 拒绝 | `配置文件解析失败：…` |
| `schema` 不认识 | 拒绝 | `配置 schema=2 不受支持（只认 1）` |
| `endpoints` 为空 | 拒绝 | `配置里没有任何端点` |
| host 带 scheme/端口/空白 | 拒绝 | `端点 host 非法：…` |
| port 越界或不是数字 | 拒绝 | `端点端口必须为 1..65535` |
| pins 为空 / 超 4 条 / 非 64 hex | 拒绝 | `端点 pin 必须是 64 位 hex，且 1..4 条` |
| session_pins 超 4 条 / 非 64 hex | 拒绝 | `endpoint 第 N 条 session_pins 非法：必须是 64 位 hex` |
| `valid_until` 已过 | 拒绝 | `配置已过期（valid_until=…）` |
| 用户层非法 | 拒绝（不回退） | `用户填写的端点非法：…` |
| 三层都没有 | 拒绝 | `没有可用的信令端点：请填写主机地址或下发 endpoint.json` |

## 6. 换域名 / 换服务器要动哪几步

1. **签发新证书**：新域名加入 SAN。服务器侧由
   `install-signaling.sh <域名> [端口] [弹性IP]` 从参数**推导** SAN
   （`DNS:<域名>` / `IP:<弹性IP>` / `IP:127.0.0.1` / `DNS:localhost`），不再手写第三个参数拼 SAN。
   生产用 `--production --cert cert.pem --key key.pem`（可选 `--ca ca.pem`）：不安装、不调用 `devcert`，
   证书与私钥 0600、`root:nycdesk`，缺任一文件**拒绝启动**。
2. **取新 pin**：生产模式启动日志有一行 `tls_pin=<64 hex> cert=…`（服务端 flag `-log-pin`，
   由安装脚本自动打开）；`journalctl -u nycdesk-signaling | grep tls_pin=` 可读。
   安装脚本会用 `openssl` 独立推导同一 pin 并**核对日志里的一致**，不一致即失败。
   脚本结束时直接打印出可粘贴的 `endpoint.json` 片段。
3. **改端点配置**：改 `endpoints[0]` 的 `host` / `port` / `pins` 三者；换的是**被控端**会话证书时
   改 `session_pins`（两者可以不同版本、不同时间轮换），
   把 `version` +1、`valid_until` 往后推（格式见 §2）。
4. **下发**：
   - Windows：覆盖 `%PROGRAMDATA%\nycdesk\endpoint.json`；
   - Android：覆盖 `filesDir/endpoint.json`（或让用户在表单里改 host 并在 pin 框里填新 pin）；
   - Go/脚本：`--endpoint-config` 指向新文件。
5. **客户端不重编译、不重装**。表单里如果用户自己填过地址（用户层），它仍然压住配置文件：
   需要用户在连接页点「恢复配置默认」，或直接在表单里改成新地址。

## 7. 本轮不做（明确留白）

- ~~不验签~~：已落地（W1.5）。三端运行时接线见 `docs/pin-manifest.md` §10：
  Go `internal/manifesttrust`、Android `ManifestTrust.kt`、桌面 `src/trust/manifest_trust.dart`。
  配置文件的完整性不再"仅靠文件系统权限"——**pins 只从验签通过的 manifest 来**。
- ~~不做 `version` 回滚保护~~：已在验签读盘层实现（`ErrRollback`，见 `docs/pin-manifest.md` §8.2），
  **不在**解析层：解析层只回答「文档合不合法」，读盘层才回答「比已接受的那份新吗」。
- **不做多端点 failover**：只用 `endpoints[0]`。
- ~~不做桌面端会话的 pin 校验~~：已由会话通道 TLS 落地（见 §4.5），桌面端 pins 现在真参与握手。
- **不改 `protocol/schema/`**：schema_rev 仍是 8；本格式不是 wire 协议，不进 codegen。
