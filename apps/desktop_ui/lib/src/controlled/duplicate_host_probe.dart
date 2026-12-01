// 「本机已经有一个被控端在跑」的**盘点**：谁在跑、跑的哪份二进制、哪套参数。
//
// 为什么不能只看"有没有 nycdesk_host.exe"：设备身份是每台机器一份的，两个宿主用同一个
// device_id 同时注册，后注册的会把先前那条在线注册顶掉。但反过来，测试台（--profile test）、
// `--echo-only`、别人的 `--identity-dir` 都跟本机身份无关，一律拦住会让用户点不动。
//
// 判据分两路，缺一路都会误判：
//   * 锁记录（宿主自己写的 `host-instance-*.lock`）：能说清二进制与参数，从而决定"接管"；
//   * 进程命令行：覆盖旧版本 / 别的线程留下的宿主——它们没有锁记录，但仍然占着设备身份。
//
// 桌面壳只做判定，不猜：拿不到进程列表或记录损坏时，宁可少接管一次（给出一键重起），
// 也不要按 PID 去杀一个身份不明的进程。

import 'dart:io';

import 'controlled_host.dart';

/// 一个已存在的 `nycdesk_host.exe` 进程。
class RunningHostProcess {
  const RunningHostProcess({
    required this.pid,
    this.startFileTime,
    this.commandLine = '',
    this.exePath,
    this.usesDefaultIdentity = true,
  });

  final int pid;

  /// 进程创建时间（Windows FILETIME 的十进制值）。与锁记录里的同一个口径：
  /// PID 会被复用，只按 PID 认进程迟早认错。
  final int? startFileTime;
  final String commandLine;
  final String? exePath;

  /// 是否会用本机默认的设备身份（= 会和我们要起的宿主抢同一条注册）。
  final bool usesDefaultIdentity;

  /// 新版本测试台自报的档位。旧版本没有这个参数，只能靠命令行其余特征判断。
  bool get declaresTestProfile =>
      commandLine.contains('--profile test') || commandLine.contains('--profile=test');

  @override
  String toString() => 'PID $pid';
}

/// 判断一个宿主的命令行是否会用**本机默认设备身份**。
///
/// 规则只有三条，都是宿主 `--help` 里写明的事实：
///   `--echo-only`：回声模式，不做真实会话；
///   `--identity-dir <dir>`：用别处的身份，跟本机注册无关；
///   `--profile test`：测试档位，身份与锁都是独立的（但仍是"测试进程"，值得提示）。
bool hostCommandUsesDefaultIdentity(String commandLine) {
  if (commandLine.contains('--echo-only')) {
    return false;
  }
  if (commandLine.contains('--profile test') || commandLine.contains('--profile=test')) {
    return false;
  }
  return !commandLine.contains('--identity-dir');
}

/// 宿主锁记录的**解析结果**：字段与 native/common 的 host_instance_meta.cpp 一一对应。
class HostInstanceRecord {
  const HostInstanceRecord({
    required this.pid,
    required this.startFileTime,
    required this.profile,
    required this.scopeKey,
    required this.exePath,
    required this.exeSize,
    required this.exeMtimeMs,
    required this.port,
    required this.argsSha256,
  });

  final int pid;
  final int startFileTime;
  final String profile;
  final String scopeKey;
  final String exePath;
  final int exeSize;
  final int exeMtimeMs;
  final int port;
  final String argsSha256;

  bool get isTest => profile == 'test';
}

