# protocol/ — 协议单一事实源

本目录是 NYCDesk **唯一的协议定义**。会话消息、信令消息、媒体包头、错误码、两套 profile 参数表都在这里，
Go / C++ / Dart 三语言代码由 `codegen/` 生成。**任何语言里手写的消息结构体、错误码常量、profile 分支都算违规**
（`tools/ci/contract_check.py` 与 `tools/ci/boundary_check.py` 拦截）。

```
protocol/
├─ schema/protocol.toml    # 31 条消息（19 会话 + 12 信令）+ 媒体包头 + 枚举 + 常量
├─ schema/errors.toml      # 17 条错误码（9 原有 + 8 新增）
├─ profiles.toml           # office / cad 各 11 个字段
├─ codegen/                # 生成器（Python 3.13 仅 stdlib）——见 codegen/README.md
└─ gen/manifest.json       # 生成物清单：每文件 sha256 + schema_rev（生成物，勿手改）
```

## 1. 三份事实源的职责

| 文件 | 内容 | 生成物 |
|---|---|---|
| `schema/protocol.toml` | `[meta]`（protocol_version / schema_rev / generator_version）、`[constants]`、`[enums]`、`[struct.*]`、`[session.*]`（id 1–19）、`[signaling.*]`（id 101–112）、`[media.header]` | Go `messages/enums/consts_gen.go`、C++ `protocol_gen.hpp`（纯数据）+ `protocol_codec_gen.hpp`（JSON 编解码，P1-2 起）、Dart `messages_gen.dart` |
| `schema/errors.toml` | `[error.<NAME>]`：id / retryable / added / doc | Go `errors_gen.go`、C++ `errors_gen.hpp`、Dart `errors_gen.dart` |
| `profiles.toml` | `[profile.office]`、`[profile.cad]` 各 11 字段 | C++ `profiles_gen.hpp`、Dart `profiles_gen.dart`、Go `consts_gen.go` 内的 `ProfileParams` 表 |

## 2. 消息清单（43 条，MsgID 全局唯一）

| ns | 消息 | id | direction | 用途 |
|---|---|---|---|---|
| session | `hello` | 1 | both | 握手：版本 / 平台 / 能力位 |
| session | `auth_challenge` | 2 | server→client | 下发 salt / nonce / 迭代次数 |
| session | `auth_response` | 3 | client→server | 回送 PAKE 证明 + 版本 |
| session | `start` | 4 | both | 开始会话：角色 / roles / 生效方向 / 坐标空间 / profile |
| session | `config` | 5 | both | profile 参数下发（分辨率/码率/编码器/输入模式） |
| session | `input` | 6 | both | 输入事件（归一化绝对/相对、按键、滚轮、修饰键） |
| session | `keyframe_request` | 7 | both | 请求关键帧（丢包/回退/重连，带 stream_id） |
| session | `stats` | 8 | both | fps/rtt/frame_gap_p95/ladder_level/misses |
| session | `bye` | 9 | both | 正常结束 |
| session | `error` | 10 | both | 会话内错误（fatal 标记） |
| session | `grant` | 11 | both | 输入注入租约（grant_id / direction_hint / holder / expires_at_ms / revoked） |
| session | `text` | 12 | both | 已上屏文本注入（输入法组合完成后整段发送） |
| session | `input_stats` | 13 | server→client | 注入统计推送（注入失败可观测） |
| session | `input_ack` | 14 | server→client | 回显输入 seq（主控端据此测往返延迟） |
| session | `lock_screen` | 15 | both | 请求对端锁屏（宿主调 `LockWorkStation`；**没有** unlock，解锁只能在被控端本机做） |
| session | `lock_screen_ack` | 16 | both | 锁屏结果（ok / 错误码 / `GetLastError`） |
| session | `privacy_screen` | 17 | both | 显示/撤掉被控端隐私遮罩（`enabled`） |
| session | `privacy_screen_ack` | 18 | both | 遮罩实际状态 + `capture_excluded`（false = 降级，远端也会黑） |
| session | `lock_state` | 19 | server_to_client | 被控端的会话锁状态推送（`Locked`/`Unlocked`）：客户端据此复原「已锁屏」，**不许**用出帧推断 |
| session | `file_offer` | 26 | both | 发起文件传输：transfer_id / direction / name / size / sha256 / resume_from |
| session | `file_accept` | 27 | both | 接收端同意并给出窗口信用（resume_from + window_bytes）；`window_bytes = 0` = 已校验落盘 |
| session | `file_reject` | 28 | both | 拒绝传输：reason ∈ NoSpace / Denied / Busy / TooLarge / Unsupported |
| session | `file_chunk` | 29 | both | 一块数据（≤64 KB，base64）：offset / data / crc32c |
| session | `file_done` | 30 | both | 发送完毕：size / sha256 / ok；接收端据此校验并原子改名 |
| session | `file_cancel` | 31 | both | 任一端中止；接收端删除 `.part`（reason 仅日志用途） |
| signaling | `register` | 101 | client→server | 注册设备 + 公钥 + 候选，返回一次性配对码 |
| signaling | `lookup` | 102 | client→server | 凭 6 位配对码查设备（一次性，10 分钟过期） |
| signaling | `connect` | 103 | both | 建会话（分配 session_id） |
| signaling | `candidate` | 104 | both | 双向候选交换 |
| signaling | `relay` | 105 | both | 中继授权：申请只带 `session_id`，服务器填满 addr/port/token 后推给两端（TURN 外置，P2 启用） |
| signaling | `ping` | 106 | both | 心跳（3s × 3 缺失判超时） |
| signaling | `error` | 107 | server→client | 信令错误（含 RATE_LIMITED 的 retry_after_ms） |
| signaling | `register_reply` | 108 | server→client | 注册应答：设备 id + 一次性配对码 |
| signaling | `lookup_reply` | 109 | server→client | 查询应答：目标设备与候选 |
| signaling | `connect_reply` | 110 | server→client | 建会话应答：session_id / 角色 |
| signaling | `candidate_reply` | 111 | server→client | 候选交换应答 |
| signaling | `ping_reply` | 112 | server→client | 心跳应答 |

