// 声音与静音：控制器语义 + 面板上的两个按钮（v1.22 / schema_rev 29，COL-255）。
//
// 这一份守的是本功能最坏的一种错法：**界面说静音了，房间里还在响**。
//   * 静音按钮不做乐观置位：点了之后状态不变，等 host_audio_state 回来才变；
//   * 被控端不支持时按钮**保持可点**，并明确写出"被控端不支持"；
//   * 声音失败的原因按错误码给出下一步动作（插设备 / 关占用者），并带上 errors.toml 原文。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/media/audio_player_win.dart';
import 'package:nycdesk_desktop_ui/src/session/control_panel.dart';

import 'support/audio_fakes.dart';
import 'support/session_page.dart';
import 'support/session_summary.dart';
import 'support/window.dart';

Future<void> pumpPanel(
  WidgetTester tester, {
  AudioController? audio,
  HostAudioController? hostAudio,
}) async {
  useFixedWindow(tester, const Size(1000, 700));
  await tester.pumpWidget(
    MaterialApp(
      home: Scaffold(
        body: SizedBox(
          width: 1000,
          height: 700,
          child: Stack(
            children: <Widget>[
              ControlPanel(
                layout: const ControlPanelLayout(),
                onLayoutChanged: (_) {},
                session: kSession,
                audio: audio,
                hostAudio: hostAudio,
              ),
            ],
          ),
        ),
      ),
    ),
  );
  await tester.pump();
}

