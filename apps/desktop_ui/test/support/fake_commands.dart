// 假的命令行执行面：三个用例文件（自启 / 解锁服务 / 设置页）共用一份。
//
// 为什么要共享：这三处测的是同一件事的两端——"命令真的发出去了吗"和"输出被正确解读了吗"。
// 各写一份 FakeCommands 的后果是门禁把它判成复制，而且三份的调用记录口径会慢慢分叉
// （一份记 argv、一份记拼好的串），断言就再也对不上。

import 'package:nycdesk_desktop_ui/src/platform/command_runner.dart';
import 'package:nycdesk_desktop_ui/src/settings/unlock_service_control.dart';

/// ctl 一条命令的预置响应：参数、退出码、输出。
///
/// 起别名不只是省字：这个记录类型在三个用例文件里出现十几次，逐字抄写会让
/// 门禁把它算成复制，也让"改一个字段"变成改十几处。
typedef CtlResponse = ({List<String> args, int code, String output});

/// 按 handler 回放、并把每次调用原样记下来的假实现。
class FakeCommandRunner implements CommandRunner {
  FakeCommandRunner(this.handler);

  /// 收到 (可执行文件, 参数) 决定怎么回。
  final CommandResult Function(String executable, List<String> arguments) handler;

  final List<({String executable, List<String> arguments})> calls =
      <({String executable, List<String> arguments})>[];

  /// 所有调用压平成一个字符串列表，便于 `contains` 断言（顺序保持真实调用顺序）。
  List<String> get flat => <String>[
        for (final ({String executable, List<String> arguments}) call in calls) ...<String>[
          call.executable,
          ...call.arguments,
        ],
      ];

  @override
  Future<CommandResult> run(String executable, List<String> arguments) async {
    calls.add((executable: executable, arguments: arguments));
    return handler(executable, arguments);
  }
}

/// 按顺序回放预置响应，用掉一条取一条。
///
/// 为什么按队列而不是按参数匹配：ctl 的契约是"一条命令一条 JSON"，顺序回放能让
/// 「先查状态、再关服务」这类两次调用的用例逐条对上，也不会在参数拼错时静默命中。
FakeCommandRunner queuedRunner(
  List<CtlResponse> responses,
) {
  final List<CtlResponse> queue =
      List<CtlResponse>.of(responses);
  return FakeCommandRunner((String executable, List<String> arguments) {
    if (queue.isEmpty) {
      return (code: 1, output: 'no more responses');
    }
    final CtlResponse next = queue.removeAt(0);
    return (code: next.code, output: next.output);
  });
}

/// 自启那组命令：`schtasks /Query`、`reg query|add|delete`。
///
/// 状态（计划任务在不在、Run 键里是什么）保存在闭包里，`add`/`delete` 会真的改它，
/// 这样"开关之后重新查一遍"的用例才验得动。
FakeCommandRunner autostartRunner({bool taskExists = false, String? runValue}) {
  String? value = runValue;
  return FakeCommandRunner((String executable, List<String> arguments) {
    if (executable == 'schtasks') {
      return taskExists
          ? (code: 0, output: '任务名: NYCDesk\r\n状态: 就绪\r\n')
          : (code: 1, output: 'ERROR: 系统找不到指定的文件。');
    }
    final String verb = arguments.isEmpty ? '' : arguments.first;
    if (verb == 'query') {
      return value == null
          ? (code: 1, output: 'ERROR: 系统找不到指定的注册表项或值。')
          : (
              code: 0,
              output: '\r\nHKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run\r\n'
                  '    NYCDesk    REG_SZ    $value\r\n\r\n',
            );
    }
    if (verb == 'add') {
      value = arguments[arguments.indexOf('/d') + 1];
      return (code: 0, output: '操作成功完成。');
    }
    if (verb == 'delete') {
      value = null;
      return (code: 0, output: '操作成功完成。');
    }
    return (code: 1, output: 'unsupported');
  });
}

/// 用预置响应构造一个 `UnlockServiceControl`（Windows 口径）。
///
/// 两个用例文件都要「给 ctl 一条命令的假回放」，三行构造各写一遍就是复制；
/// 这里把 ctlPath / isWindows / queuedRunner 固定下来，用例只表达"回什么"。
UnlockServiceControl unlockControlWith(
  List<CtlResponse> responses, {
  String ctlPath = r'C:\app\unlock_service\nycdesk_unlock_ctl.exe',
}) =>
    UnlockServiceControl(ctlPath: ctlPath, isWindows: true, commands: queuedRunner(responses));
