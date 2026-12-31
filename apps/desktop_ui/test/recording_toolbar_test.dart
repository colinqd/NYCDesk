import 'dart:io' show Platform;

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

import 'support/expect_keys.dart';
import 'support/recording_fakes.dart';
import 'support/session_page.dart';

Icon _recordIcon(WidgetTester tester) => tester.widget<Icon>(
      find
          .descendant(
            of: find.byKey(const Key('sessionToolbarRecord')),
            matching: find.byType(Icon),
          )
          .first,
    );

IconButton _recordButton(WidgetTester tester) =>
    tester.widget<IconButton>(find.byKey(const Key('sessionToolbarRecord')));

Future<void> _drainSnackBars(WidgetTester tester) async {
  await tester.pump(const Duration(seconds: 5));
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('没有录像通道时不显示录制按钮', (WidgetTester tester) async {
    await pumpSessionUiPage(tester, openDesktop: true);
    expectNoKey('sessionToolbarRecord');
  });

  testWidgets('老 DLL 不支持录像导出时不显示录制按钮', (WidgetTester tester) async {
    final FakeRecordingChannel channel =
        FakeRecordingChannel(recordingSupported: false);
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );
    expectNoKey('sessionToolbarRecord');
  });

  testWidgets('已连接且远程桌面画面开着：录制按钮可点，空闲图标/提示正确',
      (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );

    expectKey('sessionToolbarRecord');
    expect(_recordButton(tester).onPressed, isNotNull);
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record);
    expect(_recordIcon(tester).color, Colors.white70);
    expect(find.byTooltip('录制远程桌面画面'), findsOneWidget);
  });

  testWidgets('会话未连接时录制按钮灰掉不可点', (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      session: sessionSummaryForTests(running: false),
      recordingChannel: channel,
    );

    expectKey('sessionToolbarRecord');
    expect(_recordButton(tester).onPressed, isNull);
    expect(_recordIcon(tester).color, Colors.white38);
    expect(find.byTooltip('录制远程桌面画面'), findsOneWidget);
  });

  testWidgets('原生报告会话不可录（available=0）时按钮灰掉不可点', (WidgetTester tester) async {
    final FakeRecordingChannel channel =
        FakeRecordingChannel(recordingAvailable: false);
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );

    expectKey('sessionToolbarRecord');
    expect(_recordButton(tester).onPressed, isNull);
    expect(_recordIcon(tester).color, Colors.white38);
  });

  testWidgets('远程桌面画面关着时录制按钮灰掉不可点（没有压缩帧可录）',
      (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: false,
    );

    expectKey('sessionToolbarRecord');
    expect(_recordButton(tester).onPressed, isNull);
    expect(_recordIcon(tester).color, Colors.white38);
  });

  testWidgets('点击开始→录制中红色停止方块→再点停止→封装中禁用→完成提示已保存并恢复图标',
      (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );

    await tester.tap(find.byKey(const Key('sessionToolbarRecord')));
    await tester.pump();
    expect(channel.startKinds, <RecordingKind>[RecordingKind.desktop]);
    expect(
      channel.startDirectories.single,
      endsWith('${Platform.pathSeparator}Videos${Platform.pathSeparator}NYCDesk'),
      reason: '默认落盘 ~/Videos/NYCDesk（Win/Linux 同规则）',
    );
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record,
        reason: '只入队：native 回事件之前不许乐观画成录制中');

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateWaitingKeyframe);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.stop);
    expect(_recordIcon(tester).color, kDanger, reason: '录制中 = 红色停止方块');
    expect(find.byTooltip('停止录制远程桌面画面'), findsOneWidget);

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateRecording, frames: 5, bytes: 2048, durationMs: 300);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.stop);
    expect(_recordIcon(tester).color, kDanger);
    expect(find.byTooltip('停止录制远程桌面画面'), findsOneWidget);

    await tester.tap(find.byKey(const Key('sessionToolbarRecord')));
    await tester.pump();
    expect(channel.stopKinds, <RecordingKind>[RecordingKind.desktop]);

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateFinalizing);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record,
        reason: '封装中图标恢复原样');
    expect(_recordButton(tester).onPressed, isNull, reason: '封装中不可再点');
    expect(find.byTooltip('正在保存…'), findsOneWidget);

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateIdle, path: 'C:/v/NYCDesk-screen-1.mp4');
    await tester.pump();
    await tester.pump();
    expect(find.text('已保存：C:/v/NYCDesk-screen-1.mp4'), findsOneWidget);
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record);
    expect(_recordIcon(tester).color, Colors.white70);
    expect(_recordButton(tester).onPressed, isNotNull);
    expect(find.byTooltip('录制远程桌面画面'), findsOneWidget);
    await _drainSnackBars(tester);
  });

  testWidgets('等关键帧失败：SnackBar 显示原因，按钮恢复可重试', (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );

    await tester.tap(find.byKey(const Key('sessionToolbarRecord')));
    await tester.pump();
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateWaitingKeyframe);
    await tester.pump();
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateFailed, message: '未等到关键帧：请确认画面正在推流');
    await tester.pump();
    await tester.pump();

    expect(find.text('未等到关键帧：请确认画面正在推流'), findsOneWidget);
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record);
    expect(_recordButton(tester).onPressed, isNotNull);
    expect(find.byTooltip('录制远程桌面画面'), findsOneWidget);
    await _drainSnackBars(tester);
  });

  testWidgets('native 拒绝开始（目录不可写）：提示保存失败，状态保持空闲',
      (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel()
      ..startResult = nycdeskErrIo;
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );

    await tester.tap(find.byKey(const Key('sessionToolbarRecord')));
    await tester.pump();
    await tester.pump();
    expect(find.text('保存失败：无法创建或写入录像目录'), findsOneWidget);
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record);
    expect(_recordButton(tester).onPressed, isNotNull);
    await _drainSnackBars(tester);
  });

  testWidgets('关闭远程桌面画面会先停录制，之后按钮因画面关着而禁用',
      (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );

    await tester.tap(find.byKey(const Key('sessionToolbarRecord')));
    await tester.pump();
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateRecording);
    await tester.pump();

    await tester.tap(find.byKey(const Key('sessionLaneDesktop')));
    await tester.pump();
    expect(channel.stopKinds, <RecordingKind>[RecordingKind.desktop],
        reason: '关画面前先停录制：让已录部分封装收尾');

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateIdle, path: 'C:/v/NYCDesk-screen-2.mp4');
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record);
    expect(_recordButton(tester).onPressed, isNull,
        reason: '画面关着没有压缩帧可录，按钮回到灰色');
    await _drainSnackBars(tester);
  });

  testWidgets('录制中会话断开（running→false）：图标复位为空闲，不弹已保存提示',
      (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );

    await tester.tap(find.byKey(const Key('sessionToolbarRecord')));
    await tester.pump();
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateRecording, frames: 3, bytes: 1024, durationMs: 120);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.stop);
    expect(_recordIcon(tester).color, kDanger);

    // 会话意外断掉：页面随 running 由 true 翻成 false 重建，不依赖 native 重置事件。
    await pumpSessionUiPage(
      tester,
      session: sessionSummaryForTests(running: false),
      recordingChannel: channel,
    );
    await tester.pump();

    expect(_recordIcon(tester).icon, Icons.fiber_manual_record,
        reason: '断开后必须兜底回空闲图标，不能停在红色停止方块');
    expect(_recordIcon(tester).color, Colors.white38);
    expect(_recordButton(tester).onPressed, isNull, reason: '会话断开后不可再点');
    expect(find.byTooltip('录制远程桌面画面'), findsOneWidget);
    expect(find.byKey(const Key('recordingNotice_desktop')), findsNothing,
        reason: '断开不是保存完成：不许误弹已保存提示');
    expect(channel.stopKinds, isEmpty,
        reason: 'onSessionEnded 只复位界面，不额外发 record_stop');
  });

  testWidgets('录制中页面销毁：dispose 先停录制，不留录制器空转',
      (WidgetTester tester) async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(channel.close);
    await pumpSessionUiPage(
      tester,
      recordingChannel: channel,
      openDesktop: true,
    );

    await tester.tap(find.byKey(const Key('sessionToolbarRecord')));
    await tester.pump();
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateRecording);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.stop);

    await tester.pumpWidget(const SizedBox.shrink());
    await tester.pump();

    expect(channel.stopKinds, <RecordingKind>[RecordingKind.desktop],
        reason: '页面销毁时控制器 dispose 必须给还在录的一路发 recordStop');
  });
}
