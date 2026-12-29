// 远程解锁主控端控制器（v1.36，schema_rev 14）。
//
// 行为规则与 Android RemoteUnlockState.kt 逐条对齐：
//   * 3 次上限 / 10 分钟窗口 / 35 秒超时（宿主助手 30s + 5s 余量）；
//   * 只有 lock_state=Locked 才可发；服务真值只消费 unlock_service_state（未知 fail-closed）；
//   * 不自动重试；失败不自动重开对话框；
//   * lock_state 按「seq 不重复」去重（宿主重启 seq=1 要接受，NYCD-322）；
//   * 新会话与锁态变化（任一方向）重置次数；仅 unlock_send 返回 OK（已入队）才消耗次数；
//   * 错误分类白名单；文案带剩余次数与下一步，绝不包含口令。
//
// 与 Android 的唯一刻意差异：只有 FFI 返回 OK 才计一次尝试（本地校验失败 / 未 TLS /
// 在途 BUSY 都不消耗），因为那些情况口令根本没进入协议通道。

import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart';
import 'unlock_service_availability.dart';

enum UnlockGate {
  ready,
  serviceStopped,
  noInteractiveSession,
  serviceUnknown,
  lockUnknown,
  notLocked,
  exhausted,
  pending,
}

enum UnlockSendStatus { sent, blocked, invalid, failed }

class UnlockSendOutcome {
  const UnlockSendOutcome(this.status, {this.message = '', this.seq = 0});

  final UnlockSendStatus status;
  final String message;
  final int seq;

  bool get isSent => status == UnlockSendStatus.sent;
}

class RemoteUnlockController extends ChangeNotifier {
  RemoteUnlockController({
    required this.channel,
    required this.lockChannel,
    this.service,
    this.pendingTimeout = const Duration(seconds: 35),
    DateTime Function()? now,
  }) : _now = now ?? DateTime.now {
    // 先读留存快照再订阅：ack/推送可能早于控制器创建（广播流不重放）。
    final LockScreenStatusSnapshot? lockRetained = lockChannel.lockScreenStatus;
    if (lockRetained != null) {
      _applyLockSnapshot(lockRetained);
    }
    final UnlockStatusSnapshot? unlockRetained = channel.unlockStatus;
    if (unlockRetained != null) {
      _applyUnlockSnapshot(unlockRetained, channel.unlockMessage);
    }
    _unlockSubscription = channel.unlockStateEvents.listen(
      (UnlockStateEvent event) => _applyUnlockSnapshot(event.snapshot, event.message),
    );
    _lockSubscription = lockChannel.lockStateEvents.listen(
      (LockScreenStateEvent event) => _applyLockSnapshot(event.snapshot),
    );
    service?.addListener(_onServiceChanged);
  }

  static const int maxAttempts = 3;
  static const Duration attemptWindow = Duration(minutes: 10);

  final UnlockChannel channel;
  final LockScreenChannel lockChannel;
  final UnlockServiceAvailability? service;
  final Duration pendingTimeout;
  final DateTime Function() _now;

  StreamSubscription<UnlockStateEvent>? _unlockSubscription;
  StreamSubscription<LockScreenStateEvent>? _lockSubscription;
  Timer? _timeoutTimer;
  Timer? _attemptTimer;

  bool _pending = false;
  int _pendingSeq = 0;
  int _lastSentSeq = 0;
  bool _haveState = false;
  bool _ok = true;
  int _errorCode = nycdeskUnlockErrNone;
  int _lastAckSeq = 0;
  int _attemptsUsed = 0;
  int _lastAttemptAtMs = 0;
  bool? _peerLocked;
  int _lastLockStateSeq = 0;
  bool _unlockedByRemote = false;
  String? _message;
  bool _warning = false;

  int _nowMs() => _now().millisecondsSinceEpoch;

  /// 没有导出（老 DLL）、会话不在跑、或明文会话（FFI 门禁）时，界面不显示解锁入口。
  bool get available => channel.unlockSupported && channel.unlockAvailable;

  bool get pending => _pending;
  bool get haveState => _haveState;
  bool get ok => _ok;
  int get errorCode => _errorCode;

  /// 宿主最近一次推送的锁状态（true = 此刻锁着）。null = 还没收到过。
  ///
  /// 成功 ack 后立即视为已解锁（不必等 lock_state=Unlocked）；收到新 lock_state 时清除。
  bool? get peerLocked => _unlockedByRemote ? false : _peerLocked;

  bool get unlockedByRemote => _unlockedByRemote;
  int get attemptsUsed => _attemptsUsed;
  int get attemptsLeft => maxAttempts - _attemptsUsed < 0 ? 0 : maxAttempts - _attemptsUsed;
  int get lastAttemptAtMs => _lastAttemptAtMs;

