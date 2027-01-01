# protocol/ — 协议单一事实源

本目录是 NYCDesk **唯一的协议定义**。会话消息、信令消息、媒体包头、错误码、两套 profile 参数表都在这里，
Go / C++ / Dart 三语言代码由 `codegen/` 生成。**任何语言里手写的消息结构体、错误码常量、profile 分支都算违规**
（`tools/ci/contract_check.py` 与 `tools/ci/boundary_check.py` 拦截）。

```
protocol/
├─ schema/protocol.toml    # 会话 + 信令消息、媒体包头、枚举、常量（条数以 gen/manifest.json 为准）
├─ schema/errors.toml      # 错误码（条数以 gen/manifest.json 为准）
├─ profiles.toml           # office / cad 各 11 个字段
├─ codegen/                # 生成器（Python 3.13 仅 stdlib）——见 codegen/README.md
└─ gen/manifest.json       # 生成物清单：每文件 sha256 + schema_rev（生成物，勿手改）
```

## 1. 三份事实源的职责

| 文件 | 内容 | 生成物 |
|---|---|---|
| `schema/protocol.toml` | `[meta]`（protocol_version / schema_rev / generator_version）、`[constants]`、`[enums]`、`[struct.*]`、`[session.*]`（id 1–67）、`[signaling.*]`（id 101–115）、`[media.header]` | Go `messages/enums/consts_gen.go`、C++ `protocol_gen.hpp`（纯数据）+ `protocol_codec_gen.hpp`（JSON 编解码，P1-2 起）、Dart `messages_gen.dart` |
| `schema/errors.toml` | `[error.<NAME>]`：id / retryable / added / doc | Go `errors_gen.go`、C++ `errors_gen.hpp`、Dart `errors_gen.dart` |
| `profiles.toml` | `[profile.office]`、`[profile.cad]` 各 11 字段 | C++ `profiles_gen.hpp`、Dart `profiles_gen.dart`、Go `consts_gen.go` 内的 `ProfileParams` 表 |

## 2. 消息族（逐条 id 以 `schema/protocol.toml` 为准）

会话 id 必须从 1 连续、信令从 101 连续，`protocol/codegen/model.py` 的 `validate()` 会拦「加了消息却忘了同步计数」。
所以这里**不再逐条抄 id**：抄一份就漂一份（2026-12-02 核对时这份表还停在 43 条、id 只写到 31，
而 schema 已经是 49 条）。逐条定义看 schema，条数看 `gen/manifest.json`，当前实测数字看 `DOC/STATUS.md` §2。

