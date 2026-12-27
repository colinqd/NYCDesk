import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';

import 'support/expect_keys.dart';
import 'support/session_page.dart';

/// 「键盘抢控制」缺陷的界面层判别用例（NYCD-433）。
///
/// 现场症状：直连会话里第一次点鼠标可用，用键盘打字之后再点鼠标没反应。
/// 这份用例在 Dart 层复现同一条事件序列（点击 → 按键 → 再点击/滚动/移动），
/// 断言鼠标事件**逐条**仍走 onInput：
///   * 全绿 → Dart 层无误，缺陷在更下层（FFI/native/宿主注入），按层排查；
///   * 变红 → 缺陷就在会话页的状态机里，红的那条断言就是复现。
void main() {
  List<DesktopInputEvent> kindOf(
    List<DesktopInputEvent> events,
    int kind,
  ) =>
      events.where((DesktopInputEvent event) => event.kind == kind).toList();

  Future<List<DesktopInputEvent>> pumpWithCapture(
    WidgetTester tester,
    List<DesktopInputEvent> events,
  ) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      pumps: 2,
    );
    events.clear();
    return events;
  }

  testWidgets('键盘打字（含修饰键）之后，鼠标移动/点击/滚轮仍逐条外发',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpWithCapture(tester, events);
    expectKey('sessionCaptureBadge');

    // 1) 键盘阶段：普通键 + Shift 组合 + Ctrl 按住/抬起。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.shiftLeft);
    await tester.pump();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyB);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyB);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.shiftLeft);
    await tester.pump();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    final int keyEventsBefore = kindOf(events, desktopInputKey).length;
    expect(keyEventsBefore, greaterThan(0), reason: '键盘前置阶段必须真的转发了按键');

    // 2) 键盘之后：移动 + 点击（startGesture 自带 down，up 配对）+ 断言逐条外发。
    final Offset center = tester.getCenter(find.byKey(const Key('sessionVideoSurface')));
    final TestGesture gesture = await tester.startGesture(center, kind: PointerDeviceKind.mouse);
    await gesture.moveBy(const Offset(30, 20));
    await tester.pump();
    await gesture.up();
    await tester.pump();

    expect(kindOf(events, desktopInputMouseMove), isNotEmpty,
        reason: '键盘之后鼠标移动必须仍外发');
    expect(
      kindOf(events, desktopInputMouseButton).where((DesktopInputEvent e) => e.down),
      isNotEmpty,
      reason: '键盘之后鼠标按下必须仍外发',
    );
    expect(
      kindOf(events, desktopInputMouseButton).where((DesktopInputEvent e) => !e.down),
      isNotEmpty,
      reason: '键盘之后鼠标抬起必须仍外发（抬起丢了远端卡键）',
    );
  });

  testWidgets('键盘输入框拿到焦点后再点画面，物理键必须回到远端（被键盘抢控制）',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      onText: (String text, int replaceLen, int coveredKey) => 0,
      initialLocalImeEnabled: true,
      pumps: 2,
    );
    events.clear();

    // 用户点进面板的「键盘输入」框：焦点落在本地面板上。
    await tester.tap(find.byKey(const Key('controlPanelText')));
    await tester.pump();
    // 此时打字只会进本地文本框（设计如此：这一步是手动文本通道）。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyZ);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyZ);
    await tester.pump();

    // 点回画面：键盘归属必须跟着回去。这一下点击本身照样外发。
    await tester.tap(
      find.byKey(const Key('sessionVideoSurface')),
      warnIfMissed: false,
    );
    await tester.pump();
    await tester.pump();
    final int keysBefore = kindOf(events, desktopInputKey).length;

    // 再打一个键：必须转发到远端（此前它会被面板文本框一直吞着）。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(kindOf(events, desktopInputKey).length, greaterThan(keysBefore),
        reason: '点回画面之后物理键必须回到远端，不能继续被本地面板吞掉');
  });

  testWidgets('退出捕获（Esc）再点画面后，物理键必须重新可达（IME 开）',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      onText: (String text, int replaceLen, int coveredKey) => 0,
      initialLocalImeEnabled: true,
      pumps: 2,
    );
    events.clear();

    // Esc 退出捕获（捕获态里 Esc 被本地消费，不外发），再点画面重新进入捕获。
    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    await tester.tap(
      find.byKey(const Key('sessionVideoSurface')),
      warnIfMissed: false,
    );
    await tester.pump();
    await tester.pump();

    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(kindOf(events, desktopInputKey), isNotEmpty,
        reason: '重新进入捕获后键盘必须立刻可用（IME 落点必须重新拿回焦点）');
  });

  testWidgets('按住修饰键的状态下点击，再抬起修饰键，第三次点击仍外发',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpWithCapture(tester, events);

    // Ctrl 按住期间点击一次（模拟 Ctrl+A 之后手还搭在 Ctrl 上就点鼠标）。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    await tester.tap(find.byKey(const Key('sessionVideoSurface')), warnIfMissed: false);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();

    // 抬起之后再点一次：这一下必须完整（move + down + up）。
    events.clear();
    await tester.tap(find.byKey(const Key('sessionVideoSurface')), warnIfMissed: false);
    await tester.pump();
    final List<DesktopInputEvent> downs =
        kindOf(events, desktopInputMouseButton).where((DesktopInputEvent e) => e.down).toList();
    final List<DesktopInputEvent> ups =
        kindOf(events, desktopInputMouseButton).where((DesktopInputEvent e) => !e.down).toList();
    expect(downs, hasLength(1), reason: '修饰键抬起后的点击必须外发按下');
    expect(ups, hasLength(1), reason: '修饰键抬起后的点击必须外发抬起');
  });
}
