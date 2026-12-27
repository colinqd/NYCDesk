// 声音与静音通道的测试假实现（FFI v1.22 的 AudioChannel / HostAudioChannel）。
//
// 与 camera_fakes.dart 同一条纪律：**不模拟任何状态机**。上游是 DLL，它只说"对端回了
// 什么"；假实现只提供 emitState / emitMute，让测试自己决定回什么 —— 这样"按钮等回包
// 才变"这条判据才真的是在测产品代码，而不是在测一份与产品同构的假逻辑。

import 'dart:async';

import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';

class FakeAudioChannel implements AudioChannel {
  FakeAudioChannel({this.audioSupported = true, this.audioAvailable = true});

  @override
  bool audioSupported;
  @override
  bool audioAvailable;
  int starts = 0;
  int stops = 0;
  String lastAudioId = '';
  int lastKbps = 0;
  int lastSource = 0;
  int startResult = nycdeskOk;

  final StreamController<AudioStateEvent> _states =
      StreamController<AudioStateEvent>.broadcast();

  void emitState(int state, {int errorCode = nycdeskAudioErrNone, String message = ''}) {
    _states.add(AudioStateEvent(state: state, errorCode: errorCode, message: message));
  }

  @override
  int audioStart({String audioId = '', int kbps = 0, int source = 0}) {
    starts += 1;
    lastAudioId = audioId;
    lastKbps = kbps;
    lastSource = source;
    return startResult;
  }

  @override
  int audioStop() {
    stops += 1;
    return nycdeskOk;
  }

  @override
  AudioStatusSnapshot? get audioStatus =>
      const AudioStatusSnapshot(state: nycdeskAudioStateOff);

  @override
  String get audioMessage => '';

  @override
  Stream<AudioStateEvent> get audioStateEvents => _states.stream;
}

/// 画面开关通道的测试假实现（schema_rev 36，NYCD-433 任务 B）。
/// 只记录调用；video_enable 没有应答消息，无可回放的状态。
class FakeVideoControlChannel implements VideoControlChannel {
  int enables = 0;
  int disables = 0;
  bool? lastEnabled;
  String? lastDetail;

  @override
  int videoEnable({required bool enabled, String detail = ''}) {
    enabled ? enables++ : disables++;
    lastEnabled = enabled;
    lastDetail = detail;
    return nycdeskOk;
  }
}

class FakeHostAudioChannel implements HostAudioChannel {
  FakeHostAudioChannel({
    this.hostAudioSupported = true,
    this.hostAudioAvailable = true,
    this.retained,
  });

  /// DLL 里留存的状态快照。被控端在会话建立时就推一条真实状态，而那一条可能早于控制器
  /// 创建（广播流不重放），所以控制器必须能从这里读到它。
  HostAudioStatusSnapshot? retained;

  @override
  bool hostAudioSupported;
  @override
  bool hostAudioAvailable;
  int requests = 0;
  bool? lastMuted;
  int requestResult = nycdeskOk;

  final StreamController<HostAudioStateEvent> _states =
      StreamController<HostAudioStateEvent>.broadcast();

  void emitMute({
    required bool haveState,
    required bool ok,
    required bool muted,
    int errorCode = nycdeskHostAudioErrNone,
    String message = '',
  }) {
    _states.add(HostAudioStateEvent(
      haveState: haveState,
      ok: ok,
      muted: muted,
      errorCode: errorCode,
      message: message,
      pending: false,
    ));
  }

  @override
  int hostAudioSetMute({required bool muted}) {
    requests += 1;
    lastMuted = muted;
    return requestResult;
  }

  @override
  HostAudioStatusSnapshot? get hostAudioStatus => retained;

  @override
  String get hostAudioMessage => '';

  @override
  Stream<HostAudioStateEvent> get hostAudioStateEvents => _states.stream;
}
