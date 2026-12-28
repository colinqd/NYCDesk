// D6（NYCD-450）：断线/重连的界面呈现。
//
// 439 与 433 自评点名的缺陷：会话建立即死（session.sessionRunning=false 且
// live.sessionError=null）时胶囊走「连接中…」，用户永远等不到结果。这里钉住：
//   * 进场即死 → 胶囊「已断开」+ 居中卡片（原因/重新连接/返回），不再是连接中；
//   * 重连中 → 胶囊与卡片都说「重连中…」，卡片带倒计时与次数；
//   * 重连失败 → 胶囊与卡片都说「重连失败」并保留原因；
//   * 按钮真的接回调（重新连接 / 返回）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/session_page.dart';

void main() {
  testWidgets('进场即死会话：胶囊显示已断开而不是连接中，居中卡片给出重连与返回',
      (WidgetTester tester) async {
    int reconnects = 0;
    int disconnects = 0;
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      live: const SessionLiveState(sessionRunning: false),
      enterCapture: false,
      openDesktop: false,
      onReconnect: () => reconnects++,
      onDisconnect: () => disconnects++,
    );

    final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
    expect(
      find.descendant(of: capsule, matching: find.text('已断开')),
      findsOneWidget,
      reason: '会话建立即死必须显示已断开，不能永远停在连接中',
    );
    expect(
      find.descendant(of: capsule, matching: find.textContaining('连接中')),
      findsNothing,
    );

    expect(find.byKey(const Key('sessionDropCard')), findsOneWidget);
    expect(
      find.descendant(
        of: find.byKey(const Key('sessionDropCard')),
        matching: find.text('会话已断开'),
      ),
      findsOneWidget,
    );
    expect(find.byKey(const Key('sessionReconnectButton')), findsOneWidget);
    expect(find.byKey(const Key('sessionDropBackButton')), findsOneWidget);

    await tester.tap(find.byKey(const Key('sessionReconnectButton')));
    await tester.pump();
    expect(reconnects, 1, reason: '重新连接按钮必须真的接上重连回调');
    await tester.tap(find.byKey(const Key('sessionDropBackButton')));
    await tester.pump();
    expect(disconnects, 1, reason: '返回按钮必须真的回到连接页（断开）');
  });

  testWidgets('重连中：胶囊与卡片都说重连中，卡片带倒计时与次数', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      live: const SessionLiveState(sessionRunning: false),
      reconnecting: true,
      reconnectAttempt: 1,
      reconnectIn: const Duration(seconds: 3),
      enterCapture: false,
      openDesktop: false,
      onReconnect: () {},
    );

    final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
    expect(
      find.descendant(of: capsule, matching: find.textContaining('重连中')),
      findsOneWidget,
    );
    final Finder card = find.byKey(const Key('sessionDropCard'));
    expect(card, findsOneWidget);
    expect(
      find.descendant(of: card, matching: find.textContaining('重连中')),
      findsOneWidget,
    );
    expect(
      find.descendant(of: card, matching: find.textContaining('3 秒')),
      findsOneWidget,
      reason: '自动重连必须让用户看见还有多久',
    );
    expect(
      find.descendant(of: card, matching: find.textContaining('第 2 次')),
      findsOneWidget,
      reason: '已经重试过几次要如实说（attempt=1 表示下一次是第 2 次）',
    );
  });

  testWidgets('重连失败（不可重试）：胶囊与卡片都说重连失败并保留原因', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      live: const SessionLiveState(sessionRunning: false),
      reconnectError: '配对认证失败',
      enterCapture: false,
      openDesktop: false,
      onReconnect: () {},
    );

    final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
    expect(
      find.descendant(of: capsule, matching: find.textContaining('重连失败')),
      findsOneWidget,
    );
    final Finder card = find.byKey(const Key('sessionDropCard'));
    expect(card, findsOneWidget);
    expect(
      find.descendant(of: card, matching: find.textContaining('重连失败')),
      findsOneWidget,
    );
    expect(
      find.descendant(of: card, matching: find.text('配对认证失败')),
      findsOneWidget,
      reason: '重连失败原因必须能照做地显示',
    );
  });
}
