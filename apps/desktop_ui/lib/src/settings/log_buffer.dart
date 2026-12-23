// 桌面端的日志缓冲区：给「日志」面板提供最近 N 行，并顺手落一份文件。
//
// 为什么是"顺手落盘"：桌面 App 平时从资源管理器双击启动，stdout 没人看。
// 用户报问题时唯一能拿到的证据就是文件。本进程写的每一行都同时进缓冲与文件
// （同一批行、同一顺序），所以面板里不会出现"面板有、文件没有"。
//
// 两个来源：
//  * 本进程的 Dart 输出，采集点是 `debugPrint`：本仓库的 Dart 侧诊断输出全部走它
//    （FFI 网关、信任取值、会话状态），另开一套 log API 会让现有调用点全部漏采；
//  * **宿主进程**（`nycdesk_host.exe`）的 stdout/stderr：它是另一个进程，自己把输出写进
//    `host-<时间戳>.log`，本进程的缓冲天然看不到它。控制器（`controlled_session_controller.dart`）
//    把宿主的每一行 tee 进这里，前缀 [kHostLogPrefix]。
// 没有第二条时，日志页上只剩 release 里稀稀拉拉的几条 Dart 输出——用户在页面上看到的
// 就是"空白"（2026-12-14 现场：「日志页面实际没有作用，也没有日志」）。
//
// 打开面板时还会补读历史（[LogBuffer.preloadHistory]）：缓冲只记住本进程启动之后的行，
// 而用户打开它的动机恰恰是"刚才那次为什么失败"。

import 'dart:async';
import 'dart:collection';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart';

import '../controlled/adopted_host_log.dart' show newestHostLogPath;

/// 默认保留行数。500 行足够覆盖一次"启动→配对→会话→断开"，再多面板也没人滚。
const int kLogBufferLines = 500;

/// 宿主进程的行进面板时的前缀。
///
/// 控制器 tee 实时行（`controlled_session_controller.dart`）与打开页面时补读历史
/// （[LogBuffer.preloadHistory]）必须用同一个前缀：两种来源在页面上是同一种东西，
/// 而且"面板里已经有宿主行了"正是补读要不要跳过宿主日志的判据。
const String kHostLogPrefix = '[host] ';

/// 从 [path] 的尾部读最多 [maxLines] 行；文件不存在或读不动时返回空表。
///
/// 为什么只读尾部：这两份日志长跑之后都是几 MB，为了页面上的 500 行把整份读进来是
/// 白花的 IO；而且文件可能正被另一个进程追加写，整份读会读到写了一半的行。
/// 从中间起读时第一条必然是半行，丢掉它——宁可少一行，也不要在页面上出现半句。
Future<List<String>> readLogTail(
  String path, {
  int maxLines = kLogBufferLines,
  int maxBytes = 512 * 1024,
}) async {
  final File file = File(path);
  RandomAccessFile handle;
  try {
    if (!await file.exists()) {
      return const <String>[];
    }
    handle = await file.open();
  } on FileSystemException {
    return const <String>[];
  }
  try {
    final int size = await handle.length();
    if (size <= 0) {
      return const <String>[];
    }
    final int from = size > maxBytes ? size - maxBytes : 0;
    await handle.setPosition(from);
    String text = utf8.decode(await handle.read(size - from), allowMalformed: true);
    if (from > 0) {
      final int cut = text.indexOf('\n');
      text = cut < 0 ? '' : text.substring(cut + 1);
    }
    final List<String> lines = text
        .split('\n')
        .map((String line) =>
            line.endsWith('\r') ? line.substring(0, line.length - 1) : line)
        .toList();
    if (lines.isNotEmpty && lines.last.isEmpty) {
      lines.removeLast();
    } else if (lines.isNotEmpty && !text.endsWith('\n')) {
      // 结尾没有换行 = 读到的是别人写了一半的最后一行：丢掉它。两份日志的写入方
      // （`LogBuffer._append` 与宿主那一侧的 `writeln`）都保证行以换行结束，
      // 所以"没换行的尾巴"一定不是完整的一行。
      lines.removeLast();
    }
    if (lines.length > maxLines) {
      return lines.sublist(lines.length - maxLines);
    }
    return lines;
  } on FileSystemException {
    return const <String>[];
  } finally {
    await handle.close();
  }
}

