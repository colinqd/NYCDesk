# NYCD-266 宿主日志保留策略 + 日志级别过滤语义

## 结论

- 任务 A：每次起宿主**之前**清理 `%LOCALAPPDATA%\NYCDesk` 下的宿主日志，只留最近 10 份
  （`kHostLogFilesKept`）。一份 = 同一时间戳下的 `.log` + 同名 `.err.log` / `.log.err`，
  成组删；被占用（正在写）的那组整组不动；清理失败只记一行，不阻断宿主启动。
- 任务 B：基线里日志页**已经有**级别分段控件与 `logLevelOf` 判级（不是我这次新加的）；
  本次补齐的是：**持久化**（`desktop-settings.json` 的 `logs_filter`）、页面上的语义小字、
  「采集条数在两档下相同」的反向护栏测试，以及 `docs/desktop-settings.md` / `docs/controlled-mode.md`
  的口径。没有另起一套判级。

## 根因

- 宿主每起一次就由 `_newLogFile()` 新建一份 `host-<时间戳>.log`，宿主异常退出后控制器还会
  自动重启（最多 3 次），而**目录从来没有清理者**。2026-12-14 实测 `%LOCALAPPDATA%\NYCDesk`：
  109 份 `host-*.log`、共 17 MB（另有 5 份 `.err.log`）。桌面端自己的 `desktop-ui.log`
  有 4 MB 单代轮换，真正无限增长的是宿主日志。
- 日志过滤此前只活在 `LogsPage` 的 State 里：重启回到「全部」，用户在排错中段重开程序就得
  重新点一次。且页面没有一句话说明"过滤不改采集"——而这条语义一旦被做进采集层，
  用户切档位的那一刻就会丢证据。

## 改动

| 文件 | 改动 |
|---|---|
| `apps/desktop_ui/lib/src/controlled/host_log_retention.dart` | 新增：`kHostLogFilesKept = 10`、按组（`.log` / `.err.log` / `.log.err`）按 mtime 留最近 10 组、主文件先删、失败不抛、返回 `HostLogCleanup(deleted/failed/keptGroups/totalGroups)` |
| `apps/desktop_ui/lib/src/controlled/controlled_host.dart` | `ProcessControlledHostLauncher.start()` 起宿主前调用 `pruneHostLogs()`（再包一层 try/catch）；`_newLogFile()` 改为复用 `hostLogDirectory()`，写与清同一个目录来源 |
| `apps/desktop_ui/lib/src/settings/desktop_settings.dart` | 新增 `logsFilter`（`LogLevel?`，JSON `logs_filter`，null=全部不写键）、`withLogsFilter()`、`copyWith` 透传（否则改帧率会顺手冲掉档位）、解码时认不出回落全部 |
| `apps/desktop_ui/lib/src/settings/logs_page.dart` | 读 `settingsStore.current.logsFilter` 初始化；切换时写回设置（失败吞掉只影响"下次还记得"）；加小字「过滤只影响这一页显示的行与「复制 / 导出」的内容；日志缓冲与 desktop-ui.log 始终记录全部行。」 |
| `apps/desktop_ui/lib/src/shell/app_shell.dart` | 把 `settingsStore` 传给 `LogsPage` |
| `apps/desktop_ui/test/host_log_retention_test.dart` | 新增 5 条：15 份→10 份且成对；正在写的那份不在删除列表；旧文件锁住时返回而不抛且成组保留；目录不存在不抛；`.log.err` 也算同一份 |
| `apps/desktop_ui/test/logs_page_test.dart` | 新增：档位持久化（重开页面仍是「错误」、切回全部写 null）；导出内容随档位变化 + 采集条数两档都等于 3（反向护栏）；页面小字 |
| `apps/desktop_ui/test/desktop_settings_test.dart` | 新增：`logs_filter` 往返 / 「全部」不写键 / 认不出的值回落 / `copyWith` 不冲掉档位 |
| `apps/desktop_ui/test/logs_wiring_test.dart` | teardown 加有上限的重试：全量跑时 `LogBuffer` 的异步落盘可能比 teardown 晚，删临时目录偶发 `errno=32`。只重试清理，不动任何断言 |
| `docs/desktop-settings.md` | §2 字段表加 `logs_filter`；§3 开关表加一行；新增 §5.1（过滤语义）与 §5.2（宿主日志保留策略） |
| `docs/controlled-mode.md` | 新增 §10：保留策略 + 过滤语义（交叉引用 desktop-settings §5.1） |

### 自审补的两处（Capy 评审因组织额度不可用，按 `review-pr` 技能自审）

1. `LogsPage._rememberFilter` 原来是 `unawaited(async ...)`：两次快速切换各走一遍
   read-modify-write，落盘顺序若反过来，文件里留下先点的档位、界面显示后点的档位，
   重启后"明明刚才选的不是这个"。改成 `_saveChain` 串行化。
2. 宿主日志目录原来只用 launcher 的 `environment` 覆盖表解析：覆盖表不含 `LOCALAPPDATA`
   时会写到临时目录，而清理去翻另一个目录。改成与 `_launchArguments` 同一条规则
   （`{...Platform.environment, ...environment}`）。

## 红绿原文

### 旧实现下必须红

把 `lib` 的 5 处改动 `git stash` 掉（只留新测试），`flutter test -j 1`：

