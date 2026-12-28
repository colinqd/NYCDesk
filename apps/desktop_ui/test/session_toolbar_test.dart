import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

import 'support/audio_fakes.dart';
import 'support/expect_keys.dart';
import 'support/session_page.dart';

/// 常驻工具条（NYCD-433 批 1 · D2）：会话动作收进底部中央的单排工具条。
///
/// 提案 P3/D2：断开原本在滚动列里（要滚动才够到），声音/静音的真入口埋在面板
/// 深处——「入口深」是主诉。工具条常驻画面底部中央，收编**已存在**的能力：
/// 不新增能力，只挪入口；每个能力仍然只有一个入口、一套真相（D-03 不变，家搬了）。
void main() {
  testWidgets('工具条常驻底部中央：不悬停也可见，水平居中', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      pumps: 2,
    );
    final Size page = tester.getSize(find.byKey(const Key('sessionShellPage')));
    final Rect toolbar = tester.getRect(find.byKey(const Key('sessionToolbar')));
    expect(
      (toolbar.left + toolbar.width / 2) - page.width / 2,
      closeTo(0, 2),
      reason: 'D2：工具条水平居中（底部中央常驻形态），不再挂在右上角',
    );
    expect(
      page.height - toolbar.bottom,
      closeTo(12, 2),
      reason: 'D2：工具条贴底常驻，不依赖悬停/滚动',
    );
  });

  testWidgets('断开入口在工具条里：红色填充主入口，点击真的断开', (WidgetTester tester) async {
    int disconnects = 0;
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      onDisconnect: () => disconnects++,
      pumps: 2,
    );
    final Finder button = find.byKey(const Key('sessionDisconnectButton'));
    expect(
      find.descendant(of: find.byKey(const Key('sessionToolbar')), matching: button),
      findsOneWidget,
      reason: '断开收进工具条（P3：短窗口不用滚动、不用找面板就能停）',
    );
    final FilledButton widget = tester.widget<FilledButton>(button);
    expect(
      widget.style?.backgroundColor?.resolve(<WidgetState>{}),
      kDanger,
      reason: '红=停止：与被控端的红色「断开被控」同一语义',
    );
    await tester.tap(button);
    await tester.pump();
    expect(disconnects, 1, reason: '唯一入口必须真的能断开');
  });

  testWidgets('听麦克风入口：点了真的发起采集，再点关闭', (WidgetTester tester) async {
    final FakeAudioChannel audio = FakeAudioChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      audioChannel: audio,
      enterCapture: false,
      openDesktop: false,
    );
    expect(audio.starts, 0, reason: '前置：没有点过就不许有请求');
    await tester.tap(find.byKey(const Key('sessionToolbarMic')));
    await tester.pump();
    expect(
      audio.starts,
      1,
      reason: '工具条入口必须真的接到采集通道（有判据的入口才许上，CREW 纪律）',
    );
    await tester.tap(find.byKey(const Key('sessionToolbarMic')));
    await tester.pump();
    expect(audio.stops, 1, reason: '同一个入口再点一次是关闭，不是第二个按钮');
  });

  testWidgets('外放静音入口：点了真的发静音指令', (WidgetTester tester) async {
    final FakeHostAudioChannel hostAudio = FakeHostAudioChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      hostAudioChannel: hostAudio,
      enterCapture: false,
      openDesktop: false,
    );
    expect(hostAudio.requests, 0, reason: '前置：没有点过就不许有请求');
    await tester.tap(find.byKey(const Key('sessionToolbarMute')));
    await tester.pump();
    expect(
      hostAudio.requests,
      1,
      reason: '工具条入口必须真的接到静音通道（有判据的入口才许上）',
    );
  });

  testWidgets('输入法开关在工具条：开=绿，再点回灰', (WidgetTester tester) async {
    // 真路径判据：平台通道回 ok 才翻状态（LocalImeControl.setEnabled 的承诺）。
    // 通道在测试里没有插件，替身回 true——测的是「回 ok → 状态翻 → 图标亮」。
    tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
      const MethodChannel('nycdesk/ime'),
      (MethodCall call) async =>
          call.method == 'setLocalImeEnabled' ? true : null,
    );
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      pumps: 2,
    );
    Finder iconOf(Finder button) => find
        .descendant(of: button, matching: find.byType(Icon))
        .first;
    final Finder button = find.byKey(const Key('sessionToolbarIme'));
    expect(button, findsOneWidget);
    final Icon before = tester.widget<Icon>(iconOf(button));
    expect(before.color, Colors.white70, reason: '默认关（原始按键是默认态）');
    await tester.tap(button);
    await tester.pump();
    final Icon after = tester.widget<Icon>(iconOf(button));
    expect(after.color, kSuccess, reason: '开=正在生效（绿），与工具条其它状态色同一语言');
    await tester.tap(button);
    await tester.pump();
    final Icon restored = tester.widget<Icon>(iconOf(button));
    expect(restored.color, Colors.white70);
    // Linux runner 跳过：LocalImeControl 只认 Windows 平台通道，走不到真路径。
    expectNoKey('controlPanelLocalIme');
  }, skip: !Platform.isWindows);

  testWidgets('工具条可收起：画面控制让位，断开与展开保留', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      onInput: (DesktopInputEvent event) => 0,
      pumps: 2,
    );
    await tester.tap(find.byKey(const Key('sessionToolbarCollapse')));
    await tester.pump();
    // reason: '收起 = 画面控制让位（锁定/缩放这些不常用）'
    expectNoKey('sessionZoomReset');
    expectNoKey('sessionLaneCamera');
    // reason: '收起后留一个展开把手'
    expectKey('sessionToolbarHandle');
    // reason: '断开是唯一停止入口，收起不藏它'
    expectKey('sessionDisconnectButton');
    await tester.tap(find.byKey(const Key('sessionToolbarHandle')));
    await tester.pump();
    expectNoKey('sessionToolbarHandle');
    // reason: '展开后全部入口回来'
    expectKey('sessionLaneCamera');
  });

  testWidgets('面板动作退役：声音/静音/输入法的按钮只在工具条，读数还在面板', (
    WidgetTester tester,
  ) async {
    final FakeAudioChannel audio = FakeAudioChannel();
    final FakeHostAudioChannel hostAudio = FakeHostAudioChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      audioChannel: audio,
      hostAudioChannel: hostAudio,
      enterCapture: false,
      openDesktop: false,
    );
    // reason: '一套真相：动作按钮不重复两处（D-03）'
    expectNoKey('controlPanelAudio');
    expectNoKey('controlPanelHostAudio');
    expectNoKey('controlPanelLocalIme');
    // 批 2：面板收进「更多」弹层，读数点开才出现。
    await openSessionMore(tester);
    // reason: '面板保留读数：为什么不可用、现在什么状态'
    expectKey('controlPanelAudioStatus');
  });
}
