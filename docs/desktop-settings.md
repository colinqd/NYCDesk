# 桌面端设置（desktop-settings.json）与界面上的每个开关

> 目的：把原先只能靠启动参数/手改文件的东西摆到界面上，并**逐项写清它在哪里生效**。
> 本文件同时是"不许做假开关"的判据表：任何一项在表里找不到读取方，就不该出现在界面上。

## 1. 两个文件，两种语义

| 文件 | 位置 | 谁写 | 坏了怎么办 |
|---|---|---|---|
| `endpoint.json` | `%PROGRAMDATA%\nycdesk\endpoint.json` | 运维下发（签名 manifest） | **拒绝连接并报错**：它是安全输入，静默回退等于"连到旧服务器却以为切换完成" |
| `endpoint-user.json` | `%APPDATA%\nycdesk\endpoint-user.json` | 设置页「保存端点」（只写 host/port） | 同上报错（层名会出现在文案里） |
| `desktop-settings.json` | `%APPDATA%\nycdesk\desktop-settings.json` | 被控端页（画质/端口/配对码，改完即写）、壳（`last_tab`）、托盘（关窗提示） | **回落默认值 + 界面留一条警告**：这是本机偏好，坏文件不该把用户挡在设置页外面 |

前两者的格式与校验见 `docs/endpoint-config.md`（唯一权威）。本文件只讲第三个，以及界面上每个开关的去向。

## 2. `desktop-settings.json` 格式

```json
{
  "schema": 1,
  "controlled": {
    "capture": "auto",
    "fps": 30,
    "listen_port": 7812,
    "tls": "tls"
  },
  "logs_filter": "error"
}
```

| 字段 | 取值 | 默认 | 含义 |
|---|---|---|---|
| `schema` | 整数，目前只认 `1` | 1 | 不认识的版本整体回落默认值并留警告（不猜新格式） |
| `controlled.capture` | `auto` \| `wgc` \| `dxgi` \| `gdi` | `auto` | 捕获档位；`auto` = 不传 `--capture`，由宿主的平台档位表选（Windows: WGC→DXGI→GDI） |
| `controlled.fps` | `10` \| `15` \| `20` \| `30` \| `60`（`kAllowedFps`） | `30` | 视频帧率，映射到 `--fps` |
| `controlled.listen_port` | `1..65535`（留空 = 7812） | `7812` | 被控宿主监听端口。**`--serve` 下 0 不成立**：宿主报「需要固定端口」并以 `exit code=2` 退出（2026-11-30 真机），所以 0 不是合法输入（NYCD-169）；旧文件里遗留的 `0` 与越界值由 `effectiveListenPort()` 落到 `kListenPortDefault`（7812）。被控页的「直连」区块可直接改它，实际生效端口以宿主报回的 `port=` 为准 |
| `controlled.pair_code` | 6 位数字（**必填**） | 空 | 唯一凭证：主控端靠它找到并接入这台被控端。空码时「允许被控」不可点（服务端也会用 `PAIR_CODE_REQUIRED` 拒掉不带码的注册）。改码后旧码立即失效 |
| `controlled.max_width` | `0` / `1280` / `960` / `640` | `0` | 画面宽度上限，映射到 `--max-width`；`0` = 不缩放（不传参数） |
| `controlled.bitrate_kbps` | `0` / `4000` / `3000` / `2000` / `1500` / `800` / `300` | `0` | 目标码率，映射到 `--bitrate`；`0` = 不限制（**不传**该参数，宿主默认 8000）。**不是每个值都能配每档宽度**，见 §2.1 |
| ~~`controlled.allow_remote_input`~~ | — | — | **已删除**（COL-249，用户 2026-12-10）：桌面壳启动宿主时恒定带 `--allow-input`，界面上没有关闭入口。旧文件里这个键被忽略，保存一次后消失 |
| ~~`controlled.allow_remote_camera`~~ / ~~`controlled.allow_remote_audio`~~ | — | — | **已删除**（同上）：恒定带 `--allow-camera` / `--allow-audio`。风险与门槛见 §2.2 |
| ~~`controlled.allow_file_transfer`~~ | — | — | **不存在这个设置项**（用户 2026-12-14 定）：桌面壳启动宿主时恒定带 `--allow-file-transfer`，并写死 `--browse-root`（用户主目录）与 `--file-recv-dir`（`Downloads\NYCDesk-recv`）；界面上没有开关。口径与风险见 `docs/controlled-mode.md` §9 |
| ~~`controlled.tls`~~ | — | — | **已删除**（COL-38/COL-40，2026-12-12）：会话通道加密不是设置项。宿主默认 TLS，桌面壳不提供关闭入口；旧文件里的 `plaintext` 被忽略，保存一次后消失 |
| `logs_filter` | `info` \| `warning` \| `error`，缺省 = 全部 | 无键 = 全部 | 日志页上次选的级别过滤。**只影响面板显示与导出内容**，`LogBuffer` 与 `desktop-ui.log` 仍收全部行（见 §5）。选「全部」时这个键被删掉；认不出的值回落「全部」，不留警告 |

