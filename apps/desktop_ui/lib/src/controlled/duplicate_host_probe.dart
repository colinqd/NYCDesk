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

/// 一个已存在的 `nycdesk_host` / `nycdesk_host.exe` 进程。
class RunningHostProcess {
  const RunningHostProcess({
    required this.pid,
    this.startFileTime,
    this.commandLine = '',
    this.exePath,
    this.usesDefaultIdentity = true,
    this.parentPid = 0,
  });

  final int pid;

  /// 进程创建时间，与锁记录里的同一个口径：
  ///   * Windows：FILETIME 的十进制值（100ns 自 1601-01-01）；
  ///   * Linux：`/proc/<pid>/stat` 的 starttime（自开机的时钟 tick）。
  /// PID 会被复用，只按 PID 认进程迟早认错。两个平台各自与宿主写记录时的量一致，
  /// 但不许跨平台换算——所以界面上的启动时刻只在 Windows 上显示（见 [startedAt]）。
  final int? startFileTime;
  final String commandLine;
  final String? exePath;

  /// 创建它的那个进程（CIM 的 ParentProcessId）。0 = 系统没报（或不是 Windows）。
  /// 它只用来回答一个问题：**还有没有人对这个宿主负责**（见 [HostConflictKind.orphan]）。
  /// 注意 Windows 不会在父进程退出后清掉这个字段，所以它只是线索，不是事实：
  /// 真正的判据是"这个 PID 现在还活着吗"。
  final int parentPid;

  /// 是否会用本机默认的设备身份（= 会和我们要起的宿主抢同一条注册）。
  final bool usesDefaultIdentity;

  /// 新版本测试台自报的档位。旧版本没有这个参数，只能靠命令行其余特征判断。
  bool get declaresTestProfile =>
      commandLine.contains('--profile test') || commandLine.contains('--profile=test');

  /// 进程启动时刻（本地时区）；拿不到或不合理时 null —— 界面上宁可空着，也不要编一个。
  ///
  /// Linux 的 start_time 是开机 tick，不是时间戳：没有 `/proc/stat` 的 btime 就算不出
  /// 挂钟时间，硬套 FILETIME 换算会显示一个 1970 年附近的日子。宁可不显示。
  DateTime? get startedAt {
    if (!Platform.isWindows) {
      return null;
    }
    final int? ticks = startFileTime;
    if (ticks == null || ticks <= 0) {
      return null;
    }
    // FILETIME 是 100ns 自 1601-01-01 的计数；两边都是 Windows 口径，换算只此一处。
    const int epochDeltaMs = 11644473600000;
    final int milliseconds = ticks ~/ 10000 - epochDeltaMs;
    if (milliseconds <= 0) {
      return null;
    }
    return DateTime.fromMillisecondsSinceEpoch(milliseconds, isUtc: true).toLocal();
  }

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
    this.parentPid = 0,
  });

  final int pid;

  /// 宿主自报的"起我的那个进程"（`--parent-pid`）。0 = 没有生命周期绑定：
  /// 命令行手工起的，或 2026-12-02 之前没有这一位的旧版本记录。
  final int parentPid;
  final int startFileTime;
  final String profile;
  final String scopeKey;
  final String exePath;
  final int exeSize;
  final int exeMtimeMs;
  final int port;
  final String argsSha256;

  bool get isTest => profile == 'test';

  /// 记录里有没有"谁起的我"这一位。没有绑定的宿主不会随任何人退出 —— 它要么是用户
  /// 手工起的，要么就是上一次留下、再也没人管的那种。
  bool get hasParentBinding => parentPid > 0;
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
    parentPid: int.tryParse(fields['parent_pid'] ?? '') ?? 0,
  );
}

enum HostConflictKind {
  /// 本版本、同配置：直接接管，不新起宿主。
  adoptable,

  /// 同身份但二进制/参数不同（升级过、或另一套设置）：只能一键重起。
  mismatched,

  /// 旧版本 / 没有锁记录的宿主：身份不明，只能一键重起。
  unmanaged,

  /// 孤儿：进程确实在跑、也确实占着锁，但**没有主人**——起它的那个进程已经没了，
  /// 而它又不是被 `--parent-pid` 绑着的那种（不会自己退出）。
  ///
  /// 这是 2026-12-02 那个"桌面端没运行、却有个没界面的宿主占着生产锁"的现场。
  /// 与 [mismatched] 分开，是因为对用户来说出路不同：mismatched 还能"停止并重新启动"，
  /// 孤儿则是"它本来就不该还在"——界面直接给「停止它」。
  orphan,