/// 宿主日志文件里的一行（`<ISO 时间> out|err|meta <正文>`）折成面板里的形态。
///
/// 这两个形态必须对齐：实时行由控制器 tee 出来（`[host] <正文>`），历史行由这里从文件
/// 折出来。两边不一致的话，"补读的历史"与"正在发生的行"在页面上看起来像两种东西，
/// 而用户正是拿这两段对照着看。
String? hostLogLineForPanel(String raw) {
  final String line = raw.trimRight();
  if (line.trim().isEmpty) {
    return null;
  }
  final RegExpMatch? match = RegExp(r'^(\S+) (out|err|meta) (.*)$').firstMatch(line);
  if (match == null) {
    // 不是那个形态（旧版本/手工拼的行）：带上前缀原样进页面，宁可格式不齐也不丢行。
    return '$kHostLogPrefix$line';
  }
  final String channel = match.group(2)!;
  final String body = match.group(3)!;
  if (channel == 'err') {
    return '$kHostLogPrefix[stderr] $body';
  }
  return '$kHostLogPrefix$body';
}

/// 遮罩后保留的占位：形状与键名都留着，排障时一眼看得出"这里原本有个配对码"。
const String kLogRedacted = '******';

/// 就地遮掉一行日志里的**配对码值**（键名锚定，不做泛化过滤）。
///
/// 为什么在**写入**的地方做、而不是导出/显示时做：遮在导出层的话文件里仍是明文，
/// 「面板里看到的就是文件里的那些行」这条承诺当场自相矛盾，而且谁都能直接去文件里读明文。
///
/// 为什么用键名锚定而不是"看到 6 位数字就遮"：端口（`port=7812`）、帧号、毫秒数都是数字，
/// 泛化过滤会把排障需要的那半行一起毁掉。宿主现在只打 `pair_code=<redacted> pair_code_len=N`
/// （值不进日志，NYCD-351 N-01），这张表继续兜住旧日志/被壳抄下来的命令行：
/// `--require-code 246810` / `--pair-code 246810`（`ABCD-2345`、`AB_CDEF`、中文码都在内）。
/// 注意 `pair_code_ignored mode=direct` 这类**不是**赋值，不能误遮（正则要求键名后面跟分隔符）。
String redactLogSecrets(String line) => line.replaceAllMapped(
      _logSecretValue,
      (Match match) => '${match[1]}$kLogRedacted',
    );

