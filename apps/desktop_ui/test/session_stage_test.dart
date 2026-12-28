import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart' show SignalChannelCode;
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/session_page.dart';

/// 会话页舞台化（NYCD-433 批 1 · D1）：画面占满客户区，滚动卡片列退役。
///
/// 提案 P1：视频装在 `Center > SingleChildScrollView > ConstrainedBox(max 960)`
/// 的滚动卡片列里，1080p 被缩到 ≤960 宽、页面可滚动——远控的本体是画面，
/// 它应该是页面本身，而不是卡片列里的一张卡。
void main() {
  testWidgets('画面背板占满整个客户区（宽度不再被 960 卡片列截住）', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) => 0,
      pumps: 2,
    );
    final Size page = tester.getSize(find.byKey(const Key('sessionShellPage')));
    final Rect box = tester.getRect(find.byKey(const Key('sessionVideoBox')));
    expect(
      box.width,
      closeTo(page.width, 0.5),
      reason: '舞台化：背板宽度 = 客户区宽度，不再被 960 卡片列截住',
    );
    expect(
      box.height,
      greaterThan(1200),
      reason: '舞台化：背板高度吃满视口（1280x2000 视口减 AppBar 后远大于 480 上限）',
    );
  });

  testWidgets('卡片列退役：meta 卡不再出现在页面上（地址并入面板「连接详情」）', (
    WidgetTester tester,
  ) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) => 0,
      pumps: 2,
    );
    await openSessionMore(tester);
    expect(
      find.byKey(const Key('sessionMetaCard')),
      findsNothing,
      reason: 'meta 卡退役：host:port / 设备名 / 纹理读数并入控制面板「连接详情」',
    );
    expect(
      find.byKey(const Key('controlPanelAddress')),
      findsOneWidget,
      reason: 'meta 信息搬家但不消失：连接详情的地址行必须存在',
    );
    expect(
      find.textContaining('127.0.0.1:3389'),
      findsOneWidget,
      reason: '地址文本在连接详情里能找到（设备名同行展示）',
    );
  });

  group('D4 状态胶囊（右上）', () {
    // 会话状态的四个口态说一行：连接中 / 已连接（通道 + RTT）/ 已断开 / 失败（原因）。
    // 常驻 chip 与失败卡是同一件事的旧表达，随胶囊退役（一套真相，不两处说）。
    testWidgets('已连接：胶囊带通道与 RTT，常驻并入、旧 chip 退役', (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(
          persistent: true,
          signaling: SignalingInfo(channel: SignalChannelCode.direct),
        ),
        live: const SessionLiveState(inputRttMs: 15, sessionRunning: true),
        onInput: (DesktopInputEvent event) => 0,
        pumps: 2,
      );
      final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
      expect(capsule, findsOneWidget);
      expect(
        find.descendant(of: capsule, matching: find.text('已连接')),
        findsOneWidget,
      );
      expect(
        find.descendant(of: capsule, matching: find.textContaining('直连')),
        findsOneWidget,
        reason: '走哪条通道（直连/打洞/中继）是胶囊的一句话事实',
      );
      expect(
        find.descendant(of: capsule, matching: find.textContaining('RTT 15ms')),
        findsOneWidget,
        reason: 'RTT 是远控手感的第一读数，常驻胶囊',
      );
      expect(
        find.byKey(const Key('sessionCapsulePersistent')),
        findsOneWidget,
        reason: '常驻事实并入胶囊（不再单开一枚 chip）',
      );
      expect(
        find.byKey(const Key('sessionPersistentChip')),
        findsNothing,
        reason: '旧 chip 退役：同一事实不再有第二个表达',
      );
    });

    testWidgets('失败：原因进胶囊，失败卡退役', (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(running: false),
        live: const SessionLiveState(
          sessionRunning: false,
          sessionError: '配对认证失败',
        ),
        enterCapture: false,
        openDesktop: false,
      );
      final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
      expect(capsule, findsOneWidget);
      expect(
        find.descendant(of: capsule, matching: find.textContaining('会话失败')),
        findsOneWidget,
      );
      expect(
        find.descendant(of: capsule, matching: find.text('配对认证失败')),
        findsOneWidget,
      );
      expect(find.byKey(const Key('sessionFailureCard')), findsNothing);
    });

    testWidgets('连接中：会话还没跑起来时给进行时提示', (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(running: false),
        enterCapture: false,
        openDesktop: false,
      );
      final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
      expect(capsule, findsOneWidget);
      expect(
        find.descendant(of: capsule, matching: find.textContaining('连接中')),
        findsOneWidget,
      );
    });

    testWidgets('已断开：进场时在跑、live 说停了', (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(running: true),
        live: const SessionLiveState(sessionRunning: false),
        enterCapture: false,
        openDesktop: false,
      );
      final Finder capsule = find.byKey(const Key('sessionStatusCapsule'));
      expect(capsule, findsOneWidget);
      expect(
        find.descendant(of: capsule, matching: find.textContaining('已断开')),
        findsOneWidget,
        reason: '断开不是连接中，也不是失败：三种口态分开说',
      );
    });

    testWidgets('失败原因很长：胶囊不出屏（左界右界各 12）', (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(running: false),
        live: const SessionLiveState(
          sessionRunning: false,
          sessionError:
              'TLS_PIN_MISMATCH：服务端证书与 pin 不匹配（expected sha256=ab12cd34ef56gh78…，actual=ef56gh78ab12cd34…），请核对被控端指纹后重新配对',
        ),
        enterCapture: false,
        openDesktop: false,
      );
      final Rect page = tester.getRect(find.byKey(const Key('sessionShellPage')));
      final Rect capsule = tester.getRect(
        find.byKey(const Key('sessionStatusCapsule')),
      );
      expect(
        capsule.left,
        greaterThanOrEqualTo(page.left + 11.5),
        reason: '439 评审 2：长失败原因不许把胶囊顶出屏幕左边（实测曾到 -966）',
      );
      expect(
        capsule.right,
        lessThanOrEqualTo(page.right - 11.5),
        reason: '右界保持 12：原因长时省略号收尾，胶囊加宽不越界',
      );
    });
  });
}
