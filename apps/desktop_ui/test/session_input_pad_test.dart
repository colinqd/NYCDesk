import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

Future<void> pumpPad(
  WidgetTester tester, {
  required bool enabled,
  required List<DesktopInputEvent> events,
}) async {
  await tester.pumpWidget(MaterialApp(
    home: Scaffold(
      body: Center(
        child: SizedBox(
          width: 400,
          height: 440,
          child: SessionInputPad(
            enabled: enabled,
            onInput: (DesktopInputEvent event) {
              events.add(event);
              return 0;
            },
          ),
        ),
      ),
    ),
  ));
}

void main() {
  testWidgets('启用时鼠标点击产生按下/归一移动/抬起事件', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    final Finder area = find.byKey(const Key('sessionMouseArea'));
    await tester.tapAt(tester.getCenter(area));
    await tester.pump();

    expect(events.length, 3);
    expect(events[0].kind, desktopInputMouseButton);
    expect(events[0].button, desktopButtonLeft);
    expect(events[0].down, isTrue);
    expect(events[1].kind, desktopInputMouseMove);
    // 点在正中心：x/y 都应为归一化中点（0..10000）。
    expect(events[1].xNorm, 5000);
    expect(events[1].yNorm, 5000);
    expect(events[2].kind, desktopInputMouseButton);
    expect(events[2].down, isFalse);
  });

  testWidgets('拖动产生多条 MouseMove 且坐标落在 0..10000', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    await tester.drag(find.byKey(const Key('sessionMouseArea')), const Offset(60, 30));
    await tester.pump();

    final Iterable<DesktopInputEvent> moves =
        events.where((DesktopInputEvent event) => event.kind == desktopInputMouseMove);
    expect(moves.length, greaterThan(1));
    for (final DesktopInputEvent move in moves) {
      expect(move.xNorm, allOf(greaterThanOrEqualTo(0), lessThanOrEqualTo(10000)));
      expect(move.yNorm, allOf(greaterThanOrEqualTo(0), lessThanOrEqualTo(10000)));
    }
  });

  testWidgets('方向键发送按键 down/up，scanCode 采用 Set-1', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    await tester.tap(find.byKey(const Key('sessionKeyArrowUp')));
    await tester.pump();

    expect(events.length, 2);
    expect(events[0].kind, desktopInputKey);
    expect(events[0].scanCode, 0x48);
    expect(events[0].down, isTrue);
    expect(events[1].kind, desktopInputKey);
    expect(events[1].scanCode, 0x48);
    expect(events[1].down, isFalse);
  });

  testWidgets('禁用时输入板不产生任何事件', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: false, events: events);

    await tester.tap(find.byKey(const Key('sessionMouseArea')));
    await tester.tap(find.byKey(const Key('sessionKeyArrowUp')));
    await tester.pump();

    expect(events, isEmpty);
    expect(find.text('会话未连接，输入已禁用'), findsOneWidget);
  });
}