| 族 | 会话 id | 消息 |
|---|---|---|
| 握手与会话骨架 | 1–5 | `hello` / `auth_challenge` / `auth_response` / `start` / `config` |
| 输入 | 6, 11–14 | `input`、`grant`（注入租约）、`text`（已上屏文本）、`input_stats`（节流快照）、`input_ack`（逐条回推 seq，测往返延迟） |
| 视频与统计 | 7–8 | `keyframe_request`、`stats` |
| 结束与错误 | 9–10 | `bye`、`error` |
| 会话控制 | 15–19 | `lock_screen` / `lock_screen_ack` / `privacy_screen` / `privacy_screen_ack` / `lock_state` |
| 远程解锁 | 20–24 | `unlock` / `unlock_ack` / `unlock_service_get` / `unlock_service_set` / `unlock_service_state` |
| 拥塞自适应 | 25 | `video_feedback`（主控端测到的收帧情况；与 `stats` 的方向和语义都不同） |
| 文件互传 | 26–31 | `file_offer` / `file_accept` / `file_reject` / `file_chunk` / `file_done` / `file_cancel` |
| 摄像头 | 32–35 | `camera_list` / `camera_start` / `camera_stop` / `camera_state`（第二路流走 `stream_id=1`） |
| 可视区 | 36–37 | `viewport` / `viewport_ack`（主控端报可视区，被控端回**实际采用的**矩形） |
| 麦克风 | 38–41 | `audio_list` / `audio_start` / `audio_stop` / `audio_state`（第三路流走 `stream_id=3`、`kind=1`，schema_rev 24） |
| 光标通道 | 42–45 | `cursor` / `cursor_shape` / `cursor_shape_request` / `cursor_fallback`（schema_rev 26/27） |
| 被控端外放静音 | 46–47 | `host_audio` / `host_audio_state`（schema_rev 29） |
| 文件管理器 | 48–49 | `file_list`（列远端目录，请求/应答共用，`reply` 判别）/ `file_get`（请求下载一份；字节仍走 26–31） |
| 文件管理器写操作 | 50–57 | `file_mkdir` / `file_delete` / `file_move` / `file_rename` / `file_stat` / `file_copy_start` / `file_copy_progress` / `file_copy_done`（schema_rev 31） |
| 锁屏画面共享 | 58 | `lock_share_state`（schema_rev 32） |
| 独立文件通道 | 59–64 | `file_channel` / `file_channel_hello` / `file_channel_ready` / `file_resume`（保留未实现）/ `file_task_status` / `file_task_control`（schema_rev 33） |
| 剪贴板 | 65–67 | `clipboard` / `clipboard_get` / `clipboard_data`（schema_rev 34） |
| 信令 | 101–115 | `register` / `lookup` / `connect` / `candidate` / `relay` / `ping` / `error` + 5 条 reply + `punch_offer` / `punch_reply` / `peer_state` |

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
- **TOFU 信任记录跨会话持久**（schema_rev 9 起，`server/signaling/internal/identity`）：首次注册即绑定
  `device_id → 公钥`（`identity_bound`），之后换钥一律 `IDENTITY_CHANGED`，跨会话/跨进程重启成立；
  重置只能人工 `signtool identity reset`。仍存的缺口（只校验请求方、记录本机可写、上限 4096 不淘汰）见 §7。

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
| 16 | `stream_id` | u8 | 媒体流标识：0 桌面 / 1 摄像头 / 3 麦克风（host→client），2 = client→host |
| 17 | `duration_ms` | u8 | 本帧时长（毫秒）。音频必填（21/22），视频写 0 = 未知。schema_rev 24 由 `reserved` 改名，字节数与偏移都没变 |
| 18 | `display_id` | u16 | 显示器 ID（与 `start.display_id` 对齐，0 = 主屏） |

校验：`validate()` 强制 offset 从 0 连续、无重叠、累计字节数 = `[media.header].size` = `constants.media_header_size`。
C++ 侧另有编译期兜底 `static_assert(sizeof(MediaHeader) == kMediaHeaderSize)`；Go/C++/Dart 都提供显式小端的
`Pack/Unpack`（越界返回 false / null，不 panic）。

## 4. 错误码（按组记，条数以 `gen/manifest.json` 为准）

**清单只在 `schema/errors.toml` 里**，这里只记分组，不抄条目（2026-12-02 核对时这份文档还停在 18 条）：

| id | 组 |
|---|---|
| 1–9 | 原有：认证 / 离线 / 忙 / 超时 / 捕获 / 编解码 / 网络 / 需要中继 / 内部 |
| 10–13 | 协议与准入：版本不受支持、配对码无效 / 过期、按 IP 限流 |
| 14–17 | 角色与租约：角色冲突、租约被占 / 过期、能力前缀未知 |
| 18 | `IDENTITY_CHANGED`：设备身份已变更（见下） |
| 19–23 | 远程解锁：口令错 / 未锁屏 / 不可用 / 失败 / 被禁用 |
| 24–26 | 中继：票据过期 / 不可用 / 被拒 |
| 27–28 | 配对码：被占（`PAIR_CODE_TAKEN`）、必需（`PAIR_CODE_REQUIRED`） |
| 29–31 | 摄像头：无设备 / 忙 / 被拒 |
| 32–34 | 音频：无设备 / 忙 / 被拒 |
| 35–36 | 被控端外放静音：不支持 / 失败 |
| 37–42 | 文件管理器（浏览/下载）：拒绝 / 不存在 / 无权限 / 是目录 / 忙 / 不是目录 |
| 43–46 | 文件管理器（写操作）：已存在 / 需要递归 / 磁盘满 / IO 错误 |
| 47–50 | 独立文件通道：令牌无效 / 令牌过期 / 忙 / 版本不支持 |
| 51–53 | 剪贴板：不可用 / 过期 / 过大 |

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
| `use_udp` | true | true | 保留未实现（媒体当前走 TCP） |
| `keyframe_interval` | 60 | 30 | |
| `req_keyframe_on_gap` | true | true | 帧间隔超阈值立即请求关键帧 |

