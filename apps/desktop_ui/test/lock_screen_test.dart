// 锁屏远端：控制器语义 + 工具条入口 + 面板读数（v1.33 / schema_rev 12/13/32，NYCD-465）。
//
// 这一份守的是本功能最坏几种错法：
//   * 请求发出就回显「已锁屏」—— 对端没锁，用户以为锁上了；
//   * 已锁屏/在途还能再点 —— 两条 ack 互相覆盖，界面状态与对端实际状态错位；
//   * 锁上后不说清「不是断线」—— 用户看到锁屏画面/黑屏，第一反应是反复重连；
//   * lock_share_state 的失败原因没送到界面 —— 画面黑着，用户不知道去被控端修服务；
//   * 宿主重启 seq 归零后新实例的 seq=1 被当成重复丢掉（NYCD-322 同款）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/native/lock_screen_ffi.dart';
import 'package:nycdesk_desktop_ui/src/session/lock_screen_controller.dart';

import 'support/lock_screen_fakes.dart';
import 'support/session_page.dart';

Finder lockKey(String key) => find.byKey(Key(key));
Finder lockText(String text) => find.textContaining(text);

void main() {
  test('锁屏控制器不做乐观置位：请求发出后等 ack 才变', () async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    final LockScreenController controller = LockScreenController(channel: channel);
    addTearDown(controller.dispose);

    expect(controller.available, isTrue);
    expect(controller.lockRequested, isFalse);
    expect(controller.canRequest, isTrue);
    expect(controller.statusText, contains('未锁屏（可请求远端锁屏）'));

    expect(await controller.confirmLock(), isTrue);
    expect(channel.requests, 1);
    expect(controller.pending, isTrue);
    expect(controller.lockRequested, isFalse, reason: 'ack 未到不许显示已锁屏');
    expect(controller.canRequest, isFalse, reason: '在途时不能再发第二条请求');
    expect(controller.statusText, contains('正在请求远端锁屏'));

    channel.emitAck(ok: true, locked: true, seq: 1);
    await Future<void>.delayed(Duration.zero);
    expect(controller.pending, isFalse);
    expect(controller.lockRequested, isTrue);
    expect(controller.haveState, isTrue);
    expect(controller.message, contains('不是断线'));
    expect(controller.statusText, contains('已锁屏'));
    expect(controller.statusText, contains('不是断线'));
    expect(controller.canRequest, isFalse, reason: '锁屏是单程动作，会话内不能再发');
  });

  test('失败 ack：保持未锁屏并带出 OS 错误码与协议错误码', () async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    final LockScreenController controller = LockScreenController(channel: channel);
    addTearDown(controller.dispose);

    expect(await controller.confirmLock(), isTrue);
    channel.emitAck(
      ok: false,
      errorCode: nycdeskLockErrFailed,
      lockError: 5,
      message: 'LockWorkStation failed',
    );
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isFalse);
    expect(controller.pending, isFalse);
    expect(controller.lockError, 5);
    expect(controller.errorCode, nycdeskLockErrFailed);
    expect(controller.message, contains('远端锁屏失败'));
    expect(controller.message, contains('系统拒绝（错误码 5）'));
    expect(controller.message, contains('LockWorkStation failed'));
    expect(controller.statusText, contains('上次请求失败'));
    expect(controller.canRequest, isTrue, reason: '失败后允许再试一次');

    expect(await controller.confirmLock(), isTrue);
    channel.emitAck(
      ok: false,
      errorCode: nycdeskLockErrUnsupported,
      message: 'host has no session-control backend',
      seq: 2,
    );
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isFalse);
    expect(controller.message, contains('远端没有实现这个功能'));
    expect(controller.message, contains('host has no session-control backend'));
  });

  test('超时：3s 没 ack 复位 pending 并允许再点', () async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    final LockScreenController controller = LockScreenController(
      channel: channel,
      pendingTimeout: const Duration(milliseconds: 20),
    );
    addTearDown(controller.dispose);

    expect(await controller.confirmLock(), isTrue);
    expect(controller.pending, isTrue);
    expect(controller.lockRequested, isFalse, reason: '超时前不回显');
    await Future<void>.delayed(const Duration(milliseconds: 40));
    expect(controller.pending, isFalse);
    expect(controller.lockRequested, isFalse);
    expect(controller.message, contains('远端没有响应锁屏请求'));
    expect(controller.canRequest, isTrue);
    expect(await controller.confirmLock(), isTrue);
    expect(channel.requests, 2, reason: '超时复位后必须能再点一次');
  });

  test('busy：FFI 说在途/已锁时复位 pending 且不置锁', () async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel()
      ..requestResult = nycdeskErrBusy;
    final LockScreenController controller = LockScreenController(channel: channel);
    addTearDown(controller.dispose);

    expect(await controller.confirmLock(), isFalse);
    expect(controller.pending, isFalse);
    expect(controller.lockRequested, isFalse);
    expect(controller.message, contains('远端已锁屏或锁屏请求在途'));
    expect(controller.canRequest, isTrue, reason: '本地没进在途态，允许重试');
  });

  test('lock_state 按不重复 seq 去重（宿主重启归零后 seq=1 仍被接受）', () async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    final LockScreenController controller = LockScreenController(channel: channel);
    addTearDown(controller.dispose);
    int notifications = 0;
    controller.addListener(() => notifications += 1);

    channel.emitLockState(locked: true, seq: 1);
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isTrue);
    expect(controller.peerLocked, isTrue);
    expect(controller.message, contains('不是断线'));
    expect(controller.statusText, contains('已锁屏'));
    expect(notifications, 1);

    channel.emitLockState(locked: true, seq: 1);
    await Future<void>.delayed(Duration.zero);
    expect(notifications, 1, reason: '同 seq 重复推送不能重复刷新');

    channel.emitLockState(locked: false, seq: 2);
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isFalse);
    expect(controller.peerLocked, isFalse);
    expect(controller.message, contains('远端已在本机解锁，控制已恢复'));
    expect(controller.canRequest, isTrue);
    expect(notifications, 2);

    // 宿主重启：新实例 seq 从 1 重新开始，必须被接受（不能比大小）。
    channel.emitLockState(locked: true, seq: 1);
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isTrue);
    expect(controller.peerLocked, isTrue);

    // 同一实例的旧 seq（1）再来一次不同值：不能把已锁状态倒回解锁。
    channel.emitLockState(locked: false, seq: 1);
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isTrue);
    expect(controller.peerLocked, isTrue);
  });

  test('lock_share_state：四种失败原因四种说法，恢复/旧 seq/Stopped 各有处理', () async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    final LockScreenController controller = LockScreenController(channel: channel);
    addTearDown(controller.dispose);

    final List<String> messages = <String>[];
    int seq = 0;
    for (final int reason in <int>[
      nycdeskLockShareReasonServiceUnavailable,
      nycdeskLockShareReasonServiceBusy,
      nycdeskLockShareReasonServiceTooOld,
      nycdeskLockShareReasonLocal,
    ]) {
      seq += 1;
      channel.emitLockShareState(
        state: nycdeskLockShareFailed,
        reason: reason,
        message: reason == nycdeskLockShareReasonLocal ? 'spawn failed' : '',
        seq: seq,
      );
      await Future<void>.delayed(Duration.zero);
      expect(controller.message, contains('锁屏画面共享没起来'));
      expect(controller.warning, isTrue);
      messages.add(controller.message!);
    }
    expect(messages.toSet().length, 4, reason: '四种原因不能显示同一句');
    expect(messages[0], contains('远程解锁服务没运行'));
    expect(messages[0], contains('本机解锁'));
    expect(messages[1], contains('正忙'));
    expect(messages[2], contains('过旧'));
    expect(messages[3], contains('spawn failed'));

    channel.emitLockShareState(state: nycdeskLockShareSharing, seq: 5);
    await Future<void>.delayed(Duration.zero);
    expect(controller.message, contains('锁屏画面共享已建立'));
    expect(controller.warning, isFalse);

    channel.emitLockShareState(
      state: nycdeskLockShareFailed,
      reason: nycdeskLockShareReasonServiceBusy,
      seq: 4,
    );
    await Future<void>.delayed(Duration.zero);
    expect(controller.message, contains('锁屏画面共享已建立'), reason: '旧 seq 不能把状态倒回去');

    channel.emitLockShareState(state: nycdeskLockShareStopped, seq: 6);
    await Future<void>.delayed(Duration.zero);
    expect(controller.message, contains('锁屏画面共享已建立'), reason: 'Stopped 不另起一句话');
  });

  test('新会话重置：seq 水位与已锁状态清空，新宿主 seq=1 生效', () async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    final LockScreenController controller = LockScreenController(channel: channel);
    addTearDown(controller.dispose);

    channel.emitLockState(locked: true, seq: 5);
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isTrue);
    expect(controller.peerLocked, isTrue);

    channel.emitReset();
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isFalse);
    expect(controller.peerLocked, isNull);
    expect(controller.haveState, isFalse);
    expect(controller.message, isNull);
    expect(controller.canRequest, isTrue);

    channel.emitLockState(locked: true, seq: 1);
    await Future<void>.delayed(Duration.zero);
    expect(controller.lockRequested, isTrue, reason: '新实例 seq=1 必须被接受');
    expect(controller.peerLocked, isTrue);
  });

  test('留存快照：早到的 ack/推送不丢', () {
    final FakeLockScreenChannel channel = FakeLockScreenChannel(
      retained: const LockScreenStatusSnapshot(
        haveState: true,
        ok: true,
        locked: true,
        seq: 1,
        haveLockState: true,
        lockStateSeq: 1,
      ),
    );
    final LockScreenController controller = LockScreenController(channel: channel);
    addTearDown(controller.dispose);
    expect(controller.lockRequested, isTrue);
    expect(controller.peerLocked, isTrue);
    expect(controller.haveState, isTrue);
  });

  test('会话未建立：confirmLock 直接拒绝，不发请求', () async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel(lockScreenAvailable: false);
    final LockScreenController controller = LockScreenController(channel: channel);
    addTearDown(controller.dispose);
    expect(controller.available, isFalse);
    expect(controller.canRequest, isFalse);
    expect(controller.statusText, contains('会话未建立'));
    expect(await controller.confirmLock(), isFalse);
    expect(channel.requests, 0);
  });

  testWidgets('工具条锁屏入口：点一下弹二次确认，确认后才发请求；ack 后显示已锁屏（不是断线）',
      (WidgetTester tester) async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      lockScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);

    expect(lockKey('controlPanelRemoteControl'), findsOneWidget);
    expect(lockKey('controlPanelLockScreenStatus'), findsOneWidget);
    expect(lockText('未锁屏（可请求远端锁屏）'), findsOneWidget);
    expect(lockKey('sessionToolbarLockLabel'), findsNothing);

    await tester.tap(lockKey('sessionToolbarLock'));
    await tester.pump();
    expect(lockKey('lockScreenConfirmDialog'), findsOneWidget);
    expect(lockText('锁屏远端？'), findsOneWidget);
    expect(lockText('这不是断线'), findsOneWidget);
    expect(channel.requests, 0, reason: '确认之前不许发请求');

    await tester.tap(lockKey('lockScreenConfirmOk'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(channel.requests, 1);
    expect(lockKey('lockScreenConfirmDialog'), findsNothing);
    expect(
      tester.widget<Text>(lockKey('controlPanelLockScreenStatus')).data,
      '正在请求远端锁屏…',
    );
    expect(lockKey('sessionToolbarLockLabel'), findsNothing, reason: 'ack 未到不显示已锁屏');

    channel.emitAck(ok: true, locked: true, seq: 1);
    await tester.idle();
    await tester.pump();
    expect(lockKey('sessionToolbarLockLabel'), findsOneWidget);
    expect(
      tester.widget<Text>(lockKey('sessionToolbarLockLabel')).data,
      '已锁屏（不是断线）',
    );
    expect(
      tester.widget<Text>(lockKey('controlPanelLockScreenStatus')).data,
      contains('不是断线'),
    );
    expect(
      tester.widget<Text>(lockKey('controlPanelLockScreenMessage')).data,
      contains('已请求远端锁屏'),
    );

    await tester.tap(lockKey('sessionToolbarLock'));
    await tester.pump();
    expect(lockKey('lockScreenConfirmDialog'), findsNothing, reason: '已锁屏后按钮置灰');
    expect(channel.requests, 1);
  });

  testWidgets('取消二次确认不发请求', (WidgetTester tester) async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      lockScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);

    await tester.tap(lockKey('sessionToolbarLock'));
    await tester.pump();
    expect(lockKey('lockScreenConfirmDialog'), findsOneWidget);
    await tester.tap(lockKey('lockScreenConfirmCancel'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(lockKey('lockScreenConfirmDialog'), findsNothing);
    expect(channel.requests, 0);
    expect(lockText('未锁屏（可请求远端锁屏）'), findsOneWidget);
  });

  testWidgets('lock_share_state 失败：面板显示原因与下一步', (WidgetTester tester) async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      lockScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);

    await tester.tap(lockKey('sessionToolbarLock'));
    await tester.pump();
    await tester.tap(lockKey('lockScreenConfirmOk'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    channel.emitAck(ok: true, locked: true, seq: 1);
    await tester.idle();
    await tester.pump();

    channel.emitLockShareState(
      state: nycdeskLockShareFailed,
      reason: nycdeskLockShareReasonServiceUnavailable,
      seq: 1,
    );
    await tester.idle();
    await tester.pump();
    final String message =
        tester.widget<Text>(lockKey('controlPanelLockScreenMessage')).data!;
    expect(message, contains('远程解锁服务没运行'));
    expect(message, contains('本机解锁'));
  });

  testWidgets('lock_state 推送：远端本机锁屏/解锁都能在工具条与面板看到', (WidgetTester tester) async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      lockScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);

    channel.emitLockState(locked: true, seq: 1);
    await tester.idle();
    await tester.pump();
    expect(lockKey('sessionToolbarLockLabel'), findsOneWidget);
    expect(
      tester.widget<Text>(lockKey('controlPanelLockScreenStatus')).data,
      contains('已锁屏'),
    );
    expect(
      tester.widget<Text>(lockKey('controlPanelLockScreenMessage')).data,
      contains('不是断线'),
    );

    channel.emitLockState(locked: false, seq: 2);
    await tester.idle();
    await tester.pump();
    expect(lockKey('sessionToolbarLockLabel'), findsNothing);
    expect(
      tester.widget<Text>(lockKey('controlPanelLockScreenMessage')).data,
      contains('远端已在本机解锁，控制已恢复'),
    );

    await tester.tap(lockKey('sessionToolbarLock'));
    await tester.pump();
    expect(lockKey('lockScreenConfirmDialog'), findsOneWidget, reason: '解锁后入口重新可用');
    await tester.tap(lockKey('lockScreenConfirmCancel'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
  });

  testWidgets('老 DLL：没有锁屏通道时不显示入口', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    expect(lockKey('sessionToolbarLock'), findsNothing);
    await openSessionMore(tester);
    expect(lockKey('controlPanelRemoteControl'), findsNothing);
  });

  testWidgets('会话未建立：入口置灰，面板说清不可用', (WidgetTester tester) async {
    final FakeLockScreenChannel channel = FakeLockScreenChannel(lockScreenAvailable: false);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      lockScreenChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);
    expect(lockText('会话未建立，锁屏远端不可用'), findsOneWidget);
    await tester.tap(lockKey('sessionToolbarLock'));
    await tester.pump();
    expect(lockKey('lockScreenConfirmDialog'), findsNothing);
    expect(channel.requests, 0, reason: '不可用时点了也不发请求');
  });
}
