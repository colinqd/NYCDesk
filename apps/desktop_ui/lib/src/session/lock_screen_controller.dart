// 锁屏远端主控端控制器（v1.34，schema_rev 12/13/32）。
//
// 语义与 Android RemoteControlState 的锁屏那一半逐条对齐：
//   * 锁屏是单程动作：必须二次确认；锁上之后输入失效、画面切到安全桌面，界面必须
//     说清「不是断线」；不能自动重试；
//   * 请求 → 等 ack → 按 ack 显示（不做乐观置位）；3s 超时复位 busy 并允许再点；
//   * lock_state 的 seq 只在宿主实例内单调（宿主重启归零），按「不重复」去重（NYCD-322）；
//   * lock_share_state 的失败原因（服务未装/忙/过旧/本地失败）必须送到界面，否则用户
//     只看到黑屏会反复重连/锁屏。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart';

class LockScreenController extends ChangeNotifier {
  LockScreenController({
    required this.channel,
    this.pendingTimeout = const Duration(seconds: 3),
  }) {
    // 先读留存快照再订阅：ack/推送可能早于控制器创建（广播流不重放）。
    final LockScreenStatusSnapshot? retained = channel.lockScreenStatus;
    if (retained != null) {
      _applySnapshot(retained, channel.lockScreenMessage);
    }
    _ackSubscription = channel.lockScreenStateEvents.listen(_onEvent);
    _lockSubscription = channel.lockStateEvents.listen(_onEvent);
  }

  final LockScreenChannel channel;

  /// 等 ack 的时限：与 Android 的 CONTROL_TIMEOUT_MS 同一个数（3s 够一个局域网往返）。
  final Duration pendingTimeout;

  StreamSubscription<LockScreenStateEvent>? _ackSubscription;
  StreamSubscription<LockScreenStateEvent>? _lockSubscription;
  Timer? _pendingTimer;

  bool _pending = false;
  bool _haveState = false;
  bool _ok = true;
  bool _lockRequested = false;
  int _lockError = 0;
  int _errorCode = nycdeskLockErrNone;
  int _lastAckSeq = 0;
  bool? _peerLocked;
  int _lastPeerLockSeq = 0;
  int _lastLockShareSeq = 0;
  bool _lockShareFailed = false;
  String? _message;
  bool _warning = false;

  /// 没有导出（老 DLL）或会话不在跑时，界面不显示这个入口。
  bool get available => channel.lockScreenSupported && channel.lockScreenAvailable;

  /// 请求已发出、在等 ack。
  bool get pending => _pending;

  /// 还没收到过被控端的 ack。
  bool get haveState => _haveState;

  /// 远端已经锁屏（收到 ok=true 的 ack 或 lock_state=Locked）。会话结束前不会自己恢复。
  bool get lockRequested => _lockRequested;

  /// 宿主最近一次推送的会话锁状态（true = 此刻锁着）。null = 还没收到过。
  bool? get peerLocked => _peerLocked;

  /// 最近一次失败 ack 的 `LockWorkStation` 错误码（0 = 无）。
  int get lockError => _lockError;

  /// 最近一次失败 ack 的协议错误码（`nycdeskLockErr*`）。
  int get errorCode => _errorCode;

  /// 最近一次失败/状态说明（空 = 没有说明）。
  String? get message => _message;

  /// 当前说明是不是警告（失败 / 已锁屏 / 共享失败）；false = 普通信息。
  bool get warning => _warning;

  /// 锁屏画面共享失败（画面黑不是断线；原因见 [message]）。
  bool get lockShareFailed => _lockShareFailed;

  /// 能不能发起一次新的锁屏请求（已锁屏或在途时不行 —— 单程动作，不能重复发）。
  bool get canRequest => available && !_pending && !_lockRequested;

  /// 工具条按钮提示：点下去会发生什么。
  String get actionLabel {
    if (!available) {
      return '锁屏远端不可用（会话未建立或本机版本不支持）';
    }
    if (_pending) {
      return '正在请求远端锁屏…';
    }
    if (_lockRequested) {
      return '远端已锁屏：画面为 Windows 锁屏桌面，不是断线；在被控端本机解锁后恢复';
    }
    return '锁屏远端（需二次确认；锁上后输入失效，直到在被控端本机解锁）';
  }