void main() {
  test('静音控制器从留存快照起步：早到的那条 host_audio_state 不许丢', () async {
    // 被控端在会话建立时就推一条 seq=0 的真实状态，它可能早于控制器创建（广播流不重放）。
    // 丢掉它的后果很具体：界面显示"还没收到"，用户第一次点按钮发的是「静音」——
    // 对一台本来就静音的被控端来说，那正是最坏的一次猜测。
    final FakeHostAudioChannel channel = FakeHostAudioChannel(
      retained: const HostAudioStatusSnapshot(haveState: true, ok: true, muted: true),
    );
    final HostAudioController controller = HostAudioController(channel: channel);
    addTearDown(controller.dispose);

    expect(controller.haveState, isTrue);
    expect(controller.muted, isTrue);
    expect(controller.actionLabel, '取消被控端静音');

    // 留存快照是不支持时的形态：按钮保持可点、文案写清为什么现在点了没用。
    final FakeHostAudioChannel unsupported = FakeHostAudioChannel(
      retained: const HostAudioStatusSnapshot(
        haveState: true,
        ok: false,
        muted: false,
        errorCode: nycdeskHostAudioErrUnsupported,
      ),
    );
    final HostAudioController blocked = HostAudioController(channel: unsupported);
    addTearDown(blocked.dispose);
    expect(blocked.unsupported, isTrue);
    expect(blocked.actionLabel, '被控端不支持');
  });

  test('host mute 不做乐观置位：点了之后状态不变，等回包', () async {
    final FakeHostAudioChannel channel = FakeHostAudioChannel();
    final HostAudioController controller = HostAudioController(channel: channel);
    addTearDown(controller.dispose);

    // 先让被控端报一次"未静音"。
    channel.emitMute(haveState: true, ok: true, muted: false);
    await Future<void>.delayed(Duration.zero);
    expect(controller.haveState, isTrue);
    expect(controller.muted, isFalse);

    await controller.toggle();
    // ★ 请求已发出，但状态**没有**乐观变成 true。
    expect(channel.requests, 1);
    expect(channel.lastMuted, isTrue);
    expect(controller.muted, isFalse);
    expect(controller.pending, isTrue);

    // 被控端回"静音成功"才变。
    channel.emitMute(haveState: true, ok: true, muted: true);
    await Future<void>.delayed(Duration.zero);
    expect(controller.muted, isTrue);
    expect(controller.pending, isFalse);
  });

  test('host mute 对端不回话：超时后复位 pending 并允许再点（D-11）', () async {
    final FakeHostAudioChannel channel = FakeHostAudioChannel();
    final HostAudioController controller = HostAudioController(
      channel: channel,
      pendingTimeout: const Duration(milliseconds: 20),
    );
    addTearDown(controller.dispose);

    await controller.toggle();
    expect(controller.pending, isTrue);
    await Future<void>.delayed(const Duration(milliseconds: 40));
    expect(controller.pending, isFalse);
    expect(controller.message, contains('没有回应'));
    expect(controller.actionLabel, isNot('等待被控端…'));

    await controller.toggle();
    expect(channel.requests, 2, reason: '超时复位后必须能再点一次');
  });

  test('host mute 不支持时按钮保持可点，文案说清"被控端不支持"', () async {
    final FakeHostAudioChannel channel = FakeHostAudioChannel();
    final HostAudioController controller = HostAudioController(channel: channel);
    addTearDown(controller.dispose);

    channel.emitMute(
      haveState: true,
      ok: false,
      muted: false,
      errorCode: nycdeskHostAudioErrUnsupported,
      message: 'this host build has no speaker-mute backend',
    );
    await Future<void>.delayed(Duration.zero);

    expect(controller.unsupported, isTrue);
    expect(controller.available, isTrue);
    expect(controller.actionLabel, contains('被控端不支持'));
    expect(controller.statusText, contains('被控端不支持'));
    expect(controller.message, contains('重试无用'));
    // 错误码原文（errors.toml）也要在里面：运维能按它搜到同一句。
    expect(controller.message, contains('Linux'));
  });

  test('声音 denied 的原因带上 errors.toml 的原文', () async {
    final FakeAudioChannel channel = FakeAudioChannel();
    final AudioController controller = AudioController(channel: channel);
    addTearDown(controller.dispose);

    channel.emitState(nycdeskAudioStateDenied, errorCode: nycdeskAudioErrDenied);
    await Future<void>.delayed(Duration.zero);

    expect(controller.state, AudioState.denied);
    expect(controller.message, contains('被控端没有允许使用音频'));
    expect(controller.message, isNot(contains('被控端没有允许使用麦克风')));
    expect(controller.message, contains('--allow-audio'));
  });

  test('声音 no_device 与 busy 给出不同的下一步动作', () async {
    final FakeAudioChannel channel = FakeAudioChannel();
    final AudioController controller = AudioController(channel: channel);
    addTearDown(controller.dispose);

    channel.emitState(nycdeskAudioStateError, errorCode: nycdeskAudioErrNoDevice);
    await Future<void>.delayed(Duration.zero);
    final String noDevice = controller.message ?? '';
    expect(noDevice, contains('播放设备'));

    channel.emitState(nycdeskAudioStateError, errorCode: nycdeskAudioErrBusy);
    await Future<void>.delayed(Duration.zero);
    final String busy = controller.message ?? '';
    expect(busy, contains('独占'));
    expect(busy, isNot(noDevice));
  });

  test('CAPABILITY_UNSUPPORTED 文案中性：不把被控端旧说成本机不支持', () {
    final String text = audioErrorText(
      nycdeskAudioErrUnsupported,
      '被控端没有可用的扬声器端点（可能没有扬声器，或版本过旧不支持扬声器转发）',
    );
    expect(text, contains('当前环境不支持这个音频功能'));
    expect(text, isNot(contains('本版本不支持在本机播放声音')));
    expect(text, contains('被控端没有可用的扬声器端点'));
  });

  testWidgets('工具条静音入口：点一下只进入等待，回包后才改状态', (WidgetTester tester) async {
    final FakeHostAudioChannel channel = FakeHostAudioChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      hostAudioChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    // 控制器随页面创建，进页面后才订阅；广播流的事件要 idle 冲一次微任务才落
    // （只 pump 不 flush，状态会停在「还没收到」）。
    channel.emitMute(haveState: true, ok: true, muted: false);
    await tester.idle();
    await tester.pump();
    await openSessionMore(tester);

    expect(find.byKey(const Key('controlPanelHostAudioStatus')), findsOneWidget);
    expect(find.text('被控端扬声器未静音'), findsOneWidget);

    await tester.tap(find.byKey(const Key('sessionToolbarMute')));
    await tester.pump();
    expect(channel.requests, 1);
    // 等待中：状态行仍然是"未静音"（不回显请求），入口提示写"等待被控端…"。
    expect(find.text('被控端扬声器未静音'), findsOneWidget);
    final HostAudioController controller = tester
        .widget<ListenableBuilder>(
          find.ancestor(
            of: find.byKey(const Key('sessionToolbarMute')),
            matching: find.byType(ListenableBuilder),
          ).first,
        )
        .listenable as HostAudioController;
    expect(
      controller.actionLabel,
      '等待被控端…',
      reason: '等待期提示挂在工具条气泡上（D-11：等待不回显成状态）',
    );

    // 回包同样 idle 冲一次微任务再 pump（与上面的留存事件同一条纪律，
    // 不赌 pump 恰好把它 flush 了）。
    channel.emitMute(haveState: true, ok: true, muted: true);
    await tester.idle();
    await tester.pump();
    expect(find.text('被控端扬声器已静音'), findsOneWidget);
  });

  testWidgets('工具条声音入口：没有播放能力时置灰，面板读数说清为什么', (WidgetTester tester) async {
    final FakeAudioChannel channel =
        FakeAudioChannel(audioSupported: false, audioAvailable: false);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      audioChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();

    final Finder button = find.byKey(const Key('sessionToolbarMic'));
    // 入口在（点不了没有惊讶），灰 = 没能力；为什么，读数在面板里写着。
    expect(button, findsOneWidget);
    final Icon icon = tester.widget<Icon>(
      find.descendant(of: button, matching: find.byType(Icon)).first,
    );
    expect(icon.color, Colors.white38, reason: '没能力 = 灰（工具条状态语言）');
    await openSessionMore(tester);
    expect(find.text('本版本不支持在本机播放声音'), findsOneWidget);
  });
}
