# pin manifest 签名与验签（manifest v1）

> 本文是「端点配置里的签名」的**唯一权威**，是 `docs/endpoint-config.md` 的补充而不是替代：
> 文件格式、字段校验、三级来源优先级仍由那份文档规定；本文只规定**签什么、用什么签、
> 客户端内置哪些验签公钥、验签失败之后用哪一份**。
>
> 实现：`server/signaling/internal/pinmanifest/`（Go，服务端/运维工具与验收测试共用一份）。
> 签发/验签命令行：`server/signaling/cmd/manifesttool/`。
> 跨语言对拍向量：`server/signaling/internal/pinmanifest/testdata/vector-*.json`。

## 0. 为什么 manifest 签名是第三根信任根

客户端信任的东西只有三样：**中间 CA 的 SPKI**（TLS 身份）、**manifest 签名公钥**（信任集本身）、
**设备身份密钥**（配对后的对端）。前两者的差别在于：中间 CA 泄露只影响「这台服务器是不是真的」，
manifest 签名私钥泄露却能**直接改写客户端信任的 pin 集合**——攻击者签一份 `endpoints[0]` 指向自己、
`pins` 指向自己证书的 manifest 即可，不再需要任何 TLS 层面的破绽。

由此三条设计要求（它们解释了后面每一条规则）：

1. **验签公钥内置多把、按 key_id 选**：轮换不能要求「先发版才有新公钥」，否则泄露响应只能等发版；
2. **作废是版本化的**：`signing_key_id → revoked_from_version`，客户端拒绝该 key 在 ≥ 该版本上签的
   manifest，**即使签名本身有效**——这把「换掉 key」和「作废旧 key 签过的历史」分开；
3. **签名私钥离线**：签发机只做「对已生成的 manifest 签名」这一件事（见 §9）。

## 1. 文件形态

manifest 就是 `docs/endpoint-config.md` §2 那份 JSON，**不加新字段**，只是把两个占位字段填上：

```json
{
  "schema": 1,
  "version": 20261201,
  "endpoints": [
    { "host": "signal.aisvr.asia", "port": 3000, "pins": ["<64 hex>"] }
  ],
  "valid_from": "2026-12-01T00:00:00Z",
  "valid_until": "2027-03-01T00:00:00Z",
  "signing_key_id": "nycd-manifest-2026a",
  "signature": "<EC256 DER 签名的 hex>"
}
```

- 未签名的配置（`signing_key_id`/`signature` 为 `null` 或缺省）在**客户端读盘层**仍然合法，
  但**不构成一个可信的 manifest**：W1.3 的验签入口拒绝它（`ErrUnsigned`），回退链里也不接受它（§8）。
  这是为了在密钥材料就位之前不把三端现有配置全部判死，同时不留「没签名就放行」的口子。
- endpoint 对象可以带 `session_pins`（会话通道对端 pin）。它与 `pins` 一样在签名范围内，
  不允许「签名只管信令身份」。见 §2.1 规则 2。
- manifest **不是协议消息**，不进 `protocol/schema/`、不参与 codegen（schema_rev 不变）。

### 1.1 `signing_key_id`

| 规则 | 值 |
|---|---|
| 必填 | 是（签名 manifest） |
| 形式 | `^[a-z0-9][a-z0-9._-]{0,63}$`（ASCII 小写、数字、`.` `_` `-`） |
| 语义 | 在客户端内置的公钥表里**精确匹配**一把公钥；不匹配即拒绝，不做「唯一一把就用它」的猜测 |

为什么是运维指定的、而不是公钥指纹：

- **指纹要在三端各自算一遍**（DER SPKI 的 SHA-256），而 DER 编码的细节（曲线点是否压缩、
  SPKI 里的参数是否省略）在不同语言的导出接口下并不总是一致。key_id 是一段约定字符串，
  三端只做字节比较，没有任何编码歧义。
- **可审计**：`nycd-manifest-2026a` 换成 `2027a` 在日志和 runbook 里一眼能看出是哪一代。
- 代价是**运维可能把 id 贴错**。错的 id 只会导致「验签失败、回退到上次已验证副本」，
  是一个安全方向的失败（fail-closed），不是绕过。

公钥指纹仍然计算，但**只用于日志**：`sha256(SPKI DER)` 的前 8 字节（16 hex）。日志里永不出现私钥、
也永不出现完整签名（§10）。

### 1.2 `signature`

- 算法：**ECDSA P-256 + SHA-256**（§5）。
- 编码：ASN.1 DER `ECDSA-Sig-Value ::= SEQUENCE { r INTEGER, s INTEGER }` 的小写 hex。
  即 JCA 的 `SHA256withECDSA`、Go 的 `ecdsa.SignASN1`、CNG 的 `BCRYPT_ECDSA_P256_ALGORITHM` 的原生输出，
  三端都不需要自己拼 ASN.1。
