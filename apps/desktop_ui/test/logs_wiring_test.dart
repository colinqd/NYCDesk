// 日志页的**接线**：宿主输出有没有真的进来、打开页面有没有历史。
//
// 为什么要单独一组：日志页原先的用例（`logs_page_test.dart`）测的全是"缓冲区里已经有行
// 时页面怎么渲染"。那批用例在宿主一行都没进来的情况下照样全绿——这正是一个页面可以
// 一年都好看、却一条日志都没有的原因（2026-12-14 现场：「日志页面实际没有作用」）。
//
// 所以这里的每条都对着**来源**钉：
//  * 宿主进程 stdout/stderr 的每一行 → 面板缓冲；
//  * 宿主重启换成新进程 → 面板跟着新进程走；
//  * 打开页面 → 从既有文件的尾部补回历史（含启动轮换出来的 `.1`）；
//  * 补读的行同样落进缓冲自己的文件（面板、导出、文件同源）；
//  * 配对码在**写入处**就遮成 ******（缓冲、文件、导出、host-*.log 同一个口径）。

import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';
import 'package:nycdesk_desktop_ui/src/settings/logs_page.dart';

import 'support/controlled_fakes.dart';
import 'support/log_buffer_fixture.dart';

void main() {
  final LogSandbox Function() sandbox = useLogSandbox();
  String inSandbox(String name) => sandbox().path(name);

  group('宿主输出进面板（tee）', () {

    test('宿主往 stdout 打一行，面板缓冲里就有这一行', () async {
      final FakeLauncher launcher = FakeLauncher();
      final LogBuffer panel = memoryLogBuffer();
      final ControlledSessionController controller = controllerWithUiLog(launcher, panel);
      addTearDown(controller.dispose);

      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('host_display id=0 adapter=NVIDIA width=1920 height=1080');

      expect(
        panel.lines,
        contains('[host] host_display id=0 adapter=NVIDIA width=1920 height=1080'),
        reason: '宿主是独立进程：不 tee 进来，日志页上永远不会有它说的话',
      );
    });

    test('宿主的 stderr 也进来，并标出是报错的那一半', () async {
      final FakeLauncher launcher = FakeLauncher();
      final LogBuffer panel = memoryLogBuffer();
      final ControlledSessionController controller = controllerWithUiLog(launcher, panel);
      addTearDown(controller.dispose);

      await controller.allow();
      await launcher.started.single.emitError('host: 监听 0.0.0.0:7812 失败（AddressInUse）');

      expect(panel.lines, contains('[host] [stderr] host: 监听 0.0.0.0:7812 失败（AddressInUse）'));
    });

    test('宿主重启换了新进程，面板跟着新进程走（不钉在第一个进程上）', () async {
      final FakeLauncher launcher = FakeLauncher();
      final LogBuffer panel = memoryLogBuffer();
      final ControlledSessionController controller = controllerWithUiLog(launcher, panel);
      addTearDown(controller.dispose);

      await controller.allow();
      final FakeHostProcess first = launcher.started.single;
      await first.emit('port=52001');
      expect(panel.lines, contains('[host] port=52001'));

      await controller.deny();
      await controller.allow();
      final FakeHostProcess second = launcher.started.last;
      expect(identical(first, second), isFalse, reason: '第二次授权必须是一个新进程');
      await second.emit('port=52002');

      expect(panel.lines, contains('[host] port=52002'), reason: '新进程的行必须照样进来');
      expect(panel.lines.where((String line) => line == '[host] port=52001').length, 1,
          reason: '旧进程的行不重复、不混进新一轮');
    });
  });

  group('打开页面时补读历史', () {
    test('从自己那份文件的尾部补回 N 行（面板不是从空白开始）', () async {
      final String path = inSandbox('desktop-ui.log');
      final List<String> old = <String>[for (int i = 0; i < 600; ++i) '旧行 $i'];
      File(path).writeAsStringSync('${old.join('\n')}\n');

      final LogBuffer panel = LogBuffer(capacity: 50, filePath: path);
      final int added = await panel.preloadHistory();

      expect(added, 500, reason: '读了文件尾部的 500 行历史');
      expect(panel.lines.length, 50);
      expect(panel.lines.first, '旧行 550');
      expect(panel.lines.last, '旧行 599');

      // 幂等：再打开一次不会又长出一截（这些行本来就在文件里，不该再写一遍）。
      expect(await panel.preloadHistory(), 0);
      expect(panel.lines.length, 50);
      expect(File(path).readAsStringSync().split('\n').where((String l) => l.isNotEmpty).length, 600,
          reason: '补读只动内存：每打开一次页面就往文件里再抄一遍，文件会全是重复');
    });

    test('结尾写了一半的行不进面板（宁缺半句，不要半句）', () async {
      final String path = inSandbox('desktop-ui.log');
      File(path).writeAsStringSync('完整的一行\n另一行\n写到一半的行');

      expect(await readLogTail(path), <String>['完整的一行', '另一行']);
    });

    test('启动轮换出来的 .1 也补回来：上一次运行的最后几行不能丢', () async {
      final String path = inSandbox('desktop-ui.log');
      File('$path.1').writeAsStringSync('上一轮 A\n上一轮 B\n');
      File(path).writeAsStringSync('本轮 1\n');

      final LogBuffer panel = LogBuffer(capacity: 50, filePath: path);
      await panel.preloadHistory();

      expect(panel.lines, <String>['上一轮 A', '上一轮 B', '本轮 1']);
    });

    test('宿主日志尾部折成面板那一套格式，并且同样落进缓冲的文件', () async {
      final List<String> hostLines = <String>[
        '[启动] nycdesk_host 2026-12-13T22:15:00.000000 out host_instance pid=4242 lock=abc',
        '2026-12-13T22:15:01.000000 out host_display id=0 adapter=NVIDIA',
        '2026-12-13T22:15:02.000000 err host: 监听 0.0.0.0:7812 失败（AddressInUse）',
        '2026-12-13T22:15:03.000000 meta host exited code=3',
      ];
      // 宿主那份文件是 CRLF（`IOSink.writeln` 在 Windows 上写的就是它）。
      File(inSandbox('host-20261213-221500.log'))
          .writeAsStringSync('${hostLines.join('\r\n')}\r\n');

      final String path = inSandbox('logs${Platform.pathSeparator}desktop-ui.log');
      // 与真实进程一致：目录由 main() 的 rotateIfNeeded() 先建好。
      Directory(File(path).parent.path).createSync(recursive: true);
      final LogBuffer panel = LogBuffer(capacity: 50, filePath: path);
      await panel.preloadHistory(hostLogDirectory: sandbox().dir.path);

      expect(panel.lines.first, '── 补读宿主日志 host-20261213-221500.log（最后 4 行）──');
      expect(panel.lines, contains('[host] host_display id=0 adapter=NVIDIA'));
      expect(panel.lines, contains('[host] [stderr] host: 监听 0.0.0.0:7812 失败（AddressInUse）'));
      expect(panel.lines, contains('[host] host exited code=3'));
      // 不是宿主的形态（旧版本/手工拼的行）也不许丢，带前缀原样进页面。
      expect(panel.lines, contains('[host] [启动] nycdesk_host 2026-12-13T22:15:00.000000 out host_instance pid=4242 lock=abc'));

      final String written = await readLogFileUntil(path, (String text) => text.contains('[host] host exited code=3'));
      expect(written, contains('[host] host_display id=0 adapter=NVIDIA'),
          reason: '补读的行必须也进缓冲自己的文件：面板、导出、文件三处同源');
    });

    test('面板里已经有宿主行时不再补读（tee 正在跑，补一遍等于说两遍）', () async {
      File(inSandbox('host-20261213-221500.log'))
          .writeAsStringSync('2026-12-13T22:15:00.000000 out host_display id=0\n');
      final LogBuffer panel = memoryLogBuffer();
      panel.add('[host] port=52001');

      expect(await panel.preloadHistory(hostLogDirectory: sandbox().dir.path), 0);
      expect(panel.lines, <String>['[host] port=52001']);
    });

    test('没有宿主日志、也没有自己的文件时，补读什么都不做（不抛）', () async {
      final LogBuffer panel = memoryLogBuffer();
      expect(await panel.preloadHistory(hostLogDirectory: sandbox().dir.path), 0);
      expect(await panel.preloadHistory(hostLogDirectory: inSandbox('nope')), 0);
      expect(panel.lines, isEmpty);
    });
  });

  group('页面', () {
    testWidgets('打开日志页不是空白：从文件尾部补读并渲染出行数', (WidgetTester tester) async {
      final String path = inSandbox('desktop-ui.log');
      File(path).writeAsStringSync('上一轮的一行\n上一轮的另一行\n');
      final LogBuffer buffer = LogBuffer(capacity: 20, filePath: path);

      await tester.pumpWidget(MaterialApp(home: Scaffold(body: LogsPage(buffer: buffer))));
      // 补读是真实文件 IO：FakeAsync 里 pump 推不动它，要让真实事件循环跑几拍。
      for (int i = 0; i < 100 && buffer.lines.isEmpty; ++i) {
        await tester.runAsync(() => Future<void>.delayed(const Duration(milliseconds: 10)));
        await tester.pump();
      }
      await tester.pump();

      expect(buffer.lines, <String>['上一轮的一行', '上一轮的另一行']);
      expect(find.byKey(const Key('logsEmpty')), findsNothing, reason: '打开就有历史，不该是空白页');
      expect(find.text('上一轮的一行'), findsOneWidget);
      expect(find.textContaining('最近 2 行'), findsOneWidget);
      final OutlinedButton copy =
          tester.widget<OutlinedButton>(find.byKey(const Key('logsCopyButton')));
      expect(copy.onPressed, isNotNull, reason: '有行就必须能复制/导出');
    });
  });

  group('写入处遮罩（缓冲 / 文件 / 导出同一批行）', () {
    test('宿主自报的 pair_code 进缓冲时已是 ******，文件与导出都不含明文', () async {
      final String path = inSandbox('desktop-ui.log');
      final LogBuffer panel = LogBuffer(capacity: 50, filePath: path);
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller = controllerWithUiLog(launcher, panel);
      addTearDown(controller.dispose);

      await controller.allow();
      // 宿主现在只打 `pair_code=<redacted> pair_code_len=N`（NYCD-351 N-01）；这张表继续遮
      // 旧日志与命令行里出现过的真实码值，历史文件同样不许留明文。
      await launcher.started.single
          .emit('pair_code=246810 device_id=nycdesk-host-1 signaling=10.0.0.2:8443');

      expect(panel.lines,
          contains('[host] pair_code=****** device_id=nycdesk-host-1 signaling=10.0.0.2:8443'));
      expect(panel.text, isNot(contains('246810')), reason: '导出写的就是 panel.text');
      final String written =
          await readLogFileUntil(path, (String text) => text.contains('device_id=nycdesk-host-1'));
      expect(written, isNot(contains('246810')), reason: '文件里也不许留明文');
      expect(written, contains('pair_code=******'), reason: '键名留着：排障时要看得出这里原本是码');
    });

    test('命令行那几种变体也遮（--require-code / --pair-code / pairing_code，含带连字符的码）', () {
      expect(redactLogSecrets('nycdesk_host.exe --serve --require-code 246810'),
          'nycdesk_host.exe --serve --require-code ******');
      expect(redactLogSecrets('--pair-code 246810 --listen 0.0.0.0:7812'),
          '--pair-code ****** --listen 0.0.0.0:7812');
      expect(redactLogSecrets('pairing_code=ABCD-2345 ok'), 'pairing_code=****** ok');
      expect(redactLogSecrets('require_code=654321'), 'require_code=******');
    });

    test('遮罩字符集与合法配对码一致：下划线/中文/引号边界值也遮（D-08）', () {
      expect(redactLogSecrets('pair_code=AB_CDEF ok'), 'pair_code=****** ok');
      expect(redactLogSecrets('--require-code 中文配对码六 --port 7812'),
          '--require-code ****** --port 7812');
      expect(redactLogSecrets('pair_code="AB_CDEF" ok'), 'pair_code=****** ok');
      expect(redactLogSecrets('pair_code=AB"CDEF ok'), 'pair_code=****** ok');
      // 缺值时不能把下一个参数当成码遮掉。
      expect(redactLogSecrets('--require-code --port 7812'),
          '--require-code --port 7812');
    });

    test('反向护栏：端口、帧号、毫秒数、pair_code_ignored 都不许被误遮', () {
      const String line =
          'port=7812 frame_id=123456 elapsed_ms=246810 pair_code_ignored mode=direct applied=6';
      expect(redactLogSecrets(line), line);
      // 不是赋值的形态（键名后面没有分隔符）不能当成码来遮。
      expect(redactLogSecrets('pair_code_ignored mode=direct'), 'pair_code_ignored mode=direct');
      // 短于 6 位的不是合法码：不猜着遮（猜了会让"这行到底改没改"变得不可读）。
      expect(redactLogSecrets('pair_code=123'), 'pair_code=123');
    });

    test('补读回来的宿主历史同样被遮（历史行与实时行一个口径）', () async {
      File(inSandbox('host-20261214-080000.log')).writeAsStringSync(
          '2026-12-14T08:00:00.000000 out pair_code=246810 device_id=dev\n');
      final LogBuffer panel = memoryLogBuffer();

      await panel.preloadHistory(hostLogDirectory: sandbox().dir.path);

      expect(panel.lines, contains('[host] pair_code=****** device_id=dev'));
      expect(panel.text, isNot(contains('246810')));
    });

    test('宿主日志文件那一行也遮（host-*.log 是用户最常发出来的那份文件）', () {
      final String line = hostLogFileLine(
          '2026-12-14T08:00:00.000000', 'out', 'pair_code=246810 device_id=dev');
      expect(line, '2026-12-14T08:00:00.000000 out pair_code=****** device_id=dev');
      expect(line, isNot(contains('246810')));
    });
  });
}
