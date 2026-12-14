/// 接管来的宿主：它的日志从哪里来。
///
/// 用户 2026-12-11 报的现场：接管一台已在运行的宿主之后，「宿主日志」一直是空的、
/// 进度也不动，清空按钮还是灰的。根因不在界面——接管路径**没有进程句柄**，拿不到
/// stdout/stderr，而 [ControlledSessionController] 的日志缓冲只由那两条流喂养。
/// 于是接管 = 日志整条死掉：看起来像界面坏了，其实是这条路径压根没有日志源。
///
/// 药方：宿主自己一直在往 `%LOCALAPPDATA%/NYCDesk/host-<时间戳>.log` 写（[启动] 时
/// 由 `_newLogFile` 建的那份）。接管时按 **PID** 在目录里认出那一份，从文件末尾往前
/// 追读，新行照样喂进同一条 `_onStdout`——接管与自启这时才在界面上等价。
///
/// 为什么按 PID 认文件而不是"取最新的"：目录里会同时躺着上一次宿主的日志；取最新那份
/// 在"刚杀过一个又起了一个"的瞬间就会读到别人身上去，而 PID 是唯一能把日志绑到
/// **这一台**进程上的字段（宿主第一行就写 `host_instance pid=<pid>`）。
library;

import 'dart:async';
import 'dart:convert';
import 'dart:io';


/// 宿主的日志目录：与 `controlled_host.dart` 的 `_newLogFile` 同一处。
///
/// 两处必须一致，否则"写在这里、读在那里"会静默变成"接管没有日志"，而这正是本 bug 的形态；
/// 因此读侧不复制一份平台判断，而是复用同一个目录解析（见 [hostLogDirectory]）。
Directory hostLogDirectory({Map<String, String>? environment}) {
  final Map<String, String> env = environment ?? Platform.environment;
  final String base = env['LOCALAPPDATA'] ??
      env['XDG_STATE_HOME'] ??
      Directory.systemTemp.path;
  final Directory dir = Directory('$base${Platform.pathSeparator}NYCDesk');
  return dir;
}

/// 日志目录里的 `host-*.log`，**新的在前**（同一 PID 那个不一定有，所以按修改时间排）。
List<File> hostLogFiles(Directory directory) {
  if (!directory.existsSync()) {
    return const <File>[];
  }
  final List<File> files = <File>[];
  try {
    for (final FileSystemEntity entity in directory.listSync(followLinks: false)) {
      if (entity is! File) {
        continue;
      }
      final String name = entity.uri.pathSegments.last;
      if (!name.startsWith('host-') || !name.endsWith('.log')) {
        continue;
      }
      files.add(entity);
    }
  } on Object {
    return const <File>[];
  }
  files.sort((File a, File b) {
    try {
      return b.statSync().modified.compareTo(a.statSync().modified);
    } on Object {
      return 0;
    }
  });
  return files;
}

/// 目录里**最新**的一份宿主日志；null = 一份都没有。
///
/// 日志页补读用它：把"上一轮宿主说的话"接回面板，用户不用先去点「允许被控」才能看到
/// 上一次为什么失败。按修改时间取最新一份，不按 PID——页面这边没有进程可对。
Future<String?> newestHostLogPath({Directory? directory}) async {
  final List<File> files = hostLogFiles(directory ?? hostLogDirectory());
  return files.isEmpty ? null : files.first.path;
}

/// 在日志目录里找出 `pid` 那一台宿主的日志文件；找不到返回 null。
///
/// 判定只看文件**开头**：宿主第一行是 `host_instance pid=... lock=...`，之后才是其它内容。
/// 只读前 [headBytes] 字节，避免为了认一个 PID 把几十 MB 的历史日志整份读进来。
Future<String?> findAdoptedHostLogPath(
  int pid, {
  Directory? directory,
  int headBytes = 4096,
  Future<String> Function(String path, int maxBytes)? readHead,
}) async {
  if (pid <= 0) {
    return null;
  }
  final Directory dir = directory ?? hostLogDirectory();
  // 新的先看：同一 PID 理论上只会有一份，但复用了 PID 的旧文件可能还躺着。
  final List<File> candidates = hostLogFiles(dir);
  final Future<String> Function(String, int) head = readHead ?? _defaultReadHead;
  for (final File file in candidates) {
    String text;
    try {
      text = await head(file.path, headBytes);
    } on Object {
      continue;
    }
    if (_pidInHead(text, pid)) {
      return file.path;
    }
  }
  return null;
}