**向后兼容**：缺字段回落该项默认值，未知字段忽略，非法单值（`fps: 47`、`listen_port: 70000`、未知枚举）各自回落默认值；
`schema` 不是 `1` 或 JSON 坏了则整份回落默认值并在设置页顶部显示警告。理由是这份文件只影响体验，而 endpoint 配置影响安全——两者不能共用一套"坏了就拒绝"的策略。

### 2.1 分辨率 × 码率的地板（硬约束，不是建议）

**「宽度」和「码率」不是两个独立旋钮**：同样的码率摊到更多像素上，每像素分到的比特就更少，文字先糊。
所以两者之间有一条硬地板（每像素比特数的粗估，三个地板值来自 Captain 2026-11-30 现场定数）：

| 宽度档 | 码率地板 | 依据 |
|---|---|---|
| `0`（不缩放，源 1080p） | 1200 kbps | 1080p 静止文档在 1200 kbps 下每像素约 0.019 bit/帧，配合静止跳帧与文字区锐化，字是可读的下限；1200 是**地板**不是"清晰点"，真正清晰的是预设「清晰」的 4000 |
| `1280`（720p） | 700 kbps | 720p 在 700 kbps 下每像素约 0.025 bit/帧，与 1080p 档同量级 |
| `960` / `640` | 400 kbps | 降到 540p 以下再压码率只会更糊，400 是这张表的最小值（与 `AdaptiveLimits::min_kbps` 默认值一致） |

这个地板在**三个地方同时生效**，取的都是同一组数（`native/common/src/media/adaptive_rate.cpp` 的
`ResolutionBitrateFloor` 与 `apps/desktop_ui/lib/src/settings/desktop_settings.dart` 的 `qualityFloorKbps`）：

1. **被控端页**（「画面质量」卡，COL-249 从设置页搬来）：选了「不缩放 + 300 kbps」这种组合时，
   选中后当场被改成该档地板的最近一档（1080p → 1500 kbps），并把原因写在卡片里；写盘前再判一次——
   判不过就不写盘。
2. **读设置文件**：手改出来的违规组合（例如 `0 / 300`）在 `DesktopSettings.decode` 里被纠正，
   纠正后的值会写回文件，并给一条说明。这一条**不受 `quality_migration` 旗子保护**——它是硬约束。
3. **宿主启动**：`nycdesk_host.exe --bitrate 300`（脚本、旧配置、命令行直接起）在参数解析后立刻抬到地板，
   日志留 `config param=bitrate_kbps set=300 effective=1200 ... reason=below_floor`。

纠正方向一律是**保分辨率、抬码率**：降分辨率会静默改掉用户看到的画面尺寸，抬码率只可能更清楚。
真要省流量，正确表达是"低码率 + 低分辨率"这一**组合**，也就是「流畅 / 省流」预设（≤960 宽 · 800 kbps），
而不是"低码率 + 全分辨率"。

### 2.2 摄像头 / 麦克风 / 键鼠注入：默认授权，界面上没有开关（COL-249）

用户 2026-12-10 定：被控端默认授权这三项，设置页与被控端页**不留任何**开关、徽标、状态行。
读代码的人只需要看两个地方：

- 桌面壳：`ControlledHostArguments` 恒定追加 `--allow-camera --allow-audio --allow-input`，并在子进程环境里
  放 `NYCDESK_ALLOW_INJECT=1`（`apps/desktop_ui/lib/src/controlled/controlled_host.dart`）。
