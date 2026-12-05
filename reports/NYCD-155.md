# NYCD-155 解锁服务安装器：递归建目录 + 迁移旧登记 + 诚实报错

分支 `fix/NYCD-155-unlock-install`：功能提交 `8a234cc2f33bddf1b515f7f19de5b3b4ad3b8aa1`（父 `124b3f01`），
本报告是它后面的那次提交（分支 head 用 `git -C D:/MyProg/NYCDesk rev-parse fix/NYCD-155-unlock-install` 取准）。
未 push、未开 PR（用户 2026-11-26 明示暂不同步 GitHub）。

## 1. 根因

现场（Captain 实测，管理员会话）：`nycdesk_unlock_service.exe install` → `install_exit=1`，
stderr `安装失败：无法把文件放进 C:\Program Files\NYCDesk\unlock（创建安装目录失败 (win32=3) 系统找不到指定的路径。）。install 需要**管理员**命令提示符。`

两个缺陷叠在一起：

1. **只建一级目录**。`install_win.cpp` 的 `MakeInstallDirAcl` 调一次
   `CreateDirectoryW("C:\Program Files\NYCDesk\unlock")`。本机没有 `C:\Program Files\NYCDesk`，
   父目录缺失时 Win32 返回 `ERROR_PATH_NOT_FOUND(3)`——单层 API 不建父链，这是它的定义行为。
2. **所有失败都归因成权限**。`service_main.cpp` 的失败文案是写死的字符串
   `…install 需要**管理员**命令提示符。`，不看失败原因。于是「路径不存在」被印成「需要提权」，
   用户（Captain）用管理员重跑一遍，得到一模一样的输出——一个不会有任何进展的提示。

为什么以前的修法没碰到它：`unlock_control_test.cpp` 钉的是 **sc 计划**（`sc create/config` 的参数），
而「建目录」这一跳是平台层、没有用例，且只有真装时才执行。计划全绿、门禁全绿，装机才炸。

第三条与此同源：`install` 是否「已经装过」只问 `installed`（在不在），**不问登记在哪里**。
`ServiceStatusInfo` 里根本没有 `binPath` 字段，所以「服务在、但挂的是别处那份」无从判断。

## 2. 改动（file:line）