- **低 S 强制**：`s <= n/2`（`n` 是 P-256 的阶）。同一条消息的 `(r, s)` 与 `(r, n-s)` 都验证通过，
  不强制低 S 就有两种合法字节表示，任何「按字节比较签名」的缓存/日志/审计都会给出两个答案。
  签发端负责归一化，验签端拒绝 `s > n/2`。
- 长度与内容随 `r`/`s` 的首字节变化（DER 最小长度编码，不补前导 0），因此**签名字节不固定**——
  不要在客户端之间按签名做等值比较，只按验签结果判断。

## 2. 签名范围：规范化 JSON

被签名的是**一段确定的字节串**，它由文档内容唯一决定，与 JSON 的书写方式（字段顺序、空白、
`+08:00` 与 `Z` 的时区写法）**无关**：

```
signed_bytes = "NYCDESK-PIN-MANIFEST-v1" || 0x00 || canonical_json
```

- **域分隔前缀**：没有它，同一把密钥为别的用途签的报文可能被当成 manifest 重放；
  带 `\0` 结尾则任何合法的 canonical JSON 都不可能以它开头，前缀无歧义。
- `canonical_json` 是 UTF-8、无 BOM。

### 2.1 canonical JSON 的构造规则（三端必须逐字节一致）

1. **只序列化已知字段**，按**字段名 ASCII 升序**排列，对象内不写任何空白（无空格、换行）：
   - 顶层顺序：`endpoints`, `schema`, `signing_key_id`, `valid_from`, `valid_until`, `version`
   - endpoint 对象顺序：`host`, `pins`, `port`, `session_pins`
2. `valid_from` 缺省时**整个键不出现**（不是 `null`）。endpoint 的 `session_pins`
   （会话通道 pin，见 `docs/endpoint-config.md` §4.5）同理：缺省或空数组都**不出现**——
   两者语义相同（会话身份未配置），没有可区分的判定；一旦非空就必须进签名范围，
   否则「签名覆盖信令身份、不覆盖会话身份」等于留了一个在签名之外替换会话对端的口子。
