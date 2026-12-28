// 失败原因完整展示（NYCD-450，439 残留 low）。
//
// 胶囊是单行省略收尾（长原因不能把胶囊顶出屏幕），但 TLS_PIN_MISMATCH 这类
// 约 180 字符的文案里两段 pin 都要能照着改配置：完整原因必须同时出现在
// 胶囊 Tooltip、居中卡片与面板「连接详情」里。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/session_page.dart';

const String kLongError =
    '服务器证书与配置的 pin 不匹配（TLS_PIN_MISMATCH）：对方是 '
    'ab12cd34ef56ab12cd34ef56ab12cd34ef56ab12cd34ef56ab12cd34ef56ab12，'
    '你配置的是 ef56ab12cd34ef56ab12cd34ef56ab12cd34ef56ab12cd34ef56ab12cd34ef56';

void main() {
  testWidgets('长失败原因：胶囊 Tooltip、居中卡片与面板连接详情都能读全', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      live: const SessionLiveState(sessionRunning: false, sessionError: kLongError),
      enterCapture: false,
      openDesktop: false,
    );

    final Finder tooltip = find.byKey(const Key('sessionStatusCapsuleTooltip'));
    expect(tooltip, findsOneWidget, reason: '胶囊必须能悬停看全文（439 建议）');
    expect(
      tester.widget<Tooltip>(tooltip).message,
      kLongError,
      reason: 'Tooltip 必须是完整原因，不能是省略后的半句',
    );

    await openSessionMore(tester);
    final Finder panelError = find.byKey(const Key('controlPanelSessionError'));
    expect(panelError, findsOneWidget, reason: '完整原因必须住进面板「连接详情」');
    expect(tester.widget<Text>(panelError).data, kLongError);

    expect(
      find.descendant(
        of: find.byKey(const Key('sessionDropCard')),
        matching: find.text(kLongError),
      ),
      findsOneWidget,
      reason: '居中卡片也要显示完整原因（两段 pin 都能照着改配置）',
    );
  });

  testWidgets('重连失败原因同样进 Tooltip 与连接详情', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      live: const SessionLiveState(sessionRunning: false),
      reconnectError: kLongError,
      enterCapture: false,
      openDesktop: false,
      onReconnect: () {},
    );

    expect(
      tester.widget<Tooltip>(find.byKey(const Key('sessionStatusCapsuleTooltip'))).message,
      kLongError,
    );
    await openSessionMore(tester);
    expect(
      tester.widget<Text>(find.byKey(const Key('controlPanelSessionError'))).data,
      kLongError,
    );
  });
}
