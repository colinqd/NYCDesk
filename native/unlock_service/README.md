# native/unlock_service —— SYSTEM 助手服务（远程解锁）

一个 Windows 服务（`NYCDeskInput`，`SERVICE_WIN32_OWN_PROCESS`）+ 一条本机命名管道 +
六个请求（`ping` / `inject_key` / `inject_mouse` / `unlock` / `start_lock_screen` / `stop_lock_screen`）。它是「远端在锁屏/登录界面上
输入口令」这条能力的执行端：登录界面在 Winlogon 安全桌面上，只有 SYSTEM 权限、且位于
**目标用户会话**的进程才能 `OpenInputDesktop` + `SetThreadDesktop` 之后把输入送上去。

交付形态（2026-12-05）：管道 + 双向认证 + **跨会话投放**（会话内助手）+ 安全桌面注入 +
安装/卸载/状态查询闭环。真机验收（锁屏后用手机解锁）需要用户手动做一次，见文末「验收」。

## 组成

| 文件 | 作用 |
|---|---|
| `src/protocol.cpp` | 定长头（20B）+ 载荷 + HMAC-SHA256 尾；**v2 握手**（服务端证明 + 会话密钥派生） |
| `src/control.cpp` | 控制命令解析 + `sc.exe` 安装计划 + 安装布局/复制计划 + 助手投放参数 |
| `src/client.cpp` | 宿主侧 `UnlockClient`（握手 + 结论分类）与服务端 `RequestHandler`（握手状态机、重放守卫） |
| `src/keyfile.cpp` | 会话密钥文件（原子写 + 收窄 DACL；**密钥永不上管道**） |
| `src/pipe_win.cpp` | 命名管道实例（ACL）+ 客户端令牌校验 + 带截止时间的读写 |
| `src/inject_win.cpp` | 同会话的 `OpenInputDesktop` + `SetThreadDesktop` + `SendInput`；把 `unlock` 交给助手 |
| `src/helper_win.cpp` / `src/helper_input_win.cpp` | **会话内助手**：`CreateProcessAsUser` 投放进目标会话，锁屏校验后逐字符输入口令（输入/凭据面动作在 `helper_input_win.cpp`） |
| `src/lock_share.cpp` / `src/lock_share_win.cpp` | 锁屏共享段布局（128B 头 + 4 帧 + 输入环）与 SYSTEM 侧对象创建、令牌、ACL |
| `src/lock_helper_win.cpp` / `src/lock_helper_share_win.cpp` / `src/lock_helper_input_win.cpp` | **锁屏画面助手**：跟随当前输入桌面、15fps 采集锁屏画面、消费输入环并 `SendInput`；锁态复核 + 桌面跟随（会话解锁或宿主心跳消失才退出） |
| `src/lock_screen_host_win.cpp` | 宿主侧 `LockScreenChannel`：起共享、打开共享段，包装成 `CaptureBackend` / `InputBackend` |
| `src/auto_unlock.cpp` | 自动解锁凭据文件（功能 2）的格式：开关位 + 已学习位 + DPAPI 密文；纯逻辑 |
| `src/auto_unlock_win.cpp` | 同一份凭据的 DPAPI 机器域加解密与原子落盘（ctl 写、宿主读） |
| `src/install_win.cpp` | 安装落地：复制进 `%ProgramFiles%\NYCDesk\unlock` + 收窄目录 DACL；卸载时删除 |
| `src/service_win.cpp` | SCM 状态机、管道循环、每条连接的身份校验与请求分发 |
| `src/service_main.cpp` / `src/ctl_main.cpp` | 两个 exe 的入口（服务/安装 与 宿主侧客户端/诊断） |
| `scripts/*.cmd` | 管理员用的安装/卸载入口（只转调 exe，参数只有一份） |

## 部署（一次，管理员）

需要管理员的原因只有两条：① `sc create` 登记 SYSTEM 自启服务；② 往 `%ProgramFiles%` 写文件，
并把那个目录的 DACL 收窄成「SYSTEM / Administrators 可写，其他用户只读+执行」。
第②条不是洁癖：`binPath` 指向一个用户可写的目录，等于让任何能写那个目录的人在下次开机时
以 SYSTEM 执行任意代码。

