# NYCD-187 Linux 上 5 条测试失败：解析器只认 Windows

## Outcome

分支 `fix/NYCD-187-linux-portability`，代码提交 `87c9b821`（其后唯一的提交只加本报告）。
Windows `flutter test -j 1`：**767 通过 / 2 跳过 / 0 失败**；Linux（WSL2 Ubuntu 22.04）同一棵树：
**767 通过 / 2 跳过 / 0 失败**。改前基线 760/2（Windows），本批新增 7 条平台感知用例。

### 根因

不是"测试写错了"。用例断言的两条契约本来就是平台中立的——"文件存在就该解析出路径"、
"宿主在跑就该被盘点出来"；错在实现里 Windows 被当成了唯一平台：

1. **可执行文件解析**（`lib/src/platform/executable_paths.dart` 当时版本）
   把文件名写死成 `nycdesk_host.exe` / `nycdesk_unlock_ctl.exe`，第三层候选写死成"上一级目录"，
   分隔符取 `Platform.pathSeparator`。Linux 上"同目录放一份 `nycdesk_host`"永远拼不到，
   于是 `resolveFirstExisting` 只能返回 null。
2. **进程盘点**（`duplicate_host_probe.dart`）只有 `tasklist` / `Get-CimInstance Win32_Process`
   两条 Windows 命令，函数开头就是 `if (!Platform.isWindows) return const [];`。
   Linux 上"空表"恒成立，所以除了"没有宿主是空表"那一条，其它用例都拿不到数据。

**为什么以前的修法没碰到**：`executableCandidates` 那次抽象只抽了"三层顺序"，
把"Windows 的名字与 Windows 的目录"一起固化成了常量；`findRunningHostProcesses`
则从来没有非 Windows 分支——两处都把平台差异留在了代码里，而测试只断言 Windows 期望，
于是"Windows 全绿"一直成立，缺口被绿色盖住。

### 改了什么

- `apps/desktop_ui/lib/src/platform/executable_paths.dart`
  - `kPosixExecutableDirectories`（:15）：`/usr/local/bin`、`/usr/bin`、`/opt/nycdesk/bin`，三个调用方共用一张表。
  - `pathSeparatorFor`（:23）、`executableNameFor`（:26）、`parentDirectoryOf`（:31）：
    分隔符/扩展名/父目录都由**注入的平台参数**决定，不再用 `Platform.*`（后者会让 Linux 候选表在
    Windows 上测不了）。父目录不再用 `Directory.parent`，它在 Windows 上会把 `/opt/app` 解析成 `\opt`。
  - `resolveFirstExisting`（:44）：新增 `isWindows` / `isExecutable` 注入；POSIX 上要求 0o111 任一可执行位
    （一个没 `+x` 的同名文件交给 `Process.start` 只会得到 EACCES）。
  - `executableCandidates`（:76）：Windows 第三层仍是上一级目录；Linux 第三层换成系统目录表。
- `lib/src/controlled/controlled_host.dart:308`：`controlledHostCandidates` 按平台取文件名与候选；
  `resolveControlledHostExecutable:337` 透传平台与"可执行"判据。Windows 候选顺序不变。
- `lib/src/settings/unlock_service_control.dart:87`：`unlockCtlCandidates` 同上；Program Files 只在 Windows 追加；
  用户可见的文件名（`_ctlName`）也按平台取。
- `lib/src/settings/signaling_probe.dart:40`：`signalingClientCandidates` 同口径（`nycdesk_client` /
  `nycdesk_client.exe`），少了这条，Linux 上自检客户端会"找不到"。
