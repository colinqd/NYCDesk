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
//  * 补读的行同样落进缓冲自己的文件（面板、导出、文件同源）。

import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';
import 'package:nycdesk_desktop_ui/src/settings/logs_page.dart';

import 'support/controlled_fakes.dart';
import 'support/log_buffer_fixture.dart';

void main() {
  late Directory sandbox;

  setUp(() {
    sandbox = Directory.systemTemp.createTempSync('nycdesk-logs-wiring-');
  });

  // 清理要重试：LogBuffer 的落盘是异步串行的（`_append` 链），全量跑时 teardown
  // 可能比最后一条写先到，`deleteSync` 就会拿到 errno=32（共享冲突）。这不是断言，
  // 加重试不掩盖任何失败；不重试则会偶发地把一条通过的用例报成红。
  tearDown(() async {
    for (int i = 0; i < 20; ++i) {
      if (!sandbox.existsSync()) {
        return;
      }
      try {
        sandbox.deleteSync(recursive: true);
        return;
      } on FileSystemException {
        await Future<void>.delayed(const Duration(milliseconds: 50));
      }
    }
  });

  String inSandbox(String name) => '${sandbox.path}${Platform.pathSeparator}$name';

  group('宿主输出进面板（tee）', () {
    ControlledSessionController controllerWith(LogBuffer panel, FakeLauncher launcher) =>
        ControlledSessionController(
          hostInstances: FakeHostInstanceService(),
          launcher: launcher,
          fixedPairCode: () => '246810',
          adoptedProbeInterval: null,
          externalWatchInterval: null,
          signalingTickerInterval: null,
          uiLog: panel,
        );

    test('宿主往 stdout 打一行，面板缓冲里就有这一行', () async {
      final FakeLauncher launcher = FakeLauncher();
      final LogBuffer panel = memoryLogBuffer();
      final ControlledSessionController controller = controllerWith(panel, launcher);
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
      final ControlledSessionController controller = controllerWith(panel, launcher);
      addTearDown(controller.dispose);

      await controller.allow();
      await launcher.started.single.emitError('host: 监听 0.0.0.0:7812 失败（AddressInUse）');

      expect(panel.lines, contains('[host] [stderr] host: 监听 0.0.0.0:7812 失败（AddressInUse）'));
    });

    test('宿主重启换了新进程，面板跟着新进程走（不钉在第一个进程上）', () async {
      final FakeLauncher launcher = FakeLauncher();
      final LogBuffer panel = memoryLogBuffer();
      final ControlledSessionController controller = controllerWith(panel, launcher);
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
      await panel.preloadHistory(hostLogDirectory: sandbox.path);

      expect(panel.lines.first, '── 补读宿主日志 host-20261213-221500.log（最后 4 行）──');
      expect(panel.lines, contains('[host] host_display id=0 adapter=NVIDIA'));
      expect(panel.lines, contains('[host] [stderr] host: 监听 0.0.0.0:7812 失败（AddressInUse）'));
      expect(panel.lines, contains('[host] host exited code=3'));
      // 不是宿主的形态（旧版本/手工拼的行）也不许丢，带前缀原样进页面。
      expect(panel.lines, contains('[host] [启动] nycdesk_host 2026-12-13T22:15:00.000000 out host_instance pid=4242 lock=abc'));

      final String written = await readUntil(path, (String text) => text.contains('[host] host exited code=3'));
      expect(written, contains('[host] host_display id=0 adapter=NVIDIA'),
          reason: '补读的行必须也进缓冲自己的文件：面板、导出、文件三处同源');
    });

    test('面板里已经有宿主行时不再补读（tee 正在跑，补一遍等于说两遍）', () async {
      File(inSandbox('host-20261213-221500.log'))
          .writeAsStringSync('2026-12-13T22:15:00.000000 out host_display id=0\n');
      final LogBuffer panel = memoryLogBuffer();
      panel.add('[host] port=52001');

      expect(await panel.preloadHistory(hostLogDirectory: sandbox.path), 0);
      expect(panel.lines, <String>['[host] port=52001']);
    });

    test('没有宿主日志、也没有自己的文件时，补读什么都不做（不抛）', () async {
      final LogBuffer panel = memoryLogBuffer();
      expect(await panel.preloadHistory(hostLogDirectory: sandbox.path), 0);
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
}

/// 等文件出现预期内容：落盘是串行的异步写，测试里不能假设它已经完成。
Future<String> readUntil(String path, bool Function(String text) done) async {
  for (int i = 0; i < 200; ++i) {
    if (File(path).existsSync()) {
      final String text = File(path).readAsStringSync();
      if (done(text)) {
        return text;
      }
    }
    await Future<void>.delayed(const Duration(milliseconds: 10));
  }
  fail('日志文件没有写出预期内容：$path');
}