- 宿主：这三个参数仍是**显式授权入口**，不给就拒绝（`native/host/main.cpp`）。反方向的开关只有两个，
  **只给测试与取证用，产品路径永远不传**：`--no-input`（不注入键鼠）与 `--deny-media`（不给摄像头/麦克风，
  日志 reason 写 `deny-media`，与"调用方没给授权"的 `no-allow-*` 分开）。

**协议与日志仍然如实上报**：`input_authorization` / `camera_authorization` / `audio_authorization` 照旧
打 `granted` 或 `denied reason=…`，主控端与排障脚本读的就是这几行——删掉的是设置项，不是观测。

**风险（写清楚，不藏在代码里）**：默认开启意味着任何拿到配对码的人连上后即可看摄像头、听麦克风、
操作这台电脑。配对码就是唯一门槛，所以它的长度与私密性是关键；在**公网**（非局域网）环境建议不要开被控。

## 3. 每个开关在哪生效

界面分四页（`apps/desktop_ui/lib/src/shell/app_shell.dart`）：**首页 / 被控端 / 主控端 / 设置**，底部另有日志页。
判据只有一条（用户 2026-12-10，COL-249）：**一个设置只有一个可编辑的地方**，而且紧挨着它决定的那件事。

| 界面项 | 在哪一页 | 落到哪里 | 生效时机 |
|---|---|---|---|
| 画面质量（档位 / 帧率 / 码率 / 宽度 / 捕获源） | 被控端 →「画面质量」（高级四项默认收起） | `controlledHostArguments()` → `--max-width` / `--bitrate` / `--fps` / `--capture` | 改完立即写盘；下一次点「允许被控」生效；正在跑时可点「立即重启被控」 |
| 监听端口 | 被控端 →「直连设置」 | `--listen 0.0.0.0:<port>`（留空 → 7812） | 下一次「允许被控」；端口下方有「立即重启被控」 |
| 配对码 | 被控端 → 直连卡与信令卡各一格（同一个值） | `--require-code` / `--pair-code` | 失焦即写盘；没在监听 → 下次生效；在监听且无会话 → 立刻重启；正在被控 → 只保存 |
| 信令服务器列表 | 被控端「经服务器注册」卡 / 主控端连接卡 | `--via-signaling` + `--tls-pin`（三样齐备才挂） | 下一次「允许被控」 |
| 历史连接（被控端地址） | 主控端 → 直连组 | 服务器簿 `servers.json` | 点一行即选中 |
| 摄像头 / 麦克风 / 键鼠注入 | **没有界面项**（见 §2.2） | 恒定 `--allow-camera --allow-audio --allow-input` | 每一次「允许被控」 |
| 会话通道加密 | **没有界面项**（COL-38/COL-40） | 恒定不传 `--insecure-plaintext`（宿主默认 TLS） | 每一次「允许被控」 |
| 设备身份（短指纹 / 重新生成） | 设置 → 通用 → 设备信息 / 安全与身份 | `nycdesk_host.exe --print-identity` / `--reset-identity` | 立即 |
| 信任清单（来源 / 导入 manifest） | 设置 → 通用 | 验签通过后复制到 `%PROGRAMDATA%\nycdesk\endpoint.json` | 立即（重新读取信任） |
| 接受远程解锁请求 | 设置 → 通用 | `nycdesk_unlock_ctl.exe service on\|off --json` | 立即（实查 SCM，不缓存） |
| 日志级别过滤 | 日志页顶部（全部 / 信息 / 警告 / 错误） | `logs_filter`（本文件） | 选中即写盘；下一次打开日志页按它显示。只改视图，不改采集 |

**设置页只剩全局项**：设备信息、身份与信任、manifest 导入、远程解锁服务、界面预览、关于。
角色相关的四组（被控端 / 主控端 / 信令服务器 / 媒体支持）在 2026-12-10 整段删除，
删除依据与逐项落点见 `reports/COL-249.md`；`apps/desktop_ui/test/settings_layout_test.dart` 钉住
"这四组连 key 都不许回来"。

**没有「保存」按钮的地方**：画质与端口都改完立即写盘（取值来自固定候选，没有"改了一半"的中间态）。
跨字段校验（分辨率 × 码率地板）在写盘前当场判、当场纠正。

