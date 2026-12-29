// 隐私屏主控端控制器（v1.32，schema_rev 12）。
//
// 语义与 Android RemoteControlState 的隐私屏那一半逐条对齐：
//   * 请求 → 等 ack → 按 ack 显示（不做乐观置位）；
//   * 3s 超时复位 busy 并给出「远端没有响应」；
//   * 降级（enabled && !captureExcluded）单独一态：本机黑、远端也黑；
//   * 失败保持原状态，只更新失败原因；
//   * 同值重发幂等由宿主保证，这里 busy 防连点。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart'
    show
        PrivacyScreenStatusSnapshot,
        nycdeskOk,
        nycdeskPrivacyErrNone,
        nycdeskPrivacyErrUnsupported;

class PrivacyScreenController extends ChangeNotifier {
  PrivacyScreenController({
    required this.channel,
    this.pendingTimeout = const Duration(seconds: 3),
  }) {
    // 先读留存快照再订阅：ack 可能早于控制器创建（广播流不重放）。
    final PrivacyScreenStatusSnapshot? retained = channel.privacyScreenStatus;
    if (retained != null && retained.haveState) {
      _apply(retained.haveState, retained.ok, retained.enabled, retained.captureExcluded,
          retained.errorCode, channel.privacyScreenMessage);
    }
    if (retained != null && retained.pending) {
      _pending = true;
      _armTimeout();
    }
    _subscription = channel.privacyScreenStateEvents.listen(_onEvent);
  }

  final PrivacyScreenChannel channel;

  /// 等 ack 的时限：与 Android 的 CONTROL_TIMEOUT_MS 同一个数（3s 够一个局域网往返）。
  final Duration pendingTimeout;

  StreamSubscription<PrivacyScreenStateEvent>? _subscription;
  Timer? _pendingTimer;

  bool _pending = false;
  bool _haveState = false;
  bool _ok = true;
  bool _enabled = false;
  bool _captureExcluded = false;
  int _errorCode = nycdeskPrivacyErrNone;
  String? _message;

  /// 没有导出（老 DLL）或会话不在跑时，界面不显示这个入口。
  bool get available => channel.privacyScreenSupported && channel.privacyScreenAvailable;

  /// 还没收到过被控端的真实状态。
  bool get haveState => _haveState;

  /// 遮罩实际开着（以 ack 为准，不以「我请求了什么」为准）。
  bool get on => _haveState && _enabled;

  /// 遮罩在，但没能从被控端捕获里排除 —— 远端也会黑。
  bool get degraded => on && !_captureExcluded;

  bool get pending => _pending;

  /// 被控端这一版不支持：按钮保持可点（用户可能换了被控端），但文案写清原因。
  bool get unsupported => _errorCode == nycdeskPrivacyErrUnsupported;

  String? get message => _message;

  /// 工具条按钮提示：点下去会发生什么。
  String get actionLabel {
    if (!available) {
      return '不可用';
    }
    if (_pending) {
      return '等待被控端…';
    }
    if (on) {
      return '关闭隐私屏（恢复本机屏幕）';
    }
    return '开启隐私屏（本机屏幕黑屏，不影响本机软件运行）';
  }

  /// 面板读数：现在是什么状态。
  String get statusText {
    if (!available) {
      return '会话未建立，隐私屏不可用';
    }
    if (_pending) {
      return '正在请求远端…';
    }
    if (degraded) {
      return '隐私屏·降级（本机黑屏，远端也会黑）';
    }
    if (on) {
      return '隐私屏·开（本机黑屏，远端画面正常）';
    }
    if (_haveState && !_ok) {
      return '隐私屏·关（上次请求失败）';
    }
    return '隐私屏·关（本机屏幕正常显示）';
  }

  Future<void> toggle() async {
    if (!available || _pending) {
      return;
    }
    final bool target = !on;
    _pending = true;
    _message = null;
    notifyListeners();
    final int rc = channel.privacyScreenSet(enabled: target);
    if (rc != nycdeskOk) {
      _pending = false;
      _message = '请求隐私屏失败（FFI 错误码 $rc）';
      notifyListeners();
      return;
    }
    // 成功排队后**不改** on：等 privacy_screen_ack 回来。对端一直不回话时到点复位，
    // 让用户能再点一次，而不是永久卡在「等待被控端…」。
    _armTimeout();
  }

  void _armTimeout() {
    _pendingTimer?.cancel();
    _pendingTimer = Timer(pendingTimeout, _onAckTimeout);
  }

  void _onAckTimeout() {
    _pendingTimer = null;
    if (!_pending) {
      return;
    }
    _pending = false;
    _message = '远端没有响应隐私屏请求（可能版本过旧或链路已断）';
    notifyListeners();
  }

  void _onEvent(PrivacyScreenStateEvent event) {
    _pendingTimer?.cancel();
    _pendingTimer = null;
    _pending = false;
    _apply(event.haveState, event.ok, event.enabled, event.captureExcluded, event.errorCode,
        event.message);
    notifyListeners();
  }

  /// 回包与留存快照走同一个入口：两条路各写一份就会出现「订阅来的对、快照来的错」。
  void _apply(bool haveState, bool ok, bool enabled, bool captureExcluded, int errorCode,
      String message) {
    _haveState = haveState;
    _ok = ok;
    _errorCode = errorCode;
    if (ok) {
      _enabled = enabled;
      _captureExcluded = enabled && captureExcluded;
      _message = null;
    } else {
      // 失败时保持原状态：界面显示的必须是远端**实际**的状态，不是我们想要的。
      _message = privacyScreenErrorText(errorCode, message);
    }
  }

  @override
  void dispose() {
    _pendingTimer?.cancel();
    unawaited(_subscription?.cancel());
    super.dispose();
  }
}

/// 隐私屏失败原因：先给下一步动作，再接上被控端/协议的原话。
String privacyScreenErrorText(int errorCode, String message) {
  final String next = switch (errorCode) {
    nycdeskPrivacyErrUnsupported => '远端版本不支持隐私屏（主机需要更新版本）',
    _ => '隐私屏切换失败',
  };
  final String extra = message.trim();
  return extra.isEmpty ? next : '$next：$extra';
}
