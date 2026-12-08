# NYCD-179 桌面 App 启动即白屏（SignalingMemoryPaths 在 Windows 上抛 RangeError）

## Outcome

**已修，本地提交，未 push、未开 PR。** 分支 `fix/NYCD-179-signaling-memory-path`，基点 main `416099dd`。

### 根因

`SignalingMemoryPaths.forCurrentPlatform` 原来靠字符串切割从服务器簿路径反推目录：

```dart
final String book = ServerBookPaths.forCurrentPlatform(environment).path;
final int cut = book.lastIndexOf(RegExp(r'[\/]'));
return SignalingMemoryPaths(path: '${book.substring(0, cut)}/signaling-last.json');
```

`r'[\/]'` 的字符类里 `\/` 只是**转义的斜杠**（等价于 `/`），反斜杠根本不在类里。
Windows 的 `C:\Users\DHL\AppData\Roaming\nycdesk\servers.json` 一个分隔符都匹配不到 →
`cut = -1` → `substring(0, -1)` → `RangeError`。这条表达式跑在 `main()` 里、`runApp` 之前，
于是进程活着、窗口建好、一帧没画 = 白屏。

本机 `dart` 复核（`~/.capy/work/NYCD-179/probe.dart`，两行是同一个事实的两半）：

```
C:\Users\DHL\AppData\Roaming\nycdesk\servers.json -> C:\Users\DHL\AppData\Roaming\nycdesk
/home/u/.config/nycdesk/servers.json -> /home/u/.config/nycdesk
unused -> .
regex cut=-1
```

为什么 716 条用例没抓到：`SignalingMemoryPaths` 之前**一条测试都没有**
（`grep -rln SignalingMemoryPaths apps/desktop_ui/test` 为空）；NYCD-178 的 e2e 走 FFI +
`nycdesk_client.exe`，不经过 Dart 启动路径；widget 测试用假网关，也不构造这个类。

### 改法：目录只留一个出处

1. `apps/desktop_ui/lib/src/connect/server_book.dart:198,201`：`ServerBookPaths` 自己给出目录 ——
   `String get directory => File(path).parent.path;`（平台路径 API，不切字符串）+
   `String sibling(String fileName)`（`'$directory${Platform.pathSeparator}$fileName'`）。
   `ServerBookPaths(path: ...)` 构造保留，`test/server_book_test.dart` 的 3 处与
   `test/support/pairing_fakes.dart:13` 的 `const ServerBookPaths(path: 'unused')` 一行未动。
2. `apps/desktop_ui/lib/src/connect/signaling_server_memory.dart:54-60`：改成
   `ServerBookPaths.forCurrentPlatform(environment).sibling('signaling-last.json')`；
   `lastIndexOf(RegExp(...))` 与 `substring` 已删，全文件不再推算目录。

### 同类扫描（任务书第 4 条）

```
$ grep -rn "lastIndexOf(RegExp" apps/desktop_ui/lib
apps/desktop_ui/lib/src/connect/server_book.dart:195:  /// NYCD-179 就是切出来的：`lastIndexOf(RegExp(r'[\/]'))` ...
```

扫描后只剩我自己写的**注释**里那一处（记录历史形状），代码里为零。`substring(` 与
`lastIndexOf(` 逐条看过，同一形状（反推目录）还有两处，已按同一口径改：

- `apps/desktop_ui/lib/src/session/control_panel.dart:136`：`_siblingPath` 原是
  `lastIndexOf(Platform.pathSeparator)` + `substring`，改成 `File(settingsPath).parent.path`。
  旧写法在另一侧分隔符（Windows 上给 `/` 的路径）上会退回 `.`，`session-panel.json` 就落到工作目录。
- `apps/desktop_ui/lib/src/trust/desktop_trust.dart:128`：`_lastGoodPath` 同一形状，同改。
  这处还捎带修掉一个静默错位：manifest 副本会落到进程工作目录而不是 manifest 旁边。

**不动** `apps/desktop_ui/lib/native/desktop_native.dart:143`（`resolveNativeLibraryPath`）：
它的 separator 是显式注入参数（`pathSeparator`），并有 `cut > 0` 守卫，`substring(0, -1)` 走不到；
改成 `File().parent` 反而会让 Windows 上钉 POSIX 形态的 `test/desktop_native_library_test.dart`
（全部用 `pathSeparator: '/'` 注入）失去能力。这是读过函数与其测试后的判断，不是漏看。

### 先红后绿（原文）

