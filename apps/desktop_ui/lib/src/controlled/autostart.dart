// 开机/登录自启（Windows）与"谁在管它"的如实上报。
//
// 需求是"被控端要能长期驻留、登录就起来"：托盘常驻负责"一直开着"，自启负责"重启之后
// 还会回来"，这两件事必须都成立，缺一个用户就会遇到"昨天还好、今天连不上"。
//
// 机制只有两种，且**同一时刻只能有一种生效**：
//   1. 用户级 Run 键（HKCU\...\Run）：不需要管理员，App 里的开关直接管它；
//   2. 安装版计划任务（AtLogOn + 失败重启）：需要一次管理员授权，由安装脚本注册。
// 两种同时存在 = 登录时起两份进程，两份都会监听/抢托盘。所以这里的规则是：
// **看见计划任务就承认它、并拒绝再写 Run 键**，而不是各管各的。
//
// 为什么用 reg.exe / schtasks.exe 而不是新加 FFI 导出：这两个是 Windows 自带、
// 有稳定退出码与可解析输出的命令行；为三个注册表操作再造一层 C ABI 只会多一处
// 需要 /W4 /WX 守着的平台代码。

import 'dart:io';

import 'package:flutter/foundation.dart';

import '../platform/command_runner.dart';

/// 自启当前由谁提供。
enum AutostartOwner {
  /// 没有自启。
  none('未开启'),

  /// App 自己写的 HKCU Run 键（可从这里关掉）。
  runKey('已开启（用户级登录自启）'),

  /// 安装程序注册的计划任务（带失败重启，需要管理员才能改）。
  scheduledTask('已开启（由安装程序管理：计划任务）');

  const AutostartOwner(this.label);

  final String label;
}

/// 一次查询的结果。
class AutostartStatus {
  const AutostartStatus({required this.owner, this.detail});

  final AutostartOwner owner;

  /// 附加说明（例如计划任务名、Run 键里现有的命令行）。给日志与设置页的一行小字。
  final String? detail;

  bool get enabled => owner != AutostartOwner.none;
}

/// 计划任务名。安装脚本与 App 必须用同一个名字，否则"承认它"这件事不可能成立。
const String kAutostartTaskName = 'NYCDesk';

/// Run 键下的值名。
const String kAutostartRunValueName = 'NYCDesk';

/// 注册表路径（HKCU，所以不需要管理员）。
const String kAutostartRunKeyPath = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Run';

/// 可执行文件在 Run 键里的命令行：带引号 + `--autostart`。
///
/// `--autostart` 是给主进程的信号：这次是**登录自启**，应该直接最小化到托盘、
/// 不抢前台（用户刚登录，正在用别的东西）。它不做任何与授权有关的事。
String autostartCommandLine(String executablePath) => '"$executablePath" --autostart';

/// 查注册表里的自启项：`reg query` 的输出按「值名    REG_SZ    命令行」解析。
///
/// 退出码非 0（常见 1 = 值不存在）返回 null；有空行/多余空格都容忍。
String? parseRunValue(String output, {String valueName = kAutostartRunValueName}) {
  for (final String raw in output.split('\n')) {
    final String line = raw.trimRight();
    if (line.trim().isEmpty) {
      continue;
    }
    final List<String> parts = line.trim().split(RegExp(r'\s{2,}'));
    if (parts.length >= 3 && parts.first.trim() == valueName) {
      return parts.sublist(2).join('  ').trim();
    }
  }
  return null;
}

/// 自启的查询与开关。非 Windows 上一律"不可用"，绝不假装成功。
class AutostartController {
  AutostartController({
    CommandRunner commands = const ProcessCommandRunner(),
    this.executablePath,
    this.taskName = kAutostartTaskName,
    bool? isWindows,
  })  : _commands = commands,
        _isWindows = isWindows ?? Platform.isWindows;

  final CommandRunner _commands;

  /// null = 当前进程的可执行文件（生产路径）；测试给固定值。
  final String? executablePath;

  /// 计划任务名。安装脚本与 App 必须一致，否则"承认它"这件事不成立。
  final String taskName;

  final bool _isWindows;

  String get _executable => executablePath ?? Platform.resolvedExecutable;

  /// 查询当前自启状态。计划任务优先（见文件头：两种同时存在会起两份）。
  Future<AutostartStatus> query() async {
    if (!_isWindows) {
      return const AutostartStatus(owner: AutostartOwner.none, detail: '仅 Windows 支持登录自启');
    }
    final CommandResult task =
        await _commands.run('schtasks', <String>['/Query', '/TN', taskName]);
    if (task.code == 0) {
      return AutostartStatus(
        owner: AutostartOwner.scheduledTask,
        detail: '计划任务 $taskName：登录自启 + 失败自动重启（由安装程序注册）',
      );
    }
    final CommandResult value = await _commands
        .run('reg', <String>['query', kAutostartRunKeyPath, '/v', kAutostartRunValueName]);
    final String? commandLine = value.code == 0 ? parseRunValue(value.output) : null;
    if (commandLine != null) {
      return AutostartStatus(owner: AutostartOwner.runKey, detail: commandLine);
    }
    return const AutostartStatus(owner: AutostartOwner.none);
  }

  /// 开启（写 HKCU Run 键，不需要管理员）。计划任务已在管时拒绝，并说明去哪儿改。
  Future<AutostartStatus> enable() async {
    if (!_isWindows) {
      return const AutostartStatus(owner: AutostartOwner.none, detail: '仅 Windows 支持登录自启');
    }
    final AutostartStatus current = await query();
    if (current.owner == AutostartOwner.scheduledTask) {
      return current;
    }
    final CommandResult result = await _commands.run('reg', <String>[
      'add', kAutostartRunKeyPath, '/v', kAutostartRunValueName, '/t', 'REG_SZ',
      '/d', autostartCommandLine(_executable), '/f',
    ]);
    if (result.code != 0) {
      debugPrint('[nycdesk] 写自启项失败（${result.code}）：${result.output.trim()}');
    }
    return query();
  }

  /// 关闭。只删自己写的 Run 键；计划任务需要管理员，交给卸载脚本。
  Future<AutostartStatus> disable() async {
    if (!_isWindows) {
      return const AutostartStatus(owner: AutostartOwner.none, detail: '仅 Windows 支持登录自启');
    }
    final AutostartStatus current = await query();
    if (current.owner == AutostartOwner.scheduledTask) {
      return current;
    }
    final CommandResult result = await _commands.run('reg', <String>[
      'delete', kAutostartRunKeyPath, '/v', kAutostartRunValueName, '/f',
    ]);
    if (result.code != 0) {
      debugPrint('[nycdesk] 删除自启项失败（${result.code}）：${result.output.trim()}');
    }
    return query();
  }
}
