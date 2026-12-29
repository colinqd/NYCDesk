// 远程解锁：控制器语义 + 工具条/面板/对话框（v1.36 / schema_rev 14，NYCD-471）。
//
// 这一份守的是本功能最坏几种错法：
//   * 未锁屏/服务未知/服务停止/次数用尽仍可发 —— 口令白跑甚至触发账户锁定；
//   * 本地校验失败、未 TLS、在途 BUSY 也消耗次数 —— 用户无谓损失 3 次机会；
//   * ack 不等在途 seq / 失败后自动重开对话框 —— 连点把次数用完；
//   * lock_state 按大小去重导致宿主重启 seq=1 被丢（NYCD-322 同款）；
//   * 新会话/锁态变化不重置次数，或旧 ack 串进新会话；
//   * 口令进日志/状态/对话框语义，或输入缓冲调用后没清零；
//   * 与本机设置页的「远程解锁服务」开关混淆（文案必须写明被控端）。

import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/session/remote_unlock_controller.dart';

import 'support/lock_screen_fakes.dart';
import 'support/privacy_fakes.dart';
import 'support/remote_unlock_fakes.dart';
import 'support/session_page.dart';
import 'support/unlock_service_fakes.dart';

Finder unlockKey(String key) => find.byKey(Key(key));

typedef UnlockWidgetSetup = ({
  FakeUnlockChannel unlock,
  FakeLockScreenChannel lock,
  FakeUnlockServiceChannel service,
});

Future<UnlockWidgetSetup> pumpUnlockPage(
  WidgetTester tester, {
  FakeUnlockChannel? unlockChannel,
  FakeLockScreenChannel? lockChannel,
  FakeUnlockServiceChannel? serviceChannel,
  PrivacyScreenChannel? privacyScreenChannel,
}) async {
  final FakeUnlockChannel unlock = unlockChannel ?? FakeUnlockChannel();
  final FakeLockScreenChannel lock = lockChannel ?? FakeLockScreenChannel();
  final FakeUnlockServiceChannel service = serviceChannel ?? FakeUnlockServiceChannel();
  await pumpSessionShellPage(
    tester,
    session: sessionSummaryForTests(),
    lockScreenChannel: lock,
    unlockChannel: unlock,
    unlockServiceChannel: service,
    privacyScreenChannel: privacyScreenChannel,
    enterCapture: false,
    openDesktop: false,
  );
  await tester.pump();
  return (unlock: unlock, lock: lock, service: service);
}

Future<void> makeLockedReady(WidgetTester tester, UnlockWidgetSetup setup) async {
  setup.service.emitState(running: true, available: true, seq: 1);
  setup.lock.emitLockState(locked: true, seq: 1);
  await tester.idle();
  await tester.pump();
}

Future<void> disposePage(WidgetTester tester) async {
  await tester.pumpWidget(const SizedBox());
  await tester.pump();
}

Future<void> failAttempt(
  UnlockHarness harness, {
  int errorCode = nycdeskUnlockErrWrongPassword,
  String message = '',
}) async {
  final UnlockSendOutcome outcome = harness.controller.sendPassword('pw-471');
  expect(outcome.status, UnlockSendStatus.sent);
  harness.unlock.emitAck(
    ok: false,
    errorCode: errorCode,
    message: message,
    seq: outcome.seq,
  );
  await settle();
}