新测试 `apps/desktop_ui/test/signaling_server_memory_test.dart` 写在改实现**之前**，6 条：
Windows 形态（`APPDATA`）、POSIX 形态（`HOME`）、`XDG_CONFIG_HOME` 优先、
与服务器簿同目录（父目录相等，防漂移的根断言）、编解码往返、坏内容返回空记录。

红（未修树上，`flutter test -j 1 test/signaling_server_memory_test.dart`）：

```
00:00 +0: 路径：与服务器簿同目录 Windows 形态：%APPDATA% 下的 nycdesk\signaling-last.json
00:00 +0 -1: 路径：与服务器簿同目录 Windows 形态：%APPDATA% 下的 nycdesk\signaling-last.json [E]
  RangeError (end): Invalid value: Not in inclusive range 0..49: -1
  dart:core                                                                  _StringBase.substring
  package:nycdesk_desktop_ui/src/connect/signaling_server_memory.dart 59:47  new SignalingMemoryPaths.forCurrentPlatform
  test\signaling_server_memory_test.dart 28:32                               main.<fn>.<fn>

00:00 +0 -1: 路径：与服务器簿同目录 POSIX 形态：HOME 下的 .config/nycdesk/signaling-last.json
00:00 +1 -1: 路径：与服务器簿同目录 XDG_CONFIG_HOME 优先于 HOME
00:00 +2 -1: 路径：与服务器簿同目录 与服务器簿落在同一个目录（两份判据不许漂移）
00:00 +2 -2: 路径：与服务器簿同目录 与服务器簿落在同一个目录（两份判据不许漂移） [E]
  RangeError (end): Invalid value: Not in inclusive range 0..49: -1
  dart:core                                                                  _StringBase.substring
  package:nycdesk_desktop_ui/src/connect/signaling_server_memory.dart 59:47  new SignalingMemoryPaths.forCurrentPlatform
  test\signaling_server_memory_test.dart 48:64                               main.<fn>.<fn>

00:00 +2 -2: 解码：坏内容按「没有记录」处理（不把人挡在连接页外面） 写出去再读回来是同一个地址
00:00 +3 -2: 解码：坏内容按「没有记录」处理（不把人挡在连接页外面） 坏 JSON、错 schema、缺字段、空地址都返回空记录
00:00 +4 -2: Some tests failed.
```

绿（改完实现后同一条命令）：

```
00:00 +0: loading .../test/signaling_server_memory_test.dart
00:00 +0: 路径：与服务器簿同目录 Windows 形态：%APPDATA% 下的 nycdesk\signaling-last.json
00:00 +1: 路径：与服务器簿同目录 POSIX 形态：HOME 下的 .config/nycdesk/signaling-last.json
00:00 +2: 路径：与服务器簿同目录 XDG_CONFIG_HOME 优先于 HOME
00:00 +3: 路径：与服务器簿同目录 与服务器簿落在同一个目录（两份判据不许漂移）
00:00 +4: 解码：坏内容按「没有记录」处理（不把人挡在连接页外面） 写出去再读回来是同一个地址
00:00 +5: 解码：坏内容按「没有记录」处理（不把人挡在连接页外面） 坏 JSON、错 schema、缺字段、空地址都返回空记录
00:00 +6: All tests passed!
```

回退验证（把实现退回 HEAD：`git restore --source=HEAD --worktree -- apps/desktop_ui/lib`，再跑同一条命令），
两条红仍在同一行 —— 红来自 RangeError，不是路径不等：

```
00:00 +0 -1: ... Windows 形态：%APPDATA% 下的 nycdesk\signaling-last.json [E]
  RangeError (end): Invalid value: Not in inclusive range 0..49: -1
  package:nycdesk_desktop_ui/src/connect/signaling_server_memory.dart 59:47  new SignalingMemoryPaths.forCurrentPlatform
00:00 +4 -2: Some tests failed.
```

随后用保存的补丁 `git apply` 复原（`git diff --stat` 回到 3 文件 17+/9−，`grep` 复核 `sibling` 就位）。

### 真进程复核（main.dart:320 的那条表达式）

`~/.capy/work/NYCD-179/real_path.dart`（独立 `dart run`，读真实进程环境）：

```
APPDATA        = C:\Users\DHL\AppData\Roaming
servers.json   = C:\Users\DHL\AppData\Roaming\nycdesk\servers.json
signaling-last = C:\Users\DHL\AppData\Roaming\nycdesk\signaling-last.json
same dir       = true
```

### 验收（原文数字）