- `lib/src/controlled/duplicate_host_probe.dart`
  - `findRunningHostProcesses:578`：平台分派；Linux 走 `_findHostProcessesFromPs:643`。
  - `_findHostProcessesFromPs`：`ps -eo pid=,ppid=,args=` 只负责"谁在跑、命令行是什么"；
    创建时间取 `_linuxProcessStartTicks:693`（`/proc/<pid>/stat` 第 22 字段 starttime），
    镜像取 `/proc/<pid>/exe`。starttime 与宿主写锁记录时用的是**同一个量**
    （`native/linux_media/host_instance_linux.cpp` 的 `ProcStartTime`），不能用 `ps` 的 `lstart`
    ——单位不同会把同一个进程判成 stale，接管永远不成立。命令失败/不存在仍返回空表，不抛。
  - `isProcessAlive:544`：Linux 看 `/proc/<pid>`；没有 /proc 的系统返回 null（"不知道"）。
  - `isHostProcessAlive:722`：修掉一个 Linux 上的真 bug——旧代码在非 Windows 上
    `return Process.killPid(pid);`，而 `killPid` 默认发 **SIGTERM**，等于"查询即杀掉"，
    接管后的轮询会亲手收掉正在跑的被控端。现在看 `/proc/<pid>/exe` 的文件名。
  - `stopHostProcess:756`：Linux 在核对 PID + 创建时间之后发 SIGTERM（给宿主写锁、退信令的机会）；
    不支持的平台仍如实返回 false，不按 PID 猜杀。
  - `RunningHostProcess.startedAt`：Linux 的 start_time 是开机 tick，没有 `/proc/stat` 的 btime 就不换算，
    返回 null（界面上宁可空着，也不要显示 1970）。
- 测试：`test/duplicate_host_probe_test.dart:11`、`test/controlled_session_controller_test.dart:119`、
  `test/unlock_service_control_test.dart:169` 全部改成用**注入的平台参数**各自断言两个平台的期望，
  没有一条 `skip:`。`test/controlled_host_arguments_test.dart` 的夹具从"临时写一个假 `nycdesk_host.exe`"
  换成 `Platform.resolvedExecutable`（Linux 上解析器要看可执行位，临时文件没有 `+x`）。

### 一并核查的 `.exe` / `C:\` 硬编码（任务书第 4 项）

`grep -rn "\.exe\|C:\\\\" apps/desktop_ui/test`（原样）后逐条判定：

| 位置 | 性质 | 处理 |
| --- | --- | --- |
| `test/autostart_test.dart:13,19,20` | `reg query` 输出的**纯字符串夹具**，被测的是平台无关的 `parseRunValue` | 无需改；Linux 上本来就绿 |
| `test/controlled_page_test.dart:258` | 错误文案夹具（`ControlledHostExecutableMissing` 的候选列表） | 纯数据，无需改 |
| `test/file_transfer_ffi_gateway_test.dart:146+` | 传输路径数据 | 纯数据，无需改 |
| `test/identity_probe_test.dart:13+` | `identity_dir=...` 输出数据 | 纯数据，无需改 |
| `test/host_instance_e2e_test.dart` | 需要真实的 Windows `nycdesk_host.exe`（`NYCDESK_HOST_E2E_EXE`），没设就跳过 | 设计如此（2 条跳过之一） |
| `test/controlled_host_arguments_test.dart:218` | 临时文件当宿主可执行文件 | **已改**（见上） |
| `test/duplicate_host_probe_test.dart` 的 `PID\|created\|...` 管道格式 | Windows CIM 输出格式 | 保留，但显式 `isWindows: true` 下断言 |
| 生产代码 `explorer.exe`（`controlled_page.dart:80,873`、`log_buffer.dart:128`） | 打开资源管理器 | 已有 `Platform.isWindows` 闸门，非 Windows 走 `openLogDirectory` |

### 验证（原文）

- Windows，代码提交 `87c9b821`：
  `flutter test -j 1` → `01:23 +767 ~2: All tests passed!`
- Linux，WSL2 里同一棵树：
  ```
  wsl -e bash -lc "cd ~/nycdesk-linux && git fetch /mnt/d/MyProg/NYCDesk fix/NYCD-187-linux-portability && git checkout FETCH_HEAD && cd apps/desktop_ui && ~/flutter/bin/flutter --no-version-check test -j 1"
  ```
  → `01:19 +767 ~2: All tests passed!`（0 失败）