final RegExp _logSecretValue = RegExp(
  r'(?<![A-Za-z0-9_-])'
  r'((?:--require-code|--pair-code|--pairing-code|pair_code|pairing_code|require_code)'
  r'\s*[=: ]\s*)'
  // 合法配对码 6–64 个码点，除空白/控制字符/@ 外任意字符（见 connect_string.dart 的
  // normalizePairCode）：不能只认 [A-Za-z0-9-]，否则 `AB_CDEF`、中文码会原文落盘。
  // 按「键名后的非空白值」保守匹配（含引号等标点，整段吃掉）：下限 6 与合法码一致；
  // 上限不设，避免按 UTF-16 码元计数把 64 个码点的非 BMP 字符截成半截明文。
  // `(?!-)` 避免把缺值的 `--require-code --port 7812` 里的下一个参数当成码遮掉。
  r'((?!-)\S{6,})',
  caseSensitive: false,
);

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
    _addLines(line.split('\n'));
  }

  /// 一批行一起进缓冲：只通知一次、只落一次盘（补读历史时一批可能是几百行）。
  ///
  /// 这里是**唯一的写入点**（面板、落盘、导出都从这批行来），所以配对码的遮罩放在这里：
  /// 一处遮住，三处同时干净。
  void _addLines(List<String> parts, {bool notify = true}) {
    final List<String> lines = parts.map(redactLogSecrets).toList();
    for (final String part in lines) {
      _lines.addLast(part);
      while (_lines.length > capacity) {
        _lines.removeFirst();
      }
    }
    if (notify) {
      notifyListeners();
    }
    _pending = _pending.then((_) => _append(lines.join('\n')));
  }

  bool _ownHistoryLoaded = false;

  /// 打开日志页时补读历史：把**本进程启动之前**写下的行接回面板。
  ///
  /// 为什么必须有它：缓冲只记住本进程启动之后的行，而用户打开日志页的动机恰恰是
  /// "刚才那次为什么失败"——那多半发生在上一次运行里。没有补读，用户启动后什么都不做
  /// 就打开日志页，看到的是一张白纸（2026-12-14 现场：「日志页面实际没有作用，也没有日志」）。
  ///
  /// 两条来源：
  ///  * 自己那份文件（`desktop-ui.log`，以及启动时超过 4 MB 轮换出来的 `.1`）：与面板
  ///    同一套格式，接回**顶部**。这些行本来就在文件里，因此不再写一遍——写了就是每打开
  ///    一次页面文件长一截，里面全是重复。
  ///  * 宿主日志（[newestHostLogPath]）：只在面板里还没有 [kHostLogPrefix] 行时补读。
  ///    宿主的行由控制器逐行 tee 进来，tee 已经在跑时再补一遍就是把同一句话在页面上
  ///    说两次。补读块带一行写明来源的标题，并且**照常写进本缓冲的文件**：面板、导出
  ///    与文件因此在补读这件事上也保持同源。
  ///
  /// 幂等：重复调用不会重复添加（按行内容对齐已有的行）。
  ///
  /// 返回值是**补读到的**行数（超出容量的会被挤出面板，但仍计入）；0 表示没有历史可补。
  Future<int> preloadHistory({String? hostLogDirectory}) async {
    final int added = await _preloadOwnFile() +
        (hostLogDirectory == null ? 0 : await _preloadHostLog(hostLogDirectory));
    if (added > 0) {
      notifyListeners();
    }
    return added;
  }

  Future<int> _preloadOwnFile() async {
    final String? path = filePath;
    if (path == null || _ownHistoryLoaded) {
      return 0;
    }
    _ownHistoryLoaded = true;
    // 先 `.1` 再当前文件：启动时轮换会把上一段挪进 `.1`，上一次运行的最后几行就在那里；
    // 只读当前文件的话，"刚才那次为什么失败"恰好落在看不到的那一半。
    final List<String> older = <String>[
      ...await readLogTail('$path.1'),
      ...await readLogTail(path),
    ];
    return _prependUnseen(older);
  }

  /// 把比面板里更早的行接到顶部。
  ///
  /// 已有的行与 [older] 尾部重叠（同一份文件、同一个顺序），所以按行内容对齐：
  /// 面板里已经有的那几行不再加。重复行（心跳之类）在这里会被收缩成一条——宁可少一条
  /// 历史，也不要在页面上把同一句话并排显示两次。
  int _prependUnseen(List<String> older) {
    if (older.isEmpty) {
      return 0;
    }
    final Map<String, int> seen = <String, int>{};
    for (final String line in _lines) {
      seen[line] = (seen[line] ?? 0) + 1;
    }
    final List<String> fresh = <String>[];
    for (final String line in older) {
      final int count = seen[line] ?? 0;
      if (count > 0) {
        seen[line] = count - 1;
        continue;
      }
      fresh.add(line);
    }
    for (final String line in fresh.reversed) {
      _lines.addFirst(line);
    }
    // 超出容量时丢最旧的：刚 prepend 进来的就在最前面。
    while (_lines.length > capacity) {
      _lines.removeFirst();
    }
    return fresh.length;
  }

  Future<int> _preloadHostLog(String directory) async {
    if (_lines.any((String line) => line.startsWith(kHostLogPrefix))) {
      return 0;
    }
    String? path;
    try {
      path = await newestHostLogPath(directory: Directory(directory));
    } on Object {
      path = null;
    }
    if (path == null) {
      return 0;
    }
    final List<String> body = <String>[];
    for (final String raw in await readLogTail(path)) {
      final String? line = hostLogLineForPanel(raw);
      if (line != null) {
        body.add(line);
      }
    }
    if (body.isEmpty) {
      return 0;
    }
    final String name = path.split(Platform.pathSeparator).last;
    final List<String> lines = <String>[
      '── 补读宿主日志 $name（最后 ${body.length} 行）──',
      ...body,
    ];
    // 通知由 [preloadHistory] 统一发一次：一批几百行逐个通知会让页面白重建几百次。
    _addLines(lines, notify: false);
    return lines.length;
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