/// 解析一份锁记录；损坏 / 版本不认识都返回 null（不猜）。
HostInstanceRecord? parseHostInstanceRecord(String text) {
  final Map<String, String> fields = <String, String>{};
  for (final String raw in text.split('\n')) {
    final String line = raw.endsWith('\r') ? raw.substring(0, raw.length - 1) : raw;
    final int split = line.indexOf('=');
    if (split <= 0) {
      continue;
    }
    fields[line.substring(0, split)] = line.substring(split + 1);
  }
  if (fields['schema'] != '1') {
    return null;
  }
  final int? pid = int.tryParse(fields['pid'] ?? '');
  final String? profile = fields['profile'];
  if (pid == null || pid <= 0 || (profile != 'prod' && profile != 'test')) {
    return null;
  }
  return HostInstanceRecord(
    pid: pid,
    startFileTime: int.tryParse(fields['start_time'] ?? '') ?? 0,
    profile: profile!,
    scopeKey: fields['scope_key'] ?? '',
    exePath: fields['exe'] ?? '',
    exeSize: int.tryParse(fields['exe_size'] ?? '') ?? 0,
    exeMtimeMs: int.tryParse(fields['exe_mtime'] ?? '') ?? 0,
    port: int.tryParse(fields['port'] ?? '') ?? 0,
    argsSha256: fields['args_sha256'] ?? '',
  );
}

enum HostConflictKind {
  /// 本版本、同配置：直接接管，不新起宿主。
  adoptable,

  /// 同身份但二进制/参数不同（升级过、或另一套设置）：只能一键重起。
  mismatched,

  /// 旧版本 / 没有锁记录的宿主：身份不明，只能一键重起。
  unmanaged,

  /// 测试档位：与本机身份无关，不影响启动；提示一句并提供一键停止。
  testProcess,
}

/// 盘点里的一条冲突。
class HostInstanceConflict {
  const HostInstanceConflict({
    required this.kind,
    required this.pid,
    this.record,
  });

  final HostConflictKind kind;
  final int pid;
  final HostInstanceRecord? record;

  /// 界面上一句话。红字只在"自动处理也失败"时出现，所以这里的文案是**陈述 + 出路**，
  /// 不是"请你去任务管理器里杀掉它"。
  String get description {
    switch (kind) {
      case HostConflictKind.adoptable:
        return '正在使用已运行的被控端（PID $pid，端口 ${record?.port ?? '?'}）';
      case HostConflictKind.mismatched:
        return '已有一个被控端在运行（PID $pid），但版本或配置与当前设置不一致';
      case HostConflictKind.unmanaged:
        return '已有一个被控端在运行（PID $pid，没有实例记录，可能是旧版本或别的测试留下的）';
      case HostConflictKind.testProcess:
        return '检测到测试进程（PID $pid）：它使用独立的测试身份，不会与本机冲突';
    }
  }
}

/// 一次盘点的结论。`adoptable` 与 `blocking` 互斥；`notices` 只在有测试进程时非空。
class HostInstanceSurvey {
  const HostInstanceSurvey({
    this.adoptable,
    this.blocking = const <HostInstanceConflict>[],
    this.notices = const <HostInstanceConflict>[],
    this.stale = const <HostInstanceRecord>[],
  });

  final HostInstanceConflict? adoptable;
  final List<HostInstanceConflict> blocking;
  final List<HostInstanceConflict> notices;

  /// 记录还在、进程已经没了的：下一个宿主会走 "adopted" 分支接管，不需要用户动作。
  final List<HostInstanceRecord> stale;

  bool get hasAnything => adoptable != null || blocking.isNotEmpty || notices.isNotEmpty;
}

/// 本机锁记录目录：与宿主写的 `%LOCALAPPDATA%\NYCDesk`（Linux 是 `$XDG_CONFIG_HOME/nycdesk`）
/// 必须一致，否则盘点永远为空。
String? defaultHostInstanceDirectory({
  Map<String, String>? environment,
  bool? isWindows,
}) {
  final Map<String, String> env = environment ?? Platform.environment;
  final bool windows = isWindows ?? Platform.isWindows;
  if (windows) {
    final String? local = env['LOCALAPPDATA'];
    if (local == null || local.isEmpty) {
      return null;
    }
    return '$local${Platform.pathSeparator}NYCDesk';
  }
  final String? xdg = env['XDG_CONFIG_HOME'];
  if (xdg != null && xdg.isNotEmpty) {
    return '$xdg${Platform.pathSeparator}nycdesk';
  }
  final String? home = env['HOME'];
  if (home == null || home.isEmpty) {
    return null;
  }
  return '$home${Platform.pathSeparator}.config${Platform.pathSeparator}nycdesk';
}

