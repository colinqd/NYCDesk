import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

Future<void> pumpPad(
  WidgetTester tester, {
  required bool enabled,
  required List<DesktopInputEvent> events,
}) async {
  await tester.pumpWidget(
    MaterialApp(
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
    ),
  );
}

void main() {
  testWidgets('启用时鼠标点击先定位再按下，抬起配对', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    final Finder area = find.byKey(const Key('sessionMouseArea'));
    await tester.tapAt(tester.getCenter(area));
    await tester.pump();

    expect(events.length, 3);
    // 顺序必须是「先移动再按下」：否则会在旧坐标产生一次误点击。
    expect(events[0].kind, desktopInputMouseMove);
    // 点在正中心：x/y 都应为归一化中点（0..10000）。
    expect(events[0].xNorm, 5000);
    expect(events[0].yNorm, 5000);
    expect(events[1].kind, desktopInputMouseButton);
    expect(events[1].button, desktopButtonLeft);
    expect(events[1].down, isTrue);
    expect(events[2].kind, desktopInputMouseButton);
    expect(events[2].down, isFalse);
  });

  testWidgets('拖动产生多条 MouseMove 且坐标落在 0..10000', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    await tester.drag(
      find.byKey(const Key('sessionMouseArea')),
      const Offset(60, 30),
    );
    await tester.pump();

    final Iterable<DesktopInputEvent> moves = events.where(
      (DesktopInputEvent event) => event.kind == desktopInputMouseMove,
    );
    expect(moves.length, greaterThan(1));
    for (final DesktopInputEvent move in moves) {
      expect(
        move.xNorm,
        allOf(greaterThanOrEqualTo(0), lessThanOrEqualTo(10000)),
      );
      expect(
        move.yNorm,
        allOf(greaterThanOrEqualTo(0), lessThanOrEqualTo(10000)),
      );
    }
  });

  testWidgets('方向键发送按键 down/up，scanCode 带 E0 扩展位', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    await tester.tap(find.byKey(const Key('sessionKeyArrowUp')));
    await tester.pump();

    expect(events.length, 2);
    expect(events[0].kind, desktopInputKey);
    // 0x48 | 0x0100：漏掉扩展位会被对端注入成小键盘 8。
    expect(events[0].scanCode, 0x0148);
    expect(events[0].down, isTrue);
    expect(events[1].kind, desktopInputKey);
    expect(events[1].scanCode, 0x0148);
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

  testWidgets('Ctrl 点一下锁定并发 down，再点一下解锁并发 up', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    final Finder ctrl = find.byKey(const Key('sessionKeyCtrl'));
    await tester.tap(ctrl);
    await tester.pump();

    expect(events.length, 1);
    expect(events[0].scanCode, 0x1D);
    expect(events[0].down, isTrue);
    // 锁定必须可见：否则用户会以为输入坏了。
    expect(find.byKey(const Key('sessionKeyModifierHint')), findsOneWidget);
    expect(find.text('Ctrl 已按下'), findsOneWidget);

    await tester.tap(ctrl);
    await tester.pump();

    expect(events.length, 2);
    expect(events[1].scanCode, 0x1D);
    expect(events[1].down, isFalse);
    expect(find.byKey(const Key('sessionKeyModifierHint')), findsNothing);
  });

  testWidgets('Ctrl 锁定后字母键带上 modifiers 位且不自动释放', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    await tester.tap(find.byKey(const Key('sessionKeyCtrl')));
    await tester.pump();
    await tester.tap(find.byKey(const Key('sessionKeyA')));
    await tester.pump();

    final List<DesktopInputEvent> keyEvents =
        events
            .where((DesktopInputEvent event) => event.kind == desktopInputKey)
            .toList();
    expect(keyEvents.length, 3); // Ctrl down + A down + A up
    expect(keyEvents[1].scanCode, 0x1E);
    expect(keyEvents[1].modifiers & 0x0001, 0x0001);
    expect(keyEvents[2].down, isFalse);
    // 「不自动释放」：发完 A 之后 Ctrl 仍锁定，便于连续 Ctrl+C / Ctrl+V。
    expect(find.byKey(const Key('sessionKeyModifierHint')), findsOneWidget);
    expect(
      keyEvents
          .where((DesktopInputEvent event) => event.scanCode == 0x1D)
          .length,
      1,
    );
  });

  testWidgets('按住方向键只发 down，松手才发 up', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    final TestGesture gesture = await tester.startGesture(
      tester.getCenter(find.byKey(const Key('sessionKeyArrowLeft'))),
    );
    await tester.pump();

    expect(events.length, 1);
    expect(events[0].kind, desktopInputKey);
    expect(events[0].scanCode, 0x014B);
    expect(events[0].down, isTrue);

    await gesture.up();
    await tester.pump();

    expect(events.length, 2);
    expect(events[1].down, isFalse);
    expect(events[1].scanCode, 0x014B);
  });

  testWidgets('按住键后拖出键帽再松手，仍补发 up（防卡键）', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    final Finder key = find.byKey(const Key('sessionKeyArrowRight'));
    final TestGesture gesture = await tester.startGesture(
      tester.getCenter(key),
    );
    await tester.pump();
    // 拖到鼠标区之外，触发 pointer cancel 路径。
    await gesture.moveTo(const Offset(390, 430));
    await tester.pump();
    await gesture.up();
    await tester.pump();

    final List<DesktopInputEvent> ups =
        events
            .where(
              (DesktopInputEvent event) =>
                  event.kind == desktopInputKey && !event.down,
            )
            .toList();
    expect(ups.length, 1);
    expect(ups.single.scanCode, 0x014D);
  });

  testWidgets('会话断开时清除粘滞修饰键并补发 up', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpPad(tester, enabled: true, events: events);

    await tester.tap(find.byKey(const Key('sessionKeyShift')));
    await tester.pump();
    expect(find.byKey(const Key('sessionKeyModifierHint')), findsOneWidget);

    // 切到禁用态（模拟会话断开）：本地锁定状态必须清空，否则重连后 Ctrl/Shift 语义反了。
    await pumpPad(tester, enabled: false, events: events);
    await tester.pump();

    expect(find.byKey(const Key('sessionKeyModifierHint')), findsNothing);
    expect(events.last.scanCode, 0x2A);
    expect(events.last.down, isFalse);
  });
}
