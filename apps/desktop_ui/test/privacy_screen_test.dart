// 隐私屏：控制器语义 + 工具条入口 + 面板读数（v1.33 / schema_rev 38，NYCD-462 / NYCD-468）。
//
// 这一份守的是本功能最坏的一种错法：**界面说隐私屏开了，被控端屏幕其实没黑**，
// 或者反过来——降级（遮罩在但没从捕获排除）被报成成功，用户在远端看到一片黑。
//   * 请求发出后不做乐观置位，等 privacy_screen_ack 才变；
//   * 降级（enabled && !captureExcluded）单独一态；
//   * 失败保持原状态并给出原因；
//   * 3s 超时复位 busy，允许再点；
//   * block_input 默认开、随开关变化，老 DLL 走 UNSUPPORTED 不静默降级；
//   * 本地键鼠实际状态按 ack 的 input_blocked 显示（钩子可能装不上）；
//   * 静音联动只恢复由本端联动静音的那一次（本来已静音的不动）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/media/audio_player_win.dart';
import 'package:nycdesk_desktop_ui/src/session/privacy_mute_link.dart';
import 'package:nycdesk_desktop_ui/src/session/privacy_screen_controller.dart';

import 'support/audio_fakes.dart';
import 'support/privacy_fakes.dart';
import 'support/session_page.dart';

Finder privacyKey(String key) => find.byKey(Key(key));
Finder privacyText(String text) => find.textContaining(text);

/// 隐私屏 + 外放静音 + 联动的组合夹具：测试只决定「对端回了什么」。
({
  FakePrivacyScreenChannel privacyChannel,
  FakeHostAudioChannel hostAudioChannel,
  PrivacyScreenController privacy,
  HostAudioController hostAudio,
  PrivacyMuteLink link,
}) muteLinkFixture({
  HostAudioStatusSnapshot? retainedAudio,
}) {
  final FakePrivacyScreenChannel privacyChannel = FakePrivacyScreenChannel();
  final FakeHostAudioChannel hostAudioChannel =
      FakeHostAudioChannel(retained: retainedAudio);
  final PrivacyScreenController privacy = PrivacyScreenController(channel: privacyChannel);
  final HostAudioController hostAudio = HostAudioController(channel: hostAudioChannel);
  final PrivacyMuteLink link = PrivacyMuteLink(privacy: privacy, hostAudio: hostAudio);
  // tearDown 逆序执行：先 link（它可能补发恢复），再控制器。
  addTearDown(hostAudio.dispose);
  addTearDown(privacy.dispose);
  addTearDown(link.dispose);
  return (
    privacyChannel: privacyChannel,
    hostAudioChannel: hostAudioChannel,
    privacy: privacy,
    hostAudio: hostAudio,
    link: link,
  );
}

Future<void> enablePrivacy(
  FakePrivacyScreenChannel channel, {
  bool inputBlocked = true,
}) async {
  channel.emitState(
    haveState: true,
    ok: true,
    enabled: true,
    captureExcluded: true,
    inputBlocked: inputBlocked,
  );
  await Future<void>.delayed(Duration.zero);
}

Future<void> disablePrivacy(FakePrivacyScreenChannel channel) async {
  channel.emitState(haveState: true, ok: true, enabled: false, captureExcluded: false);
  await Future<void>.delayed(Duration.zero);
}

