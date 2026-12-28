// D6（NYCD-450）：连接页层面的重连闭环。
//
// 判据落在用户最终看到什么：会话建立即死或中途断开时，页面留在会话舞台并给出
// 重连卡片；重连成功后回到舞台（不回配对表单），胶囊恢复「已连接」。

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';

import 'support/expect_keys.dart';
import 'support/session_page.dart';

class _PageReconnectGateway extends PairingGateway {
  _PageReconnectGateway(this.responses);

  final List<Future<PairingResult> Function()> responses;
  final ValueNotifier<SessionLiveState> live =
      ValueNotifier<SessionLiveState>(const SessionLiveState());
  int calls = 0;

  @override
  Future<PairingResult> pair(PairingRequest request) {
    final int index = calls < responses.length ? calls : responses.length - 1;
    calls++;
    return responses[index]();
  }

  @override
  ValueListenable<SessionLiveState> get liveState => live;
}

Future<void> _submit(WidgetTester tester) async {
  await tester.enterText(
    find.byKey(const Key('pairingConnectField')),
    '123456@127.0.0.1:3389',
  );
  await tester.pump();
  await tester.tap(find.byKey(const Key('pairingSubmitButton')));
  await tester.pump();
  await tester.pump();
}

void main() {
  testWidgets('会话建立即死：留在舞台显示重连中，重连成功回舞台不回表单',
      (WidgetTester tester) async {
    late final _PageReconnectGateway gateway;
    gateway = _PageReconnectGateway(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: false);
        return PairingSuccess(sessionSummaryForTests());
      },
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(sessionSummaryForTests());
      },
    ]);
    await tester.pumpWidget(MaterialApp(home: PairingPage(gateway: gateway)));
    await _submit(tester);

    expectKey('sessionShellPage');
    final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
    expect(
      find.descendant(of: capsule, matching: find.textContaining('重连中')),
      findsOneWidget,
      reason: '进场即死必须进入重连，不能显示连接中',
    );
    expect(
      find.descendant(of: capsule, matching: find.textContaining('连接中')),
      findsNothing,
    );
    expectKey('sessionDropCard');
    expectNoKey('pairingConnectField');

    // 默认退避 1 秒后自动重连成功：回到舞台，卡片消失，仍不在表单。
    await tester.pump(const Duration(seconds: 1));
    await tester.pump();
    await tester.pump();
    expect(
      find.descendant(of: capsule, matching: find.text('已连接')),
      findsOneWidget,
    );
    expectNoKey('sessionDropCard');
    expectKey('sessionShellPage');
    expectNoKey('pairingConnectField');
    expect(gateway.calls, 2);
  });

  testWidgets('会话中途断开：卡片出现，重连成功回舞台不回表单', (WidgetTester tester) async {
    late final _PageReconnectGateway gateway;
    gateway = _PageReconnectGateway(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(sessionSummaryForTests());
      },
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(sessionSummaryForTests());
      },
    ]);
    await tester.pumpWidget(MaterialApp(home: PairingPage(gateway: gateway)));
    await _submit(tester);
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