- `flutter analyze` → `No issues found!`
- `python tools/ci/runall.py` → 10/10 PASS；dup `ratio=0.014671`、`tokens=20871/1422625`、
  `cap=21339`、`headroom=468`、`input_digest=64c0b042427e`。按任务书要求**没有**刷新基线
  （ratchet 对旧 digest 判 stale，本轮不报警）。
- `python tools/ci/runall.py --selftest` → `SELFTEST 44/44 DETECTED -> OK`
- `/proc` 字段下标在 WSL 上实测：`index19 = 529`、`awk '{print $22}'` = `529`；
  `ps -eo pid=,ppid=,args=` 的实际输出形如 `      1       0 /sbin/init`，与本实现的解析正则一致。

### 断言的红验证（不是"看着像成立"）

- 原 5 条失败的现场（Captain 实测，改前）：`Expected: 'C:\pkg\desktop\unlock_service\nycdesk_unlock_ctl.exe'`
  / `Actual: <null>`。
- 新加的可执行位判据：把用例里 `isExecutable: (_) => false` 临时改成 `true` →
  `Expected: null / Actual: '/opt/nycdesk/app/nycdesk_host'`（红），恢复后绿。
- Linux 盘点的宿主过滤：把同一条 `ps` 输出里 bash 进程的镜像临时改成宿主名 → 多出一条，
  `found.single` 红（`+34 -2`），恢复后 `+61: All tests passed!`。

### 未验证 / 留口

- **没有**在 Linux 上起过真实的 `nycdesk_host` 去走一遍"盘点 → 接管"。本轮只证明了纯函数与解析
  （ps 行、/proc starttime、/proc exe）在真实 Linux 上口径正确；真机接管需要一份 Linux 宿主构建，
  且会绑端口/抓屏，未在本机做。后续若要验，最小路径是：起 `nycdesk_host --profile test`
  → 调 `SystemHostInstanceService.survey()` → 断言盘点出该 PID 且 `record.start_time` 与
  `/proc/<pid>/stat` 第 22 字段相等。
- `test/controlled_session_controller_test.dart` 的 Linux 分支用注入谓词断言，没有用真实文件系统，
  因为 Dart 没有 chmod——真文件可执行位的端到端验证放在 Linux 全量跑里（候选表与默认判据都已覆盖）。

## PR

无。按任务书与 CREW.md（用户 2026-11-26 明示暂不同步 GitHub）只在本地分支提交，不 push、不开 PR。

## Needs

无阻塞。一条需要 Captain 知道的账：dup 基线仍是旧 digest（按"不改基线"的要求没有
`--update-baseline`），下一批合并时若想刷新，由 Captain 决定。

## Cost

- Windows 全量 `flutter test -j 1`：86.7 s；Linux 全量：81.2 s；`flutter analyze`：1.8 s。
- 门禁 54.6 s，selftest 14.8 s。
- dup headroom 由约 749 降到 **468**（新增 ~500 行含测试）；仍在 200 黄线以上，没有抬 cap。

## Lesson

- **平台假设要作为输入参数**，不能留在实现里靠 `Platform.*` 分支。抽成纯函数之后，两个平台的
  候选表/解析器在任一平台上都能断言，Linux 的缺口才不会再被"Windows 全绿"盖住。
- 流程上的一个具体坑：`Process.killPid(pid)` 默认发 SIGTERM，"查进程是否活着"这么写就是
  "查询即杀掉"。这类非 Windows 分支在这次之前从没被执行过，所以它活了很久。
- 同一个量才算同一个量：Linux 的进程创建时间必须取 `/proc/<pid>/stat` 的 starttime
  （与宿主写锁记录一致），用 `ps` 的 `lstart` 会因单位/精度不同把接管判成 stale。

## 结尾

- 分支：`fix/NYCD-187-linux-portability`
- 代码提交：`87c9b821`（本报告单独一次提交，见 `git log`）
- Windows：767 通过 / 2 跳过 / 0 失败（`-j 1`，改前基线 760/2）
- Linux：767 通过 / 2 跳过 / 0 失败（WSL2 Ubuntu 22.04，同一棵树）