/// 文件开头那一小段是不是这一台宿主写的。
///
/// 用 `pid=<数字>` 边界匹配：`pid=785` 不能命中 `pid=7856`（否则接管会读到别人的日志，
/// 症状是"日志里全是另一台机器的[REDACTED]和配对码"）。
bool _pidInHead(String text, int pid) {
  final RegExp pattern = RegExp('host_instance\\s+pid=$pid(?![0-9])');
  return pattern.hasMatch(text);
}

Future<String> _defaultReadHead(String path, int maxBytes) async {
  final RandomAccessFile raf = File(path).openSync();
  try {
    final int size = raf.lengthSync();
    final int take = size < maxBytes ? size : maxBytes;
    final List<int> bytes = raf.readSync(take);
    return utf8.decode(bytes, allowMalformed: true);
  } finally {
    raf.closeSync();
  }
}

/// 追读一台已运行宿主的日志文件，把每一条新行交给 [onLine]。
///
/// 用轮询而不是 `File.watch`：[File.watch] 在 Windows 上对"另一个进程追加写"的可靠性
/// 不足以作为唯一信号（漏事件表现为"日志停在某一行不动"，与本 bug 的症状一模一样）；
/// 每秒一次 stat+读增量则是最坏情况下也只落后一秒，且可以失败即忽略、绝不拖垮界面。
class AdoptedHostLogTail {
  AdoptedHostLogTail({
    required this.logPath,
    required this.onLine,
    this.pollInterval = const Duration(seconds: 1),
    int Function(String path)? lengthOf,
    String Function(String path, int offset)? readFrom,
  })  : _lengthOf = lengthOf ?? _defaultLengthOf,
        _readFrom = readFrom ?? _defaultReadFrom;

  final String logPath;
  final void Function(String line) onLine;
  final Duration pollInterval;
  final int Function(String path) _lengthOf;
  final String Function(String path, int offset) _readFrom;

  Timer? _timer;
  int _offset = 0;

  /// 上一次读到的那半行（文件可能刚写一半）。没有它就会把一行拆成两条。
  String _carry = '';
  bool _reading = false;
  bool _stopped = false;

  /// 已经读到的字节位置（单测据此断言"只读增量"）。
  int get offset => _offset;

  /// 开始追：先把**已有的历史**读一遍（接管时用户要的正是"这台宿主的最近说了什么"），
  /// 之后按 [pollInterval] 追增量。
  Future<void> start() async {
    _stopped = false;
    await drainOnce();
    if (_stopped) {
      return;
    }
    _timer = Timer.periodic(pollInterval, (Timer _) => unawaited(drainOnce()));
  }

  void stop() {
    _stopped = true;
    _timer?.cancel();
    _timer = null;
  }

  /// 把水位推到文件末尾：**清空界面之后旧内容不会下一秒原样长回来**。
  ///
  /// 不删文件：宿主还握着它写，删掉只会让它写进一个已 unlink 的句柄（日志从此丢失，
  /// 且"打开日志文件"会指向一个不存在的东西）。
  void skipToEnd() {
    try {
      _offset = _lengthOf(logPath);
    } on Object {
      _offset = _offset;
    }
    _carry = '';
  }

  /// 读一次增量。并发重入直接返回：慢盘上 `Timer` 可能在上一轮还没读完时又触发。
  Future<void> drainOnce() async {
    if (_reading) {
      return;
    }
    _reading = true;
    try {
      final int size = _lengthOf(logPath);
      if (size < _offset) {
        // 文件被截短/换了一份：从头再来，否则会一直读到 EOF 之外，日志永久静止。
        _offset = 0;
        _carry = '';
      }
      if (size == _offset) {
        return;
      }
      final String chunk = _readFrom(logPath, _offset);
      _offset += utf8.encode(chunk).length;
      _emit(chunk);
    } on Object {
      // 读失败（文件被删/被占用）不影响被控本身：下一拍再试。
    } finally {
      _reading = false;
    }
  }

  void _emit(String chunk) {
    final String text = _carry + chunk;
    final List<String> parts = text.split('\n');
    _carry = parts.removeLast();
    for (final String line in parts) {
      onLine(line);
    }
  }
}

int _defaultLengthOf(String path) => File(path).lengthSync();

String _defaultReadFrom(String path, int offset) {
  final RandomAccessFile raf = File(path).openSync();
  try {
    raf.setPositionSync(offset);
    final int remaining = raf.lengthSync() - offset;
    final List<int> bytes = remaining > 0 ? raf.readSync(remaining) : const <int>[];
    return utf8.decode(bytes, allowMalformed: true);
  } finally {
    raf.closeSync();
  }
}
