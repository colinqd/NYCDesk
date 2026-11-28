import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';
import 'package:nycdesk_desktop_ui/src/settings/logs_page.dart';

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