```bat
:: 管理员命令提示符；装好并启动，然后给**当前登录的管理员账户**授予启停权限（之后设置页不再弹 UAC）
cd /d <仓库>\build\ci\common-mingw-debug\unlock_service
nycdesk_unlock_service.exe install
```

或用脚本（它只转调上面那条命令）：`scripts\install-service.cmd`。

```
卸载：nycdesk_unlock_service.exe uninstall      # 注销服务 + 删除 %ProgramFiles%\NYCDesk\unlock
状态：nycdesk_unlock_ctl.exe status [--json]    # SCM 实查，不需要密钥、不需要管理员
启停：nycdesk_unlock_ctl.exe service on|off     # 设置页「接受远程解锁请求」走的就是这条
自动：nycdesk_unlock_ctl.exe auto-unlock status|on|off|forget [--json]   # 设置页「锁屏时自动输入已存密码」
      forget = 清除已学密码（改过 Windows 口令之后用；之后要重新打开开关并手动解锁一次）
```

`install` 可重复执行，三种情况各走一条明确的路（进程输出的第一行就是 `install action=`）：

| action | 什么时候 | 做什么 |
|---|---|---|
| `Fresh` | 服务不在 SCM 里 | 建目录 → 复制两个 exe → `sc create … binPath=<安装目录>` |
| `Migrate` | 服务在，但登记的 `binPath` 在**别处**（旧构建目录、旧安装路径） | 建目录 → 复制 → `sc config binPath=<安装目录>`：把它迁过来，不当成「已是该版本」跳过 |
| `Repair` | 服务在，登记的已经是安装目录那份（或查不到） | 建目录（已存在就只收窄 DACL）→ 复制（源=目标时跳过）→ 幂等地写回 `binPath` 与自启 |

安装目录是**逐级建**出来的：`%ProgramFiles%\NYCDesk` 在多数机器上本来就不存在，单层
`CreateDirectoryW` 会以 `ERROR_PATH_NOT_FOUND(3)` 失败（NYCD-155）。失败时报错会点名**哪一级**、
带 win32 码；只有 `ERROR_ACCESS_DENIED` 才说「需要管理员」，路径不存在/只读盘/被占用各自是一句话。
装完打印的 `registered_bin_path=` 是从 SCM **读回来**的值，不是回显我们传进去的那份。

## 升级（SYSTEM 通道，需要管理员 / UAC）

已安装的服务通过 `C:\ProgramData\NYCDesk\upgrade\` + SYSTEM 计划任务 `NYCDeskUpgrade`
升级（每分钟扫一次暂存目录）。该目录只允许 SYSTEM / Administrators 写，普通用户只读+执行；
部署新版本需要管理员（UAC），用 `packaging/windows/upgrade/stage-upgrade.ps1` 或手动提权复制。
脚本、安装/修复通道、验证步骤与取舍说明见 `packaging/windows/upgrade/README.md`。

## 协议（本机 IPC，与三端 wire 协议无关）

| 帧 | 谁发 | 载荷 |
|---|---|---|
| `Hello`(5) | 客户端 | 32 字节 nonce |
| `HelloAck`(0x85) | 服务端 | 32 字节 nonce + 32 字节证明 `HMAC(key, "NYCDesk-unlock-hello-v2"‖c‖s)` |
| `Ping`/`InjectKey`/`InjectMouse`/`Unlock` | 客户端 | 见 `protocol.hpp` |
| `StartLockScreen`/`StopLockScreen` | 客户端 | 目标矩形/屏标识；Start 回 32 字节令牌 |
| `GetCaps`/`CapsAck` | 客户端/服务端 | 能力位（`kServiceCaps`）；**旧服务不认识它，会在解码处断链** |
| `Pong`/`KeyAck`/`MouseAck`/`UnlockAck`/`LockScreenAck` | 服务端 | 状态 + ≤96 字节诊断（Start 的令牌在 ack 之后单独给出） |

握手之后所有帧用派生密钥 `HMAC(key, "NYCDesk-unlock-session-v2"‖c‖s)` 封 MAC。
v1（只加 HMAC、载荷明文）已被删除，**没有降级开关**：管道名对同机任何进程都不是秘密，
谁先占住管道名谁就会拿到口令。

## 四条安全边界（都写进了代码与用例）

1. **密钥不经过管道**：宿主每会话用 CSPRNG 生成 32 字节落盘（DACL = 所有者 + SYSTEM），服务每次连接时读。
2. **先认人再谈消息**：管道 ACL 只放行 SYSTEM / Administrators / 目标会话用户；连接后按令牌确认会话号、
   SID 与完整性级别（≥ Medium）；**先完成握手**，未握手的请求一条都不执行（不回包，直接断开）。
3. **单调序号**：每条请求自增，服务端按连接维护最大值；重放一律拒。
4. **口令只走匿名管道**：助手进程的口令不在命令行（进程列表全机可见），口令本身不进日志（只记长度），
   不回显进 ack；口令缓冲与 `INPUT` 数组用完即清零。

## 解锁的执行路径

```
宿主(会话 1) --UnlockClient--> 管道 --> 服务(会话 0) --> CreateProcessAsUser(SYSTEM 令牌, 会话 1,
    lpDesktop=winsta0\default) --> 助手 --> 锁态判据（见下：LogonUI 存活 / 输入桌面 Winlogon）
    --> 打开/绑到安全桌面（已在 Winlogon 直接绑；幕布态掀幕布等系统自己切，绝不自己 SwitchDesktop）
    --> 激活凭据面 --> Enter + 清空 + 点击 --> 逐字符扫描码输入（UNICODE 兜底）--> Enter
    --> 轮询 LogonUI 是否退出直到不再锁着