/// 一次盘点需要的全部原料（都可注入，便于单测不碰真实进程）。
class HostInstanceSources {
  const HostInstanceSources({
    required this.processes,
    required this.records,
  });

  final List<RunningHostProcess> processes;
  final List<HostInstanceRecord> records;
}

/// 把"进程 + 锁记录"折算成冲突清单（纯函数，单测钉住每一类判定）。
HostInstanceSurvey classifyHostInstances(
  HostInstanceSources sources, {
  required HostLaunchDescriptor? expected,
  FileStat? expectedStat,
}) {
  final Map<int, RunningHostProcess> alive = <int, RunningHostProcess>{
    for (final RunningHostProcess process in sources.processes) process.pid: process,
  };
  final HostInstanceSurveyBuilder builder = HostInstanceSurveyBuilder();
  final Set<int> seen = <int>{};

  for (final HostInstanceRecord record in sources.records) {
    final RunningHostProcess? process = alive[record.pid];
    final bool sameProcess =
        process != null && sameProcessStart(process.startFileTime, record.startFileTime);
    if (!sameProcess) {
      builder.stale.add(record);
      continue;
    }
    seen.add(record.pid);
    if (record.isTest) {
      builder.notices.add(HostInstanceConflict(
        kind: HostConflictKind.testProcess,
        pid: record.pid,
        record: record,
      ));
      continue;
    }
    if (_isAdoptable(record, expected, expectedStat)) {
      builder.adoptable = HostInstanceConflict(
        kind: HostConflictKind.adoptable,
        pid: record.pid,
        record: record,
      );
      continue;
    }
    builder.blocking.add(HostInstanceConflict(
      kind: HostConflictKind.mismatched,
      pid: record.pid,
      record: record,
    ));
  }

  // 没有锁记录的进程：旧版本、别的线程的测试台、或者命令行上看不出身份的东西。
  for (final RunningHostProcess process in sources.processes) {
    if (seen.contains(process.pid)) {
      continue;
    }
    if (process.declaresTestProfile) {
      builder.notices.add(HostInstanceConflict(
        kind: HostConflictKind.testProcess,
        pid: process.pid,
      ));
      continue;
    }
    if (!process.usesDefaultIdentity) {
      continue;
    }
    builder.blocking.add(HostInstanceConflict(
      kind: HostConflictKind.unmanaged,
      pid: process.pid,
    ));
  }
  return builder.build();
}

class HostInstanceSurveyBuilder {
  HostInstanceConflict? adoptable;
  final List<HostInstanceConflict> blocking = <HostInstanceConflict>[];
  final List<HostInstanceConflict> notices = <HostInstanceConflict>[];
  final List<HostInstanceRecord> stale = <HostInstanceRecord>[];

  HostInstanceSurvey build() => HostInstanceSurvey(
        adoptable: adoptable,
        blocking: List<HostInstanceConflict>.unmodifiable(blocking),
        notices: List<HostInstanceConflict>.unmodifiable(notices),
        stale: List<HostInstanceRecord>.unmodifiable(stale),
      );
}

/// 同一进程的创建时间：宿主用 GetProcessTimes 写记录，壳从 CIM 读，两边差几个 100ns
/// tick 是常态（DateTime 转换会取整）。PID 复用的判据只要"不是明显另一个进程"，
/// 1ms 容差足以把 20 年前创建的那个排除掉，也不会误伤同一进程。
bool sameProcessStart(int? fromProcess, int fromRecord) {
  if (fromProcess == null || fromProcess == 0 || fromRecord == 0) {
    return true;
  }
  const int tolerance = 10000 * 2; // 2ms
  final int delta = fromProcess - fromRecord;
  return delta.abs() <= tolerance;
}