3. 字符串用最小转义：只有 `"`、`\`、U+0000..U+001F 转义（控制字符写成 `\u00xx`，hex 小写），
   其余字符（含中文）原样输出 UTF-8。本 schema 的字符串字段全部是受限 ASCII
   （host / pin / key_id / 时间），所以这条在实际数据上退化成「原样输出」。
4. 整数按十进制最短写法：无前导零、无 `+`、无小数点、无指数（`20261126` 而不是 `2.0261126e7`）。
5. **数组顺序即书写顺序**：`endpoints` 内部顺序、每条 endpoint 的 `pins` 顺序都**保持原样不排序**。
   换顺序就是改内容，必须重新签名——这条比重排语义更安全，也让「签名覆盖了哪些字节」无需再解释。
6. **归一化（把不同写法收敛成同一段字节）**：
   - `pins`：小写 hex（与 `docs/endpoint-config.md` §2.2 一致），去重后保持首次出现的顺序；
   - `host`：转小写（DNS 大小写不敏感；本格式只接受 ASCII 主机名/IPv4，无 Unicode 折叠问题）；
   - `valid_from` / `valid_until`：解析成时刻后按 UTC 输出 `2006-01-02T15:04:05Z`。
     因此 `"2026-12-01T08:00:00+08:00"` 与 `"2026-12-01T00:00:00Z"` 得到同一段字节。
     **签名 manifest 拒绝带小数秒的时间**（否则规范化要么丢精度要么不确定），见 §7 错误表。
7. **未知字段一律拒绝整份 manifest**（`ErrMalformed`）。顶层只认
   `schema`、`version`、`endpoints`、`valid_from`、`valid_until`、`signing_key_id`、`signature`，
   每个 endpoint 只认 `host`、`port`、`pins`、`session_pins`；其余任何键（含大小写不同的同名键、
   拼错的可选字段）都让整份 manifest 不可用。字段表是封闭的，加字段就是改契约。

   **这与 `docs/endpoint-config.md` §2.1 的「未知字段忽略」是相反的口径，冲突点是真实的**：
   那份文档描述的是**会被覆盖、会被用户改**的普通配置（用户层、命令行），宽松解析让
   新版运维工具写出的文件在旧客户端上仍然可用；本文描述的是**要被信任**的那一份，宽松解析
   在这里是漏洞。

   选「拒绝」而不是「忽略」的三条理由：

   - **它把一条口头规则变成可执行检查。** 「任何能改变信任判定的新字段都必须升 `schema`」
     靠人记是记不住的；未知字段直接拒，字段表就在实现里，评审与单测都能判定。
   - **客户端无法区分「未来的合法字段」和「攻击者塞的字段」。** 文件可写的人可以任意加键；
     忽略它意味着未签名的内容进了文档，只是恰好没人读。
   - **代价为零。** v1 manifest 只随包内置或由运维显式下发，本来就与客户端版本绑定；
     「加法式演进」在这里没有需要换取的东西。展示性元数据不要塞进 manifest——
     要被信任的东西必须被签名，被签名的东西就该被判定。

   由此的推论：**`schema` 版本就是字段表版本**。客户端只认 `schema == 1`，
   遇到 2 直接拒绝（而不是按 1 的字段表尽力解析），因为「同一个 schema 号下字段表不同」
   会让同一份字节在两端得到不同的信任判定。

### 2.2 为什么不做「去 signature 字段后的原文」

「把原文里的 signature 去掉再签」看起来更简单，但它把**书写细节**带进了契约：
同一份内容用 `jq` 重新格式化一次就验不过，运维会以为是密钥问题；不同语言的 JSON 序列化
（键顺序、`\uXXXX`、浮点写法）几乎必然不同。规范化让「内容」和「字节」解耦，
代价是 §2.1 那七条必须在三端逐字实现——这是可以单测的东西，而「各端 JSON 序列化恰好一致」
不是。

### 2.3 重复键必须拒绝

JSON 允许同名键出现多次，Go 的 `encoding/json` 会静默取最后一个。攻击者可以用
`{"version":20261126, ... "version":1}` 让「验签时看到的」与「解析后生效的」不是同一个值。
因此**任何一层对象出现重复键，整份 manifest 拒绝**（`ErrMalformed`），不做「以最后一次为准」。
这条对三端都成立：Kotlin 的 `JSONObject` 与 Dart 的 `jsonDecode` 同样会静默覆盖最后一个。

## 3. 内置多公钥

- 客户端**内置一张表**：`key_id → P-256 公钥`，**上限 4 把**（`MaxManifestKeys = 4`，
  与 `secure.MaxPins = 4` 同一思路：轮换要新老并存，4 能容纳 A→B→C 的过渡期）。
- 表内 `key_id` 必须唯一；重复 id 是配置错误，启动即失败（否则「到底是哪把钥匙」在人眼里就说不清）。
- **不联网取公钥**。v1 的 manifest 只随包内置或由运维显式下发到本地，公钥只随客户端版本更新
  （§9：引导悖论）。

## 4. 作废列表与最低可接受版本

客户端除公钥表外还内置一张**作废表**：

```
revoked_from: { "<key_id>": <manifest version> }
```

判定：`manifest.version >= revoked_from[manifest.signing_key_id]` → **拒绝**（`ErrKeyRevoked`），
**即使签名本身完全有效**。

语义边界要说清：

- 作废是**按版本**的，不是按时间：`{"nycd-manifest-2025a": 20261201}` 的意思是
  「从内容版本 20261201 起，不再接受 2025a 签的 manifest」。
- **低于该版本的旧 manifest 仍可验签通过**。这是刻意的：客户端升级后要能用它手里那份
  「上次已验证的副本」继续启动（§8），而不是在升级瞬间失去可用配置。
- 但「旧版本仍可验签」不等于「允许回退」：客户端还维护一条**最低可接受版本**——
  上次成功验签的 manifest 的 `version`。低于它的一律拒绝（`ErrRollback`，§8.2）。
  两条一起才闭合：作废键签的新 manifest 被 §4 拒，作废键签的旧 manifest 被 §8.2 的版本闸拒。

为什么需要 `ErrRollback`：`docs/endpoint-config.md` §7 把「`version` 回滚保护」列为 W1.3 之后的事；
实际上**没有回滚保护，作废表就形同虚设**（攻击者只要拿一份作废键签过的旧 manifest 重放）。
所以本轮把回滚保护做在**验签读盘层**（`pinmanifest.Store`），而不是做进 `endpointconfig` 的解析语义里：
解析层回答「这份文档合不合法」，读盘层回答「这份文档比我已经接受的那份新吗」。

## 5. 算法选择：ECDSA P-256 + SHA-256

备选是 Ed25519。选 P-256 的三条理由，按权重排：

1. **三端可得性**。Android 的 `minSdk = 24`（`apps/android/app/build.gradle.kts:17`），
   平台 `KeyFactory`/`Signature` 对 Ed25519 的支持从 API 33 起才有；P-256 的
   `Signature.getInstance("SHA256withECDSA")` 从 API 1 就在。Ed25519 在 API 24 上要么引第三方库
   （`BouncyCastle`/`Tink`，违反「不许新增第三方加密库」），要么手写点运算（违反「不许手写密码学」）。
   而 P-256 在每个目标平台上都是**标准库或系统 API**：
   | 平台 | P-256 验签 | 来源 |
   |---|---|---|
   | Go（服务端/工具/验收） | `crypto/ecdsa.VerifyASN1` | 标准库 |
   | Android（Kotlin，API 24+） | `java.security.Signature("SHA256withECDSA")` | 系统 |
   | Windows 原生（C++/CNG） | `BCryptVerifySignature` + `BCRYPT_ECDSA_P256_ALGORITHM` | 系统 |
   | Linux 原生 / mbedTLS（W3.6） | `mbedtls_ecdsa_verify` | 现有依赖 |
   | Dart（Flutter） | 标准库没有 ECDSA/Ed25519 任一实现 | **走 FFI 到原生，见 §5 末**
2. **与现有代码同一族**。仓库现有全部非对称材料都是 P-256：`server/signaling/internal/secure/devcert/devcert.go:120`
   （CA 与叶子都用 `elliptic.P256()`）、`internal/identity` 的 91 字节 SPKI。再引入一族曲线，
   等于给「证书链、pin、manifest」三件事各配一套参数与测试。
3. **签名格式三端原生**：DER `ECDSA-Sig-Value` 是 JCA / CNG / mbedTLS / Go 的共同输出格式；
   Ed25519 虽然更简单（固定 64 字节），但它换来的简洁性在 Android 24 上兑现不了。

代价，如实记：

- **签名不可复现**。ECDSA 每次签名的 `r` 取自新鲜随机数（Go 的 `SignASN1` 混合了随机熵），
  所以「同一份内容签两次得到两段相同字节」**不成立**，也不该被当成需求——离线签发一次、
  备份一次签名字节就够了。可复现的是**被签名的字节**（§2.1），以及「任意一段对 canonical bytes
  有效的签名，对任意书写形式的同一份内容都验得过」，验收测的正是这两条。
- **需要拒绝高 S**（§1.2），多一条编码规则。这条不能在各端"顺手"实现：
  实测 **Windows 的 `BCryptVerifySignature` 自己接受高 S**（`(r, s)` 与 `(r, n-s)` 都成立），
  所以低 S 由我们封装的入口在调用 CNG **之前**判掉；用例同时打印两侧结论
  （`native/win_media/tests/ecdsa_verify_test.cpp`，当前实测
  `cng_high_s=accept gate_high_s=reject`）。CNG 的实现哪天变了，这个用例会立刻红。
- **Dart 侧没有标准库实现**：Flutter 桌面端的验签走 FFI 到原生层。**原生原语已落地**
  （ABI v1.11 的 `nycdesk_verify_ecdsa_p256`，契约见 `docs/desktop-ffi-v1.md` §3.6：
  只做数学与编码规则，选公钥/作废/时间窗全在 Dart）。
  Dart 侧的接线（调用点 + 老 DLL 缺符号时**显式报「本机无法验签」并按无 manifest 降级**）
  属于 W1.5，本轮不做（§10）。契约按「能被 P-256 验签器实现」来写，向量文件给了逐字节对拍目标。

**不手写密码学**：本包只用 `crypto/ecdsa`、`crypto/sha256`、`crypto/x509`、`encoding/asn1`。

## 6. 验签流程（三端同一套判定）

```
verify(doc_bytes, keys, now):
  1. 结构校验（docs/endpoint-config.md §2 全部规则）+ 重复键检查       → ErrMalformed
  2. signing_key_id / signature 缺任意一个                            → ErrUnsigned
  3. canonical = DOMAIN || canonicalise(doc)                          → ErrMalformed（时间带小数秒等）
  4. key = keys[signing_key_id]                                       → ErrUnknownKey
  5. revoked_from[key] 存在且 version >= revoked_from[key]             → ErrKeyRevoked
  6. signature = DER(hex)；低 S；ecdsa_verify(sha256(canonical), r, s)  → ErrBadSignature
  7. now 落在 [valid_from, valid_until) 之外                           → ErrWindow
  8. 通过 → 返回配置