  /// 测试档位：与本机身份无关，不影响启动；提示一句并提供一键停止。
  testProcess,
}

/// 盘点里的一条冲突。
class HostInstanceConflict {
  const HostInstanceConflict({
    required this.kind,
    required this.pid,
    this.record,
    this.startedAt,
    this.listening,
  });

  final HostConflictKind kind;
  final int pid;
  final HostInstanceRecord? record;

  /// 进程启动时刻（界面上的"启动于 z"）。null = 盘点没拿到，界面就不显示这一格。
  final DateTime? startedAt;

  /// 锁记录里的端口此刻是不是**真的有东西在听**（TCP 连一下）。
  ///
  /// null = 没探（没有端口记录、或探针不可用）。为什么不能只凭"进程还在"：
  /// `--serve` 的宿主端口绑不上时不退出、只退避重试，那时进程活着但没有任何人在服务；
  /// 反过来，进程名也挡不住"别的程序占着这个端口"。判断"在服务"只能靠连一下。
  final bool? listening;

  /// 它此刻真的在服务（进程在跑 + 端口有响应）。
  bool get isServing => listening == true && (record?.port ?? 0) > 0;

  HostInstanceConflict withListening(bool? value) => HostInstanceConflict(
        kind: kind,
        pid: pid,
        record: record,
        startedAt: startedAt,
        listening: value,
      );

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
      case HostConflictKind.orphan:
        return '被控端在运行（PID $pid）但没有主人：启动它的那个程序已经不在了，'
            '它不会自己退出，也没有窗口能操作它';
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
    this.liveProcessIds,
  });

  final List<RunningHostProcess> processes;
  final List<HostInstanceRecord> records;

  /// 已被证实还活着的 PID（宿主自己 + 它们的主人）。null = **没查**：
  /// 查不动的时候不允许下"孤儿"这种断言——那会给出一个指向健康宿主的「停止它」。
  final Set<int>? liveProcessIds;
}