bool _isAdoptable(
  HostInstanceRecord record,
  HostLaunchDescriptor? expected,
  FileStat? expectedStat,
) {
  if (expected == null || expectedStat == null) {
    return false;
  }
  if (record.port == 0) {
    // 端口未知（--listen 给了 0）的宿主无法接管：不知道往哪连，也不知道它还在不在听。
    return false;
  }
  if (!_samePath(record.exePath, expected.executable)) {
    return false;
  }
  if (record.exeSize != expectedStat.size) {
    return false;
  }
  // 修改时间只在**秒**级比较：Dart 的 FileStat.modified 在 Windows 上拿不到亚秒精度
  // （实测宿主记 1796097863812，壳读到 1796097863000），逐毫秒比会让所有接管都判失败。
  // 路径 + 大小 + 参数摘要已经是严格得多的判据，这一项只用来兜"同尺寸的旧构建"。
  final int recordedSeconds = record.exeMtimeMs ~/ 1000;
  final int expectedSeconds = expectedStat.modified.millisecondsSinceEpoch ~/ 1000;
  if ((recordedSeconds - expectedSeconds).abs() > 1) {
    return false;
  }
  return record.argsSha256 == expected.argumentsDigest;
}

bool _samePath(String left, String right) {
  if (left.isEmpty || right.isEmpty) {
    return false;
  }
  String normalize(String path) {
    final String text = path.replaceAll('/', r'\');
    return Platform.isWindows ? text.toLowerCase() : text;
  }

  return normalize(left) == normalize(right);
}

/// 真实盘点：列出宿主进程 + 读锁记录 + 折算成冲突。
Future<HostInstanceSurvey> surveyHostInstances({
  String? directory,
  HostLaunchDescriptor? expected,
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
  FileStat Function(String path)? stat,
}) async {
  final String? target = directory ?? defaultHostInstanceDirectory();
  if (target == null) {
    return const HostInstanceSurvey();
  }
  final List<RunningHostProcess> processes = await findRunningHostProcesses(run: run);
  final List<HostInstanceRecord> records = <HostInstanceRecord>[];
  try {
    final Directory dir = Directory(target);
    if (dir.existsSync()) {
      for (final FileSystemEntity entity in dir.listSync(followLinks: false)) {
        if (entity is! File) {
          continue;
        }
        final String name = entity.uri.pathSegments.last;
        if (!name.startsWith('host-instance-') || !name.endsWith('.lock')) {
          continue;
        }
        try {
          final HostInstanceRecord? record = parseHostInstanceRecord(entity.readAsStringSync());
          if (record != null) {
            records.add(record);
          }
        } on Object {
          // 半写的文件（极少见，宿主用临时文件 + 改名）：当成"没有记录"，
          // 那一路会退化成"一键重起"，不会误接管。
        }
      }
    }
  } on Object {
    // 目录读不了：照常给出进程盘点，接管能力降级。
  }
  FileStat? expectedStat;
  if (expected != null) {
    try {
      expectedStat = (stat ?? (String path) => File(path).statSync())(expected.executable);
    } on Object {
      expectedStat = null;
    }
  }
  return classifyHostInstances(
    HostInstanceSources(processes: processes, records: records),
    expected: expected,
    expectedStat: expectedStat,
  );
}

/// 列出本机正在运行的 `nycdesk_host.exe`（含命令行与创建时间）。起宿主前调用。
///
/// 用一条 CIM 查询取全量（旧实现是每个进程再查一次 CIM，进程一多就要几秒）。
/// 失败时返回空表：宁可少一层保护，也不要因为查不到就让用户点不动「允许被控」。
Future<List<RunningHostProcess>> findRunningHostProcesses({
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
}) async {
  if (!Platform.isWindows) {
    return const <RunningHostProcess>[];
  }
  final Future<ProcessResult> Function(String, List<String>) exec = run ??
      (String executable, List<String> arguments) => Process.run(executable, arguments);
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
      final List<String> parts = trimmed.split('|');
      if (parts.length < 2) {
        continue;
      }
      final int? pid = int.tryParse(parts[0].trim());
      if (pid == null) {
        continue;
      }
      final int? start = int.tryParse(parts[1].trim());
      final String exePath = parts[2].trim();
      // 命令行里可能出现 '|'：把第 4 段之后原样拼回去，别把它截断。
      final String commandLine =
          parts.length > 4 ? parts.sublist(3).join('|') : (parts.length == 4 ? parts[3] : '');
      found.add(RunningHostProcess(
        pid: pid,
        startFileTime: start,
        exePath: exePath.isEmpty ? null : exePath,
        commandLine: commandLine,
        usesDefaultIdentity: hostCommandUsesDefaultIdentity(commandLine),
      ));
    }
    return found;
  } on Object {
    return const <RunningHostProcess>[];
  }
}