**纪律**：这是配置数据，不是代码分支。Session 启动时（或用户手动切换 profile 时）读**一次**参数表注入
`MediaConfig`；禁止 `if (cadMode)`，禁止按进程名自动识别 SolidWorks。

## 5.1 文件互传（schema_rev 21，id 26–31）

**为什么是第六条逻辑通道**：文件字节与输入/视频共用同一条 TLS/TCP 流，发送端必须能按
`Input.reliable > File > Video` 排序（见 `docs/session-channels.md` §6）。塞进 `session.text`
或视频分片都做不到这件事：前者的载荷语义不对，后者允许丢包且按帧重组。

**id 的最终归属**（并行分支合并时由 Captain 统一平移，规则是"谁先合谁占号"）：
文件互传 **26–31**、摄像头 **32–35**、可视区 **36–37**。**实现代码不得对具体 id 做假设**——线上消息没有信封，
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

**跨会话自动续传（`file_resume`，id 62）保留未实现**：native 会话不发送也不处理，不排期；
续传只靠同名 offer 与磁盘上的 `.part`（见 `native/common/include/nycdesk/session/file_channel.hpp`）。

**安全边界**：`name` 只允许基名（路径成分、控制字符、Windows 设备名一律拒绝）；落盘目录
由接收端决定，默认 `<用户下载目录>/NYCDesk`；重名走 ` (1)`/` (2)` 后缀，绝不覆盖；收到
的文件**只落盘**，不执行、不打开。宿主默认拒绝接收，必须 `--allow-file-transfer`。

## 5.2 文件管理器（schema_rev 30，id 48–49）

`file_list` 列远端目录（请求/应答**共用一条**消息，`reply` 是判别键），`file_get` 请求把远端
一份文件推给主控端。字节仍然只走 26–31：48/49 只回答「有什么」与「我要哪一个」，窗口信用、
CRC、整文件校验只有 `native/common/src/session/file_transfer.cpp` 一份实现。

**为什么判别键是 `reply` 而不是 `entries`**：生成器对**所有**列表恒写出（空目录也写 `[]`），
所以请求编码出来同样带 `entries`，两类帧逐字节相同。第一版因此把宿主侧的请求读成了应答
（处理器一次没被调用），被 `tests/native/peer_session_test.cpp` 当场顶红。

**路径口径（三处字段共用）**：相对被控端允许的根（缺省 `--browse-root` 为空 = 整机：Windows 上 `.` 列出盘符，路径首段为 `C:`；POSIX 上为 `/`；显式 `--browse-root` 则限制到该目录），`/` 分隔，`.` = 根；
反斜杠/控制字符一律拒；显式 `--browse-root` 下冒号一律拒，整机根下只允许首段盘符（`C:`），其余位置（含 NTFS 数据流 `a.txt:stream`）仍拒；归一化后 `..` 越出根即拒；盘根与虚拟根拒绝删除/改名/移动/复制；符号链接跳出由
`platform::FinalPathOfExisting`（Windows 句柄级、Linux `realpath`）解析后按路径分量判定。

**错误码**（errors.toml 37–42）：`FILE_DENIED`（没开通道）/ `FILE_NOT_FOUND` /
`FILE_ACCESS_DENIED`（越界或无权限）/ `FILE_IS_DIRECTORY` / `FILE_BUSY`（可重试）/
`FILE_NOT_DIRECTORY`。每一档对应不同的用户动作，不许折叠成一句「失败」。