```

判定顺序是**安全优先**的：结构→签名→时间。反过来（先判过期再验签）会让「攻击者塞一份
过期但没签名的文档」与「运维下发了一份过期但有签名的文档」在日志里长得一样。

## 7. 拒绝原因口径

| 场景 | 判定 | 哨兵错误（Go） |
|---|---|---|
| JSON 坏 / 重复键 / **未知字段** / 字段非法 / 带小数秒 | 拒绝 | `ErrMalformed` |
| 没有 `signing_key_id` 或 `signature` | 拒绝 | `ErrUnsigned` |
| `signing_key_id` 不在内置表 | 拒绝 | `ErrUnknownKey` |
| key 已作废（版本达线） | 拒绝（签名有效也拒） | `ErrKeyRevoked` |
| 签名被改 / 内容被改 / 高 S / DER 非法 | 拒绝 | `ErrBadSignature` |
| `valid_until` 已过 或 未到 `valid_from` | 拒绝 | `ErrWindow` |
| 低于上次已验证的版本 | 拒绝（读盘层） | `ErrRollback` |
| 回退链上一份可用副本都没有 | 拒绝 | `ErrNoVerifiedManifest` |

三端文案可以不同，**判定与分类必须逐条一致**：界面/日志必须能区分「签名不对」与「过期」
与「没有可用配置」——三者在运维眼里都是"连不上"，处置动作完全不同。

## 8. 回退语义

### 8.1 三级来源不变，但「可信」只有一条路

`docs/endpoint-config.md` §4 的三级来源（内置默认 < 本地文件 < 用户填写）讲的是**地址从哪来**；
本文讲的是**哪些字节可信**。两者在客户端接线（W1.5）时这样组合：

```
candidate = <运维下发/内置的 manifest 字节>          # 用户层只覆盖 host/port，不参与 manifest
loaded    = Store.Load(candidate)                    # 本文的读盘层
```

### 8.2 回退顺序

```
Load(candidate):
  lastGood = 读上次已验证副本（若存在，先验签；验签不过 → 当作不可用，但**文件保留**作证据）
  floor    = lastGood.version（没有则 0）

  if candidate 验签通过:
      if candidate.version < floor → 拒绝（ErrRollback），继续走回退
      else → 写盘（原子替换，0600）并返回 candidate        # source = candidate

  if lastGood 验签通过 → 返回 lastGood                      # source = lastgood，并带上 candidate 被拒的原因
  if bundled 验签通过  → 返回 bundled                       # source = bundled
  → ErrNoVerifiedManifest（聚合三处原因）