void main() {
  test('隐私屏控制器不做乐观置位：请求发出后等 ack 才变；block_input 默认 true', () async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);

    expect(controller.available, isTrue);
    expect(controller.on, isFalse);
    expect(controller.blockInput, isTrue, reason: '「禁用本地键鼠」默认开');
    expect(controller.statusText, contains('隐私屏·关'));

    await controller.toggle();
    expect(channel.requests, 1);
    expect(channel.lastEnabled, isTrue);
    expect(channel.lastBlockInput, isTrue, reason: '默认请求必须带 block_input=true');
    expect(controller.pending, isTrue);
    expect(controller.on, isFalse, reason: 'ack 未到不许显示已开启');
    expect(controller.actionLabel, '等待被控端…');

    channel.emitState(
      haveState: true,
      ok: true,
      enabled: true,
      captureExcluded: true,
      inputBlocked: true,
    );
    await Future<void>.delayed(Duration.zero);
    expect(controller.pending, isFalse);
    expect(controller.on, isTrue);
    expect(controller.degraded, isFalse);
    expect(controller.inputBlocked, isTrue);
    expect(controller.inputBlockStatusText, '本地键鼠已禁用');
    expect(controller.statusText, contains('隐私屏·开'));
    expect(controller.statusText, contains('远端画面正常'));
  });

  test('blockInput 随开关变化：关闭后请求带 block_input=false，开着时改开关立刻重发', () async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);

    await controller.setBlockInput(false);
    expect(channel.requests, 0, reason: '隐私屏关着时只记偏好，不发请求');
    expect(controller.blockInput, isFalse);

    await controller.toggle();
    expect(channel.requests, 1);
    expect(channel.lastEnabled, isTrue);
    expect(channel.lastBlockInput, isFalse);

    channel.emitState(
      haveState: true,
      ok: true,
      enabled: true,
      captureExcluded: true,
      inputBlocked: false,
    );
    await Future<void>.delayed(Duration.zero);
    expect(controller.on, isTrue);
    expect(controller.inputBlocked, isFalse);
    expect(controller.inputBlockStatusText, '本地键鼠未禁用');

    await controller.setBlockInput(true);
    expect(channel.requests, 2, reason: '隐私屏开着时改开关要立刻下发');
    expect(channel.lastEnabled, isTrue);
    expect(channel.lastBlockInput, isTrue);
    channel.emitState(
      haveState: true,
      ok: true,
      enabled: true,
      captureExcluded: true,
      inputBlocked: true,
    );
    await Future<void>.delayed(Duration.zero);
    expect(controller.inputBlocked, isTrue);
    expect(controller.inputBlockStatusText, '本地键鼠已禁用');
  });

  test('input_blocked=false（钩子装不上）：界面显示实际未禁用，不按开关回显', () async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);

    await controller.toggle();
    await enablePrivacy(channel, inputBlocked: false);
    expect(controller.on, isTrue);
    expect(controller.inputBlocked, isFalse);
    expect(controller.inputBlockStatusText, contains('本地键鼠未禁用'));
    expect(controller.inputBlockStatusText, isNot(contains('已禁用')));
  });

  test('老 DLL：blockInput=true 走 UNSUPPORTED，不静默降级', () async {
    final FakePrivacyScreenChannel channel =
        FakePrivacyScreenChannel(privacyScreenInputBlockSupported: false);
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);

    expect(controller.blockInput, isTrue);
    await controller.toggle();
    expect(channel.requests, 1, reason: '不许自动改发 blockInput=false 重试');
    expect(channel.lastBlockInput, isTrue);
    expect(channel.lastEnabled, isTrue);
    expect(controller.pending, isFalse);
    expect(controller.on, isFalse);
    expect(controller.message, contains('不支持'));
    expect(controller.message, contains('FFI 错误码'));

    // 用户显式关掉开关后才走老行为（block_input=false）——不是静默降级。
    await controller.setBlockInput(false);
    await controller.toggle();
    expect(channel.requests, 2);
    expect(channel.lastBlockInput, isFalse);
    expect(controller.pending, isTrue);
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

  test('留存快照：早到的 ack 不丢（含 input_blocked）', () {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel(
      retained: const PrivacyScreenStatusSnapshot(
        haveState: true,
        ok: true,
        enabled: true,
        captureExcluded: false,
        inputBlocked: true,
      ),
    );
    final PrivacyScreenController controller = PrivacyScreenController(channel: channel);
    addTearDown(controller.dispose);
    expect(controller.on, isTrue);
    expect(controller.degraded, isTrue);
    expect(controller.inputBlocked, isTrue);
  });

  test('静音联动：隐私屏开自动静音，关隐私屏恢复（只恢复自己静音的）', () async {
    final fixture = muteLinkFixture(
      retainedAudio: const HostAudioStatusSnapshot(haveState: true, ok: true, muted: false),
    );
    expect(fixture.link.enabled, isTrue, reason: '「隐私屏时静音被控端」默认开');

    await fixture.privacy.toggle();
    await enablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 1);
    expect(fixture.hostAudioChannel.lastMuted, isTrue);
    expect(fixture.link.linkedMuteOwned, isTrue);
    expect(fixture.hostAudio.muted, isFalse, reason: '未收到 host_audio_state 前不乐观置位');

    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: true);
    await Future<void>.delayed(Duration.zero);
    expect(fixture.link.muted, isTrue);
    expect(fixture.link.statusText, contains('已静音'));

    await fixture.privacy.toggle();
    await disablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 2);
    expect(fixture.hostAudioChannel.lastMuted, isFalse);
    expect(fixture.link.linkedMuteOwned, isFalse);
  });

  test('静音联动：被控端本来已静音的不动，关闭隐私屏也不取消静音', () async {
    final fixture = muteLinkFixture(
      retainedAudio: const HostAudioStatusSnapshot(haveState: true, ok: true, muted: true),
    );

    await fixture.privacy.toggle();
    await enablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 0, reason: '本来已静音：不发 Mute');

    await fixture.privacy.toggle();
    await disablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 0, reason: '不是本端联动静音的，不许取消静音');
  });

  test('静音联动：静音前状态未知先等 host_audio_state，再决定是否静音', () async {
    final fixture = muteLinkFixture();
    expect(fixture.hostAudio.haveState, isFalse);

    await fixture.privacy.toggle();
    await enablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 0, reason: '不知道静音前状态，不猜');

    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: false);
    await Future<void>.delayed(Duration.zero);
    expect(fixture.hostAudioChannel.requests, 1);
    expect(fixture.hostAudioChannel.lastMuted, isTrue);
    expect(fixture.link.linkedMuteOwned, isTrue);

    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: true);
    await Future<void>.delayed(Duration.zero);
    await fixture.privacy.toggle();
    await disablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 2);
    expect(fixture.hostAudioChannel.lastMuted, isFalse);
  });

  test('静音联动：状态未知但先到的 host_audio_state 是已静音 → 不动', () async {
    final fixture = muteLinkFixture();
    await fixture.privacy.toggle();
    await enablePrivacy(fixture.privacyChannel);
    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: true);
    await Future<void>.delayed(Duration.zero);
    expect(fixture.hostAudioChannel.requests, 0);

    await fixture.privacy.toggle();
    await disablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 0);
  });

  test('静音联动：隐私屏开着时用户手动取消静音，之后关闭隐私屏不再动它', () async {
    final fixture = muteLinkFixture(
      retainedAudio: const HostAudioStatusSnapshot(haveState: true, ok: true, muted: false),
    );
    await fixture.privacy.toggle();
    await enablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 1);

    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: true);
    await Future<void>.delayed(Duration.zero);
    // 用户手动取消静音（或静音没生效）：被控端报回 muted=false。
    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: false);
    await Future<void>.delayed(Duration.zero);
    expect(fixture.link.linkedMuteOwned, isFalse);

    await fixture.privacy.toggle();
    await disablePrivacy(fixture.privacyChannel);
    expect(fixture.hostAudioChannel.requests, 1, reason: '不再发 Unmute');
  });

  test('静音联动：开关关闭时立刻恢复本端静音；默认开', () async {
    final fixture = muteLinkFixture(
      retainedAudio: const HostAudioStatusSnapshot(haveState: true, ok: true, muted: false),
    );
    await fixture.privacy.toggle();
    await enablePrivacy(fixture.privacyChannel);
    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: true);
    await Future<void>.delayed(Duration.zero);

    fixture.link.setEnabled(false);
    expect(fixture.hostAudioChannel.requests, 2);
    expect(fixture.hostAudioChannel.lastMuted, isFalse);
    expect(fixture.link.linkedMuteOwned, isFalse);

    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: false);
    await Future<void>.delayed(Duration.zero);
    fixture.link.setEnabled(true);
    expect(fixture.hostAudioChannel.requests, 3, reason: '开着隐私屏重新打开开关要再静音');
    expect(fixture.hostAudioChannel.lastMuted, isTrue);
  });

  test('静音联动：会话结束（restoreForSessionEnd）只恢复本端联动静音的，且幂等', () async {
    final fixture = muteLinkFixture(
      retainedAudio: const HostAudioStatusSnapshot(haveState: true, ok: true, muted: false),
    );
    await fixture.privacy.toggle();
    await enablePrivacy(fixture.privacyChannel);
    fixture.hostAudioChannel.emitMute(haveState: true, ok: true, muted: true);
    await Future<void>.delayed(Duration.zero);

    fixture.link.restoreForSessionEnd();
    expect(fixture.hostAudioChannel.requests, 2);
    expect(fixture.hostAudioChannel.lastMuted, isFalse);
    fixture.link.restoreForSessionEnd();
    expect(fixture.hostAudioChannel.requests, 2, reason: '已经恢复过一次：不许重复发');
  });

  test('静音联动：页面销毁（dispose）会恢复本端联动静音', () async {
    final FakePrivacyScreenChannel privacyChannel = FakePrivacyScreenChannel();
    final FakeHostAudioChannel hostAudioChannel = FakeHostAudioChannel(
      retained: const HostAudioStatusSnapshot(haveState: true, ok: true, muted: false),
    );
    final PrivacyScreenController privacy = PrivacyScreenController(channel: privacyChannel);
    final HostAudioController hostAudio = HostAudioController(channel: hostAudioChannel);
    final PrivacyMuteLink link = PrivacyMuteLink(privacy: privacy, hostAudio: hostAudio);
    addTearDown(privacy.dispose);
    addTearDown(hostAudio.dispose);

    await privacy.toggle();
    await enablePrivacy(privacyChannel);
    hostAudioChannel.emitMute(haveState: true, ok: true, muted: true);
    await Future<void>.delayed(Duration.zero);
    expect(hostAudioChannel.requests, 1);

    link.dispose();
    expect(hostAudioChannel.requests, 2);
    expect(hostAudioChannel.lastMuted, isFalse);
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
    expect(channel.lastBlockInput, isTrue);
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

  testWidgets('面板「禁用本地键鼠」开关默认开，ack 的 input_blocked 决定状态文案', (
    WidgetTester tester,
  ) async {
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

    final Finder blockSwitch = privacyKey('controlPanelPrivacyBlockInput');
    expect(blockSwitch, findsOneWidget);
    expect(tester.widget<Switch>(blockSwitch).value, isTrue, reason: '默认开');
    expect(privacyKey('controlPanelPrivacyInputBlockStatus'), findsOneWidget);
    expect(privacyText('本地键鼠未禁用'), findsOneWidget);

    await tester.tap(privacyKey('sessionToolbarPrivacy'));
    await tester.pump();
    expect(channel.lastBlockInput, isTrue);

    channel.emitState(
      haveState: true,
      ok: true,
      enabled: true,
      captureExcluded: true,
      inputBlocked: true,
    );
    await tester.idle();
    await tester.pump();
    expect(privacyText('本地键鼠已禁用'), findsOneWidget);

    // 关掉开关：隐私屏开着 → 立刻重发 enabled=true / block_input=false。
    await tester.tap(blockSwitch);
    await tester.pump();
    expect(tester.widget<Switch>(blockSwitch).value, isFalse);
    expect(channel.requests, 2);
    expect(channel.lastEnabled, isTrue);
    expect(channel.lastBlockInput, isFalse);

    channel.emitState(
      haveState: true,
      ok: true,
      enabled: true,
      captureExcluded: true,
      inputBlocked: false,
    );
    await tester.idle();
    await tester.pump();
    expect(privacyText('本地键鼠未禁用'), findsOneWidget);
  });

  testWidgets('面板「隐私屏时静音被控端」默认开；隐私屏开→发 Mute，关→发 Unmute；状态看 host_audio_state', (
    WidgetTester tester,
  ) async {
    final FakePrivacyScreenChannel channel = FakePrivacyScreenChannel();
    final FakeHostAudioChannel hostAudio = FakeHostAudioChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      privacyScreenChannel: channel,
      hostAudioChannel: hostAudio,
      enterCapture: false,
      openDesktop: false,
    );
    hostAudio.emitMute(haveState: true, ok: true, muted: false);
    await tester.idle();
    await tester.pump();
    await openSessionMore(tester);

    final Finder linkSwitch = privacyKey('controlPanelPrivacyMuteLink');
    expect(linkSwitch, findsOneWidget);
    expect(tester.widget<Switch>(linkSwitch).value, isTrue, reason: '默认开');
    expect(privacyKey('controlPanelPrivacyMuteLinkStatus'), findsOneWidget);
    expect(privacyText('被控端扬声器未静音'), findsWidgets);

    await tester.tap(privacyKey('sessionToolbarPrivacy'));
    await tester.pump();
    channel.emitState(
      haveState: true,
      ok: true,
      enabled: true,
      captureExcluded: true,
      inputBlocked: true,
    );
    await tester.idle();
    await tester.pump();
    expect(hostAudio.requests, 1, reason: '隐私屏开 → 自动发 host_audio Mute');
    expect(hostAudio.lastMuted, isTrue);

    hostAudio.emitMute(haveState: true, ok: true, muted: true);
    await tester.idle();
    await tester.pump();
    expect(privacyText('被控端扬声器已静音'), findsWidgets);

    await tester.tap(privacyKey('sessionToolbarPrivacy'));
    await tester.pump();
    channel.emitState(haveState: true, ok: true, enabled: false, captureExcluded: false);
    await tester.idle();
    await tester.pump();
    expect(hostAudio.requests, 2, reason: '隐私屏关 → 恢复 Unmute');
    expect(hostAudio.lastMuted, isFalse);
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
