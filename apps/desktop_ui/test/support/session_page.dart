import 'dart:ui' as ui;

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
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
  int pumps = 1,
}) async {
  tester.view.devicePixelRatio = 1.0;
  tester.view.physicalSize = const Size(1280, 2000);
  addTearDown(tester.view.reset);
  await tester.pumpWidget(MaterialApp(
    home: SessionShellPage(
      initialLocalImeEnabled: initialLocalImeEnabled,
      session: session,
      onDisconnect: () {},
      cpuFrames: cpuFrames,
      onInput: onInput,
      onText: onText,
      live: live,
    ),
  ));
  for (int index = 0; index < pumps; ++index) {
    await tester.pump();
  }
}
