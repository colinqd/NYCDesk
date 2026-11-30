// 「本机已经有一个被控端在跑」的检测。
//
// 为什么必须在起自己那个宿主之前查：设备身份是**每台机器一份**的，两个宿主用同一个
// device_id 同时注册，后注册的会把先前那条在线注册顶掉——先前那条的主人（可能就是
// 正在远控的用户）会毫无征兆地掉线，日志里只有一句"信令心跳失败，停止心跳"。
//
// 判定不能只看"有没有 nycdesk_host.exe"：别的线程/别的身份目录起的宿主、
// `--echo-only` 的测试宿主，都跟本机的设备身份无关，拦住它们只会让用户点不动。

import 'dart:io';

/// 一个已存在的 `nycdesk_host.exe` 进程。
class RunningHostProcess {
  const RunningHostProcess({required this.pid, this.usesDefaultIdentity = true});

  final int pid;

  /// 是否会用本机默认的设备身份（= 会和我们要起的宿主抢同一条注册）。
  final bool usesDefaultIdentity;

  @override
  String toString() => 'PID $pid';
}

/// 判断一个宿主的命令行是否会用**本机默认设备身份**。
///
/// 规则只有两条，都是宿主 `--help` 里写明的事实：
///   `--echo-only`：回声模式，不做真实会话；
///   `--identity-dir <dir>`：用别处的身份，跟本机注册无关。
bool hostCommandUsesDefaultIdentity(String commandLine) {
  if (commandLine.contains('--echo-only')) {
    return false;
  }
  return !commandLine.contains('--identity-dir');
}

/// 列出本机正在运行的 `nycdesk_host.exe`（含命令行）。起宿主前调用。
///
/// 用 PowerShell 取命令行（`tasklist` 只给 PID，看不出身份）。失败时返回空表：
/// 宁可少一层保护，也不要因为查不到就让用户点不动「允许被控」。
Future<List<RunningHostProcess>> findRunningHostProcesses({
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
}) async {
  if (!Platform.isWindows) {
    return const <RunningHostProcess>[];
  }
  final Future<ProcessResult> Function(String, List<String>) exec =
      run ?? (String executable, List<String> arguments) => Process.run(executable, arguments);
  try {
    final ProcessResult result = await exec('powershell', <String>[
      '-NoProfile',
      '-NonInteractive',
      '-Command',
      _queryScript,
    ]);
    final String text = '${result.stdout}';
    final List<RunningHostProcess> found = <RunningHostProcess>[];
    for (final String line in text.split('\n')) {
      final String trimmed = line.trim();
      final int split = trimmed.indexOf('|');
      if (split <= 0) {
        continue;
      }
      final int? pid = int.tryParse(trimmed.substring(0, split).trim());
      if (pid == null) {
        continue;
      }
      final String commandLine = trimmed.substring(split + 1);
      found.add(RunningHostProcess(
        pid: pid,
        usesDefaultIdentity: hostCommandUsesDefaultIdentity(commandLine),
      ));
    }
    return found;
  } on Object {
    return const <RunningHostProcess>[];
  }
}

/// 输出 `PID|命令行` 一行一条；没有匹配时输出为空。
///
/// 用 raw string：PowerShell 的 `$_.Id` 在普通 Dart 字符串里会被当成插值。
const String _queryScript = r'''
Get-Process nycdesk_host -ErrorAction SilentlyContinue | ForEach-Object {
  $cmd = (Get-CimInstance Win32_Process -Filter "ProcessId=$($_.Id)").CommandLine
  "$($_.Id)|$cmd"
}
''';
