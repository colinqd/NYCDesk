// 宿主日志的保留策略：每次起宿主之前，只留下最近几份。
//
// 为什么要有：`_newLogFile()` 每起一次宿主就新建一份 `host-<时间戳>.log`，宿主异常退出
// 还会由控制器自动重启（最多 3 次），而**从来没有人删过它们**。2026-12-14 现场：用户机器上
// 109 份、17 MB；每重启一次就多一份，日志页底部「打开日志目录」点开是一屏历史。
// 真正在涨的是这里，不是桌面端自己的 `desktop-ui.log`（它有 4 MB 单代轮换）。
//
// 为什么按「份」而不是按文件数：一份日志可能是 `host-<stamp>.log`，也可能带同名
// `.err.log`（脚本把 stderr 单独重定向时会同时留下两个文件）。只删一半会留下一个
// 认不出配对的孤儿文件，所以一份 = 同一时间戳下的全部文件，成组处理。
//
// 为什么清理失败不阻断：宿主起不来是 P0（用户点「允许被控」什么都不会发生），
// 而少删几份旧日志只是多占几 MB。被占用/没权限就记一行日志、留着下一轮再删。

import 'dart:io';

import 'adopted_host_log.dart' show hostLogDirectory;

/// 保留最近多少**份**宿主日志（一份 = 同一时间戳下的 `.log` 与它的 `.err.log`）。
///
/// 唯一的阈值来源：界面、文档与测试都引这个名字，不各自写一个 10。
const int kHostLogFilesKept = 10;

/// 一次清理的结果。界面不显示它，它是测试与日志行的事实来源。
class HostLogCleanup {
  const HostLogCleanup({
    required this.deleted,
    required this.failed,
    required this.keptGroups,
    required this.totalGroups,
  });

  /// 真正删掉的文件（绝对路径）。失败的不在这里：调用方据此断言"没删成的不算删了"。
  final List<String> deleted;

  /// 删不掉的文件（被占用 / 没权限）。它们仍然在磁盘上，下一轮会再试。
  final List<String> failed;

  /// 清理后还剩几份。
  final int keptGroups;

  /// 清理前有几份。
  final int totalGroups;
}

/// 一个时间戳下的全部文件（`host-<stamp>.log` / `host-<stamp>.err.log` / `host-<stamp>.log.err`）。
class _HostLogGroup {
  _HostLogGroup(this.stem);

  final String stem;
  final List<File> files = <File>[];
  DateTime modified = DateTime.fromMillisecondsSinceEpoch(0);
}

/// `host-<stamp>.log` 这类名字的「一份」标识；不是宿主日志返回 null。
///
/// 三种后缀都要认：桌面壳自己写 `.log`（stdout/stderr 都在里面），
/// `tools/test/manual-session.ps1` 归档出 `.err.log`，`w_w_input_e2e.ps1`
/// 直接重定向出 `.log.err`。只认 `.log` 会把这些伴生文件永久留在目录里。
String? _stemOf(String name) {
  if (!name.startsWith('host-')) {
    return null;
  }
  for (final String suffix in const <String>['.err.log', '.log.err', '.log']) {
    if (name.length > suffix.length && name.endsWith(suffix)) {
      return name.substring(0, name.length - suffix.length);
    }
  }
  return null;
}

/// 删除顺序：主文件先删。
///
/// 主文件正是**正在跑的宿主**握着的那一份（壳的 IOSink 或脚本的重定向）。它删不掉时立刻
/// 停手，伴生的 `.err.log` 原样留着——一份日志宁可完整地多留一轮，也不要剩下半对。
int _deleteOrder(File file) {
  final String name = _nameOf(file);
  return name.endsWith('.err.log') || name.endsWith('.log.err') ? 1 : 0;
}

/// 路径的最后一段。不用 `File.uri.pathSegments`：它会把带空格/中文的目录名转义，
/// 而这里只需要与文件名比较后缀。
String _nameOf(File file) => file.path.split(Platform.pathSeparator).last;

/// 清理 [directory] 里的宿主日志，只留最近 [keep] 份。
///
/// 按修改时间排（一份取组内最新那个文件的 mtime）：宿主重启产生的下一份一定更新，
/// 而"正在写的那份"即使时间戳很旧也仍然是这一组里最新的。不按文件名里的时间戳排，
/// 因为 `host-150.log` 这类手工命名也在同一目录里。
///
/// 永不抛异常：读目录失败、单个文件删失败都落进返回值，调用方照常起宿主。
Future<HostLogCleanup> pruneHostLogs({
  Directory? directory,
  int keep = kHostLogFilesKept,
  void Function(String message)? onLog,
}) async {
  final Directory dir = directory ?? hostLogDirectory();
  final Map<String, _HostLogGroup> groups = <String, _HostLogGroup>{};
  try {
    await for (final FileSystemEntity entity in dir.list(followLinks: false)) {
      if (entity is! File) {
        continue;
      }
      final String name = _nameOf(entity);
      final String? stem = _stemOf(name);
      if (stem == null) {
        continue;
      }
      DateTime modified;
      try {
        modified = await entity.lastModified();
      } on FileSystemException {
        // 连时间都读不到的文件不参与排序，也就不参与删除：归属不明的先别碰。
        continue;
      }
      final _HostLogGroup group = groups.putIfAbsent(stem, () => _HostLogGroup(stem));
      group.files.add(entity);
      if (modified.isAfter(group.modified)) {
        group.modified = modified;
      }
    }
  } on FileSystemException {
    return const HostLogCleanup(
      deleted: <String>[],
      failed: <String>[],
      keptGroups: 0,
      totalGroups: 0,
    );
  }

  final List<_HostLogGroup> ordered = groups.values.toList()
    ..sort((_HostLogGroup a, _HostLogGroup b) {
      final int byTime = b.modified.compareTo(a.modified);
      // 同一毫秒写入的两份：用名字兜底，保证排序稳定（否则两轮清理可能删掉不同的那份）。
      return byTime != 0 ? byTime : b.stem.compareTo(a.stem);
    });
  final List<_HostLogGroup> victims = ordered.skip(keep).toList();

  final List<String> deleted = <String>[];
  final List<String> failed = <String>[];
  int removedGroups = 0;
  for (final _HostLogGroup group in victims.reversed) {
    final List<File> files = <File>[...group.files]
      ..sort((File a, File b) => _deleteOrder(a).compareTo(_deleteOrder(b)));
    bool complete = true;
    for (final File file in files) {
      try {
        await file.delete();
        deleted.add(file.path);
      } on FileSystemException {
        failed.add(file.path);
        complete = false;
        // 主文件删不掉就整组不动；伴生文件删不掉时剩下的也停下，别把一组拆得更碎。
        break;
      }
    }
    if (complete) {
      removedGroups++;
    }
  }

  if (onLog != null && (deleted.isNotEmpty || failed.isNotEmpty)) {
    final String failure =
        failed.isEmpty ? '' : ' failed=${failed.length} first=${failed.first}';
    onLog('[nycdesk] host.logs keep=$keep groups=${ordered.length} '
        'deleted=${deleted.length}$failure');
  }

  return HostLogCleanup(
    deleted: deleted,
    failed: failed,
    keptGroups: ordered.length - removedGroups,
    totalGroups: ordered.length,
  );
}