**命名规则**：`session.error` → `Error`（Dart 为避开 `dart:core.Error` 用 `ProtocolError`），
`signaling.error` → `SignalingError`；常量名 `MsgHello` / `MsgSignalingError`。两个命名空间共享同一 `MsgID` 空间，
必须靠前缀区分。

### 2.1 `pub_key` 的线上格式（P2.1 起有真值）

`register.pub_key` 与 `connect.pub_key` 携带的是**同一份字节**：DER 编码的 X.509 SubjectPublicKeyInfo（SPKI），
内含 P-256 公钥；JSON 上是 base64（Go `[]byte` 的默认编码，三端 JSON 库都一致）。

| 端 | 私钥存放 | 产生方式 | 长度 |
|---|---|---|---|
| Windows | CNG **持久密钥容器**（`MS_KEY_STORAGE_PROVIDER`，每用户密钥库），导出策略 `NCRYPT_EXPORT_POLICY_PROPERTY = 0` ⇒ 私钥不可导出 | `NCryptCreatePersistedKey(NCRYPT_ECDSA_P256_ALGORITHM)` → `NCryptExportKey(BCRYPT_ECCPUBLIC_BLOB)`（`04‖X‖Y`）→ `CryptEncodeObjectEx(X509_PUBLIC_KEY_INFO)` | 91 字节（`30 59 …`） |
| Android | `AndroidKeyStore`（永不出 Keystore/TEE） | `KeyPairGenerator("EC","AndroidKeyStore")` → `getCertificate(alias).publicKey.encoded` | 91 字节 |

容器名由身份目录派生（`NYCDesk.DeviceIdentity.<sha256(路径)[:16]>`），因此"同一目录 = 同一身份"跨进程稳定，
而换一个身份目录就是另一台设备（单测与联调据此隔离，不需要额外的环境变量）。

- **指纹口径**：`SHA-256(SPKI)`，小写 hex；日志、报告、界面只打印**前 8 字节**（16 个 hex 字符）。
- **`device_id` 由指纹派生**：`nycdesk-host-<指纹前 16 hex>` / `nycdesk-viewer-<指纹前 16 hex>`。
  schema 里 `device_id` 的 doc 本来就是「设备稳定标识」，而旧实现用的是 `steady_clock` 计数（每次运行都是新设备），
  那样绑定活不过一次重启，等于没有身份。
- **为什么不自造容器**（例如「魔数 + 长度 + X‖Y」）：两端都有 OS 原生的 SPI 输出，服务端和测试直接用
  `x509.ParsePKIXPublicKey` 就能验证它是真公钥。实测 Windows 产出的这 91 字节被 Go 解成 `P-256`，
  且 `MarshalPKIXPublicKey` 回编码逐字节相同（fixpoint）。
- **服务端不解释公钥内容**，只做逐字节比对，且**只约束请求方**：`connect` 携带的公钥必须等于
  *这条连接上* register 过的公钥。被控端公钥只是随 `lookup_reply.device.pub_key` 送到主控端，
  当前没有任何一端校验它（`pin_store` 是 TLS 层 SPKI pin，不是设备身份）。
