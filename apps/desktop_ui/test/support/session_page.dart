import 'dart:ui' as ui;

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_window_host.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';
import 'package:nycdesk_desktop_ui/src/session/session_fullscreen.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

/// 会话页 widget 测试的挂载与摘要夹具。
///
/// 抽出来的理由：三个测试文件各写过一份 `SessionSummary(...)` 与「放大视口 + 挂
/// MaterialApp + pump」的骨架，改动一个字段就要改三处；而 `inputEnabled` 依赖
/// nativeBacked + sessionRunning + onInput 三者同时成立，任何一份抄漏一个字段，
/// 表现都是「键盘转发莫名其妙是关的」。

/// 测试用的会话摘要：默认就是「已连上、native 已接管、纹理已注册」。
///
/// 每个测试只改自己关心的那一两项。CPU 帧路径（Linux 没有共享纹理）传
/// `textureId: null, textureRegistered: false`。
SessionSummary sessionSummaryForTests({
  String host = '127.0.0.1',
  int port = 3389,
  String deviceName = '设备 A',
  bool running = true,
  int? textureId = 42,
  bool textureRegistered = true,
  String? pinSourceLabel = '本地配置',
  bool persistent = false,
  SignalingInfo? signaling,
}) =>
    SessionSummary(
      host: host,
      port: port,
      deviceName: deviceName,
      transport: SessionTransport.tls,
      pinSourceLabel: pinSourceLabel,
      nativeBacked: true,
      textureId: textureId,
      textureRegistered: textureRegistered,
      sessionRunning: running,
      persistent: persistent,
      signaling: signaling,
    );

/// 挂载会话页。
///
/// 视口放大到 1280x2000：页面内容比默认的 800x600 高，不放大会被滚动/裁切影响
/// 断言的可见性（`findsOneWidget` 对不可见元素仍然成立，于是断言看着绿、画面是空的）。
/// [pumps] 用于需要把 post-frame 回调（例如焦点请求）跑到落地的用例。
Future<void> pumpSessionShellPage(
  WidgetTester tester, {
  required SessionSummary session,
  ValueListenable<ui.Image?>? cpuFrames,
  int Function(DesktopInputEvent event)? onInput,
  int Function(String text, int replaceLen, int coveredKey)? onText,
  SessionLiveState? live,
  bool initialLocalImeEnabled = false,
  CameraGateway? cameraGateway,
  MediaLanes? media,
  FileManagerWindowLauncher? fileManagerLauncher,
  AudioChannel? audioChannel,
  HostAudioChannel? hostAudioChannel,
  PrivacyScreenChannel? privacyScreenChannel,
  LockScreenChannel? lockScreenChannel,
  UnlockServiceChannel? unlockServiceChannel,
  UnlockChannel? unlockChannel,
  RecordingChannel? recordingChannel,
  VideoControlChannel? videoChannel,
  int pumps = 1,
  bool openDesktop = true,
  bool enterCapture = true,
  VoidCallback? onDisconnect,
  bool reconnecting = false,
  int reconnectAttempt = 0,
  Duration? reconnectIn,
  String? reconnectError,
  VoidCallback? onReconnect,
  SessionFullscreen? fullscreen,
  bool visible = true,
}) async {
  tester.view.devicePixelRatio = 1.0;
  tester.view.physicalSize = const Size(1280, 2000);
  addTearDown(tester.view.reset);
  await tester.pumpWidget(MaterialApp(
    home: SessionShellPage(
      initialLocalImeEnabled: initialLocalImeEnabled,
      session: session,
      onDisconnect: onDisconnect ?? () {},
      cpuFrames: cpuFrames,
      onInput: onInput,
      onText: onText,
      live: live,
      cameraGateway: cameraGateway,
      fileManagerLauncher: fileManagerLauncher,
      media: media ?? MediaLanes(),
      audioChannel: audioChannel,
      hostAudioChannel: hostAudioChannel,
      privacyScreenChannel: privacyScreenChannel,
      lockScreenChannel: lockScreenChannel,
      unlockServiceChannel: unlockServiceChannel,
      unlockChannel: unlockChannel,
      recordingChannel: recordingChannel,
      videoChannel: videoChannel,
      reconnecting: reconnecting,
      reconnectAttempt: reconnectAttempt,
      reconnectIn: reconnectIn,
      reconnectError: reconnectError,
      onReconnect: onReconnect,
      fullscreen: fullscreen,
      visible: visible,
    ),
  ));
  for (int index = 0; index < pumps; ++index) {
    await tester.pump();
  }
  // COL-254：连接本身不打开画面。既有用例要画面/输入，就得走用户真实的一步——
  // 点「远程桌面」，而不是给页面塞一个"初始已打开"的开关（那样测的就不是真路径了）。
  if (openDesktop && session.sessionRunning) {
    await tester.tap(find.byKey(const Key('sessionLaneDesktop')), warnIfMissed: false);
    await tester.pump();
  }
  // 键盘只在捕获态里转发（用户点了画面才算把键盘交给远端）。夹具走真实手势，
  // 而不是给页面塞一个「初始已捕获」的构造参数——那种开关会让测试与真机走两条路。
  if (enterCapture && onInput != null && session.sessionRunning) {
    await enterInputCapture(tester);
  }
}

