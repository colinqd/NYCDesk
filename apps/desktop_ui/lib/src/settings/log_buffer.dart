// 桌面端的日志缓冲区：给「日志」面板提供最近 N 行，并顺手落一份文件。
//
// 为什么是"顺手落盘"：桌面 App 平时从资源管理器双击启动，stdout 没人看。
// 用户报问题时唯一能拿到的证据就是文件。缓冲区与文件写的是**同一批行**，
// 所以面板里看到的就是文件里的最后 500 行，不会出现"面板有、文件没有"。
//
// 采集点是 `debugPrint`：本仓库的 Dart 侧诊断输出全部走它（FFI 网关、信任取值、会话状态），
// 另开一套 log API 会让现有调用点全部漏采。

import 'dart:async';
import 'dart:collection';
import 'dart:io';

import 'package:flutter/foundation.dart';

/// 默认保留行数。500 行足够覆盖一次"启动→配对→会话→断开"，再多面板也没人滚。
const int kLogBufferLines = 500;

/// 日志行的级别。只按**行内容**判，不引入结构化日志：现有所有调用点都是
/// `debugPrint('...')`，改成带级别的 API 要动几十处，而这些行本来就是给人看的。
enum LogLevel { info, warning, error }

/// 按关键字判级别。判据取的是本仓库日志里真实出现的词（`ffi_error_map` 的
/// "失败/拒绝"、`shouldRetry` 的 "重试"、Dart 侧的 "Error/Exception"）。
///
/// 为什么宁可粗：把一条普通行标成"错误"只是多一次误点进去看；把一条错误标成"信息"
/// 会让"只看错误"这个过滤器在最需要它的时候藏起真问题。所以判据取"宽进错误"。
LogLevel logLevelOf(String line) {
  final String lower = line.toLowerCase();
  if (lower.contains('error') ||
      lower.contains('exception') ||
      lower.contains('traceback') ||
      line.contains('失败') ||
      line.contains('错误') ||
      line.contains('拒绝') ||
      line.contains('无法')) {
    return LogLevel.error;
  }
  if (lower.contains('warn') ||
      line.contains('警告') ||
      line.contains('重试') ||
      line.contains('降级') ||
      line.contains('不可用')) {
    return LogLevel.warning;
  }
  return LogLevel.info;
}

/// 落盘文件的轮换阈值：超过就换成 `.1`，只保留一代。
const int kLogRotateBytes = 4 * 1024 * 1024;

class LogBuffer extends ChangeNotifier {
  LogBuffer({this.capacity = kLogBufferLines, this.filePath});

  final int capacity;

  /// null = 只留在内存里（widget 测试）。
  final String? filePath;

  final ListQueue<String> _lines = ListQueue<String>();
  bool _appendFailed = false;

  /// 串行化落盘：两次 `writeAsString(mode: append)` 并发时，后一次会截断前一次，
  /// 日志里就会凭空少行（实测：连写 a、b 只剩 b）。
  Future<void> _pending = Future<void>.value();

  List<String> get lines => List<String>.unmodifiable(_lines);

  /// 面板「复制」按钮的内容。
  String get text => _lines.join('\n');

  /// 清空**内存里的**这一份：磁盘上已经写下的日志行不动（它有轮换，不靠界面清）。
  void clear() {
    _lines.clear();
    notifyListeners();
  }

  bool get appendFailed => _appendFailed;

  String? get directory => filePath == null ? null : File(filePath!).parent.path;

  void add(String line) {
    // 一条消息里可能自带换行（异常栈），逐行存：面板里每行都要能被单独复制/定位。
    for (final String part in line.split('\n')) {
      _lines.addLast(part);
      while (_lines.length > capacity) {
        _lines.removeFirst();
      }
    }
    notifyListeners();
    _pending = _pending.then((_) => _append(line));
  }

  Future<void> _append(String line) async {
    final String? path = filePath;
    if (path == null) {
      return;
    }
    try {
      await File(path).writeAsString('$line\n', mode: FileMode.append, flush: false);
    } on FileSystemException {
      // 写不进文件不该拖垮 App：面板里的内容仍然可用，只标记一次事实。
      _appendFailed = true;
    }
  }

  /// 启动时轮换一次：单代 `.1`，避免长跑把磁盘写满。
  Future<void> rotateIfNeeded() async {
    final String? path = filePath;
    if (path == null) {
      return;
    }
    final File file = File(path);
    try {
      await file.parent.create(recursive: true);
      if (await file.exists() && await file.length() > kLogRotateBytes) {
        await file.rename('$path.1');
      }
    } on FileSystemException {
      _appendFailed = true;
    }
  }
}

/// 进程内唯一的日志缓冲（`main()` 里装好，UI 只读它）。
///
/// 全局单例是刻意的：采集点在 `debugPrint`，它没有"调用方"可以注入依赖。
final LogBuffer appLog = LogBuffer();

/// 日志目录：`%LOCALAPPDATA%\NYCDesk\logs`（与身份目录同级，删掉不影响身份）。
String defaultLogDirectory([Map<String, String>? environment]) {
  final Map<String, String> env = environment ?? Platform.environment;
  final String localAppData = env['LOCALAPPDATA'] ?? '';
  if (Platform.isWindows && localAppData.isNotEmpty) {
    return '$localAppData\\NYCDesk\\logs';
  }
  final String home = env['HOME'] ?? '';
  return '$home/.local/state/nycdesk/logs';
}

/// 把 `debugPrint` 接到 [buffer]（并保留原有控制台输出）。
///
/// 只在真实进程入口调用：widget 测试里替换 debugPrint 会把测试输出也吞进缓冲。
LogBuffer installLogCapture({LogBuffer? buffer, String? directory}) {
  final LogBuffer target = buffer ??
      LogBuffer(
        filePath: directory == null ? null : '$directory\\desktop-ui.log',
      );
  final DebugPrintCallback original = debugPrint;
  debugPrint = (String? message, {int? wrapWidth}) {
    original(message, wrapWidth: wrapWidth);
    if (message != null && message.isNotEmpty) {
      target.add(message);
    }
  };
  return target;
}

/// 打开日志目录（资源管理器 / 文件管理器）。返回 null = 成功，否则是错误文案。
Future<String?> openLogDirectory(String directory) async {
  try {
    if (Platform.isWindows) {
      // explorer 对已存在目录返回 1（不是失败）；用 start 打开才会挂到资源管理器上。
      await Process.start('explorer.exe', <String>[directory], mode: ProcessStartMode.detached);
      return null;
    }
    if (Platform.isMacOS) {
      await Process.start('open', <String>[directory], mode: ProcessStartMode.detached);
      return null;
    }
    await Process.start('xdg-open', <String>[directory], mode: ProcessStartMode.detached);
    return null;
  } on ProcessException catch (error) {
    return '无法打开日志目录：${error.message}';
  }
}