- **绑定窗口 = 设备注册记录的生命周期**（心跳 3s × 缺 3 次 ≈ 9s 无心跳即被 `sweepLocked` 删除）。
  也就是说"TOFU"目前是**连接内**自洽，不是**跨会话**记忆：换一把密钥、隔天再来，服务端没有旧记录可比。
  这是本版已知的最大缺口，见 §7。

## 3. 媒体包头（20 字节，小端序，offset 连续无洞）

| offset | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0 | `version` | u8 | 包头版本（1） |
| 1 | `kind` | u8 | 0=Video 1=Audio 2=Control（`MediaKind`） |
| 2 | `flags` | u16 | bit0 Keyframe / bit1 EndOfFrame / bit2 Fec / bit3 Encrypted（`MediaFlags`） |
| 4 | `frame_id` | u32 | 帧序号（单调递增） |
| 8 | `frag_index` | u16 | 分片下标（从 0 开始） |
| 10 | `frag_total` | u16 | 该帧分片总数 |
| 12 | `timestamp_ms` | u32 | 采集时间戳（单调时钟毫秒） |
| 16 | `stream_id` | u8 | 媒体流标识（多路流区分，0 = 默认流） |
| 17 | `reserved` | u8 | 保留字节，写入必须为 0 |
| 18 | `display_id` | u16 | 显示器 ID（与 `start.display_id` 对齐，0 = 主屏） |

校验：`validate()` 强制 offset 从 0 连续、无重叠、累计字节数 = `[media.header].size` = `constants.media_header_size`。
C++ 侧另有编译期兜底 `static_assert(sizeof(MediaHeader) == kMediaHeaderSize)`；Go/C++/Dart 都提供显式小端的
`Pack/Unpack`（越界返回 false / null，不 panic）。

## 4. 错误码（18 条）

原有 9 条：`AUTH_FAILED` `DEVICE_OFFLINE` `BUSY` `TIMEOUT` `CAPTURE_FAILED` `CODEC_UNSUPPORTED`
`NETWORK_UNREACHABLE` `RELAY_REQUIRED` `INTERNAL`。

**新增 9 条**（`added = true`，开发文档错误码表未覆盖）：
`VERSION_UNSUPPORTED`（版本协商）、`PAIR_CODE_INVALID`（配对码无效/已用）、`PAIR_CODE_EXPIRED`（配对码过期）、
`RATE_LIMITED`（按 IP 失败次数限流）；
`ROLE_CONFLICT`（14，角色冲突）、`GRANT_DENIED`（15，租约被占）、`CAPABILITY_UNSUPPORTED`（16，能力前缀未知/缺失）、
`LEASE_EXPIRED`（17，租约过期）；
`IDENTITY_CHANGED`（18，schema_rev 9，设备身份已变更：公钥与首次信任记录不一致）。

`IDENTITY_CHANGED` 为什么必须是一等错误码而不是 `AUTH_FAILED` 文案里的标记：两种失败的正确处置
正好相反 —— 凭据错可以重试，身份变了只能由运维显式重置身份记录后重新配对。机器分支不能靠字符串匹配。

## 5. profile 参数表（单客户端双 profile）

| 字段 | office | cad | 说明 |
|---|---|---|---|
| `max_width` / `max_height` | 1920 / 1080 | 1920 / 1080 | P0 口径两 profile 都是 1080p |
| `fps` | 30 | 30 | |
| `bitrate_kbps` | 8000 | 12000 | |
| `codec_pref[]` | `["h264","h265"]` | `["h265","h264"]` | |
| `chroma` | `Yuv420` | `Yuv444` | CAD 4:4:4 为**请求值**，硬件不足按降级链回落 |
| `input_mode` | `Absolute` | `Relative` | CAD 用相对鼠标（SolidWorks 旋转/缩放） |
| `capture_default` | `wgc_display` | `wgc_display` | 默认全桌面捕获 |
| `use_udp` | true | true | |
| `keyframe_interval` | 60 | 30 | |
| `req_keyframe_on_gap` | true | true | 帧间隔超阈值立即请求关键帧 |

**纪律**：这是配置数据，不是代码分支。Session 启动时（或用户手动切换 profile 时）读**一次**参数表注入
`MediaConfig`；禁止 `if (cadMode)`，禁止按进程名自动识别 SolidWorks。

## 5.1 文件互传（schema_rev 21，id 131–136）