/// 胶囊里必须出现/不得出现某段文字（D6 口态用例共用）。
void expectCapsuleText(String text, {bool present = true, bool exact = false}) {
  final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
  expect(
    find.descendant(
      of: capsule,
      matching: exact ? find.text(text) : find.textContaining(text),
    ),
    present ? findsOneWidget : findsNothing,
  );
}

/// 挂一张「重连失败、保留原因」的会话页（D6 卡片与失败原因用例共用）。
Future<void> pumpReconnectFailedPage(
  WidgetTester tester, {
  required String error,
  VoidCallback? onReconnect,
}) =>
    pumpSessionUiPage(
      tester,
      session: sessionSummaryForTests(running: false),
      live: const SessionLiveState(sessionRunning: false),
      reconnectError: error,
      onReconnect: onReconnect ?? () {},
    );

/// 挂一张已进入捕获态、带事件记录与面板文本通道的会话页（IME/全屏等用例共用）。
Future<List<DesktopInputEvent>> pumpCapturedSessionWithEvents(
  WidgetTester tester, {
  SessionFullscreen? fullscreen,
}) async {
  final List<DesktopInputEvent> events = <DesktopInputEvent>[];
  int record(DesktopInputEvent event) {
    events.add(event);
    return 0;
  }
  await pumpSessionUiPage(
    tester,
    onInput: record,
    onText: (String text, int replaceLen, int coveredKey) => 0,
    initialLocalImeEnabled: true,
    pumps: 2,
    fullscreen: fullscreen,
    openDesktop: true,
    enterCapture: true,
  );
  events.clear();
  return events;
}

/// 挂一张会话页（界面呈现类用例共用）：默认不打开画面、不进入捕获。
///
/// 与 [pumpSessionShellPage] 的区别只在默认值：D6 断线卡片、D3 全屏、面板「更多」
/// 这些用例只看界面，不必每次重复 `enterCapture: false, openDesktop: false`；
/// 需要画面/输入时显式传 `openDesktop: true, enterCapture: true`。
Future<void> pumpSessionUiPage(
  WidgetTester tester, {
  SessionSummary? session,
  SessionLiveState? live,
  int Function(DesktopInputEvent event)? onInput,
  int Function(String text, int replaceLen, int coveredKey)? onText,
  bool initialLocalImeEnabled = false,
  int pumps = 1,
  VoidCallback? onDisconnect,
  bool reconnecting = false,
  int reconnectAttempt = 0,
  Duration? reconnectIn,
  String? reconnectError,
  VoidCallback? onReconnect,
  SessionFullscreen? fullscreen,
  MediaLanes? media,
  AudioChannel? audioChannel,
  HostAudioChannel? hostAudioChannel,
  PrivacyScreenChannel? privacyScreenChannel,
  LockScreenChannel? lockScreenChannel,
  UnlockServiceChannel? unlockServiceChannel,
  UnlockChannel? unlockChannel,
  RecordingChannel? recordingChannel,
  bool visible = true,
  bool openDesktop = false,
  bool enterCapture = false,
}) async {
  await pumpSessionShellPage(
    tester,
    session: session ?? sessionSummaryForTests(),
    live: live,
    onInput: onInput,
    onText: onText,
    initialLocalImeEnabled: initialLocalImeEnabled,
    pumps: pumps,
    openDesktop: openDesktop,
    enterCapture: enterCapture,
    onDisconnect: onDisconnect,
    reconnecting: reconnecting,
    reconnectAttempt: reconnectAttempt,
    reconnectIn: reconnectIn,
    reconnectError: reconnectError,
    onReconnect: onReconnect,
    fullscreen: fullscreen,
    media: media,
    audioChannel: audioChannel,
    hostAudioChannel: hostAudioChannel,
    privacyScreenChannel: privacyScreenChannel,
    lockScreenChannel: lockScreenChannel,
    unlockServiceChannel: unlockServiceChannel,
    unlockChannel: unlockChannel,
    recordingChannel: recordingChannel,
    visible: visible,
  );
}

/// 打开工具条「更多」弹层（NYCD-450 批 2 起面板默认收起，不盖画面）。
///
/// 已经打开时是空操作：同一用例里多次断言面板内容不必自己记状态。
Future<void> openSessionMore(WidgetTester tester) async {
  if (find.byKey(const Key('controlPanel')).evaluate().isNotEmpty) {
    return;
  }
  await tester.tap(find.byKey(const Key('sessionToolbarMore')));
  await tester.pump();
}

/// 点一下画面进入捕获态。这一下点击本身也会发往远端（move + 左键 down/up），
/// 需要干净事件列表的用例把 [events] 传进来，由这里清空。
Future<void> enterInputCapture(
  WidgetTester tester, {
  List<DesktopInputEvent>? events,
}) async {
  // warnIfMissed: false —— 小视口里浮动控制面板可能正好盖住画面中心（它只挡自己那一块），
  // 点不到就说明这一条用例不需要捕获态（例如只测夹取几何），而不是夹具错了。
  await tester.tap(
    find.byKey(const Key('sessionVideoSurface')),
    warnIfMissed: false,
  );
  await tester.pump();
  await tester.pump();
  events?.clear();
}