**没有"重启生效"的开关**：宿主进程的参数在每次 `allow()` 时重新读设置
（`ProcessControlledHostLauncher` 持有 `ControlledSettings Function()`，而不是构造时快照），
所以改完不需要重启 App；但**正在运行的那个宿主**仍按启动时的那组值工作，界面要如实说清。

### 3.1 为什么设置页没有 pin 输入框（2026-12-03 删除，NYCD-127）

pin 的读取方只有信任层，而信任层永远用 manifest 的 pin 覆盖端点层：

- `lib/src/trust/desktop_trust.dart` 的 `merged` 把 `pins` / `sessionPins` 直接换成 manifest 那份；
- 连接路径只读 `merged.sessionPins`（`lib/src/pairing/pairing_page.dart`）。

所以设置页写进 `endpoint-user.json` 的 `pins` 在生产路径上**没有任何消费者**——留着只让用户面对四个
64 位 hex 输入框。随之删掉的还有"地址改了、pin 没改"的保存前确认：它保护的正是界面自己能制造出来的
矛盾配置，入口没了之后它只会在每次改地址时弹一次。

校验**没有删**：`lib/src/endpoint/endpoint_config.dart` 的 `_normalisePins` / `validateEndpoint` 仍然逐条判
64 位 hex、超过 `kMaxPins`（4）就拒；手改 `endpoint-user.json` 塞进来的非法 pin 照样报错。
历史上写进过用户层的 pins 继续被 `resolve` 合并（再被 manifest 覆盖）；要清掉就删用户层——
配对页「高级 → 恢复配置默认」（`endpointResetButton`）。设置页的地址编辑入口在 COL-249 之前
就已经不在（信令服务器列表取代），所以"填回配置层的值"那条路也一起没了。

### 3.2 启动与远程服务（两个都**实查**，都不弹 UAC）

| 界面项 | 真值来自 | 为什么这么设计 |
|---|---|---|
| 登录时自动启动 | 计划任务 `NYCDesk` 是否存在（`schtasks /Query`），否则 HKCU Run 键 | 计划任务带"崩溃后自动重启"，Run 键只能登录起一次。两种同时存在 = 登录起两份进程，所以**看见计划任务就禁用开关**，并在副标题写明"由安装脚本注册"。 |
| 远程解锁服务 | `nycdesk_unlock_ctl.exe status --json` 的 `running` / `available`（真值来自 SCM `QueryServiceStatus`） | 开关管的是**服务启停**，不是内部标志。退出码 3 = 未安装或未运行（用 `available` 区分），4 = 需要管理员。 |

- **不弹 UAC 的前提**：安装时（提权的那一次）对安装者本人 SID 授了
  `SERVICE_START|SERVICE_STOP|SERVICE_QUERY_STATUS|SERVICE_INTERROGATE`（NYCD-61 的
  `install-service.cmd` 里的 `grant_user_control`）。之后启停都是普通权限调用。
- 万一没有权限：界面显示 ctl 给的 `reason`，并给一个「以管理员重新授权」按钮——它跑的是
  **安装脚本**（权限是安装脚本给的；提权跑 `sc start` 只会白弹一次 UAC 且注定失败）。
- 这条与「被控端参数」无关：**关掉远程解锁服务不会停止被控**，反过来也一样。界面上分两处写，
  就是为了不让用户把两件事当成一件。
- 安装口径（用户 2026-11-28 要求）：安装包默认按"启用远程解锁服务 + 被控端入口"的样子装，
  **装机时需要一次管理员授权**把服务装上并授权；此后每次启动仍然停在"未被控"，
  必须由本机用户亲手点「允许被控」——自启/安装都不等于授权。
  安装脚本必须把这句话打给用户看（`packaging/windows/install-autostart.ps1` 的注释与输出）。

## 4. 身份与信任

- **身份**（`lib/src/settings/identity_probe.dart`）：起 `nycdesk_host.exe --print-identity` 读短指纹；
  重置走 `--reset-identity`（删容器，下次运行生成新的）。UI 要求**两次确认**并逐条写出后果（新设备、需重新配对、旧密钥不可恢复）。
  界面不自己派生容器名——派生规则在 `native/win_media/device_identity.cpp`，写两遍必然走样。
  身份目录、CNG 容器名与设备 ID 不再显示：前两个用户无从操作，设备 ID 就是 `nycdesk-host-` 加短指纹
  （见 `identity_probe.dart` 的输出形状），排障看日志即可。