- `flutter analyze`：`No issues found! (ran in 1.6s)`（改 `desktop_trust.dart` 前那次是 4.2 s，同为 0 issue）。
- `flutter test -j 1`：`+722 ~2: All tests passed!`（72 s；基线 716 通过 / 2 跳过 + 本批 6 条）。
- `python tools/ci/runall.py`：**10/10 PASS**。
- `python tools/ci/runall.py --selftest`：`SELFTEST 44/44 DETECTED -> OK`。
- dup：`ratio=0.014968 tokens=20802/1389810 cap=20847(ratio) headroom=45 [yellow]`；
  `ratchet[stale]：input_digest 变了（基线 486e7856c990 → 本次 71a8dc959c2e）`。
  按任务书**没有**跑 `--update-baseline`，阈值一个字符未改。
- boundary：`native/win_media 15099`（本批未碰 `native/`；`boundary` 全部 violations=0）。
- `reports/stage-b-metrics.md` 由 gates 的 metrics 自动重写（LOC 21280→21279、dup 行随之更新），随本分支提交。

### 未验证 / 边界

- 未构建、未安装 release 包。**「用户双击不再白屏」这一条是 DEFERRED**，由 Captain 统一出包装机验证
  （本批按任务书不自己出包）。单元级证据是：启动时那条表达式在真实环境里算出正确路径且不抛
  （上面 `real_path.dart` 的输出），且该表达式现在与服务器簿共用同一个目录来源。
- 没有加 `runZonedGuarded`，也没有把异常吞掉：根因是路径算错，不是没人接异常。
- `dev` 老 `D:\MyProg\NYCDesk` 主工作区未做任何写操作（只读 `git log` / 文件读）。
- 本 worktree 已在收尾时删除；分支 `fix/NYCD-179-signaling-memory-path` 保留。

## PR

无（任务书：不 push、不开 PR、不合并）。

- 分支：`fix/NYCD-179-signaling-memory-path`
- 基点：main `416099dd`
- head sha：见本节提交后的 `git log -1`（报告里不写死自己，避免与提交内容互相矛盾）

## Needs

- **出包 + 装机验证**（Captain）：release 构建后从控制台启动，确认 stderr 里
  `[nycdesk] 托盘可用=true` 之后不再有 `Unhandled Exception: RangeError`，且首帧正常渲染。
- dup headroom **45**（yellow，门槛 200）：下一批新测试开工前先抽公共夹具，不要再复制 setup。
- dup 棘轮基线是 stale 状态（本次按任务书未刷新）；Captain 合并时若要钉基线，用合并后那棵树的实测值。

## Cost

- 全程单线程、约 15 分钟工具时间；未开 subagent。
- 临时文件只在 `~/.capy/work/NYCD-179/`（`probe.dart`、`real_path.dart`、三份日志），
  仓库内无残留；worktree 已 `git worktree remove --force`。

## Lesson

- **没有测试的类，716 条绿也保不住它。** 启动路径上的类（`main.dart` 直接 new 的那种）至少要有
  一条「构造它」的用例；本批的 6 条里，防漂移那条（两个 path 的父目录相等）比具体路径断言更长寿。
- **`r'[\/]'` 在 Dart 里就是 `/`。** 想把两侧分隔符都放进字符类必须写 `r'[\\/]'`；这次少了一个反斜杠，
  整个 Windows 分支就漏了。能用平台路径 API 的地方不写正则。
- 「反推目录」这种判断只允许有一个出处（`ServerBookPaths.directory`）；再有第二个人要切路径，
  就说明目录应该由那个类自己给。
- `File(x).parent.path` 在 Windows 上同时接受 `\` 和 `/`（实测 `unused -> .`、
  `/home/u/...` 原样保留），所以 POSIX 形态的断言在 Windows 上也能跑，不必两边各写一套。
- 本批的红是**抛异常**而不是断言不等：改实现之前先写测试，才拿得到「红在崩溃行」这种原文。

## 建议（本批未实现）

1. **启动失败显示错误页，而不是白板。** 建议在 `main()` 的启动序列外加一层自绘错误页
   （`runZonedGuarded` 只用于**显示**诊断，不吞掉；白板本身就是「异常无人展示」的次生伤害）。
   本批按任务书只写建议，未动代码。
2. 把「同一目录下的另一份文件」收成一个公共函数（`ServerBookPaths.sibling`、
   `control_panel._siblingPath`、`desktop_trust._lastGoodPath` 现在各拼一次），
   下次再出现同族路径就不必三处一起改。
3. `SettingsPaths` 与 `ServerBookPaths` 的 APPDATA/XDG 判据仍是两份（`desktop_settings.dart:567`），
   与本次修的漂移是同一类风险；值得单独一批合成一处。