```

**已知缺口（2026-12-19 人审 F6 拍板暂缓，单独批次处理）**：回退顺序把「上次已验证副本」
排在「随包内置 manifest」之前，因此**换 CA 重签只随包发版**时，已经有 last-good 的机器
不会采用新的 bundled——它会继续用旧副本，直到运维下发候选 manifest（或副本被清掉）。
正确口径应是「按 version 取高」（两份都验过签名，取较新的那份），本批次不改；在那之前
换 pin 的发布必须同时下发候选 `endpoint.json`，不能只靠随包 asset。

**绝对不允许的三种"兜底"**（硬规则，评审以此为准）：

1. **不回退到 devcert / 内置 dev pin**：验签失败说明信任集本身可疑，此时接哪台服务器都可能是在跟攻击者握手；
   正确行为是「用上一次已验证的那份」或「明确报错」。
2. **不回退到"无校验"**（不验签、跳过 pin、`InsecureSkipVerify`）：一个签名错误的 manifest 与
   一份没签名的配置在安全上是同一件事。
3. **不回退到用户界面填写的地址 + manifest 里的 pin 混搭**：用户层只覆盖 host/port，
   pin 永远来自当前生效的那份已验证 manifest（§4.2 的既有语义）。

### 8.3 为什么失败后不删掉坏文件

`Store` 在「候选被拒」时**不删除**候选文件，也不删除「上次已验证副本」：
前者是事件证据（可能是攻击，也可能是运维手滑），后者是回退源。
唯一会覆盖副本的时机是「新的候选通过了验签且版本不低」。

### 8.4 「上次已验证副本」放在哪

与配置文件同目录的 `endpoint.last-good.json`（Windows 是 `%PROGRAMDATA%\nycdesk\`，
Android 是 `filesDir`）。写入用「临时文件 + rename」，权限 0600：
半写状态比没有更危险——它会让客户端以「副本损坏」为由拒绝启动，而真相是磁盘写失败。
Windows 上 `chmod` 只影响只读位，实际保护靠 `%PROGRAMDATA%` 的 ACL 与管理员权限
（这条与 `docs/endpoint-config.md` §7 的口径一致）。

## 9. 密钥生命周期（v1 范围）

| 事项 | v1 怎么做 |
|---|---|
| 私钥位置 | **离线**签发机；本仓库只有测试用的、运行时生成的临时密钥，私钥不落盘、不入库、不进日志 |
| 轮换 | 新 key_id 进下一版客户端的公钥表；旧 key 的 `revoked_from` 写进同一张表。
轮换窗口内「两把都算合法、但作废线之前的版本只认旧 key」 |
| 泄露响应 | ① 发版把泄露 key 的 `revoked_from` 定为**当前已发布版本**（让所有在用的新 manifest 立刻被拒）；
② 客户端回退到「上次已验证副本」（它的版本低于作废线，仍算合法），不至于全网失联；
③ 与中间 CA 泄露的处置分开走（两者信任根不同） |
| manifest 分发 | **只随包内置或运维显式下发**，v1 不做网络更新：客户端还没有可信通道时从网络拉 manifest，
就得先信任那条通道，那是循环论证（`DOC/plan/NYCDesk-生产化融合计划-2026-11-26.md` §1.2 改动二） |

**测试密钥**：Go 测试里用 `ecdsa.GenerateKey(elliptic.P256(), rand.Reader)` 现场生成，
私钥只存在于该进程内存；`cmd/manifesttool gen-key` 用于运维/联调时的临时密钥，写 0600 PEM 并打印
公钥指纹前 8 字节。仓库里唯一的静态材料是 §11 的**签名向量**：只含公钥、签名字节与内容，
不含任何私钥。

## 10. 三端接线（W1.5 已落地）

> W1.3 留下三条留白（三端接线、`pin_store` 接线、`ResolveAt` 的返回值改造）已在 W1.5 完成，
> 原来的"本轮不做"清单因此在这里改写成本节的实现口径。仍未做的是网络更新 manifest（§9）
> 与桌面端 GUI 级真机验收（§10.6）。

### 10.0 与 `endpointconfig.ResolveAt` 的分工

地址（host/port）仍由 `endpointconfig.ResolveAt` / `endpoint_config.dart` / `EndpointConfig.resolve`
按「内置默认 < 本地配置 < 用户填写」取；**身份（pins / session_pins）只来自本节这套验签**。
两件事在同一份文档里，但**不是同一层判定**：地址可以宽松（用户能改），身份不行（必须被签名）。
接线点是 `manifesttrust.Resolve`（Go）/ `ManifestTrust.resolve`（Kotlin）/
`resolveTrust`（Dart），它们返回的 pins 覆盖解析层给出的值。

### 10.1 实现位置与"一个判定、四份代码"

| 端 | 验签/取值实现 | 验签数学 | 信任公钥表（唯一锚点） |
|---|---|---|---|
| Go（工具链/运维） | `server/signaling/internal/manifesttrust/` | `crypto/ecdsa` | `manifesttrust.BuiltinKeys()`（当前 `nycd-prod-2026b`，见 §10.5） |
| Android | `apps/android/.../net/ManifestTrust.kt` | `Signature("SHA256withECDSA")` | `net/TrustKeys.kt` |
| Flutter 桌面 | `apps/desktop_ui/lib/src/trust/manifest_trust.dart` | FFI → 原生 CNG（v1.11） | `lib/src/trust/trust_keys.dart` |

四份代码由**同一组夹具**对齐，而不是靠评审对齐：

- 规范化字节：三端都拿 `server/signaling/internal/pinmanifest/testdata/vector-*.json`
  的 `signing_scope_utf8` 逐字节比对（Kotlin `ManifestTrustTest`、Dart `manifest_trust_test.dart`）；
- 真实验签：Go 有端到端用例（`internal/manifesttrust/e2e_test.go`，真跑 TLS 1.3 握手），
  Dart 侧有"需要 DLL"的对拍用例（`NYCDESK_FFI_DLL` 指向已构建的 `nycdesk_ffi.dll`），
  Kotlin 侧用 JVM 现生成的 P-256 密钥现签现验；
- 判定分类：三端用**同名的失败枚举**（`malformed / unsigned / unknownKey / keyRevoked /
  badSignature / window / rollback / noVerifiedManifest / noKeyring`），单测逐条断言。

### 10.2 取值顺序（三端同一套）

```
resolve(now):
  candidate = 读运维下发的 manifest（文件不存在 = 这一层没下发）
  验 candidate → 成功就用它（version 不得低于副本），日志打 key_id 与 pin_source
  副本验签通过 → 用它
  devtrust=on 且 candidate 与副本都不存在 → 用未签名开发值
  随包内置 manifest 验签通过 → 用它
  → 失败（聚合三处原因）
