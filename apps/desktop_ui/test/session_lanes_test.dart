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
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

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
  group('截图用 define（发布包里为空，行为与没有这段代码时一致）', () {
    test('按逗号解析，认不出的名字忽略', () {
      expect(initialLanesFromDefine(''), isEmpty);
      expect(initialLanesFromDefine('desktop'), <MediaLane>[MediaLane.desktop]);
      expect(initialLanesFromDefine('desktop, camera'),
          <MediaLane>[MediaLane.desktop, MediaLane.camera]);
      expect(initialLanesFromDefine('nope,desktop'), <MediaLane>[MediaLane.desktop]);
    });
  });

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

  // -------------------------------------------------------------------------
  // 三态语言（用户 2026-12-19：主控端会话页参照被控端统一）
  //
  // 被控端那三态的用色规则是：绿 = 正在工作、蓝 = 可以按的动作、黄 = 过程态、
  // 红 = 停止或坏了、灰 = 不可用。会话页的工具条与徽标原来一律用主题蓝表示"开着"，
  // 同一个颜色在两张页面上说两件事，用户得重新学一遍。
  // -------------------------------------------------------------------------
  group('三态语言：绿=正在工作，蓝=可以按，灰=不可用', () {
    Icon iconOf(WidgetTester tester, String key) => tester.widget<Icon>(
          find.descendant(of: find.byKey(Key(key)), matching: find.byType(Icon)),
        );

    Color containerColor(WidgetTester tester, String key) {
      final Container box = tester.widget<Container>(find.byKey(Key(key)));
      return (box.decoration! as BoxDecoration).color!;
    }

    testWidgets('远程桌面开着 = 绿；关着 = 白（可点）', (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(),
        onInput: (DesktopInputEvent event) => 0,
        enterCapture: false,
        openDesktop: false,
      );
      expect(iconOf(tester, 'sessionLaneDesktop').color, Colors.white70,
          reason: '还没打开时是"可以按"，不是"在工作"');

      await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
      await tester.pump();

      expect(iconOf(tester, 'sessionLaneDesktop').color, kSuccess,
          reason: '与页面工具栏里的"开着"必须是同一个绿');
    });

    testWidgets('未连接时四路都是灰的（灰=不可用，不是"关着"）',
        (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(running: false),
        enterCapture: false,
        openDesktop: false,
      );
      for (final String key in kLaneKeys) {
        expect(iconOf(tester, key).color, Colors.white38, reason: '$key 未连接时必须是灰的');
      }
    });

    testWidgets('一路失败时图标转红，并带失败红点', (WidgetTester tester) async {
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

      // 必须**钉住主题的错误色**，不能只写"不是绿/不是白"：把实现改成白 38 时
      // 那两条 isNot 照样绿，而白 38 在这套语言里读作"不可用"，看不出这一路是失败了
      // （人审 NYCD-306 ④ 用变异实验证明过这一点）。
      final Icon icon = iconOf(tester, 'sessionLaneAudio');
      final BuildContext context = tester.element(find.byKey(const Key('sessionLaneAudio')));
      expect(icon.color, Theme.of(context).colorScheme.error,
          reason: '失败的那一路必须是主题的错误红');
      expect(find.byKey(const Key('sessionLaneErrorDot')), findsOneWidget);
    });

    testWidgets('捕获中：键盘徽标转绿（键盘正在归远端）', (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(),
        onInput: (DesktopInputEvent event) => 0,
        pumps: 2,
      );
      expectKey('sessionCaptureBadge');
      expect(containerColor(tester, 'sessionCaptureBadge'), kSuccess);
    });

    testWidgets('未捕获：提示徽标仍是半透明黑（它不是状态灯）', (WidgetTester tester) async {
      // 画面开着但还没点进去：徽标在这一态给的是"下一步怎么做"，不是"现在是什么"。
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(),
        onInput: (DesktopInputEvent event) => 0,
        enterCapture: false,
      );
      expectKey('sessionCaptureHint');
      expect(containerColor(tester, 'sessionCaptureHint'), isNot(kSuccess));
    });

    testWidgets('「断开连接」只剩页面上这一处，且是红色填充（红=停止）',
        (WidgetTester tester) async {
      int disconnects = 0;
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(),
        enterCapture: false,
        openDesktop: false,
        onDisconnect: () => disconnects++,
      );
      // 用户 2026-12-19 04:31：可收起的面板里那枚删掉，只留页面常驻的红主入口。
      expect(find.text('断开连接'), findsOneWidget);
      final FilledButton button =
          tester.widget<FilledButton>(find.byKey(const Key('sessionDisconnectButton')));
      expect(button.style?.backgroundColor?.resolve(<WidgetState>{}), kDanger,
          reason: '红=停止：与被控端的红色「断开被控」同一语义');

      await tester.tap(find.byKey(const Key('sessionDisconnectButton')));
      await tester.pump();
      expect(disconnects, 1, reason: '唯一入口必须真的能断开');
    });

    testWidgets('纹理徽标：已注册亮绿点，待注册亮黄点', (WidgetTester tester) async {
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(textureRegistered: true),
        onInput: (DesktopInputEvent event) => 0,
        enterCapture: false,
      );
      expectKey('sessionTextureDotOk');
      expect(containerColor(tester, 'sessionTextureDotOk'), kSuccess);

      // 有 token 但引擎还没注册 = PARTIAL：徽标在，结论是"还在等"。
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(textureId: 7, textureRegistered: false),
        enterCapture: false,
      );
      expectKey('sessionTextureDotPending');
      expect(containerColor(tester, 'sessionTextureDotPending'), kWarning);
    });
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