```

**判据（`src/session_lock_win.cpp`，助手/服务/宿主共用一份）** 是三条现场事实的组合：

| 事实 | 能证明「锁着」 | 能证明「没锁」 | 谁能读 |
|---|---|---|---|
| 前台窗口属于 `LockApp.exe` / `LogonUI.exe`（只比 PID，不打开进程） | ✅ | ✅（天然按会话划分） | 会话内的任何进程（含**非提权宿主**） |
| 当前输入桌面名叫 `Winlogon` | ✅ | ❌（时钟锁屏的输入桌面就是 `Default`） | 会话内的任何进程 |
| 目标会话里 `LogonUI.exe` 存活 | ✅ | ✅ | 只有 SYSTEM（非提权对 SYSTEM 进程 `ProcessIdToSessionId` 必败） |

三条都不成立 = **不知道**（不猜、不打字）。`WTSSessionInfoEx` 的 `SessionFlags` **不用**：
实测记录互相矛盾（NYCD-322 现场锁屏/解锁都读到 0，而 `WTS_SESSIONSTATE_LOCK` 恰好是 0；
本批同一台机器解锁态读到 1），只留作日志证据（`wts_flags=…`）。

**可观测性不同，判据同源**：宿主是非提权进程，`OpenDesktop(Winlogon)` 与
`ProcessIdToSessionId(SYSTEM 进程)` 实测都被拒，它只有「前台」这一条；服务与助手（SYSTEM）三条都读得到。
所以「宿主看到的状态」与「助手看到的状态」可以不同 —— 宿主那边靠**轮询去抖**兜住
（解锁要连续两次读数一致才上报，见 `native/win_media/session_control_win.cpp`），
而不是靠假设两边一定一致。

失败一律**不重试**：`WrongPassword`（口令被拒或输入没到口令框——安全桌面上这两者无法区分）、
`NotLocked`（此刻不是锁屏态，拒绝注入）、`Unavailable`（没有交互会话/助手起不来/权限不足/安全桌面不可达）。
助手退出码 3（不是锁屏态）与 6（锁着但打不开或切不到 Winlogon 桌面）分开：前者「不需要解锁」，
后者「该解锁但我到不了那个桌面」，运维与客户端的下一步动作完全不同。

诊断落盘：助手把会话号、桌面名、LogonUI、退出原因追加到
`%ProgramData%\NYCDesk\NYCDeskInput\helper-logs\helper-<会话>.log`（目录只允许 SYSTEM / Administrators 访问，不含 BU 读；拒绝重解析点、超过 512KB 整份重写；日志只记长度/状态/错误码，口令、扫描码序列与 sha8 指纹一律不进；`OutputDebugStringA` 只在调试器会话里可见，
NYCD-322 的现场因此一个字都没留下来）。只看现场不注入：`nycdesk_unlock_service.exe helper --session N --diag`。

## 锁屏画面共享（功能 2，COL-73/85）

锁屏之后宿主不再从普通桌面采集：`session::LockScreenChannel` 向服务请求一次 `StartLockScreen`，
服务生成随机令牌、按「SYSTEM + 目标会话用户 SID」建共享段与事件，并投放 `lock-screen-helper`；
助手 `OpenInputDesktop` + `SetThreadDesktop` 跟随**当前输入桌面**（锁屏界面可能落在 Default 幕布态
或 Winlogon，由系统决定），按 DDA → PrintWindow → GDI `BitBlt` 的顺序采集（含手动绘制光标）
写入四缓冲帧槽，同时从输入环取键鼠/滚轮/Unicode 事件在原线程 `SendInput`。
宿主把这套共享段包装成 `CaptureBackend`（`CaptureLevel::LockScreen`）与 `InputBackend`，
锁状态变化时与 `LockedInputRouter` 一起切换；解锁时停共享、换回原采集后端。

宿主把**起不来的原因**回报主控端（`session.lock_share_state`，schema_rev 32）：四种原因
（服务不可达 / 服务忙 / 组件过旧 / 本侧起不来）分别对应四个不同的下一步，主控端据此显示
一句能照做的话，而不是让用户在黑屏前猜是不是断线了。关掉共享只在**真的在共享**时推送
`Stopped`，否则会把那条失败原因抹掉。

锁屏画面里的按键走**与解锁同一把跨进程注入互斥**（`Global\NYCDeskInjectorSlot`，
`src/inject_slot_win.cpp`）：自动/手动解锁正在往登录框里逐字符输入口令时，画面输入这一批
**整批丢掉**（不排队、不交错）。不排队的理由：等互斥释放时已经是几秒前的手指动作，
补打出去只会和用户当前的输入对不上，比丢掉更糟。

三道闸门保证只动真正的锁屏：

1. 宿主只在锁态判据（LogonUI 存活 / 输入桌面已是 Winlogon）成立时起共享；`LockedInputRouter` 在锁定且无通道时**拒绝**输入；
2. 助手每 500ms 复核「会话仍锁定」，并跟随当前输入桌面采集（桌面名变了就 `SetThreadDesktop`）；锁态/桌面判据不再因桌面名变化而退出（会话解锁或宿主心跳消失才退出，另有宿主要求停止与连续全黑重建出口）；
3. 服务只接受目标会话用户（或管理员）发起的 Start，共享对象名带随机令牌，令牌只经认证管道下发。

UAC 的安全桌面同样是 `Winlogon`，但那时会话**没有锁定**，所以第 1、2 条会把它挡在门外。

## 自动解锁（功能 2，2026-12-19）

用户口径：**开关默认关；开启后要先用主控端手动远程解锁成功一次**，宿主才会把这次的口令
加密存下来。设置页只有开关 + 状态行（已关闭 / 待学习 / 已学习），没有密码框。

```
设置页打开开关 ──> 凭据文件 enabled=true, learned=false（待学习）
主控端手动解锁 ──> 宿主 session.unlock 注入点拿到口令
                     ├─ 失败（WrongPassword/NotLocked/Unavailable）─> 丢弃，不写盘
                     └─ 成功（WTS 确认已解锁）──────────────────> DPAPI 加密写盘，learned=true