  /// 面板读数：现在是什么状态。
  String get statusText {
    if (!available) {
      return '会话未建立，锁屏远端不可用';
    }
    if (_pending) {
      return '正在请求远端锁屏…';
    }
    if (_lockRequested) {
      return '已锁屏（画面为 Windows 锁屏桌面，不是断线）';
    }
    if (_haveState && !_ok) {
      return '未锁屏（上次请求失败）';
    }
    return '未锁屏（可请求远端锁屏）';
  }

  /// 二次确认之后真正发请求。返回 true = 请求已入队（等 ack）。
  ///
  /// 为什么必须由控制器拦在途/已锁屏：同一时刻只允许一个在途的锁屏请求，否则两次点击
  /// 会产生两条 ack，后到的那条会把前一条的状态覆盖成它自己的结果。
  Future<bool> confirmLock() async {
    if (!canRequest) {
      return false;
    }
    _pending = true;
    _message = '正在请求远端锁屏…';
    _warning = false;
    notifyListeners();
    final int rc = channel.lockScreenSet();
    if (rc != nycdeskOk) {
      _pending = false;
      _message = rc == nycdeskErrBusy
          ? '远端已锁屏或锁屏请求在途'
          : '请求锁屏失败（FFI 错误码 $rc）';
      _warning = true;
      notifyListeners();
      return false;
    }
    // 成功排队后**不改** lockRequested：等 lock_screen_ack 回来。对端一直不回话时到点
    // 复位，让用户能再点一次，而不是永久卡在「正在请求远端锁屏…」。
    _armTimeout();
    return true;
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
    _message = '远端没有响应锁屏请求（可能版本过旧或链路已断）';
    _warning = true;
    notifyListeners();
  }

  void _onEvent(LockScreenStateEvent event) {
    _applySnapshot(event.snapshot, event.message);
  }

  /// 回包、推送与留存快照走同一个入口：几条路各写一份就会出现「订阅来的对、快照来的错」。
  void _applySnapshot(LockScreenStatusSnapshot snapshot, String message) {
    // 新会话重置（FFI 在 StartClientSession 里清零并推一条全零快照）：上一场的 seq 水位
    // 与「已锁屏」不能带到新会话，否则新宿主实例的 seq=1 会被当成重复丢掉（NYCD-322）。
    if (!snapshot.haveState &&
        !snapshot.haveLockState &&
        snapshot.seq == 0 &&
        snapshot.lockShareSeq == 0) {
      _resetSession();
      return;
    }
    bool changed = false;
    // 1) ack：只接受新 seq（迟到的旧 ack 由 native 过滤，这里再防一次重复事件）。
    if (snapshot.haveState && snapshot.seq != _lastAckSeq) {
      _lastAckSeq = snapshot.seq;
      _haveState = true;
      _ok = snapshot.ok;
      _lockError = snapshot.lockError;
      _errorCode = snapshot.errorCode;
      _pending = false;
      _pendingTimer?.cancel();
      _pendingTimer = null;
      if (snapshot.ok) {
        _lockRequested = true;
        _message = '已请求远端锁屏；画面会切到 Windows 锁屏桌面，可直接在画面里输入密码，这不是断线';
        _warning = true;
      } else {
        _message =
            '远端锁屏失败：${lockScreenFailureText(snapshot.errorCode, message, snapshot.lockError)}';
        _warning = true;
      }
      changed = true;
    }
    // 2) lock_state：按「不重复 seq」去重（宿主重启归零，不能比大小）。
    if (snapshot.haveLockState && snapshot.lockStateSeq != _lastPeerLockSeq) {
      _lastPeerLockSeq = snapshot.lockStateSeq;
      final bool locked = snapshot.locked;
      if (_peerLocked != locked) {
        _peerLocked = locked;
        if (locked) {
          _lockRequested = true;
          _message = '远端已锁屏（可能是本机键盘锁的）：画面为 Windows 锁屏桌面，可直接在画面里输入密码解锁，这不是断线';
          _warning = true;
        } else {
          _lockRequested = false;
          _message = '远端已在本机解锁，控制已恢复';
          _warning = false;
        }
        changed = true;
      }
    }
    // 3) lock_share_state：seq 在同一宿主实例内单调，旧值丢弃。
    if (snapshot.lockShareSeq > _lastLockShareSeq) {
      _lastLockShareSeq = snapshot.lockShareSeq;
      if (snapshot.lockShareState == nycdeskLockShareSharing) {
        if (_lockShareFailed) {
          _lockShareFailed = false;
          _message = '锁屏画面共享已建立：现在可以直接在画面里输入密码';
          _warning = false;
          changed = true;
        }
      } else if (snapshot.lockShareState == nycdeskLockShareFailed) {
        _lockShareFailed = true;
        _message =
            '锁屏画面共享没起来：${lockShareReasonText(snapshot.lockShareReason, message)}';
        _warning = true;
        changed = true;
      } else {
        _lockShareFailed = false;
      }
    }
    if (changed) {
      notifyListeners();
    }
  }

