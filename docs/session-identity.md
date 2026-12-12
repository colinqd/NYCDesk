# 会话通道身份：pin 从哪来（schema_rev 15）

会话通道（媒体 + 键鼠 + 远程解锁口令）承载的是被控端的画面与输入，所以它**必须**是
TLS 1.3 + SPKI pin 校验；没有可信身份时的正确行为是**拒绝**，不是退回明文。

这份文档只回答一个问题：**那个 pin 从哪来**。信任模型本身见 `docs/pin-manifest.md`。

## 1. 三个来源与优先级

| 优先级 | 来源 | 可信到什么程度 | 谁写进去 |
|---|---|---|---|
| 1 | 用户在连接页手填的「会话 pin」 | 用户当面核对过的值 | 人 |
| 2 | 签名 manifest / 端点配置的 `session_pins`（含**随包内置**的 `assets/endpoint.manifest.json`） | **签名验过**（`ManifestTrust`） | 运维下发 / 发版 |
| 3 | `lookup_reply.device.session_pin`（本 rev 新增） | 传输可信、**内容由信令服务器转述** | 被控端注册时自报 |
| — | 都没有 | — | 拒绝连接（绝不退回明文） |

为什么需要一个「服务器转述」的来源：会话证书是**每台被控端各自的证书**，换机器、
换证书都会换 pin，内置一个全局默认不可能对。用户只输 6 位配对码时，身份只能跟着
配对码这条路过来——否则他就得抄 64 位 hex，而现场代价是「停在连接页，报没有可信的
服务端身份」。

## 2. 安全边界（必须读这一段）

第 3 条来源是 **`服务器可信` 模型**：

- 这一跳本身是安全的：`lookup_reply` 走的是**已按信令 CA pin 校验**的 TLS 通道，
  所以「传过来的时候没被改」成立；
- 但**信令服务器可以替换这个 pin**。替换之后，客户端会被引到另一台机器上，而那台机器
  在客户端看来完全合法。能改这条回包的人（或那台服务器）等于拥有「把用户接到任意被控端」
  的能力。

不信任服务器的路径是第 2 条：签名 manifest 的验签公钥内置在客户端里，服务器改不动内容。
两条路都保留，默认走 lookup 下发（这是可用性与信任之间刻意的取舍）。

## 3. 实现落点

| 端 | 位置 | 行为 |
|---|---|---|
| 被控端（Windows host） | `native/host/main.cpp` 注册块 | 把 `config.tls_identity->SpkiPin()` 写进 `signaling.register.session_pin` |
| 信令服务器 | `internal/app/server.go`、`internal/registry` | 只存、只转发：不校验、不补造（宿主没报就是空串） |
| 主控端（Android） | `SessionTransport.decide`、`MainActivity.connectSessionChannel` | 按上表优先级选 pin；空串 → `Refused` 并提示「升级被控端 / 手填」 |
| 主控端（Android） | `TrustKeys` + `MainActivity.loadTrust()` | 内置 `pki/manifest-pub.pem` 的 SPKI；启动读 asset `endpoint.manifest.json` 传 `TrustResolver.resolve(bundled=…)`，来源 `随包内置` |
| 主控端（C++ CLI） | `native/client/main.cpp` lookup 块 | `session_pin_source=lookup` 一行日志，随后仍可被 `--peer-tls-pin` 覆盖 |

## 4. 连接前的预检不能把 lookup 判成拒绝

用户点「连接」时，`MainActivity` 会先判一次会话身份（`SessionTransport.decide(..., lookupPending = true)`）。
这次判定时 lookup **还没发生**——会话 pin 本来就只能由宿主注册时上报、在 `lookup_reply` 里回传，
所以「此刻没有 pin」是**正常的中间状态**，给 `Mode.Deferred`（界面：`TLS · 身份待配对码下发`），
流程继续走；真正的判定发生在 `connectSessionChannel`，那时 lookup 已经回来，空值就照旧 `Refused`。

例外仍然要拦：用户手填了一个**格式错误**的 pin，那是现在就确定的事实，`lookupPending` 盖不掉它。
明文调试开关也排在 `Deferred` 前面，因为「未加密」这句话要早点让用户看见。

## 5. 换证书 = 换 pin

**普通重启不换 pin**（2026-12-07，NYCD-171 起）：被控端的会话身份持久化在
`<appdata>/host-identity.pfx`（证书+私钥同一文件），跨重启复用同一对密钥 ——
主控端的 TOFU 才能成立（否则宿主每重启一次，客户端就永远连不上，而这**不是**客户端 bug）。

