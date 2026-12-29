// 隐私屏：控制器语义 + 工具条入口 + 面板读数（v1.32 / schema_rev 12，NYCD-462）。
//
// 这一份守的是本功能最坏的一种错法：**界面说隐私屏开了，被控端屏幕其实没黑**，
// 或者反过来——降级（遮罩在但没从捕获排除）被报成成功，用户在远端看到一片黑。
//   * 请求发出后不做乐观置位，等 privacy_screen_ack 才变；
//   * 降级（enabled && !captureExcluded）单独一态；
//   * 失败保持原状态并给出原因；
//   * 3s 超时复位 busy，允许再点。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/session/privacy_screen_controller.dart';

import 'support/privacy_fakes.dart';
import 'support/session_page.dart';

Finder privacyKey(String key) => find.byKey(Key(key));
Finder privacyText(String text) => find.textContaining(text);

void main() {
  test('隐私屏控制器不做乐观置位：请求发出后等 ack 才变', () async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);

    expect(controller.available, isTrue);
    expect(controller.on, isFalse);
    expect(controller.statusText, contains('隐私屏·关'));

    await controller.toggle();
    expect(channel.requests, 1);
    expect(channel.lastEnabled, isTrue);
    expect(controller.pending, isTrue);
    expect(controller.on, isFalse, reason: 'ack 未到不许显示已开启');
    expect(controller.actionLabel, '等待被控端…');

    channel.emitState(haveState: true, ok: true, enabled: true, captureExcluded: true);
    await Future<void>.delayed(Duration.zero);
    expect(controller.pending, isFalse);
    expect(controller.on, isTrue);
    expect(controller.degraded, isFalse);
    expect(controller.statusText, contains('隐私屏·开'));
    expect(controller.statusText, contains('远端画面正常'));
  });

  test('降级 ack：enabled=true captureExcluded=false 单独一态', () async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);

    await controller.toggle();
    channel.emitState(haveState: true, ok: true, enabled: true, captureExcluded: false);
    await Future<void>.delayed(Duration.zero);
    expect(controller.on, isTrue);
    expect(controller.degraded, isTrue);
    expect(controller.statusText, contains('隐私屏·降级'));
    expect(controller.statusText, contains('远端也会黑'));
  });

  test('失败 ack：保持原状态并给出失败原因', () async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);

    await controller.toggle();
    channel.emitState(haveState: true, ok: true, enabled: true, captureExcluded: true);
    await Future<void>.delayed(Duration.zero);
    expect(controller.on, isTrue);

    await controller.toggle();
    expect(channel.lastEnabled, isFalse);
    channel.emitState(
      haveState: true,
      ok: false,
      enabled: false,
      captureExcluded: false,
      errorCode: nycdeskPrivacyErrFailed,
      message: 'privacy screen could not be applied',
    );
    await Future<void>.delayed(Duration.zero);
    expect(controller.on, isTrue, reason: '失败时保持远端实际状态');
    expect(controller.message, contains('隐私屏切换失败'));
    expect(controller.message, contains('privacy screen could not be applied'));
  });

  test('不支持：文案说清远端版本不支持', () async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);

    channel.emitState(
      haveState: true,
      ok: false,
      enabled: false,
      captureExcluded: false,
      errorCode: nycdeskPrivacyErrUnsupported,
      message: 'this host has no session-control backend',
    );
    await Future<void>.delayed(Duration.zero);
    expect(controller.unsupported, isTrue);
    expect(controller.message, contains('远端版本不支持隐私屏'));
    expect(controller.message, contains('主机需要更新版本'));
  });

  test('超时：3s 没 ack 复位 pending 并允许再点', () async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final PrivacyScreenController controller = PrivacyScreenController(
      channel: channel,
      pendingTimeout: const Duration(milliseconds: 20),
    );
    addTearDown(controller.dispose);
    expect(controller.available, isTrue);

    await controller.toggle();
    expect(controller.pending, isTrue);
    expect(controller.on, isFalse, reason: '超时前不回显');
    await Future<void>.delayed(const Duration(milliseconds: 40));
    expect(controller.pending, isFalse);
    expect(controller.on, isFalse);
    expect(controller.statusText, contains('隐私屏·关'));
    expect(controller.message, contains('远端没有响应隐私屏请求'));
    expect(controller.haveState, isFalse);
    expect(controller.actionLabel, isNot('等待被控端…'));

    await controller.toggle();
    expect(channel.requests, 2, reason: '超时复位后必须能再点一次');
  });

  test('留存快照：早到的 ack 不丢', () {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel(
      retained: const PrivacyScreenStatusSnapshot(
        haveState: true,
        ok: true,
        enabled: true,
        captureExcluded: false,
      ),
    );
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);
    expect(controller.on, isTrue);
    expect(controller.degraded, isTrue);
  });

  testWidgets('工具条隐私屏入口：点一下等回包，ack 后才显示开/关', (WidgetTester tester) async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      privacyScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);

    expect(privacyKey('controlPanelRemoteControl'), findsOneWidget);
    expect(privacyKey('controlPanelPrivacyStatus'), findsOneWidget);
    expect(privacyText('隐私屏·关'), findsOneWidget);

    await tester.tap(privacyKey('sessionToolbarPrivacy'));
    await tester.pump();
    expect(channel.requests, 1);
    expect(channel.lastEnabled, isTrue);
    expect(privacyText('正在请求远端'), findsOneWidget);
    expect(privacyText('隐私屏·开'), findsNothing, reason: '等待期不回显成已开启');

    channel.emitState(haveState: true, ok: true, enabled: true, captureExcluded: true);
    await tester.idle();
    await tester.pump();
    expect(privacyText('隐私屏·开'), findsOneWidget);

    await tester.tap(privacyKey('sessionToolbarPrivacy'));
    await tester.pump();
    expect(channel.requests, 2);
    expect(channel.lastEnabled, isFalse);
    channel.emitState(haveState: true, ok: true, enabled: false, captureExcluded: false);
    await tester.idle();
    await tester.pump();
    expect(privacyText('隐私屏·关'), findsOneWidget);
  });

  testWidgets('降级 ack 在面板显示「远端也会黑」', (WidgetTester tester) async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      privacyScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);

    await tester.tap(privacyKey('sessionToolbarPrivacy'));
    await tester.pump();
    channel.emitState(haveState: true, ok: true, enabled: true, captureExcluded: false);
    await tester.idle();
    await tester.pump();
    expect(privacyText('隐私屏·降级'), findsOneWidget);
    expect(privacyText('远端也会黑'), findsOneWidget);
  });

  testWidgets('失败 ack 在面板显示失败原因', (WidgetTester tester) async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      privacyScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);

    await tester.tap(privacyKey('sessionToolbarPrivacy'));
    await tester.pump();
    channel.emitState(
      haveState: true,
      ok: false,
      enabled: false,
      captureExcluded: false,
      errorCode: nycdeskPrivacyErrFailed,
      message: 'privacy screen could not be applied',
    );
    await tester.idle();
    await tester.pump();
    expect(privacyKey('controlPanelPrivacyMessage'), findsOneWidget);
    expect(privacyText('privacy screen could not be applied'), findsOneWidget);
  });

  testWidgets('老 DLL：没有隐私屏通道时不显示入口', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    expect(privacyKey('sessionToolbarPrivacy'), findsNothing);
    await openSessionMore(tester);
    expect(privacyKey('controlPanelRemoteControl'), findsNothing);
  });

  testWidgets('会话未建立：入口置灰，面板说清不可用', (WidgetTester tester) async {
    final FakePrivacyScreenChannel channel =
        FakePrivacyScreenChannel(privacyScreenAvailable: false);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      privacyScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);
    expect(privacyText('会话未建立，隐私屏不可用'), findsOneWidget);
    await tester.tap(privacyKey('sessionToolbarPrivacy'));
    await tester.pump();
    expect(channel.requests, 0, reason: '不可用时点了也不发请求');
  });
}
