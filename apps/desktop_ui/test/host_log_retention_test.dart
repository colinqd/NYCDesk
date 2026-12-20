// 宿主日志保留策略：只留最近 10 份，成对删，删不动不抛。
//
// 每条都对着 2026-12-14 现场（`%LOCALAPPDATA%\NYCDesk` 下 109 份 / 17 MB）：
//  * 只按修改时间留最近 N 份——文件名里可能没有时间戳（`host-150.log`），也可能有；
//  * `.log` 与它的 `.err.log` 是一份，删一半会留下认不出配对的孤儿；
//  * 正在被宿主写的那一份删不掉（Windows 共享冲突），必须留着、且不算"已删"；
//  * 任何失败都不能让 `允许被控` 起不来。

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/host_log_retention.dart';

import 'support/fixtures.dart';

void main() {
  late Directory dir;

  // 建目录 + 登记清理都在夹具里（tests/support/fixtures.dart 的 tempDirForTest）：
  // 「createTempSync + 自己写 tearDown 删」这段抄写正是 dup 门禁算作复制的部分。
  setUp(() => dir = tempDirForTest('nycdesk-host-log-retention-'));

  String pathOf(String name) => '${dir.path}${Platform.pathSeparator}$name';

  /// 造一份宿主日志（主文件 + 同名的 `.err.log`），修改时间按 [minute] 递增。
  ///
  /// 用显式 mtime 而不是"写完等一会儿"：NTFS 的修改时间粒度足以让两次写入落在同一刻度，
  /// 那样"最旧的 5 份"就变成由文件系统决定，而不是由被测逻辑决定。
  void makeEntry(String stamp, int minute, {String companion = '.err.log'}) {
    final DateTime when = DateTime(2026, 12, 14, 9, minute);
    for (final String name in <String>[
      'host-$stamp.log',
      'host-$stamp$companion',
    ]) {
      final File file = File(pathOf(name))..writeAsStringSync('$name\n');
      file.setLastModifiedSync(when);
    }
  }

  List<String> logNames() =>
      dir
          .listSync()
          .whereType<File>()
          .map((File file) => file.path.split(Platform.pathSeparator).last)
          .where(
            (String name) => name.startsWith('host-') && name.endsWith('.log'),
          )
          .toList()
        ..sort();

  test('15 份只留最近 10 份，且每一份的 .err.log 跟着一起删（不剩半对）', () async {
    for (int minute = 0; minute < 15; minute++) {
      makeEntry('20261214-09${minute.toString().padLeft(2, '0')}', minute);
    }
    expect(logNames().length, 30, reason: '15 份 × (主文件 + .err.log)');

    final HostLogCleanup result = await pruneHostLogs(directory: dir);

    expect(kHostLogFilesKept, 10);
    expect(result.totalGroups, 15);
    expect(result.keptGroups, 10);
    expect(result.failed, isEmpty);
    expect(result.deleted.length, 10, reason: '删掉 5 份，每份两个文件');

    final List<String> left = logNames();
    expect(left.length, 20, reason: '剩 10 份 × 2 个文件');
    // 最新的 10 份都在；最旧的 5 份一个文件都不剩（成对删的判据）。
    for (int minute = 5; minute < 15; minute++) {
      final String stamp = '20261214-09${minute.toString().padLeft(2, '0')}';
      expect(left, contains('host-$stamp.log'));
      expect(left, contains('host-$stamp.err.log'));
    }
    for (int minute = 0; minute < 5; minute++) {
      final String stamp = '20261214-09${minute.toString().padLeft(2, '0')}';
      expect(left, isNot(contains('host-$stamp.log')));
      expect(left, isNot(contains('host-$stamp.err.log')));
    }
  });

  test('正在写的那份（被别的进程打开）不在删除列表里，其它旧日志照删', () async {
    for (int minute = 0; minute < 15; minute++) {
      makeEntry('20261214-10${minute.toString().padLeft(2, '0')}', minute);
    }
    // 最新的那一份就是"当前宿主正在写"的那份（壳的 IOSink 一直开着）。
    final File active = File(pathOf('host-20261214-1014.log'));
    final RandomAccessFile handle = active.openSync(mode: FileMode.append);
    addTearDown(handle.closeSync);

    final HostLogCleanup result = await pruneHostLogs(directory: dir);

    expect(result.keptGroups, 10);
    expect(result.failed, isEmpty, reason: '这一份本来就在保留的 10 份里，不该去碰它');
    expect(result.deleted, isNot(contains(active.path)));
    expect(active.existsSync(), isTrue);
  });

  test('旧的那份删不掉：返回而不抛，主文件与它的 .err.log 都留下（不成半对）', () async {
    for (int minute = 0; minute < 12; minute++) {
      makeEntry('20261214-11${minute.toString().padLeft(2, '0')}', minute);
    }
    // 最旧的一份主文件被占着（Windows 上 DeleteFile 报共享冲突）。
    final File locked = File(pathOf('host-20261214-1100.log'));
    final RandomAccessFile handle = locked.openSync(mode: FileMode.append);
    addTearDown(handle.closeSync);

    // 直接 await：它若抛异常，这条用例就红（"返回而不抛"正是要断言的东西）。
    final HostLogCleanup result = await pruneHostLogs(directory: dir, onLog: (String _) {});

    expect(result.failed, contains(locked.path));
    expect(result.deleted, isNot(contains(locked.path)));
    expect(locked.existsSync(), isTrue);
    expect(
      File(pathOf('host-20261214-1100.err.log')).existsSync(),
      isTrue,
      reason: '主文件删不掉时伴生文件也留着：一组要么整组删，要么整组留',
    );
    expect(result.keptGroups, 11, reason: '10 份新的 + 1 份删不掉的');
    // 其它能删的都删了：12 份里除了保留的 10 份，另一份是这一组，没有第三个失败。
    expect(result.failed.length, 1);
  });

  test('目录不存在：返回空结果，不抛', () async {
    final Directory missing = Directory(
      '${dir.path}${Platform.pathSeparator}nope',
    );
    final HostLogCleanup result = await pruneHostLogs(directory: missing);
    expect(result.totalGroups, 0);
    expect(result.deleted, isEmpty);
  });

  test('不认识的伴生后缀（.log.err）也算同一份：旧的那组两个文件一起删', () async {
    makeEntry('20261214-1200', 0, companion: '.log.err');
    for (int minute = 1; minute <= 11; minute++) {
      makeEntry('20261214-12${minute.toString().padLeft(2, '0')}', minute);
    }

    final HostLogCleanup result = await pruneHostLogs(directory: dir);

    expect(
      result.deleted,
      contains(File(pathOf('host-20261214-1200.log')).path),
    );
    expect(
      result.deleted,
      contains(File(pathOf('host-20261214-1200.log.err')).path),
    );
    expect(File(pathOf('host-20261214-1200.log.err')).existsSync(), isFalse);
  });
}