- **信任**（`lib/src/settings/manifest_import.dart`）：显示当前生效 manifest 的**来源**，以及候选被拒的原因；
  导入时**先验签再落盘**，失败显示分类 + 细节（`ManifestFailure.label` + `detail`），并说明文件未导入。
  版本 / key_id / 有效期 / 两条 pin 明细不再逐条上屏（它们是日志里的东西），
  但「身份来源」那一行带 `key_id` 与 `version`，成功时就是「签名 manifest 已验证」。
  内置验签公钥表是 `lib/src/trust/trust_keys.dart` 的 `kProductionKeys`（当前 `nycd-prod-2026b`）；
  桌面端还随包带一份 `assets/manifest/endpoint.manifest.json`，所以没等运维下发也有可信身份。
  表为空只可能出现在自建构建里：那种构建会明确报「本构建没有内置 manifest 验签公钥」，
  导入任何文件都无法建立信任——这条如实显示，不伪装成验签通过。
- **错误文案必须带处置动作**（用户 2026-12-18 定的纪律）：只报"验签失败"会让人去猜是密钥、
  时钟还是文件被改；`lib/src/trust/trust_hints.dart` 按十种失败分类各给一句可执行的处置。

### 4.0 配对码是唯一凭证

- **来源只有用户自己设定**：壳不再生成随机码，也不接受「留空自动编一个」。服务端即将删除随机码下发，
  `register` 不带 `pair_code` 会回 `PAIR_CODE_REQUIRED`。
- 设置页首屏就摆着它（填满 6 位即保存）；没设码时被控端页的「允许被控」**不可点**，旁边写明
  「需要先在设置里设定 6 位配对码」。
- `ControlledSessionController.allow()` 同样会拒绝（不只是界面禁用）：`fixedPairCode` 不是 6 位数字就
  直接 `failed`，不会起宿主。两层都拦是因为界面禁用挡不住托盘菜单那条入口。
- **换码＝换凭证**：改码后旧码立即失效；正在连着的主控端不会自动切换，需要重新输新码。

### 4.1 三种 pin 与信令端点（别混）

| 是什么 | 谁的证书 | 从哪来 | 作用 |
|---|---|---|---|
| 端点（addr） | —— | 内置默认 `100.27.204.28:8443` < 本地 `endpoint.json` < 界面手填；被控端另走 `signaling.json` | 撮合服务器地址：主控端与被控端在这里互相找到 |
| `pins`（服务端 CA pin） | 信令服务**证书链**的 SPKI | 验签 manifest / 被控端 `signaling.json` 的 `ca_pin` | 证明"我连到的信令服务就是它" |
| `session_pins`（会话 pin） | **每台被控端各自**的会话证书 SPKI | 服务端注册回报 / 运维下发 | 证明"我连到的被控端就是它" |

- **2026-12-03（P0）起，桌面连接页不再让用户填地址/端口/pin**：只有一个输入框
  （配对码，或 `配对码@主机:端口`）+ 服务器列表；服务器与每台的对端指纹记在
  `%APPDATA%\nycdesk\servers.json`（`ServerBookStore`）。设置页只剩地址与端口，折进「高级」。
- **同日（NYCD-127）删掉桌面设置页的 pin 编辑入口**：读取方是信任层（manifest 覆盖端点层，见 §3.1），
  写进用户层的 pin 没有消费者。界面上不再有 pin 输入框，校验仍在 `endpoint_config.dart`。
- `MaxPins = 4` 仍是**容量上限**（与 `server/signaling/internal/secure/pin.go` 同值），用于证书轮换时新旧 pin
  并存，由 manifest 与配置文件表达，**不是要求填 4 个**。
- 内置默认端点 `100.27.204.28:8443` 指向**这套部署实际在用的服务器**；早期计划稿里的
  `signal.aisvr.asia:3000` 那台从未部署，已从内置默认移除。

### 4.2 被控端的 `signaling.json`（发布时生成，不进仓库）

产物目录里与被控 exe 同级放一个 `signaling.json`：

```json
{"addr": "100.27.204.28:8443", "ca_pin": "<信令服务证书 SPKI 的 SHA-256>"}
```

