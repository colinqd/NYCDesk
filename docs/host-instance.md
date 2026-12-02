# 被控端单实例、接管与测试档位隔离

被控端页面曾经出现过一条把责任丢给用户的红字：

> 本机已有另一个被控端在运行（PID 28620）：同一设备身份同时注册会互相顶掉，请先停掉它再点「允许被控」

那次的实际进程是摄像头长验证（NYCD-75）留下的测试台，`--duration-ms` 本该自退，跑测试的
线程被重启打断，进程留在后台占着设备身份。本文记录的是**根修**：三层缺一层都会复发。

## 根因

1. **测试台与生产共用设备身份**：bench 起的宿主与用户真实被控端是同一份身份，一个测试残留
   就能锁死产品。
2. **没有单实例所有权**：宿主之间没有互斥，第二个起来的只能"检测到有人在跑"，然后把事实
   甩给用户。
3. **界面没有动作**：红字要求用户去任务管理器找进程，等于把进程管理要求丢给普通用户。

## 测试档位（`--profile test`）

测试台必须显式带上 `--profile test`。它做四件事：

| 行为 | 生产（默认） | 测试档位 |
|---|---|---|
| 锁作用域 | `prod\|<身份目录>` | `test\|<listen 端口>`（端口 0 时 `test\|port0`） |
| 互斥名 | `Local\NYCDesk.Host.prod.<16 hex>` | `Local\NYCDesk.Host.test.<16 hex>` |
| 设置文件 | `%LOCALAPPDATA%\NYCDesk\host-settings.json` | `%LOCALAPPDATA%\NYCDesk\test\host-settings.json` |
| 生产宿主在跑时 | —— | **拒绝启动**，`exit 4`，`reason=production_running` |

另外两条硬规则：

- `--profile test --identity-dir <生产默认身份目录>` 直接拒绝（`exit 2`）：那是"换了个参数
  继续共用身份"，隔离就是假的。
- `--profile test` 走信令必须显式 `--identity-dir`：不显式给，就意味着它要读写生产身份。

### 为什么这样派生不会撞

- **锁名只由"身份作用域"派生**（作用域 → FNV-1a 64 → 16 hex），而作用域在生产档位里就是
  设备身份目录。同一身份必然同名 → 互斥成立；换身份目录就是另一台"设备" → 本就不该互斥。
- **测试档位的作用域里带 `test|` 前缀**，与任何生产作用域不可能同名——即使测试台误配成
  生产身份目录，名字也对不上（并且上一条会直接拒绝启动）。
- **测试档位之间按端口区分**：同一端口只能有一个（它们本来也会抢端口），不同端口可以并行，
  这是并行用例需要的。**不按 PID 派生**：按 PID 派生等于"永不冲突"，两个用例同时跑在同一
  端口上时谁也发现不了对方。
