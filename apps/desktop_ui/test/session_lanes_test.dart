// COL-254：会话工具栏的四路开关（摄像头 / 声音 / 远程桌面 / 静音）。
//
// 每条都在守用户原始要求里的一句话：
//   * 连接只连接，不主动打开桌面画面；
//   * 连上之前四个按钮是灰的，连上之后才可点；
//   * 远程桌面一关，画面与键鼠转发一起停（不是"看起来停了"）；
//   * 声音/静音这一批没实现，点了必须有明确结局，不许静默无反应。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';

import 'support/expect_keys.dart';
import 'support/session_page.dart';

const List<String> kLaneKeys = <String>[
  'sessionLaneCamera',
  'sessionLaneAudio',
  'sessionLaneDesktop',
  'sessionLaneMute',
];

bool _enabled(WidgetTester tester, String key) =>
    tester.widget<IconButton>(find.byKey(Key(key))).onPressed != null;

void main() {
  testWidgets('连接后：默认不挂画面，四个按钮可点，空态卡说清下一步', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
      openDesktop: false,
    );

    expectNoKey('sessionTexture');
    expectNoKey('sessionVideoSurface');
    expectNoKey('sessionCpuFrame');
    expectKey('sessionDesktopOff');
    // 空态只说下一步动作：状态词与绿点归壳的底部状态栏（本次去重删掉的那两处）。
    expect(find.text('点远程桌面查看画面'), findsOneWidget);
    expect(find.text('已连接 · 点远程桌面查看画面'), findsNothing);
    expectNoKey('sessionDesktopOffConnected');
    for (final String key in kLaneKeys) {
      expect(_enabled(tester, key), isTrue, reason: '$key 在连上之后必须可点');
    }
  });

  testWidgets('未连接时四个按钮都是灰的', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      enterCapture: false,
      openDesktop: false,
    );

    for (final String key in kLaneKeys) {
      expect(_enabled(tester, key), isFalse, reason: '会话没连上时 $key 不许可点');
    }
    expect(find.text('连上之后才能看远程桌面'), findsOneWidget);
    expect(find.text('未连接 · 连上之后才能看远程桌面'), findsNothing);
    expectNoKey('sessionDesktopOffConnected');
  });

  testWidgets('点远程桌面：画面与输入层出现；再点：一起消失', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      enterCapture: false,
      openDesktop: false,
    );

    await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
    await tester.pump();

    expectKey('sessionTexture');
    expectKey('sessionVideoSurface');
    expectNoKey('sessionDesktopOff');

    await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
    await tester.pump();

    expectNoKey('sessionTexture');
    expectNoKey('sessionVideoSurface');
    expectKey('sessionDesktopOff');
  });

  testWidgets('关掉远程桌面后按键不再转发（键鼠转发跟随 lane）', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      pumps: 2,
    );
    // 夹具已经点过画面进入捕获态。
    await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(events.where((DesktopInputEvent e) => e.kind == desktopInputKey), isNotEmpty,
        reason: '前提：捕获态下按键确实会转发（否则下面的空集说明不了任何事）');

    await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
    await tester.pump();
    await tester.pump();
    events.clear();

    await tester.sendKeyEvent(LogicalKeyboardKey.keyB);
    await tester.pump();
    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputKey),
      isEmpty,
      reason: '远程桌面关了还往远端发按键，用户以为已经不看对面了',
    );
    expect(
      find.byKey(const Key('sessionVideoSurface')),
      findsNothing,
      reason: '输入层不许留着：它的存在就意味着点击会转发',
    );
  });

  testWidgets('声音 / 静音：点击给出明确失败原因，不静默也不假装能用', (WidgetTester tester) async {
    final MediaLanes lanes = MediaLanes();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      media: lanes,
      enterCapture: false,
      openDesktop: false,
    );

    await tester.tap(find.byKey(const Key('sessionLaneAudio')));
    await tester.pump();
    await tester.tap(find.byKey(const Key('sessionLaneMute')));
    await tester.pump();

    expect(lanes.statusOf(MediaLane.audio).phase, MediaLanePhase.failed);
    expect(lanes.statusOf(MediaLane.mute).phase, MediaLanePhase.failed);
    expect(lanes.statusOf(MediaLane.audio).reason, kMediaLanePendingReason);
    expect(
      find.byTooltip(kMediaLanePendingReason),
      findsNWidgets(2),
      reason: '两道都没实现：按钮气泡都必须说出同一句明确原因',
    );
    expect(find.byKey(const Key('sessionLaneErrorDot')), findsNWidgets(2));
    expect(lanes.statusOf(MediaLane.desktop).isOff, isTrue, reason: '点声音不该顺手打开画面');
  });
}