/// 主人还在不在。判据只有两条，且都只在**有证据**时成立：
///   * 连"谁起的"都说不出来（0）→ 没有主人；
///   * 说了但那个 PID 不在已证实活着的集合里 → 主人已经没了。
/// 没查过（null）一律当"还在"，宁可漏判一个孤儿，也不要误标一个正在被别的实例使用的宿主。
bool _ownerGone(int ownerPid, Set<int>? liveProcessIds) {
  if (liveProcessIds == null) {
    return false;
  }
  if (ownerPid <= 0) {
    return true;
  }
  return !liveProcessIds.contains(ownerPid);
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
    // 孤儿判定要在"能不能接管"之前：一个没人管的宿主即使参数一模一样也不该被静默接管，
    // 否则下一个版本的界面又把它当成"自己起的那一个"，而它永远不会随界面退出。
    final int owner = record.hasParentBinding ? record.parentPid : process.parentPid;
    if (_ownerGone(owner, sources.liveProcessIds)) {
      builder.blocking.add(HostInstanceConflict(
        kind: HostConflictKind.orphan,
        pid: record.pid,
        record: record,
        startedAt: process.startedAt,
      ));
      continue;
    }
    if (_isAdoptable(record, expected, expectedStat)) {
      builder.adoptable = HostInstanceConflict(
        kind: HostConflictKind.adoptable,
        pid: record.pid,
        record: record,
        startedAt: process.startedAt,
      );
      continue;
    }
    builder.blocking.add(HostInstanceConflict(
      kind: HostConflictKind.mismatched,
      pid: record.pid,
      record: record,
      startedAt: process.startedAt,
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
      kind: _ownerGone(process.parentPid, sources.liveProcessIds)
          ? HostConflictKind.orphan
          : HostConflictKind.unmanaged,
      pid: process.pid,
      startedAt: process.startedAt,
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

/// 端口此刻有没有人在听：连一下、立刻断开。
///
/// 为什么不看 netstat / 进程名：进程名挡不住"另一个程序占了 7812"，
/// 而监听表在 Windows 上要再 shell 一次；一次本机 TCP 握手是这里最便宜、最直接的事实。
/// 连不上（拒绝 / 超时 / 端口 0）= 没有在服务，不区分原因——界面要说的只是"没有响应"。
Future<bool> portIsListening(
  int port, {
  Duration timeout = const Duration(milliseconds: 400),
  Future<Socket> Function(String host, int port, {Duration? timeout})? connect,
}) async {
  if (port <= 0 || port > 65535) {
    return false;
  }
  final Future<Socket> Function(String, int, {Duration? timeout}) dial = connect ??
      (String host, int port, {Duration? timeout}) =>
          Socket.connect(host, port, timeout: timeout);
  try {
    final Socket socket = await dial(InternetAddress.loopbackIPv4.address, port, timeout: timeout);
    socket.destroy();
    return true;
  } on Object {
    return false;
  }
}

/// 真实盘点：列出宿主进程 + 读锁记录 + 连一次端口 + 折算成冲突。
Future<HostInstanceSurvey> surveyHostInstances({
  String? directory,
  HostLaunchDescriptor? expected,
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
  FileStat Function(String path)? stat,
  Future<bool> Function(int port)? portProbe,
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
  final HostInstanceSurvey survey = classifyHostInstances(
    HostInstanceSources(
      processes: processes,
      records: records,
      liveProcessIds: await _ownersAlive(processes, records, run: run),
    ),
    expected: expected,
    expectedStat: expectedStat,
  );
  final Future<bool> Function(int port) probe = portProbe ?? portIsListening;
  Future<HostInstanceConflict> withProbe(HostInstanceConflict conflict) async {
    final int port = conflict.record?.port ?? 0;
    return conflict.withListening(port <= 0 ? null : await probe(port));
  }

  final HostInstanceConflict? adoptable =
      survey.adoptable == null ? null : await withProbe(survey.adoptable!);
  final List<HostInstanceConflict> blocking =
      await Future.wait(survey.blocking.map(withProbe));
  return HostInstanceSurvey(
    adoptable: adoptable,
    blocking: List<HostInstanceConflict>.unmodifiable(blocking),
    notices: survey.notices,
    stale: survey.stale,
  );
}

/// 逐个确认"谁起的这个宿主"还活着。
///
/// 为什么单独查一次而不是塞进那条 CIM 查询：宿主通常只有 0~1 个，要查的主人也就一两个，
/// 一次 `tasklist` 比把全机几百个进程拉回来便宜得多。任何一次查不动就返回 null
/// （= 不知道），绝不用"查不到"当"已经死了"——那会给用户一个指向健康宿主的「停止它」。
Future<Set<int>?> _ownersAlive(
  List<RunningHostProcess> processes,
  List<HostInstanceRecord> records, {
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
}) async {
  if (processes.isEmpty) {
    return const <int>{};
  }
  // 宿主自己按定义还活着（它就在这次的进程清单里）。
  final Set<int> alive = <int>{for (final RunningHostProcess process in processes) process.pid};
  final Set<int> owners = <int>{
    for (final HostInstanceRecord record in records)
      if (record.hasParentBinding) record.parentPid,
    for (final RunningHostProcess process in processes)
      if (process.parentPid > 0) process.parentPid,
  };
  for (final int owner in owners) {
    if (alive.contains(owner)) {
      continue;
    }
    final bool? found = await isProcessAlive(owner, run: run);
    if (found == null) {
      return null;
    }
    if (found) {
      alive.add(owner);
    }
  }
  return alive;
}

/// 这个 PID 现在还活着吗？null = 查不动（没有 tasklist / 调用失败），与"已经没了"分开。
///
/// 只看**输出里有没有这个 PID**，不看本地化的 INFO 文案：中文 Windows 上
/// "没有运行的任务..." 与英文完全不同，按文案判会静默变成"永远活着"。
/// Linux 上 `/proc/<pid>` 存在即活着；没有 /proc 的系统一律"不知道"，不猜。
Future<bool?> isProcessAlive(
  int pid, {
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
}) async {
  if (pid <= 0) {
    return null;
  }
  if (!Platform.isWindows) {
    if (!Platform.isLinux) {
      return null;
    }
    return Directory('/proc/$pid').existsSync();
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
    return '${result.stdout}'.contains(',"$pid",');
  } on Object {
    return null;
  }
}

/// 列出本机正在运行的宿主进程（含命令行与创建时间）。起宿主前调用。
///
/// Windows 用一条 CIM 查询取全量（旧实现是每个进程再查一次 CIM，进程一多就要几秒）；
/// Linux 用 `ps` 列进程、`/proc` 取身份。任何一边查不动都返回空表：宁可少一层保护，
/// 也不要因为查不到就让用户点不动「允许被控」。
Future<List<RunningHostProcess>> findRunningHostProcesses({
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
  bool? isWindows,
  int? Function(int pid)? startTicks,
  String? Function(int pid)? executablePath,
}) async {
  final bool windows = isWindows ?? Platform.isWindows;
  final Future<ProcessResult> Function(String, List<String>) exec = run ??
      (String executable, List<String> arguments) => Process.run(executable, arguments);
  if (!windows) {
    return _findHostProcessesFromPs(
      exec,
      startTicks: startTicks ?? _linuxProcessStartTicks,
      executablePath: executablePath ?? _linuxProcessExecutable,
    );
  }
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
      // 父进程是"还有没有人管它"的线索（判据见 _ownerGone）。老版本脚本没有这一段时
      // 解析成 0，判定自然退化成"说不出主人"，不会凭空造一个 PID 出来。
      final int parentPid = parts.length > 3 ? (int.tryParse(parts[3].trim()) ?? 0) : 0;
      // 命令行里可能出现 '|'：把第 5 段之后原样拼回去，别把它截断。
      final String commandLine =
          parts.length > 5 ? parts.sublist(4).join('|') : (parts.length == 5 ? parts[4] : '');
      found.add(RunningHostProcess(
        pid: pid,
        startFileTime: start,
        exePath: exePath.isEmpty ? null : exePath,
        commandLine: commandLine,
        usesDefaultIdentity: hostCommandUsesDefaultIdentity(commandLine),
        parentPid: parentPid,
      ));
    }
    return found;
  } on Object {
    return const <RunningHostProcess>[];
  }
}

/// Linux 侧的盘点：`ps` 回答"谁在跑、命令行是什么"，`/proc` 回答"它是谁、什么时候起的"。
///
/// 创建时间不能用 `ps` 的 `lstart`：宿主写进锁记录的是 `/proc/<pid>/stat` 的 starttime
/// （native/linux_media/host_instance_linux.cpp），两边必须是同一个量，否则同一个进程会被
/// 判成 stale，接管永远不成立。真实二进制路径同理——`/proc/<pid>/exe` 才是宿主自报的那个。
///
/// 两个来源都可注入，Linux 的解析因此在 Windows 机器上也能单测。
Future<List<RunningHostProcess>> _findHostProcessesFromPs(
  Future<ProcessResult> Function(String executable, List<String> arguments) exec, {
  required int? Function(int pid) startTicks,
  required String? Function(int pid) executablePath,
}) async {
  try {
    final ProcessResult result = await exec('ps', <String>['-eo', 'pid=,ppid=,args=']);
    final List<RunningHostProcess> found = <RunningHostProcess>[];
    final RegExp pattern = RegExp(r'^\s*(\d+)\s+(\d+)\s+(.*)$');
    for (final String line in '${result.stdout}'.split('\n')) {
      final RegExpMatch? match = pattern.firstMatch(line.trimRight());
      if (match == null) {
        continue;
      }
      final int pid = int.parse(match.group(1)!);
      final String commandLine = match.group(3)!.trim();
      final String? resolved = executablePath(pid);
      final String image =
          (resolved == null || resolved.isEmpty) ? _firstArgument(commandLine) : resolved;
      // 与 Windows 侧 `Name='nycdesk_host.exe'` 同一口径：只看文件名，不看参数里出现过的字样。
      if (_baseName(image) != 'nycdesk_host') {
        continue;
      }
      found.add(RunningHostProcess(
        pid: pid,
        startFileTime: startTicks(pid),
        exePath: image.isEmpty ? null : image,
        commandLine: commandLine,
        usesDefaultIdentity: hostCommandUsesDefaultIdentity(commandLine),
        parentPid: int.parse(match.group(2)!),
      ));
    }
    return found;
  } on Object {
    return const <RunningHostProcess>[];
  }
}

String _baseName(String path) {
  final int index = path.lastIndexOf('/');
  return index < 0 ? path : path.substring(index + 1);
}

String _firstArgument(String commandLine) {
  final int space = commandLine.indexOf(RegExp(r'\s'));
  return space < 0 ? commandLine : commandLine.substring(0, space);
}

/// `/proc/<pid>/stat` 的第 22 字段（starttime）。`)` 之后从 state（第 3 字段）开始数，
/// 所以 starttime 的下标是 19；用 `lastIndexOf(')')` 是因为 comm（第 2 字段）自己可能带括号。
int? _linuxProcessStartTicks(int pid) {
  if (pid <= 0) {
    return null;
  }
  try {
    final String stat = File('/proc/$pid/stat').readAsStringSync();
    final int close = stat.lastIndexOf(')');
    if (close < 0) {
      return null;
    }
    final List<String> rest = stat.substring(close + 1).trim().split(RegExp(r'\s+'));
    if (rest.length <= 19) {
      return null;
    }
    return int.tryParse(rest[19]);
  } on Object {
    return null;
  }
}

String? _linuxProcessExecutable(int pid) {
  try {
    return File('/proc/$pid/exe').resolveSymbolicLinksSync();
  } on Object {
    return null;
  }
}

/// 进程是否还活着（只看存活，不判断身份；接管后的轮询用）。
Future<bool> isHostProcessAlive(
  int pid, {
  Future<ProcessResult> Function(String executable, List<String> arguments)? run,
}) async {
  if (pid <= 0) {
    return false;
  }
  if (!Platform.isWindows) {
    // Linux：PID 上还是不是宿主。旧实现在这里调 `Process.killPid(pid)` 默发送 SIGTERM，
    // 等于"查询即杀掉"——轮询会亲手把正在跑的被控端收掉。
    final String? exe = _linuxProcessExecutable(pid);
    return exe != null && _baseName(exe) == 'nycdesk_host';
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
  if (!Platform.isWindows) {
    // Linux：核对过 PID + 创建时间之后才发 SIGTERM（给宿主写锁、退信令的机会）。
    // 不支持的平台不猜——宁可如实报失败，也不要按 PID 杀一个可能已经复用的进程。
    return Platform.isLinux && Process.killPid(pid);
  }
  try {
    final ProcessResult result = await exec('taskkill', <String>['/PID', '$pid', '/F']);
    return result.exitCode == 0;
  } on Object {
    return false;
  }
}

/// 输出 `PID|创建时间|镜像路径|父 PID|命令行` 一行一条；没有匹配时输出为空。
///
/// 用 raw string：PowerShell 的 `$_` 在普通 Dart 字符串里会被当成插值。
const String _queryScript = r'''
Get-CimInstance Win32_Process -Filter "Name='nycdesk_host.exe'" | ForEach-Object {
  $created = ''
  if ($_.CreationDate -ne $null) { $created = $_.CreationDate.ToFileTimeUtc() }
  "$($_.ProcessId)|$created|$($_.ExecutablePath)|$($_.ParentProcessId)|$($_.CommandLine)"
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

  /// 这个端口此刻有没有人在听（"在服务"的最后一条事实）。
  Future<bool> probePort(int port);
}

/// 真实实现：读 `%LOCALAPPDATA%\NYCDesk` 下的锁记录 + 查进程 + 连一次端口。
///
/// [run] / [portProbe] 只为测试留的口子：把 tasklist / powershell / TCP 换成假的，
/// 用例就能用**真的**盘点代码（真的读锁文件）而不去 shell 或连真实端口。
class SystemHostInstanceService implements HostInstanceService {
  SystemHostInstanceService({this.directory, this.run, this.portProbe});

  /// null = 按平台默认目录。
  final String? directory;

  final Future<ProcessResult> Function(String executable, List<String> arguments)? run;
  final Future<bool> Function(int port)? portProbe;

  @override
  Future<HostInstanceSurvey> survey({HostLaunchDescriptor? expected}) => surveyHostInstances(
        directory: directory,
        expected: expected,
        run: run,
        portProbe: portProbe,
      );

  @override
  Future<bool> stop(int pid, int? startFileTime) =>
      stopHostProcess(pid, startFileTime, run: run);

  @override
  Future<bool> isAlive(int pid) => isHostProcessAlive(pid, run: run);

  @override
  Future<bool> probePort(int port) => (portProbe ?? portIsListening)(port);
}