  void _resetSession() {
    _pendingTimer?.cancel();
    _pendingTimer = null;
    final bool hadState = _pending ||
        _haveState ||
        _lockRequested ||
        _peerLocked != null ||
        _lastPeerLockSeq != 0 ||
        _lastLockShareSeq != 0 ||
        _message != null;
    _pending = false;
    _haveState = false;
    _ok = true;
    _lockRequested = false;
    _lockError = 0;
    _errorCode = nycdeskLockErrNone;
    _lastAckSeq = 0;
    _peerLocked = null;
    _lastPeerLockSeq = 0;
    _lastLockShareSeq = 0;
    _lockShareFailed = false;
    _message = null;
    _warning = false;
    if (hadState) {
      notifyListeners();
    }
  }

  @override
  void dispose() {
    _pendingTimer?.cancel();
    unawaited(_ackSubscription?.cancel());
    unawaited(_lockSubscription?.cancel());
    super.dispose();
  }
}

/// 锁屏失败原因：优先用 OS 错误码（`LockWorkStation` 的 `GetLastError`），再接协议错误码/原话。
///
/// `CAPABILITY_UNSUPPORTED` 只说明「这个宿主没这条能力」，而 `lock_error=5`
/// （ERROR_ACCESS_DENIED）说的是「操作系统拒绝了这次锁屏」—— 后者才是用户下次排查的方向。
String lockScreenFailureText(int errorCode, String message, int lockError) {
  final String extra = message.trim();
  if (lockError != 0) {
    return '系统拒绝（错误码 $lockError）${extra.isEmpty ? '' : '：$extra'}';
  }
  if (errorCode == nycdeskLockErrUnsupported) {
    return '远端没有实现这个功能（主机需要更新版本）${extra.isEmpty ? '' : '：$extra'}';
  }
  if (errorCode == nycdeskLockErrFailed) {
    return extra.isEmpty ? '锁屏请求失败' : '锁屏请求失败：$extra';
  }
  return extra.isEmpty ? '未知原因' : extra;
}

/// 锁屏画面共享失败原因 → 用户能照做的一句话。
///
/// 每一条都必须给「下一步去哪」，并且说清「画面黑不是断线」—— 用户在这种场景下最容易
/// 做的错事就是反复重连、反复锁屏。
String lockShareReasonText(int reason, String message) {
  final String extra = message.trim();
  switch (reason) {
    case nycdeskLockShareReasonServiceUnavailable:
      return '被控端的远程解锁服务没运行（未安装或已停止）。到被控端设置里安装/启动'
          '「接受远程解锁请求」后再锁一次；修好之前画面是黑的，只能在被控端本机解锁。';
    case nycdeskLockShareReasonServiceBusy:
      return '被控端的解锁服务正忙（正在处理另一次解锁或共享）。稍后再锁一次屏，或重连会话'
          '会重试；这一轮画面仍然是黑的。';
    case nycdeskLockShareReasonServiceTooOld:
      return '被控端的解锁服务组件与宿主版本不匹配（过旧）。在被控端重新安装解锁服务后再试。';
    default:
      return extra.isEmpty
          ? '被控端本侧起不来。画面黑不是断线，可在被控端本机解锁。'
          : '被控端本侧起不来（$extra）。画面黑不是断线，可在被控端本机解锁。';
  }
}