- 名字里不含用户名/机器名：`Local\` 命名空间本身就是按会话隔离的，同一台机器上的另一个
  用户拿不到、也不需要拿到。

## 宿主侧：单实例 + 可接管

启动时（诊断入口 `--print-identity` / `--print-caps` 除外）取一把操作系统级命名互斥
（Windows `CreateMutexW`，Linux `flock`），并在 `%LOCALAPPDATA%\NYCDesk` 写一份**记录**
（`host-instance-<prod|test>-<16 hex>.lock`）：

```
schema=1
profile=prod
pid=1234
parent_pid=5678
start_time=133456789012345678
scope_key=4976857e5a084056
exe=C:\...\nycdesk_host.exe
exe_size=771072
exe_mtime=1796097657333
port=7812
args_sha256=<argv[1..] 以 0x1F 连接后的 SHA-256>
```

记录是**旁路**：写失败不影响互斥（单实例这条底线不因磁盘问题失效），但会让桌面壳无法自动
接管（退化成"一键重起"）。记录放在临时文件 + 原子改名，读的人永远看不到半份。

`parent_pid` 是**生命周期归属**（见下一节）：桌面壳起的宿主写它的 PID，命令行起的写 0。
没有这一行的旧记录解析出来也是 0，于是判据退化成"没有绑定"，不会把整份记录当损坏丢掉。

日志（stdout，机读）：

```
host_instance pid=1234 lock=acquired owner_pid=1234 profile=prod
host_instance pid=1234 lock=adopted  owner_pid=1234 profile=prod stale_owner=4321
host_instance pid=1234 lock=refused  owner_pid=4321 profile=prod reason=another_instance
host_instance pid=1234 lock=refused  owner_pid=4321 profile=test reason=production_running
host_instance pid=0    lock=error    profile=prod reason=no_app_data_directory
```

退出码：`0` 正常；`2` 参数/配置错；`3` 锁被另一个实例持有（交给调用方接管）；`4` 测试档位
撞上正在运行的生产宿主。`3` 不是"失败"，桌面壳会改走接管判定。

**无主锁**（进程被杀、互斥由内核回收、记录还在）走 `lock=adopted`：不拒绝启动，并且留一条
`stale_owner`，否则"为什么接管了"只能靠猜。

## 桌面壳侧：接管而不是报错

「允许被控」时先盘点（锁记录 + 进程命令行），三级处置：

1. **没有同身份宿主** → 正常起进程。
2. **有，且本版本、同配置**（可执行文件路径 + 大小 + 修改时间(秒) 一致，参数摘要逐字节一致）
   → **接管**：不新起进程，界面显示"正在使用已运行的被控端（PID …）"，`debugPrint` 打
   `controlled adopt pid=… reason=same_version_same_config`。
3. **有，但版本/配置不符、或旧版本没有记录、或记录缺失** → 进入 `conflict` 状态，给一个
   「停止并重新启动被控端」的按钮（停进程前核对 PID + 创建时间，避免 PID 复用时杀错）。
   这一层**不是红字**：有出路的事不吓用户。

测试档位进程（`--profile test`）**不阻止启动**：身份是隔离的。界面只给一句提示和一个
「停止测试进程」的按钮。

红字（`failed`）只保留给"自动处理也失败了"：例如停不掉旧进程、宿主起不来。这一状态下仍然
有动作按钮（重新授权）。

## 生命周期归属：宿主跟着桌面端死（2026-12-02，NYCD-92）

### 现场与根因

09:02 有一个 `nycdesk_host.exe`（PID 7856）在跑，而 `nycdesk_desktop_ui.exe` **没有**在跑。
它持有生产档位的锁，于是用户再打开桌面端只会看到"本机已有另一个被控端在运行"——而那个
"另一个"没有窗口、没有托盘、也没有任何入口能停它。

根因不是"宿主与界面分了两个进程"：那个拆分本身是对的（输入后端必须活在被控进程里，
界面进程绝不碰注入）。缺的是**生命周期归属**：谁起的它、活多久、谁负责收尸、界面退出后
它该不该活。没有这条契约，`Process.start` 起来的子进程在 Windows 上会活得比父进程久，
于是一定会出现"进程在、界面没了、锁被占、用户无路可走"。

### 契约

| 谁起的 | 谁负责收尸 |
|---|---|
| 桌面壳（命令行里带 `--parent-pid`） | 桌面壳。它一退出（正常关闭、崩溃、被强杀），宿主走**正常收工路径**退出 |
| 命令行 / 脚本（不带 `--parent-pid`） | 用户。行为与改造前完全一致，不受任何人收走 |

宿主侧（`native/win_media/parent_watch_win.cpp`、`native/linux_media/parent_watch_linux.cpp`）：

- Windows 等的是**父进程句柄**（`OpenProcess(SYNCHRONIZE)` + `WaitForMultipleObjects`），
  不是轮询 PID：PID 会被复用，而句柄信号了就是**那个**进程结束了。
- Linux 轮询 `/proc/<pid>` 的创建时刻（stat 第 22 字段），start time 变了就是"不是它了"。
- 父进程消失后**不自杀**：置 `stop_requested`，让 accept 循环与会话循环各自看到它，走
  "放键 → 关通道 → 会话日志 → 放锁 → 删记录"的正常路径。强杀会把这些全留下 ——
  留一个按下的键在本机（远端的 keyup 不会再来了），留一份记录让下一任只能去捡无主锁。
- 父进程在启动前就已经没了：立刻收工（`host_parent_watch state=gone`），不占锁。
- 拿不到父进程句柄（权限/句柄耗尽）：**降级启动**并留一行 stderr —— 少一层保护不等于被控不能用，
  但下一次复盘必须查得到"这次为什么没有绑定"。

为什么不用 Job 对象的 `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`：那是强杀。宿主来不及放锁、删记录、
停采集，用户下次看到的仍然是"有一个宿主占着身份"。

`--parent-pid` **不进参数摘要**（`HostInstanceArgumentsDigest` 的调用方与
`HostLaunchDescriptor.argumentsDigest` 各自剔除）：它是生命周期参数，不是配置。壳每次启动
自己的 PID 都不同，留在摘要里会让"本版本、同配置"永远不成立，接管就永远不可用。

### 界面必须看得见它

进入被控页时盘一次（`ControlledSessionController.refreshInventory`）。发现本机已有宿主时
**不再只报错**，而是给事实 + 动作：

```
本机已有一个被控端在运行
PID 7856 · 端口 7812 · 启动于 2026-12-02 09:02:11
[接管它]  [停止它]  [重新检测]
```

- 「接管它」只在能证明**同版本、同配置**（参数摘要一致）时出现：接管之后界面会显示配对码，
  猜错就是替用户伪造一个凭证。它走的是与"宿主 exit 3"完全相同的那条判定（`_adoptAfterHeld`）。
- 「停止它」总是出现，动手前核对 PID + 创建时间（PID 会被复用）。

### 孤儿判定

一个活着的生产宿主，如果**没有主人**，就是孤儿。判据只有两条，且都只在有证据时成立：

| 情形 | 判定 |
|---|---|
| 记录里有 `parent_pid`，而这个 PID 不在已证实活着的集合里 | 孤儿 |
| 记录里没有绑定，系统报的父进程 PID 也不在了（或根本没有） | 孤儿 |
| 主人还活着 | 不是孤儿（照旧走 接管 / 版本不符） |
| **查不动**（`tasklist` 失败、非 Windows） | 不断言。宁可漏判一个孤儿，也不要给出一个指向健康宿主的「停止它」 |

孤儿**不静默接管**，即使参数摘要一模一样：它不会随本界面退出，接管等于把同一个坑留给下一次。
界面上只给「停止它」。

锁记录里 PID 被别的进程复用时（创建时间对不上），记录归到 `stale`：那个宿主已经死了，
内核早已回收互斥，新宿主会走 `lock=adopted` 直接接管 —— 不需要用户做任何事，也**绝不能**
按记录的 PID 去杀（那会杀掉一个与本产品无关的进程）。

## 已知边界

- **接管来的宿主没有 stdout**：控制器拿不到它的会话事件，所以"在线/有会话"只按端口与
  PID 轮询判断，精确到"它还活着"。会话内的帧率/注入计数只对**自己起的**宿主有效。
- 锁记录的 `exe_mtime` 在壳这一侧只有秒级精度（Dart `FileStat.modified` 实测丢亚秒），
  因此比较按秒；同路径 + 同大小 + 参数摘要已足够严格。
- `--instance-dir` 只给联调/验收用（把记录写到临时目录）。桌面壳**永远**读
  `%LOCALAPPDATA%\NYCDesk`。
- 测试台清理仍然要求脚本在 `finally` 里 kill 自己起的宿主（`tools/test/host-instance-accept.ps1`
  是范本）。单实例锁是兜底，不是"可以不管进程残留"的许可。
- 「会话进行中父进程消失」的端到端验收**只到平台边界**：`host_parent_gone`（ctest）用的是
  记录型注入后端，断言的是"哪个扫描码被 `ReleaseAll` 抬起"，**不**证明 `SendInput` 落到了
  用户桌面的某个窗口。后者只能在有窗口的真机上手工验（见 `docs/test-injection-gate.md`）。
  这条边界是刻意的：测试不许有能力往真实桌面注入（2026-11-30 事故）。

## 验收

```powershell
# 跨进程：真宿主写记录、壳那份 Dart 盘子读记录（需要先构建 nycdesk_host.exe）
$env:NYCDESK_HOST_E2E_EXE = "<...>\nycdesk_host.exe"
cd apps/desktop_ui; flutter test -j 1 test/host_instance_e2e_test.dart