任何一次**真的**换证书（自签 → LE → step-ca，重装、显式 `--reset-tls-identity`、
或身份文件损坏后按提示重建）都会换 pin。规则的落点是：

1. 被控端重启后自动上报新的 pin（无需人工干预）；
2. 若客户端手填过 pin（第 1 优先级），**它优先**——换证书后用户会看到 `TLS_PIN_MISMATCH`，
   这是刻意的：手填代表用户当面核对过那个值，不该被静默覆盖；
3. 若走签名 manifest（第 2 优先级），必须重新下发 manifest；内置 manifest 的客户端要发版。

### 5.1 桌面壳的对齐（2026-12-01，NYCD-82）

桌面主控端曾经是这张表里唯一的例外：`FfiPairingGateway` 在 `sessionPins` 为空时**静默降级为明文**
（`ffi_pairing_gateway.dart`），对 TLS 宿主表现为 `SRP_TIMEOUT`、界面翻成「配对超时」。
现在它和 Android 同口径：空 pin + 空码 → `SESSION_PIN_MISSING`，老 DLL 没有 TLS 导出 →
`SESSION_TLS_UNSUPPORTED`，两者都**不拨号**；空 pin + 有码 → TLS + SRP（不是明文）。
明文只剩显式开发开关（`NYCDESK_ALLOW_PLAINTEXT=1`，只给联调；不设置就拒绝），打开时打一行告警。

2026-12-12（COL-38/COL-40）**删掉了桌面控制页的「会话通道使用 TLS」开关**：加密不是设置项，
`controlled_host` 永远不传 `--insecure-plaintext`，旧设置里的 `"tls":"plaintext"` 读取时忽略。
FFI 旧明文导出（`nycdesk_connect*`）也加了硬闸门：必须显式 `NYCDESK_ALLOW_PLAINTEXT=1`，
否则返回 `NYCDESK_ERR_UNSUPPORTED`——以前只打一行 stderr 警告。

## 6. 已知缺口

- 第 3 条来源**没有 TOFU 记录**：每次配对都接受服务器说的 pin。要做到「换 pin 必须显式
  确认」，需要把上一次的 pin 记进 `last-good`（`ManifestTrust` 已有这份设施，尚未接这条路径）。
- manifest 里的 `pins` 是**信令服务签发 CA** 的 pin，不是会话 pin；`session_pins` 目前**故意留空**
  （那是**每台被控端各自**的会话 pin，内置一个全局值不可能对）。会话 pin 随宿主注册由
  `lookup_reply` 下发，自 NYCD-171 起跨重启稳定。
- 内置的 manifest 有到期日（`valid_until=2029-03-02`）。到期后客户端如果没有运维下发的更新版本、
  也没有 `last-good` 副本，会明确报「没有可信身份」——这是刻意的：一个永不过期的内置身份等于没有轮换。

## 7. 会话身份的持久化（NYCD-171）

被控端的会话 TLS 身份是**本机安装身份**，不是"这次进程的身份"：

两个平台**同一个格式、同一个备份动作**：`<appdata>/host-identity.pfx`（PKCS#12，证书+私钥）。

| 平台 | 位置 | 私钥保护 |
|---|---|---|
| Windows | `%LOCALAPPDATA%\NYCDesk\host-identity.pfx` | 文件 DACL（仅本用户 + SYSTEM + 管理员只读） |
| Linux | `$XDG_CONFIG_HOME/nycdesk/host-identity.pfx`（默认 `~/.config/nycdesk/`） | 目录 0700、文件 0600 |

- 首次启动生成，之后每次启动**复用**；证书主体不含端口、信令地址，换端口不换身份。
- 私钥在文件里（因此**可导出**），保护边界就是文件权限 —— 这是持久身份必须落盘时的取舍；
  要轮换就删文件（`--reset-tls-identity`），删完下一次启动就是新身份。
- 文件不自洽（只剩一半、解析失败、公私钥不配对、自签名验不过、过期）时宿主**拒绝启动**
  并打印处置建议，**绝不静默重建**：静默重建等于悄悄换身份，主控端会按 TOFU 拒绝连接，
  而用户不知道是自己机器上的一个坏文件造成的。
- 恢复手段只有一个：`nycdesk_host --reset-tls-identity`（删掉那份 `.pfx` 后退出，
  重建留给下一次正常启动）。下一次启动的 pin 必然与旧的不同，主控端需要重新确认一次。
- 升级迁移：已存在的安装第一次跑新版本时必然生成新身份（log 与界面都会明说
  「首次生成会话身份，主控端需要重新确认一次」）。手机端文案不需要改。
