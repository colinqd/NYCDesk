// 「本机已经有一个被控端在跑」的检测。
//
// 为什么必须在起自己那个宿主之前查：设备身份是**每台机器一份**的，两个宿主用同一个
// device_id 同时注册，后注册的会把先前那条在线注册顶掉——先前那条的主人（可能就是
// 正在远控的用户）会毫无征兆地掉线，日志里只有一句"信令心跳失败，停止心跳"。
// 与其让两边的注册互相打架，不如在界面上直接说清"本机已有另一个被控端在运行"。

import 'dart:io';

/// 一个已存在的 `nycdesk_host.exe` 进程。
class RunningHostProcess {
  const RunningHostProcess({required this.pid});

  final int pid;

  @override
  String toString() => 'PID $pid';
}

/// 列出本机正在运行的 `nycdesk_host.exe`。起宿主之前调用，结果应为空。
///
/// 用 `tasklist` 而不是 Win32 快照：这条只用于"人也能复现"的诊断，
/// 而且它只读、不加载任何原生符号，失败时返回空表就够了（宁可少一层保护，
/// 也不要因为查不到就让用户点不动「允许被控」）。
Future<List<RunningHostProcess>> findRunningHostProcesses({
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
}) async {
  if (!Platform.isWindows) {
    return const <RunningHostProcess>[];
  }
  final Future<ProcessResult> Function(String, List<String>) exec =
      run ?? (String executable, List<String> arguments) => Process.run(executable, arguments);
  try {
    final ProcessResult result = await exec('tasklist', <String>[
      '/FI',
      'IMAGENAME eq nycdesk_host.exe',
      '/FO',
      'CSV',
      '/NH',
    ]);
    final String text = '${result.stdout}';
    final List<RunningHostProcess> found = <RunningHostProcess>[];
    for (final String line in text.split('\n')) {
      // 每行形如 `"nycdesk_host.exe","1234","Console","1","12,345 K"`；
      // 没有匹配时 tasklist 输出 `信息: 没有运行的任务匹配指定标准。`，按解析失败忽略。
      if (!line.toLowerCase().contains('nycdesk_host.exe')) {
        continue;
      }
      final List<String> cells = line
          .split('","')
          .map((String cell) => cell.replaceAll('"', '').trim())
          .toList();
      final int? pid = cells.length > 1 ? int.tryParse(cells[1]) : null;
      if (pid != null) {
        found.add(RunningHostProcess(pid: pid));
      }
    }
    return found;
  } on Object {
    return const <RunningHostProcess>[];
  }
}