# 其中「父进程消失 → 宿主收工」与「父进程本来就不在 → 立刻收工」两条要用真宿主跑：
# 它们断言的是退出码 0 + 记录被删 + 下一个宿主走 acquired（被强杀时会是 adopted）。

# 会话进行中父进程消失（NYCD-95）：两个真进程 + 真 SRP 会话 + 记录型注入后端。
# 断言 exit 0 / session.done / 实例记录被删 / **具体扫描码被 ReleaseAll 抬起**。
# 不看 input_stats（NYCD-21：注入计数正常 ≠ 按键到位），也不给测试注入真实桌面的能力。
ctest --test-dir build/ci/common-mingw-debug -R host_parent_gone --output-on-failure   # MinGW
ctest --test-dir build/win_media -R host_parent_gone --output-on-failure                # MSVC

# 真实投递（Linux / WSL2，Xvfb + XTest）：一个真 X 窗口收到同一个 keycode 的 KeyPress 与
# KeyRelease，且宿主把释放归因为「父进程退出」。这条验的是 XTest 的**落点**，
# 上面两条验的是平台边界。只用自己起的 Xvfb :99，不碰用户的 DISPLAY。
bash tools/test/e2e/parent-pid-linux-e2e.sh build/linux_host/nycdesk_host build/linux_host/nycdesk_client

# 纯 CLI：acquired / refused(exit 3) / 测试档位(exit 4) / --parent-pid 收工(exit 0)
#         / adopted(stale_owner) / 收工无残留
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/host-instance-accept.ps1 `
    -HostExe "<...>\nycdesk_host.exe"
```
