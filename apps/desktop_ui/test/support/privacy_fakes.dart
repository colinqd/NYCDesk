// 隐私屏通道的测试假实现（FFI v1.33 的 PrivacyScreenChannel）。
//
// 与 audio_fakes.dart 同一条纪律：**不模拟任何状态机**。上游是 DLL，它只说"对端回了
// 什么"；假实现只提供 emitState，让测试自己决定回什么 —— 这样"按钮等回包才变"这条
// 判据才真的是在测产品代码，而不是在测一份与产品同构的假逻辑。
//
// 唯一的例外是 [privacyScreenInputBlockSupported]：它对应 DLL 有没有 v1.33 的 `_set_ex`
// 导出。老 DLL 缺符号时 FFI 对 blockInput=true 返回 UNSUPPORTED（不静默降级），这里照同一条
// 契约返回，测试才能钉住「控制器不会偷偷改发 blockInput=false」。

import 'dart:async';

import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';

class FakePrivacyScreenChannel implements PrivacyScreenChannel {
  FakePrivacyScreenChannel({
    this.privacyScreenSupported = true,
    this.privacyScreenAvailable = true,
    this.privacyScreenInputBlockSupported = true,
    this.retained,
  });

  /// DLL 里留存的状态快照（ack 可能早于控制器创建）。
  PrivacyScreenStatusSnapshot? retained;

  @override
  bool privacyScreenSupported;
  @override
  bool privacyScreenAvailable;
  @override
  bool privacyScreenInputBlockSupported;

  int requests = 0;
  bool? lastEnabled;
  bool? lastBlockInput;
  int requestResult = nycdeskOk;

  final StreamController<PrivacyScreenStateEvent> _states =
      StreamController<PrivacyScreenStateEvent>.broadcast();

  void emitState({
    required bool haveState,
    required bool ok,
    required bool enabled,
    required bool captureExcluded,
    bool inputBlocked = false,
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
      inputBlocked: inputBlocked,
      errorCode: errorCode,
      message: message,
      seq: seq,
      pending: pending,
    ));
  }

  @override
  int privacyScreenSet({required bool enabled, bool blockInput = false}) {
    requests += 1;
    lastEnabled = enabled;
    lastBlockInput = blockInput;
    if (!privacyScreenInputBlockSupported && blockInput) {
      return nycdeskErrUnsupported;
    }
    return requestResult;
  }

  @override
  PrivacyScreenStatusSnapshot? get privacyScreenStatus => retained;

  @override
  String get privacyScreenMessage => '';

  @override
  Stream<PrivacyScreenStateEvent> get privacyScreenStateEvents => _states.stream;
}