下一次锁屏 + 有控制器会话 ──> 宿主解密口令 → 同一条助手管道注入
```

- 存的位置：`%LOCALAPPDATA%\NYCDesk\auto-unlock.dat`（DPAPI **机器域** + 固定 entropy，
  原子替换写入；密文上限 2 KiB）。**不进日志、不进协议、不进命令行**。
- 触发策略（`native/common/src/session/auto_unlock.cpp`，假后端单测钉住）：一次锁屏只试一次；
  主控端刚点过「锁屏」的那一轮不自动解锁（否则功能 3 会被自己立刻撤销）；**连续失败 3 次才停手，
  成功一次即清零**。计的是「连续失败」而不是「总次数」：按总次数算的话，一天锁屏 3 次、每次密码都对
  的用户会在第 4 次起静默不再自动解锁，而设置页还写着「已学习」——「用久了就失效」比没有上限更难查。
  这个计数是**进程级**的（不随会话重连、开关切换或凭据变更清零）：跟着会话清零等于给远端一个
  「断线重连就能无限试口令」的入口；闸门忙那一次（根本没执行）不计入。
- **改过 Windows 口令之后**：`auto-unlock forget` 删凭据与「可能已过期」标记。`learned=true`
  之后学习闸门永久关闭、手动解锁不会覆盖旧密文，所以这是唯一补救入口；删完之后要重新打开开关
  并手动解锁一次才会重新学会。设置页的「清除已学密码」按钮带确认，调的就是这条命令。
- 连续失败用满时，宿主在凭据旁留一个空标记 `auto-unlock.stale`（与凭据同目录）。ctl 的
  `auto-unlock status --json` 增 `stale` 字段，设置页据此把状态行改成「已学习（口令可能已过期）」
  并给出两步动作。**为什么是旁路文件**：凭据由 ctl 与宿主两处读改写，把宿主的高频状态写进
  同一个文件，会在「点开关的同时恰好有一次自动尝试」时把开关翻回去。
- 连续失败预算与**凭据**同生命：凭据不存在（从未学过 / 刚 forget）或新凭据落盘时归零。
  后者（`OnLearned`）必须与「解锁成功」分开：手动解锁成功只证明用户刚输入的那份口令，
  旧密文可能仍然是错的 —— 拿它清零预算，用户每锁一次屏就白撞一次账户锁定策略。
- 自动尝试与主控端手动解锁**共用一把进程内互斥**（`native/win_media/session_control_win.cpp`）：
  自动那次正在注入时，手动请求立刻返回失败并带「已有一次解锁正在进行」的说明（不排队，避免用户
  已经手动输入之后又冒出一次自动注入）；反过来也一样，手动进行中的自动尝试直接跳过。
  服务侧另有一层跨进程仲裁：注入槽被锁屏画面输入占着时回 `AckStatus::Busy`（不是
  `Unavailable`），宿主把它映射成「跳过」而不是「失败」——「没执行就不计预算」由此没有例外。
- 风险随交付声明：存了机器口令之后，**拿到配对码的人连上即可进桌面**（配对码是唯一门槛）；
  本机管理员账户能解密这份密文（机器域 DPAPI 的固有代价），所以文件放在用户目录而不是全机可读目录。

## 已知边界

- **多屏坐标**：`inject_mouse` 按整块虚拟桌面归一（单屏正确）；多屏要接 `DisplayMap` 的两步换算。
- **文本注入**：只有 `inject_key`/`inject_mouse`，没有通用 `inject_text`。
- **跨会话的键鼠**：`inject_key`/`inject_mouse` 仍只服务同会话连接，跨会话回 `UnsupportedDesktop`
  ——解锁本身不需要它们（解锁由助手在安全桌面上完成），解锁之后的正常控制走会话内的宿主直连路径。
- **锁屏画面的真实链路**：共享段 + 安全桌面采集/注入的端到端验收需要真人锁屏（见下节 DEFERRED），
  自动化测试只覆盖共享段布局、坐标映射、路由与协议编解码，不向真实安全桌面注入输入。
- **共享段同步**：跨进程用普通字段 + `MemoryBarrier` 的 seqlock（四缓冲），没有用 `std::atomic`；
  MinGW 自测通过，MSVC `/W4 /WX` 编译通过，但真实锁屏下的长时间稳定性仍是 DEFERRED。
- **前置设计文档冲突**：原 E9 预研稿（未冻结，已随 2026-12-24 过期文档清理删除）写的是「服务不代为注入」，
  与本交付不一致，需要随评审更新。

## 验收（需要人做的那一步）

自动化测试**不得**向用户真实桌面/安全桌面注入输入（CREW 铁律）。所以「锁屏后用手机解锁」
这条只能由用户手动验收，步骤见原 NYCD-153 交付报告的 DEFERRED 一节（报告已随 2026-12-24 过期文档清理删除）。功能 2 的
验收多两步：锁屏后远程画面应显示 Windows 登录界面（不是黑屏），且在该画面里用手机/桌面端
点击输入框位置能输入字符、能按回车。
