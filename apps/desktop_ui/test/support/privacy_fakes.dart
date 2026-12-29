// 隐私屏通道的测试假实现（FFI v1.32 的 PrivacyScreenChannel）。
//
// 与 audio_fakes.dart 同一条纪律：**不模拟任何状态机**。上游是 DLL，它只说"对端回了
// 什么"；假实现只提供 emitState，让测试自己决定回什么 —— 这样"按钮等回包才变"这条
// 判据才真的是在测产品代码，而不是在测一份与产品同构的假逻辑。

import 'dart:async';

import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';

class FakePrivacyScreenChannel implements PrivacyScreenChannel {
  FakePrivacyScreenChannel({
    this.privacyScreenSupported = true,
    this.privacyScreenAvailable = true,
    this.retained,
  });

  /// DLL 里留存的状态快照（ack 可能早于控制器创建）。
  PrivacyScreenStatusSnapshot? retained;

  @override
  bool privacyScreenSupported;
  @override
  bool privacyScreenAvailable;

  int requests = 0;
  bool? lastEnabled;
  int requestResult = nycdeskOk;

  final StreamController<PrivacyScreenStateEvent> _states =
      StreamController<PrivacyScreenStateEvent>.broadcast();

  void emitState({
    required bool haveState,
    required bool ok,
    required bool enabled,
    required bool captureExcluded,
    int errorCode = nycdeskPrivacyErrNone,
    String message = '',
    int seq = 1,
    bool pending = false,
  }) {
    _states.add(PrivacyScreenStateEvent(
      haveState: haveState,
      ok: ok,
      enabled: enabled,
      captureExcluded: captureExcluded,
      errorCode: errorCode,
      message: message,
      seq: seq,
      pending: pending,
    ));
  }

  @override
  int privacyScreenSet({required bool enabled}) {
    requests += 1;
    lastEnabled = enabled;
    return requestResult;
  }

  @override
  PrivacyScreenStatusSnapshot? get privacyScreenStatus => retained;

  @override
  String get privacyScreenMessage => '';

  @override
  Stream<PrivacyScreenStateEvent> get privacyScreenStateEvents => _states.stream;
}
