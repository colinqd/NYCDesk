// 原生剪贴板通道 → 界面控制器的翻译层。
//
// 这一层只做两件事：把原生事件流接上、把"点了没成功"翻译成控制器能判的 bool。
// 不在这里做任何状态判断 —— 状态机在原生（ClipboardBridge），界面只显示它给的快照。

import 'dart:async';

import 'clipboard.dart';

/// 把原生通道翻成 [ClipboardGateway]。
class FfiClipboardGateway implements ClipboardGateway {
  FfiClipboardGateway(this._channel) {
    _events = _channel.clipboardEvents.listen(_onRemote);
  }

  final ClipboardChannel _channel;
  late final StreamSubscription<RemoteClipboard> _events;

  final StreamController<RemoteClipboard> _remote =
      StreamController<RemoteClipboard>.broadcast();

  @override
  bool get available => _channel.clipboardAvailable;

  @override
  bool get localAvailable => _channel.clipboardLocalAvailable;

  @override
  Stream<RemoteClipboard> get remoteChanges => _remote.stream;

  @override
  RemoteClipboard get remote => _channel.clipboardRemote;

  @override
  bool fetch(ClipboardFormat format) => _channel.clipboardFetch(format);

  @override
  bool apply() => _channel.clipboardApply();

  @override
  bool push() => _channel.clipboardPush();

  /// 会话结束/页面销毁时调用：不关订阅会让已死的原生事件继续推给新页面。
  void dispose() {
    unawaited(_events.cancel());
    unawaited(_remote.close());
  }

  void _onRemote(RemoteClipboard snapshot) {
    if (!_remote.isClosed) {
      _remote.add(snapshot);
    }
  }
}
