// 面板瘦身为「更多」弹层（NYCD-450，§B 批 2 / D5 逃生门）。
//
// 批 1 把动作入口搬进了常驻工具条，但浮动面板仍默认盖在画面上（P2）。批 2 把它
// 收进工具条的「更多」：默认不占画面，点开才出现连接详情/发送文本/通道读数。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/expect_keys.dart';
import 'support/session_page.dart';

void main() {
  testWidgets('默认不显示浮动面板；点「更多」打开连接详情与发送文本，再点收起',
      (WidgetTester tester) async {
    await pumpSessionUiPage(tester);

    expectNoKey('controlPanel');
    expectKey('sessionToolbarMore');

    await tester.tap(find.byKey(const Key('sessionToolbarMore')));
    await tester.pump();
    expectKey('controlPanel');
    expectKey('controlPanelAddress');
    expectKey('controlPanelText');

    await tester.tap(find.byKey(const Key('sessionToolbarMore')));
    await tester.pump();
    expectNoKey('controlPanel');
  });

  testWidgets('「更多」面板：Esc 关闭（未捕获态）', (WidgetTester tester) async {
    await pumpSessionUiPage(tester);
    await tester.tap(find.byKey(const Key('sessionToolbarMore')));
    await tester.pump();
    expectKey('controlPanel');

    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    expectNoKey('controlPanel');
  });

  testWidgets('捕获态 Esc 先退捕获，再按一次关面板', (WidgetTester tester) async {
    await pumpSessionUiPage(
      tester,
      onInput: (DesktopInputEvent event) => 0,
      openDesktop: true,
      enterCapture: true,
    );
    expectKey('sessionCaptureBadge');
    await tester.tap(find.byKey(const Key('sessionToolbarMore')));
    await tester.pump();
    expectKey('controlPanel');

    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    expectKey('controlPanel');
    expectNoKey('sessionCaptureBadge');

    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    expectNoKey('controlPanel');
  });

  testWidgets('IME 开：捕获态 Esc 先退捕获，第二次 Esc 关面板', (WidgetTester tester) async {
    await pumpSessionUiPage(
      tester,
      onInput: (DesktopInputEvent event) => 0,
      onText: (String text, int replaceLen, int coveredKey) => 0,
      initialLocalImeEnabled: true,
      openDesktop: true,
      enterCapture: true,
    );
    expectKey('sessionCaptureBadge');
    await openSessionMore(tester);
    expectKey('controlPanel');

    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    await tester.pump();
    expectKey('controlPanel');
    expectNoKey('sessionCaptureBadge');

    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    expectNoKey('controlPanel');
  });

  testWidgets('IME 开：会话死时退捕获也把焦点收回，Esc 能关面板', (WidgetTester tester) async {
    await pumpSessionUiPage(
      tester,
      onInput: (DesktopInputEvent event) => 0,
      onText: (String text, int replaceLen, int coveredKey) => 0,
      initialLocalImeEnabled: true,
      openDesktop: true,
      enterCapture: true,
    );
    expectKey('sessionCaptureBadge');
    await openSessionMore(tester);
    expectKey('controlPanel');

    // 会话死掉（live 说不在跑）→ didUpdateWidget 走 _dropCapture；面板仍开着。
    await pumpSessionUiPage(
      tester,
      onInput: (DesktopInputEvent event) => 0,
      onText: (String text, int replaceLen, int coveredKey) => 0,
      initialLocalImeEnabled: true,
      live: const SessionLiveState(sessionRunning: false),
      openDesktop: false,
      enterCapture: false,
    );
    await tester.pump();
    await tester.pump();
    expectKey('controlPanel');
    expectNoKey('sessionCaptureBadge');

    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    expectNoKey('controlPanel');
  });
}