```

排版的刻意之处：
1. **"验签失败"与"没有下发"必须是两种结局**。候选或副本存在但验不过时不退回开发值——
   那等于把一次安全失败洗成"能连"；只有"什么都没下发"才是开发场景。
2. **devtrust 与"有没有随包 asset"解耦**：三端现在都带 asset，把 devtrust 绑在
   `bundled == null` 上会让它在带 asset 的构建里永远不可达（2026-12-19 人审 F1）。
   它仍然排在副本之后：已经有 last-good 的机器不该被开发身份顶掉。

### 10.3 开发模式（devtrust）：生产里不存在，而不是运行期关掉

| 端 | 开发身份常量所在文件 | 生产如何排除 | 显式开关 |
|---|---|---|---|
| Android | `app/src/debug/java/.../net/DevTrust.kt` | **源集**：release 用 `src/release/.../DevTrust.kt`，里面没有常量、`enabled()` 恒 false | `nycdesk.devtrust=on`（系统属性） |
| Flutter 桌面 | `lib/src/trust/dev_trust.dart` | `kReleaseMode` 编译期常量（`dart.vm.product`），release 里**硬关闭**（运行期恒 false；常量是否被 AOT 消除未实测，如实记） | `NYCDESK_DEVTRUST=on` 或 `--dart-define=NYCDESK_DEVTRUST=on` |
| Go 工具链 | `cmd/signtool/devflags_dev.go`（`//go:build dev`） | **build tag**：默认构建里 `--dev-trust` / `--manifest-keys` 两个开关根本不存在（`flag` 直接报未知开关） | `--dev-trust` |

三处的共同点是"生产里不可达且默认关"，区别在排除强度（Android/Go 是源码级不存在，
桌面是编译期常量硬关闭）：
运行期判据（环境变量、日期、构建号）一旦被改错就是生产事故，而源集/build tag/编译期常量
是编译器层面的事实。真的走了开发信任值时，三端都必须打印 `devtrust=on` 与原因。