**上传落点**：`file_offer.target_dir`（可选，schema_rev 30 新增）指出落进哪个远端目录，
判定走与 `file_list` **同一条**根校验；缺省 = 老行为（接收端自己的目录）。

## 5.3 文件管理器的写操作（schema_rev 31，id 50–57）

| id | 消息 | 方向 | 用途 |
|---|---|---|---|
| 50 | `file_mkdir` | both（请求/应答共用） | 建目录（可 `parents`） |
| 51 | `file_delete` | both | 删除文件/目录（目录必须显式 `recursive`；直接删，不进回收站） |
| 52 | `file_move` | both | 移动（同卷 rename 优先；跨卷复制+删除并回报 `mode`） |
| 53 | `file_rename` | both | 同目录改名（基名） |
| 54 | `file_stat` | both | 批量存在性/类型/大小/修改时间（排序与冲突判断） |
| 55 | `file_copy_start` | both | 发起复制（源清单、目标目录、递归、冲突策略） |
| 56 | `file_copy_progress` | server_to_client | 流式进度（条目/字节/当前名字） |
| 57 | `file_copy_done` | server_to_client | 结束：逐条失败原因 + `partial` |

**执行位置**：全部由被控端宿主执行。移动绝不实现成"下载再上传"——那会把改名字变成传整份
文件，也做不出同一卷 rename 的原子性。

**判别键**（线上无 id）：`reply` 区分请求/应答；每个操作另有 required 键：`parents`（mkdir）、
`recursive`+`permanent`（delete）、`from`+`to`（move）、`name`（rename）、`paths`/`stats`（stat）、
`sources`（copy_start）、`current`（progress）、`failures`（done）。`file_rename` 带 `path`，
浏览族的判据必须先按这些键把它排除（`protocol_dispatch.hpp:ClassifyFileBrowseMessage`）。

**语义**：
* 移动 = 先 `MoveFileNoReplace`（不覆盖、原子）；`CrossDevice` 才退化为复制+删源，并在应答
  `mode` 里如实写 `CopyDelete`。目标已存在 → `FILE_EXISTS`，两端都不动。`mode` 在请求里没有
  意义（宿主忽略），schema_rev 35 起不再是 required（请求可省略、缺省 `Rename`）；应答仍由
  宿主填写实际路径。旧宿主（≤ 34）解码器仍要求该键，现有客户端过渡期继续写 `Rename`。
* 删除 = **直接删**，应答 `permanent=true`；目录没给 `recursive` → `FILE_RECURSIVE_REQUIRED`，
  用户确认后才递归。根本身不可删/改名/移动。
* 复制按条目落盘：任一条失败（无权限/被占用/磁盘满/冲突）不中止整批；`done.partial=true` +
  `failures[]` 逐条原因（schema_rev 35 起 `failures` 标 `allow_empty`：键恒在，空表 = 全成功，
  不再是解码错误）。`Fail`/`Overwrite`/`Skip`/`Rename` 四种冲突策略；目录合并，
  文件按策略处理。**链接**：文件链接按目标内容复制（仅限根内）；**目录链接一律不跟随
  （含根内**——跟随会成环、也会把根外的整棵子树搬走），该条 `FILE_ACCESS_DENIED`；
  落点在浏览根外的链接（文件或目录）同样逐条拒绝。源本身是链接时按它指向的条目复制
  （与浏览的"能看见就能当源"一致）。
* 路径口径与 rev 30 完全相同（相对根、`/` 分隔、`..`/符号链接跳出拒）。新建目标的父目录
  必须已存在（`file_mkdir` 是唯一允许父链不存在的入口，`parents=true`）。
* 大目录列表仍按 200 项/页 + `page_token`；复制的条目树由宿主枚举，不上线（避免撞
  `max_message_bytes`）。

**新错误码**（errors.toml 43–46）：`FILE_EXISTS` / `FILE_RECURSIVE_REQUIRED` /
`FILE_DISK_FULL` / `FILE_IO_ERROR`。前三条对应"换名字/确认递归/清空间"三种不同动作，
不许折叠成一句失败。

