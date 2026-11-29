// 外部命令的最小执行面。
//
// 为什么单独一层：自启（reg/schtasks）与远程解锁服务（unlock ctl）都要跑外部命令，
// 都需要"把 stdout/stderr 合并成一段、失败也给退出码"，也都需要在测试里换成假的。
// 各自写一份 `Process.run + ProcessException` 的结果就是两段几乎一样的 try/catch，
// 而门禁的 dup 检测会把它判成复制（何况改一处漏一处是真的会出事）。
//
// 纪律：这一层**不做权限判断、不解析输出**。判据属于调用方（它们各自知道退出码的含义）。

import 'dart:io';

/// 一次命令的结果。`code == -1` 表示进程根本没起来（`ProcessException`）。
typedef CommandResult = ({int code, String output});

abstract class CommandRunner {
  Future<CommandResult> run(String executable, List<String> arguments);
}

/// 真实实现：stdout 与 stderr 合并。
///
/// 为什么合并：`sc`/`schtasks`/`reg` 把诊断信息写在 stderr、把结论写在 stdout，
/// 调用方要的是"这条命令说了什么"一整段；分成两路只会让每个调用点都要写两次拼接。
class ProcessCommandRunner implements CommandRunner {
  const ProcessCommandRunner();

  @override
  Future<CommandResult> run(String executable, List<String> arguments) async {
    try {
      final ProcessResult result = await Process.run(executable, arguments);
      return (code: result.exitCode, output: '${result.stdout}${result.stderr}');
    } on ProcessException catch (error) {
      return (code: -1, output: error.toString());
    }
  }
}