  /// 最近一次结论/失败说明（绝不含口令）。null = 没有说明。
  String? get message => _message;
  bool get warning => _warning;

  UnlockGate get gate {
    final bool? locked = peerLocked;
    if (locked == null) {
      return UnlockGate.lockUnknown;
    }
    if (!locked) {
      return UnlockGate.notLocked;
    }
    final bool? running = service?.running;
    if (running == false) {
      return UnlockGate.serviceStopped;
    }
    if (running == true && !(service?.available ?? false)) {
      return UnlockGate.noInteractiveSession;
    }
    if (attemptsLeft <= 0) {
      return UnlockGate.exhausted;
    }
    if (_pending) {
      return UnlockGate.pending;
    }
    if (running == null) {
      return UnlockGate.serviceUnknown;
    }
    return UnlockGate.ready;
  }

  bool get canAttempt => gate == UnlockGate.ready;

  /// 每一条 gate 都给下一步动作（对齐 Android gateReason）。
  String get gateReason {
    switch (gate) {
      case UnlockGate.lockUnknown:
        return '还没收到被控端的锁屏状态，稍等一秒';
      case UnlockGate.notLocked:
        return '被控端当前未锁屏，不需要解锁';
      case UnlockGate.serviceStopped:
        return '被控端的远程解锁服务已停止：在会话面板「解锁服务」里打开它再回来';
      case UnlockGate.noInteractiveSession:
        return '解锁服务在运行，但被控端此刻没有可登录的会话：需要有人在被控端登录一次';
      case UnlockGate.exhausted:
        return '已用完全部 3 次尝试。请直接在远程的锁屏画面里输入，或在被控端本机键盘上解锁 —— 再试只会触发账户锁定';
      case UnlockGate.pending:
        return '正在等待被控端回应';
      case UnlockGate.serviceUnknown:
        return '正在向被控端查询解锁服务状态…';
      case UnlockGate.ready:
        return '';
    }
  }

  String get gateLabel {
    switch (gate) {
      case UnlockGate.ready:
        return '可解锁（剩 $attemptsLeft 次）';
      case UnlockGate.exhausted:
        return '解锁·用尽';
      case UnlockGate.serviceStopped:
        return '解锁·停';
      case UnlockGate.noInteractiveSession:
        return '解锁·无人';
      case UnlockGate.pending:
        return '等待回应…';
      case UnlockGate.notLocked:
        return '未锁屏，无需解锁';
      case UnlockGate.lockUnknown:
      case UnlockGate.serviceUnknown:
        return '解锁状态未知';
    }
  }

  /// 面板状态行（§6.3 文案表）。
  String get statusText {
    switch (gate) {
      case UnlockGate.lockUnknown:
        return '解锁状态未知';
      case UnlockGate.notLocked:
        return '未锁屏，无需解锁';
      case UnlockGate.serviceUnknown:
        return '正在查询解锁服务…';
      case UnlockGate.serviceStopped:
        return '解锁服务已停止';
      case UnlockGate.noInteractiveSession:
        return '解锁服务运行中，但无可登录会话';
      case UnlockGate.exhausted:
        return '解锁·用尽';
      case UnlockGate.pending:
        return '正在等待被控端回应…';
      case UnlockGate.ready:
        return '已锁屏：可输入被控端口令解锁（剩 $attemptsLeft 次）';
    }
  }

  /// 工具条按钮提示：可用时说明「仅本次使用、不保存」，不可用时给 gateReason。
  String get actionLabel {
    if (!available) {
      return '远程解锁不可用（会话未建立或本机版本不支持）';
    }
    final UnlockGate current = gate;
    if (current == UnlockGate.ready) {
      return '用被控端 Windows 口令解锁（仅本次使用，不保存）；剩 $attemptsLeft 次';
    }
    if (current == UnlockGate.pending) {
      return '正在等待被控端回应解锁请求…';
    }
    return gateReason;
  }

  /// 打开对话框/锁态变化/解锁成功后触发一次服务真值查询（busy 时不重复发）。
  void refreshService() {
    final UnlockServiceAvailability? s = service;
    if (s != null && !s.busy) {
      s.refresh();
    }
  }

  void _onServiceChanged() {
    notifyListeners();
  }

  /// 距上次尝试 ≥10 分钟还回次数（周期定时器每秒调用；也可单测直接调用）。
  void resetAttemptsIfStale(int nowMs) {
    if (_attemptsUsed == 0 || _lastAttemptAtMs == 0) {
      return;
    }
    if (nowMs - _lastAttemptAtMs < attemptWindow.inMilliseconds) {
      return;
    }
    _attemptsUsed = 0;
    _lastAttemptAtMs = 0;
    _cancelAttemptTimer();
    notifyListeners();
  }

