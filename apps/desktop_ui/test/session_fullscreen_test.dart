// D3（NYCD-450）：会话页全屏/窗口切换。
//
// 判据落在用户动作上：工具条按钮与 F11 都能切换全屏；F11 在捕获态/面板文本框
// 持焦点时都必须被本地消费（不能顺手把 F11 发给远端）；离开会话页/切走页签时
// 退出全屏，不把应用壳留在全屏里。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/session_fullscreen.dart';

import 'support/expect_keys.dart';
import 'support/session_page.dart';

class _FakeFullscreen implements SessionFullscreen {
  bool value = false;
  int sets = 0;
  bool fail = false;

  @override
  Future<bool> isFullscreen() async => value;

  @override
  Future<void> setFullscreen(bool next) async {
    sets++;
    if (fail) {
      throw StateError('窗口不允许全屏');
    }
    value = next;
  }
}

void main() {
  testWidgets('工具条全屏按钮：点一下进入全屏，再点退出', (WidgetTester tester) async {
    final _FakeFullscreen fullscreen = _FakeFullscreen();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      enterCapture: false,
      openDesktop: false,
      fullscreen: fullscreen,
    );

    final Finder button = find.byKey(const Key('sessionFullscreen'));
    expect(button, findsOneWidget);
    Icon iconOf() => tester.widget<Icon>(
          find.descendant(of: button, matching: find.byType(Icon)).first,
        );
    expect(iconOf().icon, Icons.fullscreen);

    await tester.tap(button);
    await tester.pump();
    await tester.pump();
    expect(fullscreen.value, isTrue);
    expect(fullscreen.sets, 1);
    expect(iconOf().icon, Icons.fullscreen_exit, reason: '全屏中图标要变成退出全屏');

    await tester.tap(button);
    await tester.pump();
    await tester.pump();
    expect(fullscreen.value, isFalse);
    expect(fullscreen.sets, 2);
    expect(iconOf().icon, Icons.fullscreen);
  });

  testWidgets('F11 在捕获态切换全屏，且不把 F11 转发给远端', (WidgetTester tester) async {
    final _FakeFullscreen fullscreen = _FakeFullscreen();
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      pumps: 2,
      fullscreen: fullscreen,
    );
    events.clear();

    await tester.sendKeyEvent(LogicalKeyboardKey.f11);
    await tester.pump();
    await tester.pump();
    expect(fullscreen.value, isTrue, reason: 'F11 必须切换本地全屏');
    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputKey),
      isEmpty,
      reason: 'F11 是本地全屏键，不能顺手发给远端',
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.f11);
    await tester.pump();
    await tester.pump();
    expect(fullscreen.value, isFalse);
  });

  testWidgets('面板文本框持焦点时 F11 仍切换全屏且不外发', (WidgetTester tester) async {
    final _FakeFullscreen fullscreen = _FakeFullscreen();
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      onText: (String text, int replaceLen, int coveredKey) => 0,
      initialLocalImeEnabled: true,
      pumps: 2,
      fullscreen: fullscreen,
    );
    events.clear();

    await openSessionMore(tester);
    await tester.tap(find.byKey(const Key('controlPanelText')));
    await tester.pump();
    await tester.sendKeyEvent(LogicalKeyboardKey.f11);
    await tester.pump();
    await tester.pump();
    expect(fullscreen.value, isTrue, reason: '焦点在面板里时 F11 也要生效');
    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputKey),
      isEmpty,
      reason: 'F11 不得被转发到远端',
    );
  });

  testWidgets('离开会话页（dispose）退出全屏', (WidgetTester tester) async {
    final _FakeFullscreen fullscreen = _FakeFullscreen();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      enterCapture: false,
      openDesktop: false,
      fullscreen: fullscreen,
    );
    await tester.tap(find.byKey(const Key('sessionFullscreen')));
    await tester.pump();
    await tester.pump();
    expect(fullscreen.value, isTrue);

    await tester.pumpWidget(const MaterialApp(home: SizedBox()));
    await tester.pump();
    expect(fullscreen.value, isFalse, reason: '会话页销毁后不能把应用壳留在全屏');
  });

  testWidgets('切走页签（visible=false）退出全屏', (WidgetTester tester) async {
    final _FakeFullscreen fullscreen = _FakeFullscreen();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      enterCapture: false,
      openDesktop: false,
      fullscreen: fullscreen,
    );
    await tester.tap(find.byKey(const Key('sessionFullscreen')));
    await tester.pump();
    await tester.pump();
    expect(fullscreen.value, isTrue);

    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      enterCapture: false,
      openDesktop: false,
      fullscreen: fullscreen,
      visible: false,
    );
    await tester.pump();
    expect(fullscreen.value, isFalse, reason: '切到别的页签时全屏必须退出');
  });

  testWidgets('全屏失败：显示 SnackBar 而不是静默', (WidgetTester tester) async {
    final _FakeFullscreen fullscreen = _FakeFullscreen()..fail = true;
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      enterCapture: false,
      openDesktop: false,
      fullscreen: fullscreen,
    );
    await tester.tap(find.byKey(const Key('sessionFullscreen')));
    await tester.pump();
    await tester.pump();
    expect(find.byKey(const Key('sessionFullscreenFailed')), findsOneWidget);
    expect(fullscreen.value, isFalse);
  });

  testWidgets('没有注入全屏能力时不画全屏入口（测试/旧环境）', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      enterCapture: false,
      openDesktop: false,
    );
    expectNoKey('sessionFullscreen');
  });
}
