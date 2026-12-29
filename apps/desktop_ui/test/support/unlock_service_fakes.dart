// 被控端解锁服务通道的测试假实现（FFI v1.35 的 UnlockServiceChannel）。
//
// 假实现只转发「对端回了什么」，不模拟状态机：running/available 的真值、set 失败时
// 回包仍是 SCM 真值这些判据必须落在产品控制器上。

import 'dart:async';

import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';

class FakeUnlockServiceChannel implements UnlockServiceChannel {
  FakeUnlockServiceChannel({
    this.unlockServiceSupported = true,
    this.unlockServiceAvailable = true,
    this.retained,
    this.retainedMessage = '',
  });

  UnlockServiceStatusSnapshot? retained;
  String retainedMessage;

  @override
  bool unlockServiceSupported;
  @override
  bool unlockServiceAvailable;

  int getRequests = 0;
  final List<bool> setTargets = <bool>[];
  int requestResult = nycdeskOk;

  final StreamController<UnlockServiceStateEvent> _states =
      StreamController<UnlockServiceStateEvent>.broadcast();

  void emitState({
    required bool running,
    required bool available,
    String reason = '',
    int errorCode = nycdeskUnlockServiceErrNone,
    int seq = 1,
  }) {
    _states.add(UnlockServiceStateEvent(
      snapshot: UnlockServiceStatusSnapshot(
        haveState: true,
        running: running,
        available: available,
        errorCode: errorCode,
        seq: seq,
      ),
      message: reason,
    ));
  }

  /// 新会话重置（FFI 在 StartClientSession 里清零后推的全零快照）。
  void emitReset() {
    _states.add(const UnlockServiceStateEvent(
      snapshot: UnlockServiceStatusSnapshot(),
    ));
  }

  @override
  int unlockServiceGet() {
    getRequests += 1;
    return requestResult;
  }

  @override
  int unlockServiceSet({required bool enabled}) {
    setTargets.add(enabled);
    return requestResult;
  }

  @override
  UnlockServiceStatusSnapshot? get unlockServiceStatus => retained;

  @override
  String get unlockServiceMessage => retainedMessage;

  @override
  Stream<UnlockServiceStateEvent> get unlockServiceStateEvents => _states.stream;
}
