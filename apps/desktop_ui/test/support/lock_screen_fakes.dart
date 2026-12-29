// 锁屏远端通道的测试假实现（FFI v1.33 的 LockScreenChannel）。
//
// 与 privacy_fakes.dart 同一条纪律：**不模拟任何状态机**。上游是 DLL，它只说「对端回了
// 什么」；假实现只把 emit* 原样转发出去，让「等 ack 才变」「失败原因送到界面」这些
// 判据真的落在产品代码上，而不是在测一份与产品同构的假逻辑。

import 'dart:async';

import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/native/lock_screen_ffi.dart';

class FakeLockScreenChannel implements LockScreenChannel {
  FakeLockScreenChannel({
    this.lockScreenSupported = true,
    this.lockScreenAvailable = true,
    this.retained,
    this.retainedMessage = '',
  });

  /// DLL 里留存的状态快照（ack/推送可能早于控制器创建）。
  LockScreenStatusSnapshot? retained;
  String retainedMessage;

  @override
  bool lockScreenSupported;
  @override
  bool lockScreenAvailable;

  int requests = 0;
  int requestResult = nycdeskOk;

  final StreamController<LockScreenStateEvent> _acks =
      StreamController<LockScreenStateEvent>.broadcast();
  final StreamController<LockScreenStateEvent> _lockStates =
      StreamController<LockScreenStateEvent>.broadcast();

  void emitAck({
    required bool ok,
    bool locked = false,
    int lockError = 0,
    int errorCode = nycdeskLockErrNone,
    String message = '',
    int seq = 1,
  }) {
    _acks.add(LockScreenStateEvent(
      snapshot: LockScreenStatusSnapshot(
        haveState: true,
        ok: ok,
        locked: locked,
        lockError: lockError,
        errorCode: errorCode,
        seq: seq,
      ),
      message: message,
    ));
  }

  void emitLockState({required bool locked, int seq = 1}) {
    _lockStates.add(LockScreenStateEvent(
      snapshot: LockScreenStatusSnapshot(
        haveLockState: true,
        locked: locked,
        lockStateSeq: seq,
      ),
    ));
  }

  void emitLockShareState({
    required int state,
    int reason = nycdeskLockShareReasonOk,
    String message = '',
    int seq = 1,
  }) {
    _lockStates.add(LockScreenStateEvent(
      snapshot: LockScreenStatusSnapshot(
        lockShareState: state,
        lockShareReason: reason,
        lockShareSeq: seq,
      ),
      message: message,
    ));
  }

  /// 新会话重置（FFI 在 StartClientSession 里清零后推的全零快照）。
  void emitReset() {
    _lockStates.add(const LockScreenStateEvent(
      snapshot: LockScreenStatusSnapshot(),
    ));
  }

  @override
  int lockScreenSet() {
    requests += 1;
    return requestResult;
  }

  @override
  LockScreenStatusSnapshot? get lockScreenStatus => retained;

  @override
  String get lockScreenMessage => retainedMessage;

  @override
  Stream<LockScreenStateEvent> get lockScreenStateEvents => _acks.stream;

  @override
  Stream<LockScreenStateEvent> get lockStateEvents => _lockStates.stream;
}