| 位置 | 改动 |
|---|---|
| `native/unlock_service/src/control.cpp:387` | 新增 `DirectoryLevels()`：把绝对路径拆成要逐级创建的链（根不在链里）。`AbsoluteRootLength()`（`:304`）只认 `C:\` 与 `\\server\share\`，相对路径/缺盘符/扩展前缀一律返回空——不猜盘符 |
| `native/unlock_service/src/control.cpp:366` | 新增 `SamePath()`：sc 存下来的 `binPath` 带引号、`/`、大小写不同都算同一个文件；空串（不知道）一律不算相同 |
| `native/unlock_service/src/control.cpp:417` | `BuildFullInstallPlan()` 多收一个 `registered_bin_path`，产出 `InstallAction`：`Fresh`/`Migrate`（登记在别处）/`Repair`（已是目标或查不到）。源=目标时**不**加入复制计划（在安装目录里重跑 install 不再把正在运行的映像复制到自己身上） |
| `native/unlock_service/src/install_win.cpp:96` | `CreateDirectoryChain()`：逐级 `CreateDirectoryW`，失败时明细点名**第 n/N 级 + 路径 + win32 码 + 系统原文**；"被同名文件占着"单独识别；已存在的最后一级仍重收窄 DACL（旧版本可能装松了） |
| `native/unlock_service/src/install_win.cpp:53` | `ClassifyInstallError()`：win32 码 → `AccessDenied / InvalidArgument / NotSupported / Busy / IoError`。只有 5、1314 是权限类 |
| `native/unlock_service/src/install_win.cpp:81` | `InstallErrorHint()`：**只有** `AccessDenied` 说「需要管理员」，其余四类各一句「提权重跑不会有变化」 |
| `native/unlock_service/src/install_win.cpp:155` | `StageInstallFiles()` 改用上面两条；返回类别；`copies` 为空合法（只剩 DACL 与登记） |
| `native/unlock_service/src/service_state_win.cpp:78` + `include/.../service_state.hpp:52` | `ServiceStatusInfo::binary_path`：`QueryServiceConfigW` 里真实的 `lpBinaryPathName` |
| `native/unlock_service/src/service_main.cpp:48-59` | install 先查 SCM 拿实际登记路径 → 计划带 action → 打印 `install action= source= target=` 与 `install registered_before=` |
| `native/unlock_service/src/service_main.cpp:64-68` | 失败时打 `明细 + InstallErrorHint(staged)`，不再无条件说「需要管理员」 |
| `native/unlock_service/src/service_main.cpp:89` | 装完 `registered_bin_path=` 从 SCM **读回**（不是回显传进去的那份） |
| `native/unlock_service/src/service_main.cpp:103-107` | sc 退出码分类：5 = 被拒（提权有用）、1073 = 已存在（先卸载）、其余「见上面每条 sc 的输出」 |
| `native/unlock_service/src/utf8_win.cpp`（新增）+ `src/pipe_win.cpp` | `Narrow/Widen` 从 pipe_win.cpp 挪出：安装层要能链进单测，而不必把整条命名管道链路拖进去 |
| `native/unlock_service/CMakeLists.txt:48,106` | 平台库 + `unlock_service_tests`（仅 WIN32）编 `utf8_win.cpp`/`install_win.cpp`：目录链在真磁盘上验，一次都不碰 SCM |
| `tests/native/unlock_control_test.cpp` | 新增 8 条用例（见 §3）；已有两条改成显式传 `registered_bin_path`，断言不变 |
| `native/unlock_service/README.md` | 部署一节写清三种 action、逐级建目录、诚实报错、`registered_bin_path` 的来源 |

关于第 4 条要求（`install` 不带 `--exe` 时源取自身进程所在目录）：**现状本来就是**——
`service_main.cpp` 用 `CurrentProcessImagePath()`，`BuildFullInstallPlan` 的
`copies[0].source == installer_exe_path`、ctl 取自 `DirectoryOf(installer)`。没有改实现，
只补了断言（`unlock_control_install_stages_under_program_files` 原有那条 + 新的
`unlock_control_install_from_install_dir_copies_nothing`）。

## 3. 先红后绿（实测原文）

红：把 `CreateDirectoryChain` 临时回退成单层 `CreateDirectoryW`（旧实现），只跑新用例：

```
[ RUN      ] unlock_control_install_dir_creates_missing_grandparents
  FAIL .../unlock_control_test.cpp:475 CHECK_EQ 失败: static_cast<int>(status) == static_cast<int>(nycdesk::Status::Ok)，实际 1，期望 0
  FAIL .../unlock_control_test.cpp:476 CHECK 失败: detail.empty()
  FAIL .../unlock_control_test.cpp:477 CHECK 失败: IsDirectory(root.path() + "\\a")
  FAIL .../unlock_control_test.cpp:478 CHECK 失败: IsDirectory(root.path() + "\\a\\b")
  FAIL .../unlock_control_test.cpp:479 CHECK 失败: IsDirectory(target)
  FAIL .../unlock_control_test.cpp:483 CHECK_EQ 失败: static_cast<int>(CreateDirectoryChain(target, &again_detail)) == ...，实际 1，期望 0
  FAIL .../unlock_control_test.cpp:485 CHECK 失败: IsDirectory(target)
[  FAILED  ] unlock_control_install_dir_creates_missing_grandparents（7 处断言失败）
[ RUN      ] unlock_control_install_dir_names_the_level_it_failed_on
  FAIL ...:499 CHECK 失败: detail.find(second_level) != std::string::npos
  FAIL ...:500 CHECK 失败: detail.find("win32=123") != std::string::npos
[  FAILED  ] unlock_control_install_dir_names_the_level_it_failed_on（2 处断言失败）
[ RUN      ] unlock_control_install_dir_reports_file_in_the_way
  FAIL ...:516 CHECK 失败: detail.find(occupied) != std::string::npos
[  FAILED  ] unlock_control_install_dir_reports_file_in_the_way（1 处断言失败）

