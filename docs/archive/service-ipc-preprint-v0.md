> 状态：**历史（2026-12-10 归档）**。本文是服务/凭据 IPC 的 v0 预研稿（未冻结），
> 已被 `native/unlock_service` 的阶段 1 实现取代；其中「服务不代为注入」「当前不存在任何服务进程」
> 等结论与今天的实现相反。保留它是因为 E9 评审材料与历史报告仍引用它的威胁模型 T-1…T-9。
> 当前实现与边界以 `native/unlock_service/README.md` 为准。

# 服务与凭据 IPC 预研（v0 轮廓）

> 状态：**预研稿（未实现、未冻结）**，供 E9 外部安全评审使用。
> 归属：E9「IPC 预研」交付物；实现与冻结均需评审方结论，当前代码中**不存在**任何服务进程、命名管道或凭据接口。
> 依据：`coord/decisions.md`（D-005 P1 范围、D-018 CSPRNG、D-026/D-027 TLS 策略）、`docs/contracts.md`。
> 原则：冻结的微信/协议结构一律不猜、不改写；本文只描述 NYCDesk 自身的进程间边界。

## 1. 为什么要 IPC（问题陈述）

当前 P1 的形态是「用户会话内一个 host 进程」：`nycdesk_host` 由用户启动，直接持有媒体引擎与输入后端；
pin 目前由 `--tls-pin` 显式传入，`crypto/pin_store`（TOFU 落盘）已备但**尚未接入**。这带来三个 P1 之外的需求：

1. **常驻与自启动**：无人值守时需要在用户登录前/登录后自动可用（Windows 服务 + 会话内代理）。
2. **权限分层**：捕获/注入需要用户会话桌面；未来的锁屏、开机自启、驱动类能力需要更高权限——不能把整个 host 提权。
3. **凭据收敛**：配对码、pin 文件、将来的设备凭据不应散落在任意用户可写的目录。

这三件事共同要求「高权限服务」与「用户会话进程」之间存在一条**可认证的本地 IPC**。本稿给出 v0 轮廓与威胁模型，
**不包含实现**。

## 2. 范围与硬约束

| 项 | 约定 |
|---|---|
| 进程拓扑 | v0 只考虑「1 个 LocalSystem 服务 + 每会话 1 个用户态代理」；多用户同时在线不在 v0 |
| 传输 | 命名管道（`\\.\pipe\nycdesk-*`），不做本地 TCP（避免任何网络可达面） |
| 消息 | 复用 `transport/framing` 的定长头 + 长度前缀；**不新增协议 rev**，与 `docs/contracts.md` rev=2 保持一致 |
| **凭据（目标态）** | 一律 DPAPI 封装后落盘，禁止明文；凭据永不进入日志。**P1 现状见 §4.4「现状」条，DPAPI 尚未启用** |
| 提权 | 服务**不**代为注入输入、不代为捕获屏幕；这两件事只发生在用户会话代理内（UIPI 与桌面归属决定） |
| 冻结范围 | 不描述、不猜测微信客户端内部结构；IPC 只承载 NYCDesk 自己的控制消息 |

## 3. 威胁模型（本地攻击者视角）

假设攻击者可以在同机取得**普通用户**权限，可能已有一个进程；不考虑物理接触与内核级 Rootkit。

| 编号 | 威胁 | 后果 | v0 控制 |
|---|---|---|---|
| T-1 | 低权限进程连接服务端管道冒充控制端 | 下发输入、读取候选地址 | 服务端校验客户端令牌 SID + 会话号 + 完整性级别；ACL 只放行目标用户 SID |
| T-2 | 管道名抢占（squatting）：恶意进程先创建同名管道，诱导代理连上去 | 代理把凭据交给攻击者 | 代理端先 `CallNamedPipe`/`CreateFile` 失败即拒；校验服务端 PID 的映像路径与签名；服务端只由 SCM 启动 |
| T-3 | 服务被替换/侧加载 | 全量失守 | 服务二进制签名 + 安装目录 ACL（仅 Administrators 可写）+ 不加载当前目录 DLL |
| T-4 | pin/凭据文件被同用户其他进程读取 | 中间人可被长期接受 | DPAPI（`CRYPTPROTECT_LOCAL_MACHINE` 仅服务侧；用户侧 `CurrentUser`）+ 文件 ACL + 目录仅本用户可写 |
| T-5 | Session 0 隔离缺失（服务直接碰桌面） | 注入/捕获落到错误桌面 | 服务只做代理生命周期与凭据；所有桌面操作在用户会话代理内 |
| T-6 | PID 复用/TOCTOU：查到的 PID 已换成别的进程 | 误信恶意进程 | 用管道句柄 `GetNamedPipeClientProcessId` 取 PID 后**立即** `OpenProcess` 取令牌并比对 SID/会话/IL；不缓存 PID |
| T-7 | 提权注入：低 IL 进程借服务之手向高 IL 窗口注入 | 权限提升 | 服务不提供注入通道；代理在用户会话内按现有 UIPI 规则失败即报错 |
| T-8 | 重放/日志泄漏 | 会话被重放、配对码泄漏 | 握手带 32 字节 nonce + 单次会话密钥；日志脱敏（pairing code、pin、SID 不落盘） |
| T-9 | 拒绝服务：恶意进程刷连接 | 代理不可用 | 管道实例数上限 + 每用户单实例 + 超时踢出 |

## 4. v0 轮廓