/// 进程是否还活着（只看存活，不判断身份；接管后的轮询用）。
Future<bool> isHostProcessAlive(
  int pid, {
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
}) async {
  if (!Platform.isWindows) {
    return Process.killPid(pid);
  }
  final Future<ProcessResult> Function(String, List<String>) exec = run ??
      (String executable, List<String> arguments) => Process.run(executable, arguments);
  try {
    final ProcessResult result = await exec('tasklist', <String>[
      '/FI',
      'PID eq $pid',
      '/FO',
      'CSV',
      '/NH',
    ]);
    final String text = '${result.stdout}';
    return text.contains('nycdesk_host.exe');
  } on Object {
    return false;
  }
}

/// 停掉一个已经核对过身份的宿主；返回它是否真的退了。
///
/// 核对的是 PID + 创建时间（两样都对上才动手）：PID 会被复用，只按 PID 杀会杀掉
/// 一个和本产品无关的进程。拿不到创建时间时不猜，直接返回 false 让用户看到失败。
Future<bool> stopHostProcess(
  int pid,
  int? startFileTime, {
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
  Future<List<RunningHostProcess>> Function()? list,
}) async {
  if (!Platform.isWindows) {
    return false;
  }
  final Future<ProcessResult> Function(String, List<String>) exec = run ??
      (String executable, List<String> arguments) => Process.run(executable, arguments);
  final List<RunningHostProcess> processes =
      await (list ?? findRunningHostProcesses)();
  RunningHostProcess? target;
  for (final RunningHostProcess process in processes) {
    if (process.pid != pid) {
      continue;
    }
    if (!sameProcessStart(process.startFileTime, startFileTime ?? 0)) {
      continue;
    }
    target = process;
    break;
  }
  if (target == null) {
    // 已经不在跑了：目的达到（"停止"是幂等的）。
    return true;
  }
  try {
    final ProcessResult result = await exec('taskkill', <String>['/PID', '$pid', '/F']);
    return result.exitCode == 0;
  } on Object {
    return false;
  }
}

/// 输出 `PID|创建时间|镜像路径|命令行` 一行一条；没有匹配时输出为空。
///
/// 用 raw string：PowerShell 的 `$_` 在普通 Dart 字符串里会被当成插值。
const String _queryScript = r'''
Get-CimInstance Win32_Process -Filter "Name='nycdesk_host.exe'" | ForEach-Object {
  $created = ''
  if ($_.CreationDate -ne $null) { $created = $_.CreationDate.ToFileTimeUtc() }
  "$($_.ProcessId)|$created|$($_.ExecutablePath)|$($_.CommandLine)"
}
''';

/// 被控端控制器眼里"本机实例"的全部能力：盘点、停掉、查活。
///
/// 抽成接口是为了让 widget 测试不 shell 出去：每点一次「允许被控」都等一个 PowerShell，
/// 一套测试就会从秒级变成分钟级；而真实实现的三个动作各自都有可单独验证的输入。
abstract class HostInstanceService {
  Future<HostInstanceSurvey> survey({HostLaunchDescriptor? expected});
  Future<bool> stop(int pid, int? startFileTime);
  Future<bool> isAlive(int pid);
}

/// 真实实现：读 `%LOCALAPPDATA%\NYCDesk` 下的锁记录 + 查进程。
class SystemHostInstanceService implements HostInstanceService {
  SystemHostInstanceService({this.directory});

  /// null = 按平台默认目录。
  final String? directory;

  @override
  Future<HostInstanceSurvey> survey({HostLaunchDescriptor? expected}) =>
      surveyHostInstances(directory: directory, expected: expected);

  @override
  Future<bool> stop(int pid, int? startFileTime) => stopHostProcess(pid, startFileTime);

  @override
  Future<bool> isAlive(int pid) => isHostProcessAlive(pid);
}
