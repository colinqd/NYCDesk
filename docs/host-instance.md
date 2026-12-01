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

## 已知边界

- **接管来的宿主没有 stdout**：控制器拿不到它的会话事件，所以"在线/有会话"只按端口与
  PID 轮询判断，精确到"它还活着"。会话内的帧率/注入计数只对**自己起的**宿主有效。
- 锁记录的 `exe_mtime` 在壳这一侧只有秒级精度（Dart `FileStat.modified` 实测丢亚秒），
  因此比较按秒；同路径 + 同大小 + 参数摘要已足够严格。
- `--instance-dir` 只给联调/验收用（把记录写到临时目录）。桌面壳**永远**读
  `%LOCALAPPDATA%\NYCDesk`。
- 测试台清理仍然要求脚本在 `finally` 里 kill 自己起的宿主（`tools/test/host-instance-accept.ps1`
  是范本）。单实例锁是兜底，不是"可以不管进程残留"的许可。

## 验收

```powershell
# 跨进程：真宿主写记录、壳那份 Dart 盘子读记录（需要先构建 nycdesk_host.exe）
$env:NYCDESK_HOST_E2E_EXE = "<...>\nycdesk_host.exe"
cd apps/desktop_ui; flutter test -j 1 test/host_instance_e2e_test.dart

# 纯 CLI：acquired / refused(exit 3) / 测试档位(exit 4) / adopted(stale_owner) / 收工无残留
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/host-instance-accept.ps1 `
    -HostExe "<...>\nycdesk_host.exe"
```