```
test/host_log_retention_test.dart:61:41: Error: Method not found: 'pruneHostLogs'.
test/host_log_retention_test.dart:93:41: Error: Method not found: 'pruneHostLogs'.
...
test/desktop_settings_test.dart:43:53: Error: No named parameter with the name 'logsFilter'.
test/desktop_settings_test.dart:44:53: Error: The getter 'logsFilter' isn't defined for the class 'DesktopSettings'.
...
test/logs_page_test.dart:90:57: Error: No named parameter with the name 'settingsStore'.
lib/src/settings/logs_page.dart:22:9: Context: Found this candidate, but the arguments don't match.
  const LogsPage({super.key, this.buffer, this.directory, this.hostLogDirectory});
    ^^^^^^^^
00:00 +0 -3: Some tests failed.
```

（原文另存 `~/.capy/work/n266/red_old_impl.txt`。）

### 红→绿（本次修的问题）

- `logs_page_test` 的导出断言先红在 `Expected: '第二行：连接失败' Actual: ''`：文件先被创建、
  内容后落盘，看见文件存在就读取会读到空串。改成按"读过没有"排除旧文件并等内容非空后转绿。
- `desktop_settings_test` 的 copyWith 断言先红在 `Expected: LogLevel.error Actual: null`：
  这是我在那一轮全量测试**运行中途**才补的修复，测试编译时还没生效；改完单跑 32/32 绿。

## 清理前后文件数

在真实目录的**副本**上跑同一函数（`~/.capy/work/n266/sample-logs`，用 `cp -p` 保留 mtime），
真实目录 `%LOCALAPPDATA%\NYCDesk` 原样未动（109 个 `host-*.log` / 17 MB，下一次
「允许被控」时由产品代码自行清理）：

| 时点 | 组数 | `host-*.log` 文件数 | 体积 |
|---|---|---|---|
| 清理前 | 104 | 126（含 5 个 `.err.log`） | 17,001,109 B ≈ 16.2 MB |
| 清理后 | 10 | 12（两组带 `.err.log`，成对） | 1,845,541 B ≈ 1.76 MB |

`pruneHostLogs` 返回 `total=104 kept=10 deletedFiles=97 failed=0`；日志行
`[nycdesk] host.logs keep=10 groups=104 deleted=97`。删除 97 个文件后，
`host-identity.pfx`、`host-settings.json`、`host-instance-*.lock` 全部原样保留
（只匹配 `host-<stamp>.log` 及其伴生后缀）。

## 门禁数字

- `flutter analyze`：**No issues found!**
- `flutter test -j 1`（全量、串行）：**907 通过 / 2 跳过 / 0 红**（5:42）
- `flutter build windows --release`：**成功**（37.2 s；先按 `copy_runtime_deps.cmake` 的
  FATAL_ERROR 提示用 `bash tools/build/build_win_media.sh` 构建 `native/win_media`，
  输出 `PASS：win_media 构建成功，零告警`）
- `python tools/ci/runall.py`：**11/11 PASS**
  - dup：PASS（黄）ratio=0.014933 threshold=0.03，tokens=25251/1690993，cap=25365，
    **headroom=114**（< 200 黄线），blocks=10；ratchet=stale（input_digest
    基线 0195d6a1bf5e → 本次 6bd49d8b7e91：代码变了，本轮不报警。基线由合并者重锚，
    本分支不动 `dup_baseline.json` / rules 锁）
  - boundary：files=217 violations=0，platform_loc={'native/win_media':15880,'native/linux_media':7917,'apps/android/app/src/main':16295}
  - common_sync：common=90 win=91 excluded=4 missing=0 stale=0
  - contract：checks=30 files=11 schema_rev=30
  - semantic：pairs=44 drifts=0
  - secret：files=1303 leaks=0
  - trustpin：files=712 violations=0
  - authgate：1438 文件 / 44 声明 / allowlisted=44 unlisted=0 stale=0 evidence=16/16
  - metrics：reuse=0.7141（min 0.6）dup=0.014933 platform_loc=40092
  - rules_guard：files=5 keys=108 changed=0 added=0 removed=0
- `python tools/ci/runall.py --selftest`：**67/67 DETECTED**
- `python tools/ci/docs_drift.py`：**0 drift(s)**，37 份文档
- PR #53 GitHub CI：**13/13 全绿**（analyze c-cpp/go/python、android-unit、checks、flutter-desktop、
  go、Kotlin detekt+ktlint、linux-media-tls/transport、native-mingw/msvc、Python ruff），
  head `c4e978cda`
- `flutter build windows --release`：在最终 head `c4e978cda` 上复跑同样**成功**（104.0 s）
- 最终 head 上 `flutter test -j 1` 复跑：**907 通过 / 2 跳过 / 0 红**（5:33）

## 三问一行

1. dup headroom=114 已进黄区且 ratchet=stale：`dup_baseline.json` 与 rules 锁由你在合并时重锚，我不动（对吗）？2. `logs_wiring_test` 的 teardown 我加了有上限的重试（全量跑时 LogBuffer 异步落盘晚于 teardown，偶发 `errno=32`，断言未动），接不接受？3. 真实目录 109 份我没动（只在副本上验），要不要我在本机跑一次清理，还是让它等下一次「允许被控」自然收敛？

## 没做到 / 边界

- 没在真机上点「允许被控」验证清理真的发生：那会起一个真实宿主进程（红线：不杀正在跑的宿主、
  不动 `nycdesk_unlock_service`）。清理函数与接入点都有单测；真实目录的实测在副本上完成。
- 清理按组删、主文件先删；一组里若**主文件删成功了而伴生 `.err.log` 恰好被占用**，
  会留下一个单独的 `.err.log`（无法在两文件删除之间做原子回滚）。这是 Windows 上
  两段式删除的固有限制，已在文档里写明；被占用的主文件（正在写的宿主）这一最常见路径是成组保留的。
