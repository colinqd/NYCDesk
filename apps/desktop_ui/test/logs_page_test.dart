import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';
import 'package:nycdesk_desktop_ui/src/settings/logs_page.dart';

import 'support/fake_settings_store.dart';

void main() {
  test('installLogCapture 把 debugPrint 接进缓冲（并保留控制台输出）', () {
    final void Function(String?, {int? wrapWidth}) original = debugPrint;
    addTearDown(() => debugPrint = original);
    final LogBuffer buffer = LogBuffer();
    installLogCapture(buffer: buffer);
    debugPrint('第一行');
    debugPrint('第二行');
    expect(buffer.lines, <String>['第一行', '第二行']);
  });

  testWidgets('日志面板显示缓冲里的行，复制按钮可用', (WidgetTester tester) async {
    final LogBuffer buffer = LogBuffer(capacity: 10);
    buffer.add('[nycdesk] 会话通道降级为明文');
    buffer.add('第二行');
    await tester.pumpWidget(MaterialApp(
      home: Scaffold(body: LogsPage(buffer: buffer)),
    ));
    await tester.pump();

    expect(find.textContaining('会话通道降级为明文'), findsOneWidget);
    expect(find.text('第二行'), findsOneWidget);
    expect(find.textContaining('最近 2 行'), findsOneWidget);
    final OutlinedButton copy =
        tester.widget<OutlinedButton>(find.byKey(const Key('logsCopyButton')));
    expect(copy.onPressed, isNotNull);
  });

  testWidgets('空缓冲：复制按钮禁用，面板明说"还没有日志"', (WidgetTester tester) async {
    final LogBuffer buffer = LogBuffer();
    await tester.pumpWidget(MaterialApp(home: Scaffold(body: LogsPage(buffer: buffer))));
    await tester.pump();
    expect(find.text('还没有日志'), findsOneWidget);
    final OutlinedButton copy =
        tester.widget<OutlinedButton>(find.byKey(const Key('logsCopyButton')));
    expect(copy.onPressed, isNull);
  });

  testWidgets('按级别过滤：只显示该级别，计数写明「总数 · 显示数」', (WidgetTester tester) async {
    final LogBuffer buffer = LogBuffer(capacity: 20);
    buffer.add('[nycdesk] 普通一行');
    buffer.add('[nycdesk] 连接失败：服务端拒绝');
    buffer.add('[nycdesk] 警告：第 2 次重试');
    await tester.pumpWidget(MaterialApp(home: Scaffold(body: LogsPage(buffer: buffer))));
    await tester.pump();

    // 默认「全部」：三行都在。
    expect(find.textContaining('普通一行'), findsOneWidget);
    expect(find.textContaining('最近 3 行'), findsOneWidget);

    await tester.tap(find.byKey(const Key('logsFilterError')));
    await tester.pump();
    expect(find.textContaining('连接失败'), findsOneWidget);
    expect(find.textContaining('普通一行'), findsNothing);
    expect(find.textContaining('第 2 次重试'), findsNothing, reason: '警告不是错误');
    expect(find.textContaining('最近 3 行 · 显示 1 行'), findsOneWidget,
        reason: '过滤是视图不是裁剪：总数与显示数必须同时可读');

    await tester.tap(find.byKey(const Key('logsFilterWarning')));
    await tester.pump();
    expect(find.textContaining('第 2 次重试'), findsOneWidget);
    expect(find.textContaining('连接失败'), findsNothing);

    await tester.tap(find.byKey(const Key('logsFilterAll')));
    await tester.pump();
    expect(find.textContaining('普通一行'), findsOneWidget);
    expect(find.textContaining('连接失败'), findsOneWidget);

    // 页面上必须写明"过滤不动采集"：用户看到只剩一行时要能当场确认证据没丢。
    expect(find.byKey(const Key('logsFilterNote')), findsOneWidget);
    expect(find.textContaining('始终记录全部行'), findsOneWidget);
  });

  testWidgets('过滤档位落进桌面设置，重开页面还是这一档', (WidgetTester tester) async {
    final LogBuffer buffer = LogBuffer(capacity: 20);
    buffer.add('普通一行');
    buffer.add('连接失败：服务端拒绝');
    final FakeSettingsStore store = FakeSettingsStore();

    Future<void> pumpPage() => tester.pumpWidget(MaterialApp(
          home: Scaffold(body: LogsPage(buffer: buffer, settingsStore: store)),
        ));

    await pumpPage();
    await tester.pump();
    await tester.tap(find.byKey(const Key('logsFilterError')));
    await tester.pump();
    expect(store.savedSettings?.logsFilter, LogLevel.error,
        reason: '选了就得写进 desktop-settings.json，而不是只活在这个 State 里');

    // 重启 = 新 State；它只能从设置文件里读回档位。
    await tester.pumpWidget(const SizedBox());
    await tester.pump();
    await pumpPage();
    await tester.pump();
    expect(find.textContaining('连接失败'), findsOneWidget);
    expect(find.textContaining('普通一行'), findsNothing);

    // 切回「全部」要把这个键清掉，不能留下一个"错误"让下次启动又只显示一行。
    await tester.tap(find.byKey(const Key('logsFilterAll')));
    await tester.pump();
    expect(store.savedSettings?.logsFilter, isNull);
    expect(find.textContaining('普通一行'), findsOneWidget);
  });

  testWidgets('过滤只改显示与导出：采集条数不变，导出内容跟着档位走', (WidgetTester tester) async {
    final Directory sandbox = Directory.systemTemp.createTempSync('nycdesk-logs-export-');
    addTearDown(() {
      try {
        sandbox.deleteSync(recursive: true);
      } on FileSystemException {
        // 导出句柄可能还没释放；临时目录留给系统清理，别把断言失败盖成 teardown 失败。
      }
    });
    final LogBuffer buffer = LogBuffer(capacity: 20);
    buffer.add('第一行：普通信息');
    buffer.add('第二行：连接失败');
    buffer.add('第三行：警告 重试');

    await tester.pumpWidget(MaterialApp(
      home: Scaffold(body: LogsPage(buffer: buffer, directory: sandbox.path)),
    ));
    await tester.pump();

    // 等**这一次**导出的文件写完再读。
    //
    // 两个坑：文件先被创建、内容后落盘（看到文件存在不等于写完了）；上一份导出即使
    // 删不掉也不该被当成这一次的结果（所以按"读过没有"排除，而不是只看目录非空）。
    final Set<String> consumed = <String>{};
    Future<String?> waitForExportContent() async {
      for (int i = 0; i < 100; i++) {
        final List<File> files = sandbox
            .listSync()
            .whereType<File>()
            .where((File file) => file.path.contains('nycdesk-logs-'))
            .toList()
          ..sort((File a, File b) => b.lastModifiedSync().compareTo(a.lastModifiedSync()));
        for (final File file in files) {
          if (consumed.contains(file.path)) {
            continue;
          }
          try {
            final String text = file.readAsStringSync();
            if (text.isNotEmpty) {
              consumed.add(file.path);
              return text;
            }
          } on FileSystemException {
            // 还在写：下一拍再读。
          }
        }
        // 导出是真实文件 IO：FakeAsync 推不动它，要让真实事件循环跑几拍。
        await tester.runAsync(() => Future<void>.delayed(const Duration(milliseconds: 10)));
        await tester.pump();
      }
      return null;
    }

    await tester.tap(find.byKey(const Key('logsFilterError')));
    await tester.pump();
    expect(find.textContaining('连接失败'), findsOneWidget);
    expect(buffer.lines.length, 3, reason: '反向护栏：过滤绝不能做进采集层');

    await tester.tap(find.byKey(const Key('logsExportButton')));
    expect(await waitForExportContent(), '第二行：连接失败', reason: '导出的是当前筛选结果');

    await tester.tap(find.byKey(const Key('logsFilterAll')));
    await tester.pump();
    expect(buffer.lines.length, 3, reason: '换回全部不会让丢失的行长回来——本来就没丢');
    await tester.tap(find.byKey(const Key('logsExportButton')));
    expect(await waitForExportContent(), '第一行：普通信息\n第二行：连接失败\n第三行：警告 重试');
  });

  testWidgets('导出：没有日志目录时如实说明，而不是静默失败', (WidgetTester tester) async {
    final LogBuffer buffer = LogBuffer();
    buffer.add('一行');
    await tester.pumpWidget(MaterialApp(home: Scaffold(body: LogsPage(buffer: buffer))));
    await tester.pump();
    await tester.tap(find.byKey(const Key('logsExportButton')));
    await tester.pump();
    expect(
      tester.widget<Text>(find.byKey(const Key('logsOpenError'))).data,
      contains('无法导出'),
    );
  });

  test('截图步骤 `clear`：认得出、其它写法一律不做（发布包里那个常量是空串）', () {
    expect(logsClearFromStep('clear'), isTrue);
    expect(logsClearFromStep(' clear '), isTrue);
    for (final String step in <String>['', 'clear-all', 'CLEAR', '1']) {
      expect(logsClearFromStep(step), isFalse, reason: '认不出的写法不许触发清空');
    }
  });

  testWidgets('清空：只清这一页，磁盘上的日志文件一行不动；之后的新行照常进来',
      (WidgetTester tester) async {
    final Directory sandbox = Directory.systemTemp.createTempSync('nycdesk-logs-clear-');
    addTearDown(() {
      try {
        sandbox.deleteSync(recursive: true);
      } on FileSystemException {
        // 落盘句柄可能还没释放；临时目录交给系统，别把断言失败盖成 teardown 失败。
      }
    });
    final String path = '${sandbox.path}${Platform.pathSeparator}desktop-ui.log';
    final LogBuffer buffer = LogBuffer(capacity: 20, filePath: path);
    // 落盘是真实文件 IO，而 `add()` 排出来的那条 future 属于测试所在的 FakeAsync 区：
    // 必须在 runAsync 里**整段**做（只 delay 一下推不动它，实测文件仍是空的）。
    await tester.runAsync(() async {
      buffer.add('第一行：普通信息');
      buffer.add('第二行：连接失败');
      await Future<void>.delayed(const Duration(milliseconds: 30));
    });
    final File file = File(path);
    expect(file.existsSync(), isTrue);
    expect(file.readAsStringSync(), contains('第二行：连接失败'));

    await tester.pumpWidget(MaterialApp(
      home: Scaffold(body: LogsPage(buffer: buffer, directory: sandbox.path)),
    ));
    await tester.pump();
    expect(find.textContaining('最近 2 行'), findsOneWidget);

    await tester.tap(find.byKey(const Key('logsClearButton')));
    await tester.pump();

    expect(find.text('还没有日志'), findsOneWidget);
    expect(buffer.lines, isEmpty, reason: '清的是这一页看的这份缓冲');
    expect(
      tester.widget<IconButton>(find.byKey(const Key('logsClearButton'))).onPressed,
      isNull,
      reason: '已经空了就不该还能点',
    );
    expect(
      tester.widget<SelectableText>(find.byKey(const Key('logsExportMessage'))).data,
      contains('磁盘'),
      reason: '清完当场说明"磁盘没动"：用户最想知道的是证据还在不在',
    );
    // 反向护栏：磁盘上那一行必须还在。清空是界面动作，删文件是另一个动作。
    expect(file.readAsStringSync(), contains('第二行：连接失败'));

    buffer.add('清空之后的新行');
    await tester.pump();
    await tester.pump();
    expect(find.text('清空之后的新行'), findsOneWidget, reason: '清空不是把采集关掉');
  });

  testWidgets('新日志到达后自动追加（面板跟着缓冲刷新）', (WidgetTester tester) async {
    final LogBuffer buffer = LogBuffer();
    await tester.pumpWidget(MaterialApp(home: Scaffold(body: LogsPage(buffer: buffer))));
    await tester.pump();
    expect(find.text('还没有日志'), findsOneWidget);
    buffer.add('迟到的日志');
    await tester.pump();
    await tester.pump();
    expect(find.text('迟到的日志'), findsOneWidget);
  });
}