### 4.1 对象与命名

- 服务：`NYCDeskSvc`（LocalSystem，`SERVICE_AUTO_START`），只暴露一条控制管道。
- 代理：`nycdesk_agent.exe`（用户会话，随登录启动）。
- 管道：`\\.\pipe\nycdesk-ctl-v0`，`PIPE_REJECT_REMOTE_CLIENTS`，实例数 4，消息模式。

### 4.2 服务端管道 ACL（`SECURITY_DESCRIPTOR`）

| 主体 | 权限 |
|---|---|
| `SYSTEM` | `GENERIC_ALL` |
| `BUILTIN\Administrators` | `GENERIC_ALL` |
| 当前登录用户 SID（运行时解析，不写死） | `FILE_GENERIC_READ | FILE_GENERIC_WRITE` |
| `Everyone` / `ANONYMOUS` | 无（不继承） |

要点：不授予 `FILE_CREATE_PIPE_INSTANCE`（防 T-2 的「再建一个实例」形态），DACL 不继承父目录。

### 4.3 握手（双向认证，单轮）

```
代理 → 服务: IpcHello { proto_rev, agent_pid, session_id, nonce_c[32] }
服务 → 代理: IpcHelloAck { proto_rev, svc_nonce_s[32], hmac_s }   // hmac_s 用代理公钥/预置密钥
代理 → 服务: IpcAuth { hmac_c, dpapi_blob? }
```

- 服务端认证代理：`GetNamedPipeClientProcessId` → `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)` →
  `OpenProcessToken` → 取 `TokenUser` SID、`TokenSessionId`、`TokenIntegrityLevel`；要求
  SID ∈ 本机交互用户、session 与管道创建会话一致、IL ≥ Medium。
- 代理认证服务端：校验服务端进程映像路径位于安装目录、`WinVerifyTrust` 通过、且 `svc_nonce_s` 的 HMAC 正确。
- 任何一步失败：立即断开，不返回细节（防探测）。

### 4.4 凭据与 pin

- **现状（P1，2026-11-24）**：pin 由启动参数 `--tls-pin <64 hex>` 显式提供；`crypto/pin_store`
  虽已具备原子写/文件锁/文件 DACL，但**尚未接入产品路径**。落盘为明文（pin 本身是公钥哈希，不是私钥），
  父目录权限未加固，**未使用 DPAPI**。下文 DPAPI 与「目录仅本用户可写」均为 IPC/服务落地的**目标态**，
  不是 P1 现状。
- 服务侧保存设备级凭据（DPAPI LocalMachine + 服务账户 ACL）；用户侧保存 per-user pin（DPAPI CurrentUser）。
- `crypto/pin_store` 的 P1 遗留项（无 ACL、无文件锁）在 IPC 落地前必须先补：**原子写（临时文件 + `MoveFileEx` 替换）**、
  显式 ACL、读失败即报错（现有语义已满足「不静默」）。

### 4.5 明确不做（v0）

- 不做 ALPC/COM 自定义接口；不做跨用户共享会话；不做远程（SMB/RPC over TCP）访问；不承载媒体流。

## 5. 与现有组件的关系

| 现有组件 | 关系 |
|---|---|
| `transport/framing` + `transport/channel` | IPC 消息复用同一套帧格式；不引入第二套编解码 |
| `crypto/srp6a` | **不用于** IPC（本地已由令牌认证）；仍只用于网络配对 |
| `crypto/pin_store` | 由代理/服务按上面 4.4 的存储策略使用 |
| 输入/捕获后端 | 始终在用户会话代理内；服务不碰桌面（T-5/T-7） |

## 6. 未决问题（需评审方给结论）

| 编号 | 问题 | 影响 |
|---|---|---|
| Q1 | 是否需要「登录前可用」？若需要，代理必须在登录界面（Winlogon 桌面）运行，安全要求显著上升 | 决定 v0 是否引入 `UIAccess` |
| Q2 | 多用户/快速用户切换是否在 v1 范围 | 决定管道是否 per-session 命名 |
| Q3 | 服务端认证是否强制 Authenticode（离线机器无时间戳/无根证书时如何策略） | 决定 T-2/T-3 的强度 |
| Q4 | 是否允许非安装目录的调试版代理连接（开发态开关是否可接受） | 与 T-1/T-3 冲突，需明确默认关闭 |
| Q5 | 凭据是否需要跨会话共享 | 决定 DPAPI scope |
| Q6 | 审计日志落盘位置与保留期（是否记录 SID/会话） | 与 T-8 脱敏要求相关 |
| Q7 | 服务崩溃/升级期间的代理行为（拒绝服务 vs 降级为直连） | 决定失败开放/关闭 |
| Q8 | 是否引入 `SECURITY_CAPABILITIES`（AppContainer）限制代理 | 影响 P2 的沙箱化 |

## 7. 评审关注点（自评）

1. **认证顺序**：必须先认证再交换任何可用信息；`IpcHello` 只带 nonce，不带路径/端口。
2. **PID 竞态**：只用管道句柄绑定的 PID，且取令牌与比对之间不释放句柄。
3. **不做「服务代注入」**：这是 P1-8 已实测的 UIPI/IL 边界（见 `reports/evidence/p1-8-sendinput/README-20261124.md`），
   低 IL 或跨会话上下文的注入会静默失效，服务代注入既不安全也不可靠。
4. **失败关闭**：任何认证不确定一律断开，不提供「兼容模式」。