- **谁写它**：打包步骤。仓库里只有模板 `apps/desktop_ui/signaling.json.example`，真实值不进 git
  （也就不会撞 `trustpin` 门禁）。
- **何时读**：`main()` 启动时读一次（`loadSignalingFile()`）；手填的高级设置优先，文件只补空位，
  **不回写**设置文件——回写等于"静默认的持久覆盖"，换服务器时旧值会一直赢。
- **缺了会怎样**：被控端页正文显示「未配置信令（缺 signaling.json）」并给出「打开目录」按钮，
  同时宿主不挂 `--via-signaling`（本机在听、远端找不到）。绝不静默降级。
- **换了服务器**：换文件即可，不需要重新发版；`ca_pin` 是**服务端证书**的 pin，换服务器就随之换。

### 4.3 两个交付位置都必须自洽

| 位置 | 用途 | 怎么保证完整 |
|---|---|---|
| `apps/desktop_ui/build/windows/x64/runner/Release\` | 开发/验收：直接双击跑 | `windows/runner/CMakeLists.txt` 的 **POST_BUILD** 把 `nycdesk_host.exe`、`nycdesk_ffi.dll`、`signaling.json` 拷到 `$<TARGET_FILE_DIR>`（Debug 与 Release 同一份逻辑） |
| 打包目录（如 `unified-release/`） | 拷给别人 | 同一次 POST_BUILD 的产物整目录拷贝；`cmake --install` 也会再装一次 |

- 宿主 exe 的来源是 `native/win_media` 的构建产物（默认 `<repo>/build/win_media/nycdesk_host.exe`，
  可用 `NYCDESK_HOST_EXE` 覆盖）。**找不到时构建期直接 `FATAL_ERROR`** 并给出构建命令——
  留到运行期才报"找不到被控宿主程序"，用户拿着一句无从下手的错误，而修法只有构建者知道。
- 运行时候选顺序：`NYCDESK_HOST_EXE` → exe 同目录 → 上一级 → exe 同目录 `bin\` → 上一级 `bin\`；
  全部候选都写进错误信息，用户复制那段就能定位。

## 5. 日志

- 日志只有**一处呈现面**：左侧「日志」页。主控端 / 被控端页面不再有日志卡片（2026-12-14 用户明令）：
  两页产生的行都进同一个进程级缓冲，宿主输出由控制器 tee 进来（NYCD-258），排障只看这一页。
- 两个来源写进同一份缓冲：
  - 本进程的 Dart 输出，采集点是 `debugPrint`（`installLogCapture()` 在 `main()` 里装）。
    这些调用点**不带 `kDebugMode` 闸门**：release 里也要留下启动、配对、连接与错误这几类行。
  - **宿主进程**（`nycdesk_host.exe`）的 stdout/stderr。宿主是独立进程，它自己把输出写进
    `%LOCALAPPDATA%\NYCDesk\host-<时间戳>.log`；控制器把它的每一行 tee 进面板缓冲（前缀 `[host] `），
    接管来的宿主按 PID 追读同一份文件之后走的也是这条 tee。宿主重启换新进程时面板自动跟到新进程。
    没有这条时日志页在 release 里几乎是空的（2026-12-14 现场：「日志页面实际没有作用，也没有日志」）。
- 缓冲保留最近 500 行，逐行落盘到 `%LOCALAPPDATA%\NYCDesk\logs\desktop-ui.log`
  （超过 4 MB 启动时轮换成 `.1`）。面板、导出与文件是同一批行，不会出现"面板有、文件没有"。
- 打开日志页时**补读历史**：先按行对齐把 `desktop-ui.log`（以及 `.1`）的尾部接回缓冲顶部；
  面板里还没有宿主行时，再从 `host-*.log` 最新一份的尾部补读一块，标题写明取自哪一份文件。
  补读的宿主行照常写进 `desktop-ui.log`，所以导出的文件与面板仍然同源。
- **配对码不进日志**：遮罩发生在**写入处**（不是导出/显示时），`pair_code=`、`pairing_code=`、
  `--pair-code`、`--require-code` 后面跟的码一律换成 `******`（键名保留，排障时看得见"这里原本是码"），
  `desktop-ui.log`、`host-*.log`、面板与导出因此同一个口径。按**键名**锚定、不按"6 位数字"泛化：
  端口（`port=7812`）、帧号、毫秒数不会被误遮。
- 面板提供「复制」「导出」「打开日志目录」「清空」。落盘失败不会拖垮 App：面板仍然可用，
  标题行会写明"写入日志文件失败，仅内存可见"。
- 「清空」（标题行右侧，用户 2026-12-19）只清**这一页看到的**那份内存缓冲：
  `desktop-ui.log`、`.1` 与宿主的 `host-*.log` 一行不动，所以清完再打开一次页面就补读回来。
  不做二次确认（它不删任何文件，代价只是重新打开），但清空之后页面上有一句话写明"磁盘未动"——
  用户点完最想知道的是证据还在不在。**删文件是另一个动作**：需要自己的入口与确认，
  目前没有做，也不从这颗按钮顺手扩权。

### 5.1 级别过滤：只改视图，不改采集（2026-12-14，NYCD-266）

日志页顶部的「全部 / 信息 / 警告 / 错误」是**视图过滤器**，判据是 `logLevelOf()` 按行内容判出的
`LogLevel`（与行着色同一个函数，不另起一套）。语义只有两条：

- **影响**：面板里显示哪些行；「复制」与「导出」拿到的就是当前可见的那些行（排障时贴给别人的
  往往正是"那几条错误"）。档位落进 `desktop-settings.json` 的 `logs_filter`，重启后保持。
- **不影响**：采集与落盘。`LogBuffer` 无论选哪一档都收全部行，`desktop-ui.log` 也照常写全部行。
  这条是刻意的：把过滤做进采集层，症状是"用户复现完才切到错误，前面那几条已经没了"，
  而让他再复现一次未必复现得出来。页面上那行小字写的就是这句，用户不用读文档也能确认证据没丢。

页面行数徽标同时写「最近 N 行 · 显示 M 行」：过滤是视图不是裁剪，总数与显示数必须同时可读。

### 5.2 宿主日志只留最近 10 份（2026-12-14，NYCD-266）

每起一次宿主就新建一份 `host-<时间戳>.log`，而以前**从没人删**：2026-12-14 现场
`%LOCALAPPDATA%\NYCDesk` 下 109 份、共 17 MB，每重启一次再多一份（宿主异常退出还会自动重启，
最多 3 次）。现在每次起宿主**之前**清理一次，只留最近 10 份（`kHostLogFilesKept`，唯一常量来源）：

- 按**修改时间**排，不按文件名里的时间戳排——目录里还有 `host-150.log` 这类手工命名。
- 一份 = 同一时间戳下的全部文件：`.log` 与同名 `.err.log`（脚本归档）以及 `.log.err`（e2e 脚本
  直接重定向）成组处理。主文件先删；它删不掉（正在被宿主写）就整组不动，下一轮再试，
  绝不留下半对。
- 清理失败（被占用 / 没权限 / 目录读不了）**不阻断宿主启动**：写一行
  `[nycdesk] host.logs keep=10 ... failed=…` 就继续。少删几份只是多占几 MB，
  而起不来宿主是用户点了「允许被控」什么都不发生。
- 实现：`apps/desktop_ui/lib/src/controlled/host_log_retention.dart`；接入点在
  `ProcessControlledHostLauncher.start()`，与 `_newLogFile()` 共用 `hostLogDirectory()`
  一个目录来源（写与清必须是同一个目录，否则会安静地清一个空目录）。
- 测试：`apps/desktop_ui/test/host_log_retention_test.dart` 用 15 份假日志断言删到 10 份、
  成对不剩半对；用共享冲突锁住的文件断言"不在删除列表里且不抛"。

## 6. 已知边界（不做假验收）

- **桌面端不走信令**：FFI 直接拨被控端的会话端口，所以状态条里的"连接"指的是这条 P2P 会话通道，
  文案明确写「桌面端直连被控端（不经信令服务器）」。设置页的端点 host/port 因此同时是"配对页预填值"；
  桌面端设置页不再写 `pins`（见 §3.1），用户层的 pin 字段仍归 Android/工具链使用
  （`docs/endpoint-config.md` §4.5 的留白仍在）。
- **被控授权不落盘**：设置页保存的是参数，不是"允许被控"这个状态。重启 App 仍然回到未被控。
