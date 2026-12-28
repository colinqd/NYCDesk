// D6（NYCD-450）：连接页层面的重连闭环。
//
// 判据落在用户最终看到什么：会话建立即死或中途断开时，页面留在会话舞台并给出
// 重连卡片；重连成功后回到舞台（不回配对表单），胶囊恢复「已连接」。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';

import 'support/expect_keys.dart';
import 'support/pairing_fakes.dart';
import 'support/pairing_page_harness.dart';
import 'support/session_page.dart';

void main() {
  testWidgets('会话建立即死：留在舞台显示重连中，重连成功回舞台不回表单',
      (WidgetTester tester) async {
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway.sessionDiedThenReconnects();
    await tester.pumpWidget(MaterialApp(home: PairingPage(gateway: gateway)));
    await submitPairingCode(tester);

    expectKey('sessionShellPage');
    expectCapsuleText('重连中');
    expectCapsuleText('连接中', present: false);
    expectKey('sessionDropCard');
    expectNoKey('pairingConnectField');

    // 默认退避 1 秒后自动重连成功：回到舞台，卡片消失，仍不在表单。
    await tester.pump(const Duration(seconds: 1));
    await tester.pump();
    await tester.pump();
    expectCapsuleText('已连接', exact: true);
    expectNoKey('sessionDropCard');
    expectKey('sessionShellPage');
    expectNoKey('pairingConnectField');
    expect(gateway.calls, 2);
  });

  testWidgets('会话中途断开：卡片出现，重连成功回舞台不回表单', (WidgetTester tester) async {
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway.connectedThenReconnects();
    await tester.pumpWidget(MaterialApp(home: PairingPage(gateway: gateway)));
    await submitPairingCode(tester);
    expectKey('sessionShellPage');

    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump();
    expectKey('sessionDropCard');
    expectKey('sessionShellPage');
    expectNoKey('pairingConnectField');

    await tester.pump(const Duration(seconds: 1));
    await tester.pump();
    await tester.pump();
    expectNoKey('sessionDropCard');
    expectKey('sessionShellPage');
    expectNoKey('pairingConnectField');
    expect(gateway.calls, 2);
  });
}