### 10.4 `pin_store` 与 manifest 的关系（本次定论）

`native/common/src/crypto/pin_store.cpp` 是 P1-4 落地的本地记录（一行 64 位 hex）。
它与 manifest 的关系写死在 `native/common/src/crypto/session_pin.{hpp,cpp}`：

> **manifest 是唯一权威。`pin_store` 只在 manifest 没有给值时提供本机记录，
> 且一旦 manifest 有值，记录不参与任何判定（冲突只作日志证据）。**

具体三条：

1. manifest 的 `session_pins` 非空 → 用它握手；本机记录即使不同也不覆盖、不否决。
   记录不同这件事必须打日志（它意味着这台机器曾与另一张证书说过话）。
2. manifest 没给 → 读本机记录；有记录就用它。
3. manifest 没给且没有记录 → **明确失败**（`Status::NotFound`），
   不"猜一个"、也不"先连上再记"。

第 3 条是与"经典 TOFU"的分界：经典 TOFU 的首次连接是**零防护**的（先接受、后记录），
而本仓库的规则是"宁可连不上"。记录只能通过显式登记产生：
`nycdesk_client --session-pin-store <file> --enroll-session-pin <64 hex>`
（已有记录只比对、绝不覆盖；登记另一个值会被拒绝并要求先删文件）。

为什么不让记录压过 manifest：运维在 manifest 里换了 `session_pins` 时，
本机旧记录会形成"永久连不上"（现象是 `TLS_PIN_MISMATCH`，而运维看着自己刚下发的值无从解释）；
更糟的是，manifest 被签名保护而记录没有，让记录有否决权等于把 pin 的强度降级成本机文件权限。

### 10.5 生产公钥表已就位（2026-12-19 第二次签发）

三端的信任公钥表都填了同一把生产 key：`nycd-prod-2026b`（P-256，SPKI 91 字节，
公钥指纹 `4f897f560fb8bba4`，公钥与签名产物在仓库 `pki/`）。对应 manifest 是
`pki/manifest.json`（version 20261219，端点 `100.27.204.28:8443`，钉签发 CA 的 pin）。

为什么换了一次 key：上一把 `nycd-prod-2026a` 的私钥已在开发机上丢失，无法再签发任何文档。
它**没有**留在作废表里，而是直接从三端的公钥表删除——作废表只对"本版本仍然信任、但新文档不许接受"
的 key 有意义；一把既签不出新文档、也验证不了任何未来的公钥，留在表里只会多一条没人能轮换的信任路径。
已发布的老客户端不受这次轮换影响，但**两端的形态不同**：Android 老版本带着旧 key 与旧的内置
manifest（继续用旧身份）；桌面老版本的公钥表本来就是空的（它一直在红字 + TOFU 状态），
换不换 key 都不改变它的行为。

内置 manifest 的消费方（三份必须逐字节相同，各有测试钉住）：

| 端 | 文件 | 要填/维护的符号 |
| --- | --- | --- |
| Go | `server/signaling/internal/manifesttrust/keys.go` | `productionKeys()`（`key_id` + SPKI）、`productionRevoked()`（当前为空） |
| Android | `apps/android/app/src/main/java/com/nycdesk/app/net/TrustKeys.kt` + `app/src/main/assets/endpoint.manifest.json` | `PRODUCTION_KEYS`、`PRODUCTION_REVOKED` |
| 桌面 | `apps/desktop_ui/lib/src/trust/trust_keys.dart` + `assets/manifest/endpoint.manifest.json` | `kProductionKeys`、`kProductionRevoked` |

三端各自的"内置公钥能验通仓库产物"用例：

- Go `manifesttrust.TestBuiltinKeysVerifyPublishedManifest`（含"篡改签名必须报 `ErrBadSignature`"反例）；
- Android `BundledManifestTest`（asset 与 `pki/manifest.json` 逐字节相同）；
- 桌面 `bundled_manifest_test.dart`（同上；真实签名数学在设了 `NYCDESK_FFI_DLL` 时一并跑）。

空表（`Len() == 0`）的语义仍然是「本构建不接受任何签名 manifest」，界面按 `noKeyring` 明确报错——
这条分支现在在生产构建里不可达，但代码与用例保留：它是"有人把表删空"时的唯一回归网。

生产 pin 走的是运维下发的配置（`%PROGRAMDATA%/nycdesk/endpoint.json` / Android `filesDir/endpoint.json`），
桌面端另有一份随包内置的 manifest（`assets/manifest/endpoint.manifest.json`），所以新装客户端
第一次打开就有可信身份，而不是先红一条「没有可信的下发身份」再等人放文件。
`docs/endpoint-config.md` §4.4 里那条"内置 pin 能连上开发服务端"的过渡态已经删除；
把它加回来的人会被 §10.7 的门禁拦住。

### 10.6 本轮仍不做