  void _ensureAttemptTimer() {
    if (_attemptTimer != null) {
      return;
    }
    _attemptTimer = Timer.periodic(const Duration(seconds: 1), (_) {
      resetAttemptsIfStale(_nowMs());
    });
  }

  void _cancelAttemptTimer() {
    _attemptTimer?.cancel();
    _attemptTimer = null;
  }

  void _clearAttempts() {
    _attemptsUsed = 0;
    _lastAttemptAtMs = 0;
    _cancelAttemptTimer();
  }

  void _armTimeout() {
    _timeoutTimer?.cancel();
    final int seq = _pendingSeq;
    _timeoutTimer = Timer(pendingTimeout, () => _onTimeout(seq));
  }

  void _onTimeout(int seq) {
    _timeoutTimer = null;
    if (!_pending || _pendingSeq != seq) {
      return;
    }
    _pending = false;
    _pendingSeq = 0;
    _message = '被控端没有在超时前回应（版本过旧或链路已断）';
    _warning = true;
    notifyListeners();
  }

  /// 发送一次口令。仅 FFI 返回 OK（请求已入队）才消耗一次机会；本地校验/未 TLS/在途
  /// BUSY 都不消耗。口令字节在 finally 里清零，绝不进状态/日志/异常消息。
  UnlockSendOutcome sendPassword(String password) {
    final UnlockGate current = gate;
    if (current != UnlockGate.ready) {
      return UnlockSendOutcome(UnlockSendStatus.blocked, message: gateReason);
    }
    final Uint8List bytes = const Utf8Encoder().convert(password);
    ({int rc, int seq})? result;
    try {
      if (bytes.isEmpty) {
        return const UnlockSendOutcome(UnlockSendStatus.invalid,
            message: '请输入被控端的 Windows 登录口令');
      }
      if (bytes.length > 256) {
        return const UnlockSendOutcome(UnlockSendStatus.invalid,
            message: '口令过长（最多 256 字节）');
      }
      if (bytes.contains(0)) {
        return const UnlockSendOutcome(UnlockSendStatus.invalid,
            message: '口令包含不支持的字符（NUL）');
      }
      result = channel.unlockSend(bytes);
    } finally {
      bytes.fillRange(0, bytes.length, 0);
    }
    final ({int rc, int seq}) sent = result;
    if (sent.rc != nycdeskOk) {
      final String text;
      switch (sent.rc) {
        case nycdeskErrBusy:
          text = '上一次解锁请求还在等待回应，请稍候';
        case nycdeskErrUnsupported:
          text = '当前会话未启用加密通道或本机版本不支持，无法发送口令';
        case nycdeskErrInvalidArgument:
          text = '口令无效（为空、过长或编码不受支持）';
        default:
          text = '发送失败（FFI 错误码 ${sent.rc}）';
      }
      _message = text;
      _warning = true;
      notifyListeners();
      return UnlockSendOutcome(UnlockSendStatus.failed, message: text);
    }
    final int nowMs = _nowMs();
    _attemptsUsed += 1;
    _lastAttemptAtMs = nowMs;
    _pending = true;
    _pendingSeq = sent.seq;
    _lastSentSeq = sent.seq;
    _message = '正在等待被控端回应…';
    _warning = false;
    _armTimeout();
    _ensureAttemptTimer();
    notifyListeners();
    return UnlockSendOutcome(UnlockSendStatus.sent, seq: sent.seq);
  }

  void _applyUnlockSnapshot(UnlockStatusSnapshot snapshot, String message) {
    // 新会话重置（FFI 在新会话建立时发全零快照）：上一场的 seq 水位/在途/次数不能
    // 带进新会话，否则新宿主实例的 seq=1 会被当成旧 ack 丢掉。
    if (!snapshot.haveState && !snapshot.pending && snapshot.seq == 0) {
      _resetSession();
      return;
    }
    if (_pending) {
      // 只认在途请求的 seq：迟到/陌生 ack 不改进当前状态。
      if (!snapshot.haveState || snapshot.seq != _pendingSeq) {
        return;
      }
      _timeoutTimer?.cancel();
      _timeoutTimer = null;
      _pending = false;
      _pendingSeq = 0;
      _lastAckSeq = snapshot.seq;
      _haveState = true;
      _ok = snapshot.ok;
      _errorCode = snapshot.errorCode;
      if (snapshot.ok) {
        _unlockedByRemote = true;
        _message = '已在被控端完成解锁';
        _warning = false;
        refreshService();
      } else {
        _message = unlockAckMessage(snapshot.errorCode, message, attemptsLeft);
        _warning = true;
      }
      notifyListeners();
      return;
    }
    // 初始化/留存快照/历史结论：不改次数，也不据此改「本端刚解锁」标记；新 seq 才更新。
    if (snapshot.haveState && snapshot.seq != _lastAckSeq) {
      _lastAckSeq = snapshot.seq;
      _haveState = true;
      _ok = snapshot.ok;
      _errorCode = snapshot.errorCode;
      if (snapshot.ok) {
        _message = '已在被控端完成解锁';
        _warning = false;
      } else {
        _message = unlockAckMessage(snapshot.errorCode, message, attemptsLeft);
        _warning = true;
      }
      notifyListeners();
    }
  }