**为什么是第六条逻辑通道**：文件字节与输入/视频共用同一条 TLS/TCP 流，发送端必须能按
`Input.reliable > File > Video` 排序（见 `docs/session-channels.md` §6）。塞进 `session.text`
或视频分片都做不到这件事：前者的载荷语义不对，后者允许丢包且按帧重组。

**id 是分支内相对编号**：本分支的文件族取 26–31（保证本分支 session id 连续 1..31，
`gen.py --check` 绿）。并行分支 NYCD-75（摄像头）同样从 26 起，合并时由 Captain 统一平移：
摄像头 26–29，文件平移到 30–35，可视区（schema_rev 22，本分支取 32/33）平移到 36–37。**实现代码不得对具体 id 做假设**——线上消息没有信封，
判别一律走 `protocol_dispatch.hpp` 的键结构判据，而不是数字。

**窗口流控**（没有独立 ack 消息时的口径）：

* `file_accept` 同时承担「开始」与「信用更新」：`resume_from` = 接收端已写到的偏移
  （累计确认），`window_bytes` = 还能再收多少字节；
* 发送端只在 `[resume_from, resume_from + window_bytes)` 内发块；
* 接收端每消费半个窗口重发一次 `file_accept`。100 MB ≈ 400 次信用更新，每次 100 多字节，
  协议开销约 0.05%。
* 最后一条 `file_accept` 是「已收妥」的确认：接收端在 `.part` 通过 sha256 校验并原子改名之后，
  回一条 `resume_from` = 文件大小、`window_bytes` = 0 的 `file_accept`（正常信用窗口恒 ≥ 1，
  所以 0 只能表示这一件事）。发送端收到它才报「已发送」—— `file_done` 只说明字节发出去了，
  不能证明对端收全；少了这一步，接收端校验失败时主控端仍会显示成功。

**完整性**：每块 CRC32C（早失败），整文件 SHA-256（发送端流式计算、接收端收完对
`.part` 流式复算）。两者都在 common 里，且不把整份文件读进内存。

**断点续传**：接收端写 `<目标名>.part`；同名 offer 再来时用 `.part` 的字节数作为
`file_accept.resume_from`，发送端从那里继续。失败/取消删除 `.part`；进程被杀留下的
`.part` 会被下一次同名 offer 续上（进程内状态不持久化，续传依据是磁盘上的半成品）。

**安全边界**：`name` 只允许基名（路径成分、控制字符、Windows 设备名一律拒绝）；落盘目录
由接收端决定，默认 `<用户下载目录>/NYCDesk`；重名走 ` (1)`/` (2)` 后缀，绝不覆盖；收到
的文件**只落盘**，不执行、不打开。宿主默认拒绝接收，必须 `--allow-file-transfer`。

## 6. 改协议的流程（唯一合法路径）

```bash
# 1) 改 TOML（唯一改动点）
vim protocol/schema/protocol.toml
# 2) 生成 + 自检（幂等，二次执行零 diff）
python protocol/codegen/gen.py
python protocol/codegen/gen.py --check
# 3) 契约 + 边界 + 复制 + 指标四道门禁
python tools/ci/runall.py
```

任何一步红都不得进入下一阶段（门禁铁律）。改生成物 = 违约，`gen.py --check` 会直接判红并列出文件名。

## 7. 已知缺口（立了元数据、暂未自动生效）

| 缺口 | 现状 | 兜底位置 |
|---|---|---|
| `signaling.lookup_reply.device` 的结构体级 `required = true` | **文档属性，没有任何门禁约束**：schema 里已标（`protocol.toml` 该字段上方有 `generator TODO` 注释），但 `model.required_fields` 只覆盖 `string / bytes / list / enum`（结构体字段不参与生成校验），`tools/ci/contract_check.py` 也只是把 `required` 读进模型、**不做任何断言**（见该文件 `FieldSpec` 的注释） | `server/signaling/test/e2e/e2e_test.go` 的 `TestSignalingMainPath`：断言 `lookup_reply` 一定带 `device` 键，并用 `harness.AssertWireKeys` 校验 `device` 的键集合严格等于 `DeviceInfo` 的字段表 |
| 设备身份的 TOFU **只覆盖请求方，且信任记录本机可写** | schema_rev 9 起服务端有持久信任记录（`device_id → 公钥`，`server/signaling/internal/identity`）：首次注册即绑定（`identity_bound`），之后换钥一律 `IDENTITY_CHANGED`，跨会话/跨进程重启成立；重置只能人工 `signtool identity reset`。仍存的缺口有三条：① 只有**请求方**的公钥被校验（被控端 register 只是被记录，`lookup` 回传后由主控端自行决定信不信）；② 记录是**本机文件**，能改这个文件的人就能改信任（`0600` + 部署单实例，但没有签名/审计链）；③ 条目上限 4096 且**不淘汰**，匿名注册可以把它填满（满了明确拒绝，由运维决定清哪条） | `server/signaling/internal/registry/identity.go`（注册侧判定）、`server/signaling/internal/registry/peer.go`（connect 侧同连接比对）；端到端证据 `server/signaling/test/e2e/tofu_store_test.go`（两个独立进程）与 `tools/test/e2e/device-identity-e2e.sh` |
| `relay` 没有 `relay_reply` | 有意为之，**不是缺口**：relay 方向是 `both`，同一条消息承担「客户端申请（只带 `session_id`）」与「服务器授权推送（填满 addr/port/token/expires_at_ms）」两个动作；授权是推送而非与请求一一对应的回包，因此不另立 reply | —（若要新增 reply，等于为一个没有生产者的消息造死条目） |

