import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/session/input_pad_state.dart'
    show inputModifierCtrl;
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

/// 「真实连接中」的会话摘要：`inputEnabled` 要求 nativeBacked + sessionRunning + onInput
/// 三者同时成立，缺一个键盘转发就是关的，测不到修饰键。
SessionSummary liveSession(String deviceName) => SessionSummary(
      host: '127.0.0.1',
      port: 3389,
      deviceName: deviceName,
      tlsVersion: '已协商',
      pinStatus: '已校验',
      nativeBacked: true,
      textureId: 42,
      textureRegistered: true,
      sessionRunning: true,
    );

void main() {
  // R-01：修饰键状态必须有生命周期，不能每次 build 新建。
  //
  // 复现路径就是用户真实遇到的：按住 Ctrl → 页面因任何原因重建（会话摘要刷新、
  // 父级 setState、窗口变化…）→ 再点 A。旧实现在 build 里 `?? SharedModifierState()`，
  // 重建换新对象，KeyboardForwarder.didUpdateWidget 跟着替换内部状态，按住中的 Ctrl
  // 位当场丢失，A 的 down 事件声明「没按修饰键」——远端据此给真实按着的 Ctrl 补一条
  // KEYUP，Ctrl+A 变成纯 A。
  testWidgets('页面重建后按住 Ctrl 点 A：事件仍带 ctrl 位', (WidgetTester tester) async {
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(1280, 1600);
    addTearDown(tester.view.reset);

    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    Widget build(String deviceName) => MaterialApp(
          home: SessionShellPage(
            session: liveSession(deviceName),
            onDisconnect: () {},
            onInput: (DesktopInputEvent event) {
              events.add(event);
              return 0;
            },
          ),
        );

    await tester.pumpWidget(build('设备 A'));
    await tester.pump();

    // 只发 down、不发 up：用户正按着 Ctrl。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    expect(
      events.last.modifiers & inputModifierCtrl,
      inputModifierCtrl,
      reason: '前提：Ctrl 的按下必须已记进共享修饰键状态',
    );

    // 换一份 session 内容触发重建：widget 配置变了，State 必须保留。
    await tester.pumpWidget(build('设备 B'));
    await tester.pump();

    events.clear();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();

    expect(events, isNotEmpty, reason: 'A 的按下必须转发出去');
    expect(events.first.scanCode, 0x1e, reason: 'A 键扫描码 0x1E');
    expect(
      events.first.modifiers & inputModifierCtrl,
      inputModifierCtrl,
      reason: '重建不得丢掉按住中的 Ctrl，否则远端会把用户的 Ctrl 掐掉（R-01）',
    );
  });

  // Q1：注入被拒/投递失败必须显示出来，并给出「可能是权限」的解释。
  // 没有这两个数，用户看到的就是「点了没反应」，而 UI 上没有任何线索。
  testWidgets('注入统计：被拒/投递失败显示数字并给出 UIPI 提示', (WidgetTester tester) async {
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(1280, 2000);
    addTearDown(tester.view.reset);

    await tester.pumpWidget(MaterialApp(
      home: SessionShellPage(
        session: liveSession('设备 A'),
        onDisconnect: () {},
        onInput: (DesktopInputEvent _) => 0,
        live: const SessionLiveState(inputRejected: 3, inputDeliveryErrors: 1),
      ),
    ));
    await tester.pump();

    expect(find.text('注入被拒：3'), findsOneWidget);
    expect(find.text('投递失败：1'), findsOneWidget);
    expect(find.byKey(const Key('sessionInputBlockedHint')), findsOneWidget);
  });

  testWidgets('注入统计：全零时不显示警示', (WidgetTester tester) async {
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(1280, 2000);
    addTearDown(tester.view.reset);

    await tester.pumpWidget(MaterialApp(
      home: SessionShellPage(
        session: liveSession('设备 A'),
        onDisconnect: () {},
        onInput: (DesktopInputEvent _) => 0,
        live: const SessionLiveState(),
      ),
    ));
    await tester.pump();

    expect(find.text('注入被拒：0'), findsOneWidget);
    expect(find.byKey(const Key('sessionInputBlockedHint')), findsNothing);
  });
}