用例 3 个，失败 3 个，断言失败 10 处
```

（`status` 实际是 1 = `InvalidArgument`，因为父目录缺失时报的是 `ERROR_PATH_NOT_FOUND(3)`——
正是现场那条 `win32=3`。）

绿（恢复实现后，同一批用例 + 全套）：

```
[ RUN      ] unlock_control_install_dir_creates_missing_grandparents
[       OK ] unlock_control_install_dir_creates_missing_grandparents
[ RUN      ] unlock_control_install_dir_names_the_level_it_failed_on
[       OK ] unlock_control_install_dir_names_the_level_it_failed_on
[ RUN      ] unlock_control_install_dir_reports_file_in_the_way
[       OK ] unlock_control_install_dir_reports_file_in_the_way
用例 3 个，失败 0 个，断言失败 0 处

（--filter=unlock_control 全套）用例 19 个，失败 0 个，断言失败 0 处
（MSVC 产物 --filter=unlock_control_install）用例 8 个，失败 0 个，断言失败 0 处
```

新用例与它们的判据：

| 用例 | 造什么 | 断言 |
|---|---|---|
| `unlock_control_install_dir_creates_missing_grandparents` | `%TEMP%\nycd155-<pid>-<n>\a\b\unlock`（祖父目录全缺，先断言 `\a` 不存在） | `CreateDirectoryChain == Ok`、三级别都在磁盘上、重跑仍 `Ok` |
| `unlock_control_install_dir_names_the_level_it_failed_on` | 第 2 级用非法字符 `bad\|name` | 类别 `InvalidArgument`、明细含 `...\a\bad\|name` 与 `win32=123`、提示**不含**「管理员」 |
| `unlock_control_install_dir_reports_file_in_the_way` | 第 1 级放一个同名文件 | `InvalidArgument`、明细含该路径、提示不含「管理员」 |
| `unlock_control_install_error_classes_are_distinct` | 纯查表：5/1314 vs 3/123/183 vs 19 vs 32 vs 112 | 权限类 == `AccessDenied`，其余四类各自不同；只有 `AccessDenied` 的文案含「管理员」 |
| `unlock_control_install_migrates_foreign_registration` | 服务在、登记 `D:\old\nycdesk_unlock_service.exe` | `action == Migrate`、`registered_bin_path` 回显、`final_bin_path == <安装目录>`、计划里有一条 `config <名> binPath= <安装目录>`、**没有** `create`；同一路径再算一次是 `Repair`（两种类别分得开） |
| `unlock_control_install_from_install_dir_copies_nothing` | 安装器就是安装目录里那份 | `copies` 为空、仍然有 `config binPath=` |
| `unlock_control_same_path_ignores_sc_spelling` | 引号/小写盘符/正斜杠；空串 | 同一文件判同；不知道 ≠ 相同 |
| `unlock_control_directory_levels_walks_each_missing_parent` | 盘符路径、重复/尾部分隔符、UNC、相对路径、缺盘符、`C:\` | 3/2/2 级；后三者返回空 |

「我怎么让它红过」：上面三次红就是三个新用例各自的证明。计划层两条也真跑过红的——
把 `BuildFullInstallPlan` 临时退回旧行为（`action` 只看 `installed`、复制不再剔除源=目标）：

```
[ RUN      ] unlock_control_install_migrates_foreign_registration
  FAIL .../unlock_control_test.cpp:302 CHECK_EQ 失败: static_cast<int>(plan.action) == static_cast<int>(InstallAction::Migrate)，实际 2，期望 1
  FAIL .../unlock_control_test.cpp:333 CHECK_EQ 失败: static_cast<int>(plan.action) == static_cast<int>(InstallAction::Migrate)，实际 2，期望 1
[  FAILED  ] unlock_control_install_migrates_foreign_registration（2 处断言失败）

[ RUN      ] unlock_control_install_from_install_dir_copies_nothing
  FAIL .../unlock_control_test.cpp:344 CHECK 失败: plan.copies.empty()
