// 面板瘦身为「更多」弹层（NYCD-450，§B 批 2 / D5 逃生门）。
//
// 批 1 把动作入口搬进了常驻工具条，但浮动面板仍默认盖在画面上（P2）。批 2 把它
// 收进工具条的「更多」：默认不占画面，点开才出现连接详情/发送文本/通道读数。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';

import 'support/expect_keys.dart';
import 'support/session_page.dart';

void main() {
  testWidgets('默认不显示浮动面板；点「更多」打开连接详情与发送文本，再点收起',
      (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      enterCapture: false,
      openDesktop: false,
    );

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
}