**纪律**：上表第一行是「元数据先行」的临时状态——生成器补上结构体非空校验后必须删掉这行说明，
并让 `gen.py --check` 重新变成唯一判据；在那之前，删掉 e2e 兜底就等于这条约束无人执行。

## 8. 枚举零值规则（schema_rev 2 起）

**规则**：只有当一个枚举的零值在语义上确实是「无」时，才在首位加哨兵成员（如 `MouseButton.None`）；
否则保持首个声明成员为零值，它就是该字段的合理默认值（如 `Codec.H264`、`Chroma.Yuv420`、
`InputMode.Absolute`）。判别式/值列表枚举（`Role`、`InputKind`、`Platform` 等）不加哨兵。

**为什么**：Go 零值字符串枚举会被 `encoding/json` 写成 `""`，而 `Valid()` 声明 `""` 非法；
C++ 枚举 0 天然是首个成员。生成器给每个字符串枚举加 `MarshalJSON`，**零值写首个声明成员**，
两端规则一致（不用 `omitempty`，否则「真的按了 Left」与「未填」在 wire 上无法区分）。
`MouseButton` 加 `None` 是因为键盘/滚轮事件不该携带一个假的「左键」语义；其余三个可选枚举不加
`Auto`，避免迫使所有消费者新增「待解析」状态而没有换来回正确性。

**三端约束**：C++/Go/Dart 的枚举 0 必须都是首个声明成员；同一批 `tests/contract/fixtures/*.json`
必须能在 Go→C++→Go 与 Dart（SDK 到位后）两侧逐字节 fixpoint。

## 9. schema_rev 3 变更摘要（双向互控 W1）

| 变更 | 内容 | 原因 |
|---|---|---|
| `[meta]` | `protocol_version=2`、`schema_rev="3"` | 破坏性变更必须靠 `hello.version` 拦截 |
| `[constants].capability_prefixes` | `role:` `codec:` `render:` `input:` `tls:` 五个命名空间前缀 | 能力位必须可按类别判定，未知前缀 → `CAPABILITY_UNSUPPORTED`（不静默忽略） |
| `[media.header]` | 16 → **20** 字节，新增 `stream_id`(16) `reserved`(17) `display_id`(18) | 双向媒体需区分多路流与显示器（F-03） |
| `[session.input]` | direction → `both`；新增 `direction_hint` / `x_norm`(u16, required) / `y_norm`(u16, required)；`x` / `y` 标 **DEPRECATED**（仅解码兼容） | 绝对坐标统一 0..10000 归一，禁止继续写物理像素（F-01） |
| `[session.keyframe_request]` | direction → `both`；新增 `stream_id`(u8) | 任一方向都可请求关键帧，且要指明是哪路流 |
| `[session.start]` | 新增 `roles`(list<string>) / `active_direction` / `coord_space` | 显式声明两端角色与生效方向，避免只读 `role` 误判单向 |
| `[session.grant]` | 新增消息 id=11：`grant_id` / `direction_hint` / `holder` / `expires_at_ms` / `revoked` | 每个方向任一时刻只有一个注入者（D-049；`GRANT_DENIED` / `LEASE_EXPIRED`） |
| 错误码 | 13 → **17**（+`ROLE_CONFLICT`/`GRANT_DENIED`/`CAPABILITY_UNSUPPORTED`/`LEASE_EXPIRED`） | 角色冲突、租约被占/过期、能力不受支持必须有专门错误码 |

**写入路径纪律**：`x` / `y` 只允许出现在解码兼容分支；契约夹具（`tests/contract/fixtures/*.json`）与
新写入必须使用 `x_norm` / `y_norm`（`tools/ci/contract_check.py` 强制）。