- **网络更新 manifest**：v1 不上（§9）。
- **桌面端真实 TLS 连接的 GUI 级验收**：桌面端的会话 TLS 由原生 DLL 完成
  （`nycdesk_connect_persistent_tls`），本轮的证据到"manifest → pins → 交给 DLL"为止；
  DLL 侧的 TLS+pin 行为由 ctest 覆盖（`native/win_media/tests`）。
- **Android 真机联调**：JVM 单测覆盖了验签判定与 pin 锚定的 TrustManager，
  但没有设备可用，真机连接记 `DEFERRED`（原因：本机无 Android 设备/模拟器）。

### 10.7 源码扫描（已是 CI 门禁 `trustpin`）

生产代码里不允许出现"可信身份"的硬编码值。这条不变量由门禁守着，不靠人记：

```bash
python tools/ci/trust_pin_check.py               # 单独跑：PASS trustpin files=N violations=0
python tools/ci/trust_pin_check.py --selftest    # 5 个违规夹具 + 排除规则自检
python tools/ci/runall.py                        # 全部门禁一起跑（本门禁在 secret 之后、metrics 之前）
```

**为什么要做成门禁**：W1.5 把 pin 搬进签名 manifest 之后，"源码里没有部署 pin"就成了一条
**没人守着**的不变量。今天删干净了，三个月后有人为了现场问题把一个 pin 写回常量，
测试全绿、评审也可能放过——因为那段代码"看起来只是兜底"。而它一旦存在，
攻击者不需要中间 CA 私钥，只要让客户端走到那个常量，pin 校验的意义就没了。
理由和日志泄漏门禁同一条：**只在故障当天才失效的规则，必须往前挪到 CI。**

扫描口径（唯一来源是 `tools/ci/rules.toml [trustpin]`）：

- **范围**：三端生产源码白名单——`apps/android/app/src/{main,release}`、`apps/desktop_ui/lib`、
  `native`、`server/signaling/{internal,cmd}`；后缀 `.kt/.dart/.go/.cpp/.hpp/.h/.cc`。
- **命中三类**：64 位 hex 字面量（pin 的形态）；内嵌 X.509（PEM 头，或 `MII` 开头的 base64
  **跨行拼接**——`TlsPin.kt` 旧代码就是按 64 字符断行拼的，只看单行会漏）；
  被禁常量名（`DEFAULT_PIN_HEX` / `CA_DER_BASE64` / `BUILTIN_PIN_HEX` / `kBundledPin`），
  因为改名是最容易想到、也最容易在评审里浮过的绕过。
- **注释不算，字符串算**：注释里提 pin 不是危险，能被执行到的常量才是。所以这里自带一个
  只抹注释的扫描器——不能复用 `dupcheck.strip_noise`（它连字符串内容一起抹，
  会得到"字符串里的 pin 全看不见"的假绿）。
- **排除**：开发专用文件（`dev_trust*.dart` / `devflags_dev*.go` / `**/src/debug/**`）按**路径**放行，
  因为三端都做到了生产不可达（build tag / debug 源集 / `kReleaseMode` 常量）；测试夹具与生成物排除
  （生成物要改源头，不在这里守）。
- **自检必过两项**：五个违规夹具全 DETECTED（5/5），且把开发专用文件与注释放进临时树后
  **不得误报**——排除规则错一次，门禁就天天红，然后被人关掉。

当前数字（文件数、门禁道数、`--selftest` 计数）看 [`DOC/STATUS.md`](../DOC/STATUS.md) §2——
本节只留机制。历史（2026-11-27，分支 `feat/pki-trust-wiring`）是 `files=235 violations=0`、
`runall.py` 7/7、`--selftest` 36/36，**不要拿它当今天**。变异测试（往
`server/signaling/internal/manifesttrust/keys.go` 塞一条 64 hex 的"兜底 pin"）实测
`FAIL trustpin files=235 violations=1 … keys.go:11`，`git checkout` 后回到 `PASS`；
两次输出都记在 `NYCD-41`（Captain drive 里的报告），并写进了本线程的报告。

本门禁只拦"把可信身份写进源码"，**不判断**运维下发的 manifest 内容是否可信（那是三端验签判定的事），
也不拦文档示例里的 pin 字符串——文档不是可执行路径。

## 11. 跨语言对拍向量

`server/signaling/internal/pinmanifest/testdata/vector-v1.json` 是一份**固定的**验签输入：

```json
{
  "note": "…",
  "key_id": "nycd-test-vector-1",
  "public_key_spki_hex": "…",
  "signing_scope_utf8": "NYCDESK-PIN-MANIFEST-v1\u0000{…canonical…}",
  "manifest": { …整份签名文档… }
}
```

任何一端的验签器都应当：读 `manifest` → 算出与 `signing_scope_utf8` **完全相同的字节** →
用它验 `manifest.signature`。Dart/Kotlin 侧一旦实现，第一条测试就是拿这份文件验签通过；
这也顺带守住「规范化算法在某端被改坏」这类回归（三端各写一遍，必然有人写歪）。