[  FAILED  ] unlock_control_install_from_install_dir_copies_nothing（1 处断言失败）
```

（`实际 2` = `Repair`：旧逻辑不知道登记在别处，只能把它当"已是该版本"。）恢复后
`--filter=unlock_control` 19/19 绿。

## 4. 验证数字

| 项 | 结果 |
|---|---|
| MinGW 构建（`-Werror`，`D:\CapyData\build\nycd155\mingw`） | 110 目标，零告警 |
| MinGW `ctest` | **78/78 通过**（baseline 78；含 `local_input`），`unlock_control` 在内的 6 个 unlock 套件全过 |
| MSVC `tools/build/build_win_media.sh`（`CMAKE_BUILD_PARALLEL_LEVEL=2`） | **PASS，告警行数 0**（`/W4 /WX`） |
| MSVC `ctest`（`D:\CapyData\build\nycd155\win_media`） | **32/32 通过**（baseline 32） |
| `python tools/ci/runall.py` | **10/10 PASS**（dup / boundary / common_sync / contract / scancode / secret / trustpin / authgate / metrics / rules_guard） |
| dup | `16927 / 1175629 = 1.44%`，cap `17634`，headroom **707**，重复块 **10 个（与基线同为 10，新代码没引入复制块）** |
| `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=23, messages=51, errors=31)` |

基线刷新（按 CI 提示）：`dupcheck.py --update-baseline` →
`input_digest c24f1ed0 → f5bdce86`、`dup 16927`（不变）、`total 1171857 → 1175629`、`cap 17578 → 17634`；
再用 `rules_guard.py --update-lock --why "NYCD-155 刷新 dup 棘轮基线…"` 重签 `tools/ci/rules.lock.json`（2 文件 / 50 key）。
重跑门禁确认 dup 行不再带 `ratchet[stale]`。

附带：`reports/stage-b-metrics.md` 由 `metrics` 门禁重新生成（HEAD 上那份已经落后于
NYCD-152 的改动：`apps/desktop_ui/lib` 19039 → 19047 行），内容全是门禁自己的输出。

## 5. 没做 / 未验证

- **真实安装没有执行**（任务书：由 Captain 做）。本机没有 `C:\Program Files\NYCDesk`，
  所以真正的 `install` 现在会走到「逐级建目录」这条新路径上，首次实装的日志应当是：
  ```
  install action=Fresh source=<构建目录>\nycdesk_unlock_service.exe target=C:\Program Files\NYCDesk\unlock\nycdesk_unlock_service.exe
  staged=C:\Program Files\NYCDesk\unlock
  > sc create ...
  registered_bin_path=...
  ```
  若机器上已经有 `NYCDeskInput` 服务（挂在旧位置），第一行会是 `action=Migrate` 且多一行
  `install registered_before=...`。
- **`ERROR_ACCESS_DENIED` 的真实路径没有实测**：造一个真被拒的目录需要提权/非提权两种会话，
  本机不能假设。覆盖方式是纯查表用例 + 唯一调用点（`StageInstallFiles` 的 `ClassifyInstallError`）。
- **`sc config binPath=` 只验到计划层**（假计划向量），没有真跑 `sc`（任务书明令）。
- 迁移时若旧服务正在运行，`sc config` 之后新路径要等下次启停才生效；本次没有加「自动重启」，
  因为重启正在被手机使用的服务会打断用户，留给 Captain 实装时按现场决定。

## 6. 教训

1. **「需要管理员」是一种归因，不是一种错误码。** 文案里写死提权提示，等于把所有失败都
   改写成同一条没有信息量的建议；用户照做一次就再没有下一步。报错必须带**哪一个对象**
   （哪一级目录）、**哪一个码**，并且提示只在那一类真正匹配时才出现。
2. **单层 `CreateDirectoryW` 是个陷阱**：`%ProgramFiles%\<厂商>` 在从没装过的机器上本来就不存在，
   于是「建安装目录」这条最普通的路径在干净机器上必失败、在开发机上一装一个准（那里目录早就有了）。
   这类「只在干净机器上红」的路径必须由用例**自己造缺失的父链**，不能借宿主的现成目录。
3. 用例自己就是证据的一半：新用例先断言「祖父目录确实不存在」，否则在"目录本来就都在"的机器上
   也会绿，等于什么都没验。
4. 「服务在不在」与「服务挂在哪儿」是两件事。只用存在性判断安装状态，会让「已在」变成
   「所以什么都不用做」，而用户看到的却是新装的程序不被使用。