void main() {
  test('gate 八态优先级：lockUnknown → notLocked → serviceStopped → noInteractiveSession → exhausted → pending → serviceUnknown → ready', () async {
    final UnlockHarness h = UnlockHarness();
    addTearDown(h.dispose);

    expect(h.controller.gate, UnlockGate.lockUnknown);
    expect(h.controller.gateReason, contains('还没收到被控端的锁屏状态'));
    h.service.runningValue = false;
    h.service.notify();
    expect(h.controller.gate, UnlockGate.lockUnknown, reason: '锁态未知优先于服务停止');

    h.lock.emitLockState(locked: false, seq: 1);
    await settle();
    expect(h.controller.gate, UnlockGate.notLocked);
    expect(h.controller.gateReason, contains('不需要解锁'));

    h.lock.emitLockState(locked: true, seq: 2);
    await settle();
    expect(h.controller.gate, UnlockGate.serviceStopped);
    expect(h.controller.gateReason, contains('被控端的远程解锁服务已停止'));

    h.service.runningValue = true;
    h.service.availableValue = true;
    h.service.notify();
    for (int i = 0; i < 3; i++) {
      await failAttempt(h);
    }
    expect(h.controller.gate, UnlockGate.exhausted);
    h.service.runningValue = false;
    h.service.notify();
    expect(h.controller.gate, UnlockGate.serviceStopped, reason: '服务停止优先于次数用尽');
    h.service.runningValue = true;
    h.service.availableValue = false;
    h.service.notify();
    expect(h.controller.gate, UnlockGate.noInteractiveSession);
    expect(h.controller.gateReason, contains('没有可登录的会话'));

    h.lock.emitLockState(locked: true, seq: 3);
    await settle();
    h.service.availableValue = true;
    h.service.notify();
    expect(h.controller.gate, UnlockGate.ready);
    expect(h.controller.gateReason, isEmpty);
    expect(h.controller.canAttempt, isTrue);

    final UnlockSendOutcome outcome = h.controller.sendPassword('pw-471');
    expect(outcome.isSent, isTrue);
    expect(h.controller.gate, UnlockGate.pending);
    expect(h.controller.gateReason, '正在等待被控端回应');
    h.service.runningValue = null;
    h.service.notify();
    expect(h.controller.gate, UnlockGate.pending, reason: '在途优先于服务未知');

    h.unlock.emitAck(ok: true, seq: outcome.seq);
    await settle();
    expect(h.controller.gate, UnlockGate.notLocked, reason: '成功 ack 立即视为已解锁');
    h.lock.emitLockState(locked: true, seq: 4);
    await settle();
    expect(h.controller.gate, UnlockGate.serviceUnknown);
    expect(h.controller.gateReason, contains('正在向被控端查询解锁服务状态'));

    final FakeLockScreenChannel lock = FakeLockScreenChannel();
    final RemoteUnlockController noService = RemoteUnlockController(
      channel: FakeUnlockChannel(),
      lockChannel: lock,
    );
    addTearDown(noService.dispose);
    lock.emitLockState(locked: true, seq: 1);
    await settle();
    expect(noService.gate, UnlockGate.serviceUnknown, reason: '没有服务真值时 fail-closed');
    expect(noService.canAttempt, isFalse);
  });

  test('3 次用尽后 gate=exhausted，第 4 次被拒且不调用 unlockSend；失败文案带剩余次数与用尽文案', () async {
    final UnlockHarness h = UnlockHarness();
    addTearDown(h.dispose);
    await h.lockNow();

    await failAttempt(h);
    expect(h.controller.attemptsUsed, 1);
    expect(h.controller.message, contains('口令被拒（剩余 2 次）'));
    expect(h.controller.message, contains('输入没有到达登录框'));
    expect(h.controller.message, contains('本机键盘'));
    await failAttempt(h);
    expect(h.controller.attemptsUsed, 2);
    expect(h.controller.message, contains('口令被拒（剩余 1 次）'));
    await failAttempt(h);
    expect(h.controller.attemptsUsed, 3);
    expect(h.controller.attemptsLeft, 0);
    expect(h.controller.message, contains('已用完全部 3 次尝试'));
    expect(h.controller.message, isNot(contains('剩余 0 次')));
    expect(h.controller.gate, UnlockGate.exhausted);

    final int callsBefore = h.unlock.calls;
    final UnlockSendOutcome blocked = h.controller.sendPassword('pw-4');
    expect(blocked.status, UnlockSendStatus.blocked);
    expect(blocked.message, contains('已用完全部 3 次尝试'));
    expect(h.unlock.calls, callsBefore);
    expect(h.controller.pending, isFalse);
  });

  test('10 分钟窗口：9:59 不重置，10:00 重置并恢复 ready', () async {
    final UnlockHarness h = UnlockHarness();
    addTearDown(h.dispose);
    await h.lockNow();
    for (int i = 0; i < 3; i++) {
      await failAttempt(h);
    }
    expect(h.controller.gate, UnlockGate.exhausted);

    h.clock.advance(const Duration(minutes: 9, seconds: 59));
    h.controller.resetAttemptsIfStale(h.clock.ms);
    expect(h.controller.attemptsUsed, 3);
    expect(h.controller.gate, UnlockGate.exhausted);

    int notifications = 0;
    h.controller.addListener(() => notifications += 1);
    h.clock.advance(const Duration(seconds: 1));
    h.controller.resetAttemptsIfStale(h.clock.ms);
    expect(h.controller.attemptsUsed, 0);
    expect(h.controller.lastAttemptAtMs, 0);
    expect(h.controller.gate, UnlockGate.ready);
    expect(notifications, 1);
    h.controller.resetAttemptsIfStale(h.clock.ms);
    expect(notifications, 1, reason: '没有次数时不重复通知');
  });

  test('发送校验：空/257 字节/NUL 不消耗次数不调用 FFI；调用后字节缓冲全零', () async {
    final UnlockHarness h = UnlockHarness();
    addTearDown(h.dispose);
    await h.lockNow();

    final UnlockSendOutcome empty = h.controller.sendPassword('');
    expect(empty.status, UnlockSendStatus.invalid);
    expect(empty.message, '请输入被控端的 Windows 登录口令');
    final UnlockSendOutcome tooLong = h.controller.sendPassword('a' * 257);
    expect(tooLong.status, UnlockSendStatus.invalid);
    expect(tooLong.message, '口令过长（最多 256 字节）');
    final UnlockSendOutcome nul = h.controller.sendPassword('ab\u0000cd');
    expect(nul.status, UnlockSendStatus.invalid);
    expect(nul.message, '口令包含不支持的字符（NUL）');
    expect(h.unlock.calls, 0);
    expect(h.controller.attemptsUsed, 0);
    expect(h.controller.pending, isFalse);
    expect(h.controller.gate, UnlockGate.ready);

    final UnlockSendOutcome sent = h.controller.sendPassword('secret-471');
    expect(sent.isSent, isTrue);
    expect(h.unlock.calls, 1);
    expect(h.unlock.sentBytes.single, utf8.encode('secret-471'));
    expect(h.unlock.sentRefs.single.every((int b) => b == 0), isTrue,
        reason: '控制器 finally 必须清零传给 FFI 的同一缓冲');
    expect(h.controller.attemptsUsed, 1);
    expect(h.controller.pending, isTrue);

    final UnlockHarness boundary = UnlockHarness();
    addTearDown(boundary.dispose);
    await boundary.lockNow();
    expect(boundary.controller.sendPassword('a' * 256).isSent, isTrue);
    expect(boundary.unlock.calls, 1);

    final UnlockHarness unknown = UnlockHarness();
    addTearDown(unknown.dispose);
    final UnlockSendOutcome blocked = unknown.controller.sendPassword('pw');
    expect(blocked.status, UnlockSendStatus.blocked);
    expect(blocked.message, contains('还没收到被控端的锁屏状态'));
    expect(unknown.unlock.calls, 0);
  });

  test('FFI 非 OK：BUSY/UNSUPPORTED/INVALID_ARGUMENT/其它 不消耗次数、不置 pending、文案正确', () async {
    final Map<int, String> cases = <int, String>{
      nycdeskErrBusy: '上一次解锁请求还在等待回应，请稍候',
      nycdeskErrUnsupported: '当前会话未启用加密通道或本机版本不支持，无法发送口令',
      nycdeskErrInvalidArgument: '口令无效（为空、过长或编码不受支持）',
      nycdeskErrInternal: '发送失败（FFI 错误码 -6）',
    };
    for (final MapEntry<int, String> entry in cases.entries) {
      final UnlockHarness h =
          UnlockHarness(unlockChannel: FakeUnlockChannel(sendResult: entry.key));
      addTearDown(h.dispose);
      await h.lockNow();
      final UnlockSendOutcome outcome = h.controller.sendPassword('pw-471');
      expect(outcome.status, UnlockSendStatus.failed, reason: 'rc=${entry.key}');
      expect(outcome.message, entry.value);
      expect(outcome.seq, 0);
      expect(h.unlock.calls, 1);
      expect(h.controller.attemptsUsed, 0, reason: '没进协议通道不消耗次数');
      expect(h.controller.pending, isFalse);
      expect(h.controller.gate, UnlockGate.ready);
      expect(h.controller.message, entry.value);
      expect(h.controller.warning, isTrue);
      expect(h.unlock.sentRefs.single.every((int b) => b == 0), isTrue);
    }
  });

  test('FFI OK：消耗一次并置 pending；超时文案且不自动重试', () async {
    final RemoteUnlockController defaults = RemoteUnlockController(
      channel: FakeUnlockChannel(),
      lockChannel: FakeLockScreenChannel(),
    );
    expect(defaults.pendingTimeout, const Duration(seconds: 35));
    expect(RemoteUnlockController.attemptWindow, const Duration(minutes: 10));
    expect(RemoteUnlockController.maxAttempts, 3);
    defaults.dispose();

    final UnlockHarness h = UnlockHarness(pendingTimeout: const Duration(milliseconds: 60));
    addTearDown(h.dispose);
    await h.lockNow();
    final UnlockSendOutcome outcome = h.controller.sendPassword('pw-471');
    expect(outcome.isSent, isTrue);
    expect(outcome.seq, 1);
    expect(h.controller.attemptsUsed, 1);
    expect(h.controller.pending, isTrue);
    expect(h.controller.message, '正在等待被控端回应…');
    expect(h.controller.gate, UnlockGate.pending);

    await Future<void>.delayed(const Duration(milliseconds: 20));
    expect(h.controller.pending, isTrue, reason: '未到超时不清 pending');
    await Future<void>.delayed(const Duration(milliseconds: 80));
    expect(h.controller.pending, isFalse);
    expect(h.controller.message, contains('没有在超时前回应'));
    expect(h.controller.message, contains('版本过旧或链路已断'));
    expect(h.controller.warning, isTrue);
    expect(h.unlock.calls, 1, reason: '超时不自动重试');
    expect(h.controller.gate, UnlockGate.ready, reason: '超时后允许用户手动再试');
  });

  test('ack：只认在途 seq；ok 置 unlockedByRemote 并刷新服务；失败白名单与不自动重试', () async {
    final UnlockHarness h = UnlockHarness();
    addTearDown(h.dispose);
    await h.lockNow();
    final int refreshBase = h.service.refreshCalls;
    final UnlockSendOutcome outcome = h.controller.sendPassword('pw-471');
    expect(outcome.isSent, isTrue);

    h.unlock.emitAck(ok: true, seq: outcome.seq + 100);
    await settle();
    expect(h.controller.pending, isTrue, reason: '陌生 seq 的 ack 必须忽略');
    expect(h.controller.unlockedByRemote, isFalse);
    expect(h.controller.message, '正在等待被控端回应…');

    h.unlock.emitAck(ok: true, seq: outcome.seq);
    await settle();
    expect(h.controller.pending, isFalse);
    expect(h.controller.haveState, isTrue);
    expect(h.controller.ok, isTrue);
    expect(h.controller.unlockedByRemote, isTrue);
    expect(h.controller.peerLocked, isFalse);
    expect(h.controller.message, '已在被控端完成解锁');
    expect(h.controller.warning, isFalse);
    expect(h.service.refreshCalls, refreshBase + 1, reason: '解锁成功后刷新一次服务真值');
    expect(h.controller.gate, UnlockGate.notLocked);
    expect(h.unlock.calls, 1);

    expect(
      unlockAckMessage(nycdeskUnlockErrWrongPassword, '', 2),
      allOf(
        contains('剩余 2 次'),
        contains('输入没有到达登录框'),
        contains('本机键盘'),
      ),
    );
    expect(
      unlockAckMessage(nycdeskUnlockErrWrongPassword, '', 0),
      allOf(contains('已用完全部 3 次尝试'), isNot(contains('剩余 0 次'))),
    );
    expect(unlockAckMessage(nycdeskUnlockErrNotLocked, '', 2), '被控端此刻不是锁屏状态，已拒绝注入');
    expect(
      unlockAckMessage(nycdeskUnlockErrUnavailable, '', 2),
      '被控端的远程解锁服务不可用：未安装、未运行或没有交互会话',
    );
    expect(
      unlockAckMessage(nycdeskUnlockErrDisabled, '', 2),
      '被控端已在设置里停止远程解锁服务（在会话面板「解锁服务」里打开）',
    );
    expect(
      unlockAckMessage(nycdeskUnlockErrUnsupported, '', 2),
      '被控端版本不支持远程解锁（需要 schema_rev 14）',
    );
    expect(
      unlockAckMessage(nycdeskUnlockErrFailed, '另一次解锁正在进行，请稍后重试', 2),
      '另一次解锁正在进行，请稍后重试',
    );
    expect(
      unlockAckMessage(nycdeskUnlockErrFailed, '  ', 2),
      '被控端内部失败：请查看被控端日志',
    );
    expect(unlockAckMessage(nycdeskUnlockErrNone, '宿主原话', 2), '宿主原话');
    expect(unlockAckMessage(nycdeskUnlockErrNone, '', 2), '解锁失败（未知原因）');

    final UnlockHarness h2 = UnlockHarness();
    addTearDown(h2.dispose);
    await h2.lockNow();
    final UnlockSendOutcome second = h2.controller.sendPassword('pw-471');
    expect(second.isSent, isTrue);
    h2.unlock.emitAck(
      ok: false,
      errorCode: nycdeskUnlockErrUnavailable,
      message: '服务不可用',
      seq: second.seq,
    );
    await settle();
    expect(h2.controller.message, contains('被控端的远程解锁服务不可用'));
    expect(h2.controller.warning, isTrue);
    expect(h2.controller.pending, isFalse);
    expect(h2.controller.unlockedByRemote, isFalse);
    expect(h2.controller.haveState, isTrue);
    expect(h2.controller.ok, isFalse);
    expect(h2.controller.errorCode, nycdeskUnlockErrUnavailable);
    await settle();
    expect(h2.unlock.calls, 1, reason: '失败不自动重试');
    expect(h2.controller.gate, UnlockGate.ready, reason: '未用尽时允许用户手动再试');
  });

  test('lock_state：seq 不重复去重（两方向都重置次数）、宿主重启 seq=1 接受、解锁标记清除', () async {
    final UnlockHarness h = UnlockHarness();
    addTearDown(h.dispose);
    await h.lockNow(seq: 1);
    await failAttempt(h);
    expect(h.controller.attemptsUsed, 1);

    h.lock.emitLockState(locked: true, seq: 1);
    await settle();
    expect(h.controller.attemptsUsed, 1, reason: '同 seq 重复推送不重置');

    h.lock.emitLockState(locked: false, seq: 2);
    await settle();
    expect(h.controller.attemptsUsed, 0, reason: '解锁方向也归还次数');
    expect(h.controller.peerLocked, isFalse);
    expect(h.controller.gate, UnlockGate.notLocked);

    h.lock.emitLockState(locked: true, seq: 3);
    await settle();
    expect(h.controller.peerLocked, isTrue);
    expect(h.controller.message, isNull, reason: '新一轮锁屏从干净状态开始');
    expect(h.controller.warning, isFalse);
    await failAttempt(h);
    expect(h.controller.attemptsUsed, 1);

    h.lock.emitLockState(locked: false, seq: 1);
    await settle();
    expect(h.controller.peerLocked, isFalse, reason: '宿主重启 seq=1 必须被接受');
    expect(h.controller.attemptsUsed, 0);
    h.lock.emitLockState(locked: true, seq: 2);
    await settle();
    expect(h.controller.peerLocked, isTrue);
    expect(h.controller.gate, UnlockGate.ready);

    final UnlockSendOutcome outcome = h.controller.sendPassword('pw-471');
    expect(outcome.isSent, isTrue);
    h.unlock.emitAck(ok: true, seq: outcome.seq);
    await settle();
    expect(h.controller.unlockedByRemote, isTrue);
    expect(h.controller.peerLocked, isFalse);
    h.lock.emitLockState(locked: true, seq: 3);
    await settle();
    expect(h.controller.unlockedByRemote, isFalse);
    expect(h.controller.peerLocked, isTrue);
  });

  test('新会话重置：全零快照清空状态；留存快照构造即应用；旧 seq ack 在新会话被忽略', () async {
    final UnlockHarness retained = UnlockHarness(
      unlockChannel: FakeUnlockChannel(
        retained: const UnlockStatusSnapshot(
          haveState: true,
          ok: false,
          errorCode: nycdeskUnlockErrWrongPassword,
          seq: 4,
        ),
      ),
      lockChannel: FakeLockScreenChannel(
        retained: const LockScreenStatusSnapshot(
          haveLockState: true,
          locked: true,
          lockStateSeq: 2,
        ),
      ),
    );
    addTearDown(retained.dispose);
    expect(retained.controller.haveState, isTrue);
    expect(retained.controller.ok, isFalse);
    expect(retained.controller.errorCode, nycdeskUnlockErrWrongPassword);
    expect(retained.controller.message, contains('口令被拒'));
    expect(retained.controller.peerLocked, isTrue);
    expect(retained.controller.attemptsUsed, 0, reason: '留存快照不消耗次数');
    expect(retained.controller.gate, UnlockGate.ready);

    final UnlockHarness h = UnlockHarness();
    addTearDown(h.dispose);
    h.unlock.nextSeq = 5;
    await h.lockNow(seq: 1);
    final UnlockSendOutcome first = h.controller.sendPassword('pw-471');
    expect(first.seq, 5);
    expect(h.controller.pending, isTrue);

    h.unlock.emitReset();
    await settle();
    expect(h.controller.pending, isFalse);
    expect(h.controller.attemptsUsed, 0);
    expect(h.controller.message, isNull);
    expect(h.controller.haveState, isFalse);
    expect(h.controller.peerLocked, isNull);
    expect(h.controller.gate, UnlockGate.lockUnknown);

    h.unlock.nextSeq = 1;
    await h.lockNow(seq: 1);
    final UnlockSendOutcome second = h.controller.sendPassword('pw-471');
    expect(second.seq, 1);
    h.unlock.emitAck(ok: true, seq: 5);
    await settle();
    expect(h.controller.pending, isTrue, reason: '旧会话 seq=5 的 ack 在新会话被忽略');
    expect(h.controller.unlockedByRemote, isFalse);
    h.unlock.emitAck(ok: true, seq: 1);
    await settle();
    expect(h.controller.unlockedByRemote, isTrue);

    h.lock.emitReset();
    await settle();
    expect(h.controller.peerLocked, isNull, reason: '全零 lock 快照同样重置会话');
    expect(h.controller.unlockedByRemote, isFalse);
  });

  test('onSessionEnded 清理全部状态并取消定时器；dispose 取消订阅与周期定时器', () async {
    final UnlockHarness h = UnlockHarness(pendingTimeout: const Duration(milliseconds: 40));
    addTearDown(h.dispose);
    await h.lockNow();
    expect(h.controller.sendPassword('pw-471').isSent, isTrue);
    expect(h.controller.pending, isTrue);
    int notifications = 0;
    h.controller.addListener(() => notifications += 1);

    h.controller.onSessionEnded();
    expect(h.controller.pending, isFalse);
    expect(h.controller.attemptsUsed, 0);
    expect(h.controller.lastAttemptAtMs, 0);
    expect(h.controller.message, isNull);
    expect(h.controller.peerLocked, isNull);
    expect(h.controller.haveState, isFalse);
    expect(h.controller.unlockedByRemote, isFalse);
    expect(h.controller.gate, UnlockGate.lockUnknown);
    final int afterEnd = notifications;
    await Future<void>.delayed(const Duration(milliseconds: 80));
    expect(notifications, afterEnd, reason: '会话结束必须取消超时定时器');
    expect(h.controller.message, isNull);

    await h.lockNow(seq: 1);
    expect(h.controller.peerLocked, isTrue, reason: '新会话 seq=1 被接受');

    final UnlockHarness h2 = UnlockHarness(pendingTimeout: const Duration(milliseconds: 40));
    await h2.lockNow();
    expect(h2.controller.sendPassword('pw-471').isSent, isTrue);
    h2.controller.dispose();
    h2.clock.advance(const Duration(minutes: 11));
    await Future<void>.delayed(const Duration(milliseconds: 1100));
    await h2.unlock.close();
  });

  testWidgets('工具条解锁入口：未锁屏不显示；锁屏后按 gate 可点/置灰并给原因', (WidgetTester tester) async {
    final UnlockWidgetSetup setup = await pumpUnlockPage(tester);
    expect(unlockKey('sessionToolbarUnlock'), findsNothing, reason: '未锁屏不占工具条');

    setup.lock.emitAck(ok: true, locked: true, seq: 1);
    await tester.idle();
    await tester.pump();
    expect(unlockKey('sessionToolbarUnlock'), findsOneWidget,
        reason: '锁屏请求 ack 后即可见（此时还没有 lock_state）');
    IconButton button = tester.widget<IconButton>(unlockKey('sessionToolbarUnlock'));
    expect(button.onPressed, isNull);
    expect(button.tooltip, contains('还没收到被控端的锁屏状态'));

    setup.lock.emitLockState(locked: true, seq: 1);
    await tester.idle();
    await tester.pump();
    button = tester.widget<IconButton>(unlockKey('sessionToolbarUnlock'));
    expect(button.onPressed, isNull);
    expect(button.tooltip, contains('正在向被控端查询解锁服务状态'));

    setup.service.emitState(running: true, available: true, seq: 1);
    await tester.idle();
    await tester.pump();
    button = tester.widget<IconButton>(unlockKey('sessionToolbarUnlock'));
    expect(button.onPressed, isNotNull);
    expect(button.tooltip, contains('仅本次使用，不保存'));
    expect(button.tooltip, contains('剩 3 次'));

    setup.service.emitState(running: false, available: false, seq: 2);
    await tester.idle();
    await tester.pump();
    button = tester.widget<IconButton>(unlockKey('sessionToolbarUnlock'));
    expect(button.onPressed, isNull);
    expect(button.tooltip, contains('被控端的远程解锁服务已停止'));
    expect(button.tooltip, contains('解锁服务'));

    setup.service.emitState(running: true, available: false, seq: 3);
    await tester.idle();
    await tester.pump();
    button = tester.widget<IconButton>(unlockKey('sessionToolbarUnlock'));
    expect(button.onPressed, isNull);
    expect(button.tooltip, contains('没有可登录的会话'));

    setup.lock.emitLockState(locked: false, seq: 2);
    await tester.idle();
    await tester.pump();
    expect(unlockKey('sessionToolbarUnlock'), findsNothing);
  });

  testWidgets('3 次错误口令后工具条置灰为用尽，对话框不自动重开', (WidgetTester tester) async {
    final UnlockWidgetSetup setup = await pumpUnlockPage(tester);
    await makeLockedReady(tester, setup);
    for (int i = 0; i < 3; i++) {
      await tester.tap(unlockKey('sessionToolbarUnlock'));
      await tester.pump();
      expect(unlockKey('unlockDialog'), findsOneWidget);
      await tester.enterText(unlockKey('unlockPasswordField'), 'wrong-$i');
      await tester.tap(unlockKey('unlockDialogConfirm'));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 300));
      expect(unlockKey('unlockDialog'), findsNothing);
      setup.unlock.emitAck(
        ok: false,
        errorCode: nycdeskUnlockErrWrongPassword,
        seq: i + 1,
      );
      await tester.idle();
      await tester.pump();
      expect(unlockKey('unlockDialog'), findsNothing, reason: '失败不自动重开对话框');
    }
    expect(setup.unlock.calls, 3);
    final IconButton button = tester.widget<IconButton>(unlockKey('sessionToolbarUnlock'));
    expect(button.onPressed, isNull);
    expect(button.tooltip, contains('已用完全部 3 次尝试'));
    await openSessionMore(tester);
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockStatus')).data,
      '解锁·用尽',
    );
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockReason')).data,
      contains('已用完全部 3 次尝试'),
    );
    await disposePage(tester);
  });

  testWidgets('一次性口令对话框：属性、取消、空提交、有效提交与清空', (WidgetTester tester) async {
    final UnlockWidgetSetup setup = await pumpUnlockPage(tester);
    await makeLockedReady(tester, setup);
    await tester.tap(unlockKey('sessionToolbarUnlock'));
    await tester.pump();
    expect(unlockKey('unlockDialog'), findsOneWidget);
    expect(find.text('解锁被控端'), findsOneWidget);
    expect(find.textContaining('剩余 3 次尝试'), findsOneWidget);
    expect(find.textContaining('不保存、不记录'), findsOneWidget);

    final TextField field = tester.widget<TextField>(unlockKey('unlockPasswordField'));
    expect(field.obscureText, isTrue);
    expect(field.autocorrect, isFalse);
    expect(field.enableSuggestions, isFalse);
    expect(field.smartDashesType, SmartDashesType.disabled);
    expect(field.smartQuotesType, SmartQuotesType.disabled);
    expect(field.keyboardType, TextInputType.visiblePassword);
    expect(field.autofillHints, isEmpty);
    expect(field.textInputAction, TextInputAction.done);

    await tester.enterText(unlockKey('unlockPasswordField'), 'abc');
    expect(
      tester.widget<TextField>(unlockKey('unlockPasswordField')).controller!.text,
      'abc',
    );
    await tester.tap(unlockKey('unlockDialogCancel'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(unlockKey('unlockDialog'), findsNothing);
    expect(setup.unlock.calls, 0);

    await tester.tap(unlockKey('sessionToolbarUnlock'));
    await tester.pump();
    await tester.tap(unlockKey('unlockDialogConfirm'));
    await tester.pump();
    expect(unlockKey('unlockDialog'), findsOneWidget);
    expect(
      tester.widget<Text>(unlockKey('unlockDialogError')).data,
      contains('请输入被控端的 Windows 登录口令'),
    );
    expect(setup.unlock.calls, 0);
    expect(setup.unlock.sentBytes, isEmpty);

    final TextEditingController editing =
        tester.widget<TextField>(unlockKey('unlockPasswordField')).controller!;
    await tester.enterText(unlockKey('unlockPasswordField'), 'pw-471');
    await tester.tap(unlockKey('unlockDialogConfirm'));
    expect(editing.text, isEmpty, reason: '提交即清空输入');
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(unlockKey('unlockDialog'), findsNothing);
    expect(setup.unlock.calls, 1);
    expect(setup.unlock.sentBytes.single, utf8.encode('pw-471'));
    expect(setup.unlock.sentRefs.single.every((int b) => b == 0), isTrue);

    await tester.tap(unlockKey('sessionToolbarUnlock'), warnIfMissed: false);
    await tester.pump();
    expect(unlockKey('unlockDialog'), findsNothing, reason: '在途时工具条置灰，不能重开');
    expect(setup.unlock.calls, 1);
    await disposePage(tester);
  });

  testWidgets('结果：失败后面板显示原因且不重开；成功后面板成功、入口隐藏、锁屏标签等 Unlocked 清除',
      (WidgetTester tester) async {
    final UnlockWidgetSetup setup = await pumpUnlockPage(tester);
    await makeLockedReady(tester, setup);

    await tester.tap(unlockKey('sessionToolbarUnlock'));
    await tester.pump();
    await tester.enterText(unlockKey('unlockPasswordField'), 'wrong-pw');
    await tester.testTextInput.receiveAction(TextInputAction.done);
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(unlockKey('unlockDialog'), findsNothing, reason: '回车等同点击解锁');
    expect(setup.unlock.calls, 1);
    setup.unlock.emitAck(ok: false, errorCode: nycdeskUnlockErrWrongPassword, seq: 1);
    await tester.idle();
    await tester.pump();
    expect(unlockKey('unlockDialog'), findsNothing, reason: '失败不自动重开');
    await openSessionMore(tester);
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockMessage')).data,
      contains('口令被拒（剩余 2 次）'),
    );
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockStatus')).data,
      contains('剩 2 次'),
    );

    await tester.tap(unlockKey('sessionToolbarUnlock'));
    await tester.pump();
    await tester.enterText(unlockKey('unlockPasswordField'), 'pw-471');
    await tester.tap(unlockKey('unlockDialogConfirm'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(unlockKey('unlockDialog'), findsNothing);
    expect(setup.unlock.calls, 2);
    setup.unlock.emitAck(ok: true, seq: 2);
    await tester.idle();
    await tester.pump();
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockMessage')).data,
      '已在被控端完成解锁',
    );
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockStatus')).data,
      '未锁屏，无需解锁',
    );
    expect(unlockKey('sessionToolbarUnlock'), findsNothing, reason: '成功后入口隐藏');
    expect(unlockKey('sessionToolbarLockLabel'), findsOneWidget,
        reason: '锁屏标签由 LockScreenController 等 lock_state=Unlocked 清除');

    setup.lock.emitLockState(locked: false, seq: 2);
    await tester.idle();
    await tester.pump();
    expect(unlockKey('sessionToolbarLockLabel'), findsNothing);
    await disposePage(tester);
  });

  testWidgets('黑屏提示：lock_share_state 失败时对话框与面板复用 lockShareReasonText', (WidgetTester tester) async {
    final UnlockWidgetSetup setup = await pumpUnlockPage(tester);
    await makeLockedReady(tester, setup);
    setup.lock.emitLockShareState(
      state: nycdeskLockShareFailed,
      reason: nycdeskLockShareReasonServiceUnavailable,
      seq: 1,
    );
    await tester.idle();
    await tester.pump();
    await openSessionMore(tester);
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockBlackScreen')).data,
      contains('画面黑不是断线'),
    );
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockStatus')).data,
      contains('已锁屏'),
    );

    await tester.tap(unlockKey('sessionToolbarUnlock'));
    await tester.pump();
    expect(unlockKey('unlockDialog'), findsOneWidget);
    final String warning =
        tester.widget<Text>(unlockKey('unlockDialogLockWarning')).data!;
    expect(warning, contains('锁屏画面共享没起来'));
    expect(warning, contains('远程解锁服务没运行'));
    expect(warning, contains('本机解锁'));
    await tester.tap(unlockKey('unlockDialogCancel'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));

    setup.lock.emitLockShareState(
      state: nycdeskLockShareFailed,
      reason: nycdeskLockShareReasonLocal,
      message: 'spawn failed',
      seq: 2,
    );
    await tester.idle();
    await tester.pump();
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockBlackScreen')).data,
      contains('画面黑不是断线'),
    );
    await tester.tap(unlockKey('sessionToolbarUnlock'));
    await tester.pump();
    final String localWarning =
        tester.widget<Text>(unlockKey('unlockDialogLockWarning')).data!;
    expect(localWarning, contains('spawn failed'));
    expect(localWarning, contains('画面黑不是断线'));
    await tester.tap(unlockKey('unlockDialogCancel'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    await disposePage(tester);
  });

  testWidgets('老 DLL：unlockSupported=false 时不显示解锁入口，锁屏/隐私屏照常', (WidgetTester tester) async {
    final FakeUnlockChannel unlock = FakeUnlockChannel(unlockSupported: false);
    final FakePrivacyScreenChannel privacy = FakePrivacyScreenChannel();
    final UnlockWidgetSetup setup = await pumpUnlockPage(
      tester,
      unlockChannel: unlock,
      privacyScreenChannel: privacy,
    );
    await makeLockedReady(tester, setup);
    expect(unlockKey('sessionToolbarUnlock'), findsNothing);
    expect(unlockKey('sessionToolbarLock'), findsOneWidget);
    expect(unlockKey('sessionToolbarPrivacy'), findsOneWidget);
    await openSessionMore(tester);
    expect(unlockKey('controlPanelUnlockStatus'), findsNothing);
    expect(unlockKey('controlPanelLockScreenStatus'), findsOneWidget);
    expect(unlockKey('controlPanelPrivacyStatus'), findsOneWidget);
    await disposePage(tester);
  });
}
