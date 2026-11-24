import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';

/// 按调用顺序返回预设结果的假网关；超出后重复最后一条。
class FakePairingGateway implements PairingGateway {
  FakePairingGateway(this.responses);

  final List<Future<PairingResult> Function()> responses;
  int calls = 0;

  @override
  Future<PairingResult> pair(PairingRequest request) {
    final int index = calls < responses.length ? calls : responses.length - 1;
    calls++;
    return responses[index]();
  }
}

const SessionSummary kSession = SessionSummary(
  host: '127.0.0.1',
  port: 3389,
  deviceName: '测试设备',
  tlsVersion: '未协商',
  pinStatus: '未设置',
);

Future<void> pumpPage(WidgetTester tester, PairingGateway gateway) async {
  await tester.pumpWidget(MaterialApp(home: PairingPage(gateway: gateway)));
}

Future<void> fillValid(WidgetTester tester) async {
  await tester.enterText(find.byKey(const Key('pairingHostField')), '127.0.0.1');
  await tester.enterText(find.byKey(const Key('pairingPortField')), '3389');
  await tester.enterText(find.byKey(const Key('pairingCodeField')), '123456');
  await tester.pump();
}

void main() {
  testWidgets('空输入不发起连接', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(
      <Future<PairingResult> Function()>[() async => const PairingTimeout()],
    );
    await pumpPage(tester, fake);
    await tester.enterText(find.byKey(const Key('pairingPortField')), 'abc');
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pump();

    expect(find.text('请输入主机地址'), findsOneWidget);
    expect(find.text('端口必须是数字'), findsOneWidget);
    expect(find.text('请输入 6 位配对码'), findsOneWidget);
    expect(fake.calls, 0);
  });

  testWidgets('错误配对码显示原因且不跳页', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(
      <Future<PairingResult> Function()>[() async => const PairingFailure('PAIR_CODE_INVALID')],
    );
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.textContaining('PAIR_CODE_INVALID'), findsOneWidget);
    expect(find.textContaining('配对码无效'), findsOneWidget);
    expect(find.byKey(const Key('sessionShellPage')), findsNothing);
    expect(fake.calls, 1);
  });

  testWidgets('超时后重试成功', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(
      <Future<PairingResult> Function()>[
        () async => const PairingTimeout(),
        () async => const PairingSuccess(kSession),
      ],
    );
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.textContaining('连接超时'), findsOneWidget);
    expect(find.byKey(const Key('pairingRetryButton')), findsOneWidget);

    await tester.tap(find.byKey(const Key('pairingRetryButton')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionShellPage')), findsOneWidget);
    expect(fake.calls, 2);
  });

  testWidgets('成功进入会话壳', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(
      <Future<PairingResult> Function()>[() async => const PairingSuccess(kSession)],
    );
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionShellPage')), findsOneWidget);
    expect(find.text('127.0.0.1:3389'), findsOneWidget);
    expect(find.byKey(const Key('videoPlaceholder')), findsOneWidget);
    expect(find.textContaining('原生纹理'), findsOneWidget);
    expect(find.byKey(const Key('pairingHostField')), findsNothing);
  });

  testWidgets('取消后迟到成功不跳页', (WidgetTester tester) async {
    final Completer<PairingResult> pending = Completer<PairingResult>();
    final FakePairingGateway fake = FakePairingGateway(
      <Future<PairingResult> Function()>[() => pending.future],
    );
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pump();

    expect(find.byKey(const Key('pairingProgress')), findsOneWidget);
    await tester.tap(find.byKey(const Key('pairingCancelButton')));
    await tester.pump();
    expect(find.byKey(const Key('pairingProgress')), findsNothing);

    pending.complete(const PairingSuccess(kSession));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('pairingHostField')), findsOneWidget);
    expect(find.byKey(const Key('sessionShellPage')), findsNothing);
    expect(find.text('127.0.0.1'), findsOneWidget);
  });
}
