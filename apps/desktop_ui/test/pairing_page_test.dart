import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';

/// 按调用顺序返回预设结果的假网关；超出后重复最后一条。
class FakePairingGateway extends PairingGateway {
  FakePairingGateway(this.responses);

  final List<Future<PairingResult> Function()> responses;
  int calls = 0;
  int disconnects = 0;

  @override
  Future<PairingResult> pair(PairingRequest request) {
    final int index = calls < responses.length ? calls : responses.length - 1;
    calls++;
    return responses[index]();
  }

  @override
  Future<void> disconnect() async {
    disconnects++;
  }
}

/// 带实时状态的假网关：能模拟「收到首帧 → 纹理重建 → 引擎 id 变化」。
class LiveFakePairingGateway extends PairingGateway {
  LiveFakePairingGateway(this.session);

  final SessionSummary session;
  final ValueNotifier<SessionLiveState> live =
      ValueNotifier<SessionLiveState>(const SessionLiveState());

  @override
  Future<PairingResult> pair(PairingRequest request) async => PairingSuccess(session);

  @override
  ValueListenable<SessionLiveState> get liveState => live;

  @override
  Future<void> disconnect() async {}
}

const SessionSummary kSession = SessionSummary(
  host: '127.0.0.1',
  port: 3389,
  deviceName: '测试设备',
  tlsVersion: '未协商',
  pinStatus: '未设置',
);

const SessionSummary kTexturedSession = SessionSummary(
  host: '127.0.0.1',
  port: 3389,
  deviceName: '测试设备',
  tlsVersion: '已协商',
  pinStatus: '已校验',
  nativeBacked: true,
  textureId: 42,
  textureSharedHandle: 0x1234,
);

const SessionSummary kRegisteredSession = SessionSummary(
  host: '127.0.0.1',
  port: 3389,
  deviceName: '测试设备',
  tlsVersion: '已协商',
  pinStatus: '已校验',
  nativeBacked: true,
  textureId: 99,
  textureSharedHandle: 0xBEEF,
  textureRegistered: true,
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

  testWidgets('成功进入会话壳并挂载 FFI 纹理', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(
      <Future<PairingResult> Function()>[() async => const PairingSuccess(kTexturedSession)],
    );
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionShellPage')), findsOneWidget);
    expect(find.byKey(const Key('sessionTexture')), findsOneWidget);
    expect(find.byType(Texture), findsOneWidget);
    expect(find.byKey(const Key('sessionTexturePending')), findsOneWidget);
    expect(find.byKey(const Key('videoPlaceholder')), findsNothing);
    expect(find.textContaining('FFI 纹理 #42'), findsOneWidget);
  });

  testWidgets('引擎注册成功后显示已注册徽标而非 PARTIAL', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(
      <Future<PairingResult> Function()>[() async => const PairingSuccess(kRegisteredSession)],
    );
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionShellPage')), findsOneWidget);
    expect(find.byKey(const Key('sessionTexture')), findsOneWidget);
    expect(find.byKey(const Key('sessionTextureActive')), findsOneWidget);
    expect(find.byKey(const Key('sessionTexturePending')), findsNothing);
    expect(find.textContaining('FFI 纹理 #99'), findsOneWidget);
  });

  testWidgets('会话页在窗口尺寸变化时不溢出', (WidgetTester tester) async {
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(1280, 800);

    final FakePairingGateway fake = FakePairingGateway(
      <Future<PairingResult> Function()>[() async => const PairingSuccess(kTexturedSession)],
    );
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    for (final Size size in <Size>[
      const Size(1280, 800),
      const Size(600, 700),
      const Size(360, 640),
    ]) {
      tester.view.physicalSize = size;
      await tester.pumpAndSettle();
      expect(tester.takeException(), isNull, reason: '窗口 $size 不应溢出');
      final Finder texture = find.byKey(const Key('sessionTexture'));
      expect(texture, findsOneWidget);
      final Size textureSize = tester.getSize(texture);
      expect(textureSize.width, lessThanOrEqualTo(size.width));
      expect(textureSize.height, lessThanOrEqualTo(480));
      expect(textureSize.width, greaterThan(0));
    }
  });

  testWidgets('收到真实帧尺寸后画面比例与纹理 id 跟着实时状态走', (WidgetTester tester) async {
    final LiveFakePairingGateway fake = LiveFakePairingGateway(kRegisteredSession);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();
    // 配对快照里没有远端分辨率 → 按 16:9 猜；纹理 id 是 99。
    expect(find.textContaining('FFI 纹理 #99'), findsOneWidget);

    // 首帧告诉我们远端是 16:10（1680×1050），纹理也已重建并重新注册为 100。
    fake.live.value = const SessionLiveState(
      textureId: 100,
      remoteWidth: 1680,
      remoteHeight: 1050,
    );
    await tester.pumpAndSettle();

    expect(find.textContaining('FFI 纹理 #100'), findsOneWidget);
    final Size texture = tester.getSize(find.byKey(const Key('sessionTexture')));
    expect(texture.width / texture.height, closeTo(1680 / 1050, 0.02));
  });

  testWidgets('帧级失败在画面上显示原因（不是黑屏）', (WidgetTester tester) async {
    final LiveFakePairingGateway fake = LiveFakePairingGateway(kRegisteredSession);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('sessionFrameError')), findsNothing);

    fake.live.value = const SessionLiveState(
      textureId: 99,
      frameError: '远端画面无法显示：显卡设备已丢失，请断开后重连',
    );
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionFrameError')), findsOneWidget);
    expect(find.textContaining('显卡设备已丢失'), findsOneWidget);
  });

  // Q2：延迟是真数据，但「还没样本」和「快到 0」必须能分开看 —— 0 显示破折号。
  testWidgets('输入延迟有样本显示毫秒，没样本显示破折号（Q2）', (WidgetTester tester) async {
    final LiveFakePairingGateway fake = LiveFakePairingGateway(kRegisteredSession);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.text('输入延迟：—'), findsOneWidget);

    // 被控端回了 input_ack，主控端算出 7ms。
    fake.live.value = const SessionLiveState(inputRttMs: 7);
    await tester.pumpAndSettle();

    expect(find.text('输入延迟：7 ms'), findsOneWidget);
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
