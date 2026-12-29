// 远程解锁（v1.36）测试假实现：假通道只 emit/记录，不实现状态机；假服务提供
// UnlockServiceAvailability 真值；假时钟推进毫秒。
//
// 与 lock_screen_fakes.dart / unlock_service_fakes.dart 同一条纪律：上游是 DLL，
// 假实现只说「对端回了什么」，3 次上限、10 分钟窗口、35 秒超时、seq 去重这些判据
// 必须落在产品控制器上，而不是在测一份与产品同构的假逻辑。

import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/session/remote_unlock_controller.dart';
import 'package:nycdesk_desktop_ui/src/session/unlock_service_availability.dart';

import 'lock_screen_fakes.dart';

class FakeUnlockChannel implements UnlockChannel {
  FakeUnlockChannel({
    this.unlockSupported = true,
    this.unlockAvailable = true,
    this.retained,
    this.retainedMessage = '',
    this.sendResult = nycdeskOk,
  });

  @override
  bool unlockSupported;
  @override
  bool unlockAvailable;

  /// DLL 里留存的状态快照（ack 可能早于控制器创建）。
  UnlockStatusSnapshot? retained;
  String retainedMessage;

  /// 下一次 unlockSend 的 FFI 返回码；非 OK 时 out_seq 恒 0（照真实 FFI 约定）。
  int sendResult;
  int nextSeq = 1;

  int calls = 0;

  /// 保存传入缓冲的引用（控制器 finally 清零后应全为 0）与调用瞬间的字节副本。
  final List<Uint8List> sentRefs = <Uint8List>[];
  final List<List<int>> sentBytes = <List<int>>[];

  final StreamController<UnlockStateEvent> _states =
      StreamController<UnlockStateEvent>.broadcast();

  void emitAck({
    required bool ok,
    int errorCode = nycdeskUnlockErrNone,
    String message = '',
    int seq = 1,
    bool pending = false,
  }) {
    _states.add(UnlockStateEvent(
      snapshot: UnlockStatusSnapshot(
        haveState: true,
        ok: ok,
        errorCode: errorCode,
        seq: seq,
        pending: pending,
      ),
      message: message,
    ));
  }

  void emitSnapshot(UnlockStatusSnapshot snapshot, {String message = ''}) {
    _states.add(UnlockStateEvent(snapshot: snapshot, message: message));
  }

  /// 新会话重置（FFI 在新会话建立时发全零事件）。
  void emitReset() {
    _states.add(const UnlockStateEvent(snapshot: UnlockStatusSnapshot()));
  }

  @override
  ({int rc, int seq}) unlockSend(Uint8List bytes) {
    calls += 1;
    sentRefs.add(bytes);
    sentBytes.add(List<int>.of(bytes));
    if (sendResult != nycdeskOk) {
      return (rc: sendResult, seq: 0);
    }
    final int seq = nextSeq;
    nextSeq += 1;
    return (rc: nycdeskOk, seq: seq);
  }

  @override
  UnlockStatusSnapshot? get unlockStatus => retained;

  @override
  String get unlockMessage => retainedMessage;

  @override
  Stream<UnlockStateEvent> get unlockStateEvents => _states.stream;

  Future<void> close() => _states.close();
}

class FakeUnlockServiceAvailability extends ChangeNotifier
    implements UnlockServiceAvailability {
  FakeUnlockServiceAvailability({
    this.runningValue = true,
    this.availableValue = true,
    this.reasonValue = '',
    this.busyValue = false,
  });

  bool? runningValue;
  bool availableValue;
  String reasonValue;
  bool busyValue;
  int refreshCalls = 0;

  @override
  bool? get running => runningValue;

  @override
  bool get available => availableValue;

  @override
  String get reason => reasonValue;

  @override
  bool get busy => busyValue;

  @override
  void refresh() {
    refreshCalls += 1;
  }

  void notify() => notifyListeners();
}

class FakeClock {
  FakeClock([DateTime? start]) : _now = start ?? DateTime(2026, 1, 1, 12);

  DateTime _now;

  DateTime now() => _now;

  int get ms => _now.millisecondsSinceEpoch;

  void advance(Duration duration) {
    _now = _now.add(duration);
  }
}

/// 控制器 + 三件假依赖的打包夹具：每个用例只改自己关心的那一项。
class UnlockHarness {
  UnlockHarness({
    FakeUnlockChannel? unlockChannel,
    FakeLockScreenChannel? lockChannel,
    FakeUnlockServiceAvailability? service,
    FakeClock? clock,
    Duration pendingTimeout = const Duration(seconds: 35),
  })  : unlock = unlockChannel ?? FakeUnlockChannel(),
        lock = lockChannel ?? FakeLockScreenChannel(),
        service = service ?? FakeUnlockServiceAvailability(),
        clock = clock ?? FakeClock() {
    controller = RemoteUnlockController(
      channel: unlock,
      lockChannel: lock,
      service: this.service,
      pendingTimeout: pendingTimeout,
      now: this.clock.now,
    );
  }

  final FakeUnlockChannel unlock;
  final FakeLockScreenChannel lock;
  final FakeUnlockServiceAvailability service;
  final FakeClock clock;
  late final RemoteUnlockController controller;

  /// 让控制器进入「已锁屏、服务可用」的 ready 前提。
  Future<void> lockNow({int seq = 1}) async {
    lock.emitLockState(locked: true, seq: seq);
    await Future<void>.delayed(Duration.zero);
  }

  void dispose() {
    controller.dispose();
    unawaited(unlock.close());
  }
}

Future<void> settle() => Future<void>.delayed(Duration.zero);