## 5.4 锁屏画面共享的状态（schema_rev 32，id 58）

| id | 消息 | 方向 | 用途 |
|---|---|---|---|
| 58 | `lock_share_state` | server_to_client | 锁屏画面共享这一路的状态与失败原因 |

**为什么只有一条、没有请求**：起共享由**被控端的锁屏事件**触发（WTS 通知会话锁定），
主控端从没发过请求，所以不存在配对的 ack；它不是「主控端点一下」的功能。

**判别键**：`action=LockShareState` + `state`。不用「只看 state」：`camera_state` 也带
`state`，靠取值不相交来分是脆的（新增一个取值就可能撞名）。

**取值**：`LockSharePhase` = `Stopped` / `Sharing` / `Failed`；`LockShareReason` =
`Ok` / `ServiceUnavailable` / `ServiceBusy` / `ServiceTooOld` / `Local`。四种失败原因
对应四个不同的用户动作（装/启动服务、等一下、重装、看被控端日志），所以它们是枚举而不是
一句字符串。主控端遇到未知 reason/state 一律当无关帧——猜成 `Sharing` 会在真黑屏时显示
「可以输入」。语义细节见 `protocol/schema/protocol.toml` 的 `session.lock_*`/`session.unlock*` 定义与 `native/common/src/session/` 实现。

## 6. 改协议的流程（唯一合法路径）

```bash
# 1) 改 TOML（唯一改动点）
vim protocol/schema/protocol.toml
# 2) 生成 + 自检（幂等，二次执行零 diff）
python protocol/codegen/gen.py
python protocol/codegen/gen.py --check
# 3) 全部门禁（契约 / 边界 / 复制 / 指标都已包含；清单以 `python tools/ci/runall.py --help` 为准）
python tools/ci/runall.py
```

任何一步红都不得进入下一阶段（门禁铁律）。改生成物 = 违约，`gen.py --check` 会直接判红并列出文件名。

## 7. 已知缺口（立了元数据、暂未自动生效）

| 缺口 | 现状 | 兜底位置 |
|---|---|---|
| 设备身份的 TOFU **只覆盖请求方，且信任记录本机可写** | schema_rev 9 起服务端有持久信任记录（`device_id → 公钥`，`server/signaling/internal/identity`）：首次注册即绑定（`identity_bound`），之后换钥一律 `IDENTITY_CHANGED`，跨会话/跨进程重启成立；重置只能人工 `signtool identity reset`。仍存的缺口有三条：① 只有**请求方**的公钥被校验（被控端 register 只是被记录，`lookup` 回传后由主控端自行决定信不信）；② 记录是**本机文件**，能改这个文件的人就能改信任（`0600` + 部署单实例，但没有签名/审计链）；③ 条目上限 4096 且**不淘汰**，匿名注册可以把它填满（满了明确拒绝，由运维决定清哪条） | `server/signaling/internal/registry/identity.go`（注册侧判定）、`server/signaling/internal/registry/peer.go`（connect 侧同连接比对）；端到端证据 `server/signaling/test/e2e/tofu_store_test.go`（两个独立进程）与 `tools/test/e2e/device-identity-e2e.sh` |
| `relay` 没有 `relay_reply` | 有意为之，**不是缺口**：relay 方向是 `both`，同一条消息承担「客户端申请（只带 `session_id`）」与「服务器授权推送（填满 addr/port/token/expires_at_ms）」两个动作；授权是推送而非与请求一一对应的回包，因此不另立 reply | —（若要新增 reply，等于为一个没有生产者的消息造死条目） |

**已收口（S-13）**：`signaling.lookup_reply.device` 的结构体级 `required = true` 已进入
`model.required_fields()`：C++ 解码器要求键存在并解出 `DeviceInfo`，Go/Dart 的 `Validate()`
调用 `DeviceInfo.Validate()`（缺键回落成零值结构体即失败）；`tools/ci/contract_check.py`
的 `required_struct_fields` 逐语言断言校验路径引用了该字段，wire 夹具的 `missing` 覆盖缺键反例。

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