  void _applyLockSnapshot(LockScreenStatusSnapshot snapshot) {
    if (!snapshot.haveState &&
        !snapshot.haveLockState &&
        snapshot.seq == 0 &&
        snapshot.lockShareSeq == 0) {
      _resetSession();
      return;
    }
    // lock_state 按「seq 不重复」去重（宿主重启归零，不能比大小，NYCD-322）。
    if (!snapshot.haveLockState || snapshot.lockStateSeq == _lastLockStateSeq) {
      return;
    }
    _lastLockStateSeq = snapshot.lockStateSeq;
    final bool locked = snapshot.locked;
    _peerLocked = locked;
    // 任一方向的新 lock_state 都清零次数（解锁后机会归还）。
    _clearAttempts();
    if (locked) {
      _unlockedByRemote = false;
      _message = null;
      _warning = false;
      refreshService();
    } else {
      _unlockedByRemote = false;
    }
    notifyListeners();
  }

  void _resetSession() {
    _timeoutTimer?.cancel();
    _timeoutTimer = null;
    _cancelAttemptTimer();
    final bool had = _pending ||
        _pendingSeq != 0 ||
        _lastSentSeq != 0 ||
        _haveState ||
        _lastAckSeq != 0 ||
        _attemptsUsed != 0 ||
        _lastAttemptAtMs != 0 ||
        _peerLocked != null ||
        _lastLockStateSeq != 0 ||
        _unlockedByRemote ||
        _message != null;
    _pending = false;
    _pendingSeq = 0;
    _lastSentSeq = 0;
    _haveState = false;
    _ok = true;
    _errorCode = nycdeskUnlockErrNone;
    _lastAckSeq = 0;
    _attemptsUsed = 0;
    _lastAttemptAtMs = 0;
    _peerLocked = null;
    _lastLockStateSeq = 0;
    _unlockedByRemote = false;
    _message = null;
    _warning = false;
    if (had) {
      notifyListeners();
    }
  }

  /// 会话结束时由页面/壳调用（与 dispose 分开：页面可能保活但会话已断）。
  void onSessionEnded() {
    _resetSession();
  }

  @override
  void dispose() {
    _timeoutTimer?.cancel();
    _timeoutTimer = null;
    _cancelAttemptTimer();
    unawaited(_unlockSubscription?.cancel());
    unawaited(_lockSubscription?.cancel());
    service?.removeListener(_onServiceChanged);
    super.dispose();
  }
}

/// 解锁失败文案白名单（对齐 Android RemoteUnlockState.messageFor）。
///
/// 每一条都给下一步；wrongPassword 同时说明「口令错 / 输入没到登录框」两种可能，
/// 并明确不要重试（账户锁定策略）。所有文案都不含口令。
String unlockAckMessage(int errorCode, String message, int attemptsLeft) {
  final String extra = message.trim();
  switch (errorCode) {
    case nycdeskUnlockErrWrongPassword:
      if (attemptsLeft <= 0) {
        return '口令被拒且已用完全部 3 次尝试。请直接在远程的锁屏画面里输入，或在被控端本机键盘上解锁 —— 再试只会触发账户锁定';
      }
      return '口令被拒（剩余 $attemptsLeft 次）。若确认密码正确，说明输入没有到达登录框：'
          '请直接在远程的锁屏画面里输入，或在被控端本机键盘上解锁';
    case nycdeskUnlockErrNotLocked:
      return '被控端此刻不是锁屏状态，已拒绝注入';
    case nycdeskUnlockErrUnavailable:
      return '被控端的远程解锁服务不可用：未安装、未运行或没有交互会话';
    case nycdeskUnlockErrDisabled:
      return '被控端已在设置里停止远程解锁服务（在会话面板「解锁服务」里打开）';
    case nycdeskUnlockErrUnsupported:
      return '被控端版本不支持远程解锁（需要 schema_rev 14）';
    case nycdeskUnlockErrFailed:
      return extra.isEmpty ? '被控端内部失败：请查看被控端日志' : extra;
    default:
      return extra.isEmpty ? '解锁失败（未知原因）' : extra;
  }
}
