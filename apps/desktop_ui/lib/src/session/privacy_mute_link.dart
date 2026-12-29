// 隐私屏 ↔ 被控端外放静音联动（schema_rev 29 / 38，NYCD-468）。
//
// 规则：
//   * 隐私屏**实际开启**（ack 之后）且开关打开时，自动请被控端静音（host_audio Mute）；
//   * 关闭隐私屏 / 关闭开关 / 会话结束时恢复（host_audio Unmute）；
//   * 只恢复**由本端联动静音**的那一次：静音前被控端本来就已经静音（host_audio_state.muted
//     为 true）就不动它，关闭时也不取消；静音前状态未知时先等 host_audio_state 到达再决定，
//     不猜（协议里 muted 是唯一真相）；
//   * 隐私屏开着时用户手动取消了静音：这一轮不再重新联动，关闭时也不再去动它。

import 'package:flutter/foundation.dart';

import '../../native/ffi.dart' show nycdeskOk;
import '../media/audio_player_win.dart';
import 'privacy_screen_controller.dart';

class PrivacyMuteLink extends ChangeNotifier {
  PrivacyMuteLink({required this.privacy, required this.hostAudio}) {
    privacy.addListener(_onPrivacyChanged);
    hostAudio.addListener(_onHostAudioChanged);
    _privacyOn = privacy.on;
  }

  final PrivacyScreenController privacy;
  final HostAudioController hostAudio;

  bool _enabled = true;
  bool _privacyOn = false;
  bool _owned = false;
  bool _waiting = false;
  bool _disengaged = false;

  /// 「隐私屏时静音被控端」开关（默认开）。
  bool get enabled => _enabled;

  /// 本端联动静音仍然生效（只恢复这一种；被控端本来就静音的不算）。
  bool get linkedMuteOwned => _owned;

  /// 联动读数：以 host_audio_state.muted 为准（不是「我发过请求」）。
  bool get muted => hostAudio.muted;
  String get statusText => hostAudio.statusText;

  void setEnabled(bool value) {
    if (value == _enabled) {
      return;
    }
    _enabled = value;
    if (!value) {
      _restore();
    } else if (_privacyOn && !_owned) {
      _begin();
    }
    notifyListeners();
  }

  /// 会话结束/断开前恢复本端联动静音（不碰原本就静音的）。
  void restoreForSessionEnd() {
    _restore();
  }

  void _onPrivacyChanged() {
    final bool nowOn = privacy.on;
    if (nowOn == _privacyOn) {
      return;
    }
    _privacyOn = nowOn;
    if (nowOn) {
      _begin();
    } else {
      _restore();
    }
    notifyListeners();
  }

  void _onHostAudioChanged() {
    if (_privacyOn && _enabled && !hostAudio.pending) {
      if (_waiting && hostAudio.haveState) {
        _waiting = false;
        if (!hostAudio.muted && !hostAudio.unsupported && !_disengaged) {
          _sendMute();
        }
      } else if (_owned && hostAudio.haveState && !hostAudio.muted) {
        // 隐私屏还开着时静音被取消（用户手动取消，或静音没生效）：不再算本端联动。
        _owned = false;
        _disengaged = true;
      }
    }
    notifyListeners();
  }

  void _begin() {
    _disengaged = false;
    if (!_enabled || !hostAudio.available || hostAudio.unsupported) {
      return;
    }
    if (hostAudio.pending || !hostAudio.haveState) {
      _waiting = true;
      return;
    }
    if (hostAudio.muted) {
      return; // 本来已静音：不动
    }
    _sendMute();
  }

  void _sendMute() {
    final int rc = hostAudio.requestMute(true);
    _owned = rc == nycdeskOk;
  }

  void _restore() {
    _waiting = false;
    if (!_owned) {
      return;
    }
    _owned = false;
    if (!hostAudio.available) {
      return;
    }
    if (hostAudio.haveState && !hostAudio.muted && !hostAudio.pending) {
      return;
    }
    hostAudio.requestMute(false);
  }

  @override
  void dispose() {
    privacy.removeListener(_onPrivacyChanged);
    hostAudio.removeListener(_onHostAudioChanged);
    _restore();
    super.dispose();
  }
}
