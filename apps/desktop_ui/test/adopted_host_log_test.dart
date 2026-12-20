import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/adopted_host_log.dart';

import 'support/fixtures.dart';

/// 接管来的宿主日志：找对文件、追到新行、清空之后不长回来。
///
/// 每一条都对着用户 2026-12-11 的现场（接管后日志空白、清空无效）：
/// 「找不到文件」与「读不到新行」在这个界面上表现完全相同，所以两件事都要单独钉。
void main() {
  late Directory dir;

  // 建目录 + 登记清理都在夹具里（tests/support/fixtures.dart 的 tempDirForTest）：
  // 「createTempSync + 自己写 tearDown 删」这段抄写正是 dup 门禁算作复制的部分。
  setUp(() => dir = tempDirForTest('nycdesk-adopted-log-'));

  File writeLog(String name, String content) {
    final File file = File('${dir.path}${Platform.pathSeparator}$name');
    file.writeAsStringSync(content);
    return file;
  }

  String head(int pid) =>
      '2026-12-11T17:00:00.000000 out host_instance pid=$pid lock=adopted owner_pid=$pid\n';

  group('按 PID 认出那一份日志', () {
    test('目录里有多份时，认的是 pid 对得上的那份（不是最新的那份）', () async {
      writeLog('host-20261211-160000.log', '${head(1111)}old\n');
      // 更新的一份属于另一个宿主：光看修改时间就会读错对象。
      sleepForNewerMtime();
      final File mine = writeLog('host-20261211-170000.log', '${head(7856)}mine\n');

      final String? path = await findAdoptedHostLogPath(7856, directory: dir);
      expect(path, mine.path);
    });

    test('pid 前缀不能命中更长的 pid（785 不能读成 7856）', () async {
      writeLog('host-a.log', head(7856));
      final String? path = await findAdoptedHostLogPath(785, directory: dir);
      expect(path, isNull, reason: '前缀匹配会把别人的日志当成这一台的');
    });

    test('没有对应的那一份就返回 null（界面据此如实说"拿不到日志"）', () async {
      writeLog('host-a.log', head(1111));
      expect(await findAdoptedHostLogPath(4242, directory: dir), isNull);
    });

    test('目录不存在时返回 null，不抛', () async {
      final Directory missing = Directory('${dir.path}${Platform.pathSeparator}nope');
      expect(await findAdoptedHostLogPath(4242, directory: missing), isNull);
    });
  });

  group('追读', () {
    test('先把已有的历史读出来，之后只读增量', () async {
      final File file = writeLog('host-a.log', 'one\ntwo\n');
      final List<String> seen = <String>[];
      final AdoptedHostLogTail tail = AdoptedHostLogTail(
        logPath: file.path,
        onLine: seen.add,
        pollInterval: const Duration(days: 1),
      );

      await tail.drainOnce();
      expect(seen, <String>['one', 'two']);

      file.writeAsStringSync('three\n', mode: FileMode.append);
      await tail.drainOnce();
      expect(seen, <String>['one', 'two', 'three'],
          reason: '第二次只该多出新增的那一行，不能把历史再灌一遍（界面会重复刷屏）');
      tail.stop();
    });

    test('写到一半的行先存着，等下一拍补齐再交出去', () async {
      final File file = writeLog('host-a.log', 'complete\nhalf');
      final List<String> seen = <String>[];
      final AdoptedHostLogTail tail = AdoptedHostLogTail(
        logPath: file.path,
        onLine: seen.add,
        pollInterval: const Duration(days: 1),
      );

      await tail.drainOnce();
      expect(seen, <String>['complete'], reason: '半行不能当一条日志交出去');

      file.writeAsStringSync('-done\n', mode: FileMode.append);
      await tail.drainOnce();
      expect(seen, <String>['complete', 'half-done']);
      tail.stop();
    });

    test('清空后把水位推到末尾：旧内容不会再长回来', () async {
      final File file = writeLog('host-a.log', 'old-1\nold-2\n');
      final List<String> seen = <String>[];
      final AdoptedHostLogTail tail = AdoptedHostLogTail(
        logPath: file.path,
        onLine: seen.add,
        pollInterval: const Duration(days: 1),
      );

      await tail.drainOnce();
      expect(seen, hasLength(2));

      // 界面「清空」＝跳过已有内容，不删文件（宿主还握着句柄在写）。
      tail.skipToEnd();
      seen.clear();
      await tail.drainOnce();
      expect(seen, isEmpty, reason: '清空之后下一拍又把旧行读回来，用户看到的就是"清空无效"');

      file.writeAsStringSync('new-1\n', mode: FileMode.append);
      await tail.drainOnce();
      expect(seen, <String>['new-1'], reason: '新行仍要能追到，清空不等于停掉日志');
      tail.stop();
    });

    test('文件被截短（换了一份）时从头读，不会永久静止', () async {
      final File file = writeLog('host-a.log', 'aaaa\nbbbb\n');
      final List<String> seen = <String>[];
      final AdoptedHostLogTail tail = AdoptedHostLogTail(
        logPath: file.path,
        onLine: seen.add,
        pollInterval: const Duration(days: 1),
      );
      await tail.drainOnce();
      seen.clear();

      file.writeAsStringSync('c\n');
      await tail.drainOnce();
      expect(seen, <String>['c'], reason: '水位超过文件长度时必须归零，否则这条日志从此不动');
      tail.stop();
    });
  });
}

/// 让"更新的那份"在修改时间上真的更新（同一秒内写两个文件的顺序不保证）。
void sleepForNewerMtime() {
  sleep(const Duration(milliseconds: 20));
}