// COL-254：会话工具栏的两路开关（摄像头 / 远程桌面）。
//
// 每条都在守用户原始要求里的一句话：
//   * 连接只连接，不主动打开桌面画面；
//   * 连上之前两个按钮是灰的，连上之后才可点；
//   * 远程桌面一关，画面与键鼠转发一起停（不是"看起来停了"）；
//   * 声音/静音的唯一入口在控制面板（D-03：工具栏不再画「本版暂未实现」的假入口）。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

import 'support/audio_fakes.dart';
import 'support/expect_keys.dart';
import 'support/session_page.dart';

const List<String> kLaneKeys = <String>[
  'sessionLaneCamera',
  'sessionLaneDesktop',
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

  testWidgets('连接后：默认不挂画面，两个按钮可点，空态卡说清下一步', (WidgetTester tester) async {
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

  testWidgets('未连接时两个按钮都是灰的', (WidgetTester tester) async {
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
    expectKey('sessionDesktopOff');
    // 输入层不再跟着消失（NYCD-433 任务 B）：黑背板就是盲控面，
    // 「点击会转发」在画面关着时依然是事实，不是 bug。
    expectKey('sessionVideoSurface');
  });

  testWidgets('关掉远程桌面后按键照常转发（输入不跟随画面，NYCD-433 任务 B）', (
    WidgetTester tester,
  ) async {
    final FakeVideoControlChannel video = FakeVideoControlChannel();
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      videoChannel: video,
      pumps: 2,
    );
    // 夹具已经点过画面进入捕获态。
    await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(events.where((DesktopInputEvent e) => e.kind == desktopInputKey), isNotEmpty,
        reason: '前提：捕获态下按键确实会转发（否则下面的非空集说明不了任何事）');

    // 老语义（输入跟随 lane）在 2026-12-27 被任务 B 推翻：用户要的就是
    // 「不开远程画面的前提下还能控制/传文件」。lane off 走 video_enable off，
    // 键鼠与捕获态原样保留。
    await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
    await tester.pump();
    expect(video.disables, 2,
        reason: '关 lane 的真实动作是把开关走上通道（第一次是挂载时的初始同步 off，'
            '这次是用户关 —— 443 medium 1：默认 lane off 也是路径）');
    events.clear();

    await tester.sendKeyEvent(LogicalKeyboardKey.keyB);
    await tester.pump();
    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputKey),
      isNotEmpty,
      reason: '关画面不停键鼠：输入是会话的常驻能力（用户 12-10 默认开启原则）',
    );
    expect(
      find.byKey(const Key('sessionVideoSurface')),
      findsOneWidget,
      reason: '输入层常驻：黑背板就是盲控面',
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

    testWidgets('未连接时两路都是灰的（灰=不可用，不是"关着"）',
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
      lanes.begin(MediaLane.camera);
      lanes.fail(MediaLane.camera, '被控端没有摄像头');
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(),
        media: lanes,
        enterCapture: false,
        openDesktop: false,
      );

      // 必须**钉住主题的错误色**，不能只写"不是绿/不是白"：把实现改成白 38 时
      // 那两条 isNot 照样绿，而白 38 在这套语言里读作"不可用"，看不出这一路是失败了
      // （人审 NYCD-306 ④ 用变异实验证明过这一点）。
      final Icon icon = iconOf(tester, 'sessionLaneCamera');
      final BuildContext context = tester.element(find.byKey(const Key('sessionLaneCamera')));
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

  testWidgets('声音/静音真入口搬进工具条；工具条不画假的 lane 按钮',
      (WidgetTester tester) async {
    final MediaLanes lanes = MediaLanes();
    final FakeAudioChannel audio = FakeAudioChannel();
    final FakeHostAudioChannel hostAudio = FakeHostAudioChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      media: lanes,
      audioChannel: audio,
      hostAudioChannel: hostAudio,
      enterCapture: false,
      openDesktop: false,
    );

    expectNoKey('sessionLaneAudio');
    expectNoKey('sessionLaneMute');
    expectKey('sessionLaneCamera');
    expectKey('sessionLaneDesktop');
    // D2（NYCD-433 批 1，Captain 2026-12-27 拍板）：真入口搬进常驻工具条——
    // 搬家不是消失，判据跟着走。
    expectKey('sessionToolbarMic');
    expectKey('sessionToolbarMute');
    // 一套真相（D-03 不变，家搬了）：面板不再留第二枚动作按钮。
    expectNoKey('controlPanelAudio');
    expectNoKey('controlPanelHostAudio');
  });

  // 任务 B（NYCD-433）的验收项：关画面 ≠ 停输入。lane off 的真实动作是
  // video_enable off（被控端停采停编停发），本端的捕获态与键鼠转发照旧。
  testWidgets('关画面不停键鼠：lane off 发 video_enable off，键照发、捕获不退', (
    WidgetTester tester,
  ) async {
    final FakeVideoControlChannel video = FakeVideoControlChannel();
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      videoChannel: video,
      pumps: 2,
    );
    // 前置：lane 打开时已发过一次 on（幂等请求，被控端本来就开着）。
    expect(video.enables, 1, reason: 'lane on 必须真的把开关走上通道（有判据的入口）');

    await enterInputCapture(tester, events: events);
    expectKey('sessionCaptureBadge');

    // 用户点「远程桌面」关画面。
    await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
    await tester.pump();

    expect(video.disables, 2,
        reason: '关 lane = video_enable off（被控端停采停编停发）；'
            '另一次是挂载时的初始同步 off（443 medium 1）');
    expect(find.byKey(const Key('sessionDesktopOff')), findsOneWidget);

    // 负对照：画面没了，键盘照发（捕获态没退）——这正是「不开画面也能控制」。
    events.clear();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(
      events.where((DesktopInputEvent event) => event.kind == desktopInputKey),
      isNotEmpty,
      reason: '关画面之后物理键必须仍然外发（键鼠不归画面开关管）',
    );
    // 捕获态没有被连带退掉（批 1 之前这条路径会退捕获+解锁）。
    expectKey('sessionCaptureBadge');
  });

  // 443 medium 1（任务 B 补判据）：默认 lane off 也是路径 —— 会话已在跑、用户没点
  // 「远程桌面」时，被控端必须从第一拍就停（连接即发 video_enable off），而不是等
  // 用户先开再关。detail 一起验（443 ⑨）：宿主日志靠它区分是谁关的画面。
  testWidgets('初始 lane off：会话建立即发 video_enable off（含来源标记）', (
    WidgetTester tester,
  ) async {
    final FakeVideoControlChannel video = FakeVideoControlChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      videoChannel: video,
      openDesktop: false,
    );
    expect(video.enables, 0, reason: '没点过开关，不该有 on');
    expect(video.disables, 1, reason: '连接即按当前 lane 状态同步一次 off（443 medium 1）');
    expect(video.lastDetail, 'session start lane off',
        reason: 'detail 进宿主日志，排障时区分是谁关的画面');
  });

  // 老 DLL（没有 video_enable 导出）：开关退回纯本地行为，不能崩、不能卡开关。
  testWidgets('没有画面开关通道时：lane 照常开关（本地行为退回）', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
      openDesktop: false,
    );
    await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
    await tester.pump();
    expect(find.byKey(const Key('sessionDesktopOff')), findsNothing,
        reason: '没有通道时 lane 仍是本地开关（退回批 1 之前的行为）');
    await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
    await tester.pump();
    expect(find.byKey(const Key('sessionDesktopOff')), findsOneWidget);
  });
}
