// 被控端解锁服务控制器（v1.35，schema_rev 14）。
//
// 与 Android RemoteUnlockState 的「服务开关」那一半逐条对齐：
//   * 查询/启停共用 unlock_service_state 回包，回包是宿主实查 SCM 的真值；
//   * 请求发出后**不做乐观置位**：running / available 只在回包到达后更新；
//   * set 是**高影响操作**（启停被控端 SYSTEM 服务），界面必须二次确认后才调用 setEnabled；
//   * running（SCM 真值）与 available（此刻能不能真的解锁）分开显示：服务在跑但无交互
//     会话时下一步是「去被控端登录」，服务停了下一步是「去启动服务」；
//   * 按 seq 丢弃迟到/重复状态（seq 由本端在会话内单调分配；新会话重置事件把水位清零）；
//   * set 失败时回包仍是 SCM 真值：界面照回包显示 running，不照着请求的目标显示；
//   * AccessDenied 等错误分类提示（权限 / 未安装 / 超时 / 版本不支持）。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart'
    show
        UnlockServiceStatusSnapshot,
        nycdeskErrBusy,
        nycdeskOk,
        nycdeskUnlockServiceErrNone,
        nycdeskUnlockServiceErrUnsupported;

class UnlockServiceController extends ChangeNotifier {
  UnlockServiceController({
    required this.channel,
    this.pendingTimeout = const Duration(seconds: 12),
  }) {
    // 先读留存快照再订阅：回包可能早于控制器创建（广播流不重放）。
    final UnlockServiceStatusSnapshot? retained = channel.unlockServiceStatus;
    if (retained != null) {
      _applySnapshot(retained, channel.unlockServiceMessage);
    }
    if (retained != null && retained.pending) {
      _pending = true;
      _armTimeout();
    }
    _subscription = channel.unlockServiceStateEvents.listen(_onEvent);
  }

  final UnlockServiceChannel channel;

  /// 等回包的时限：启停要等被控端 SCM 真的换状态（最长 10s），与 Android 的
  /// SERVICE_TIMEOUT_MS 同口径（12s 留余量）。
  final Duration pendingTimeout;

  StreamSubscription<UnlockServiceStateEvent>? _subscription;
  Timer? _pendingTimer;

  bool _pending = false;
  bool _haveState = false;
  bool _running = false;
  bool _unlockAvailable = false;
  int _errorCode = nycdeskUnlockServiceErrNone;
  int _lastSeq = 0;
  bool _requestIsSet = false;
  bool _requestTarget = false;
  String? _message;
  String _detail = '';
  bool _warning = false;

  /// 没有导出（老 DLL）或会话不在跑时，界面不显示这个入口。
  bool get available => channel.unlockServiceSupported && channel.unlockServiceAvailable;

  bool get pending => _pending;
  bool get haveState => _haveState;

  /// SCM 真值：服务是否在运行（以回包为准，不以「我点过什么」为准）。
  bool get running => _haveState && _running;

  /// 此刻能不能真的解锁（在跑 + 被控端有交互会话）。与 [running] 分开。
  bool get unlockAvailable => _haveState && _unlockAvailable;

  int get errorCode => _errorCode;

  /// 最近一次回包的 SCM 说明（原样，不含凭据）。
  String get detail => _detail;

  /// 最近一次操作的结果/失败分类提示（空 = 没有）。
  String? get message => _message;

  /// [message] 是否是失败/警告。
  bool get warning => _warning;

  /// 能不能点开关：必须已查到真值、没有在途请求、且通道可用。
  bool get canToggle => available && _haveState && !_pending;

  String get actionLabel {
    if (!available) {
      return '被控端解锁服务不可用（会话未建立或本机版本不支持）';
    }
    if (_pending) {
      return '正在等待被控端回应解锁服务请求…';
    }
    if (!_haveState) {
      return '尚未查询被控端解锁服务状态（打开面板时自动查询）';
    }
    return _running ? '停止被控端解锁服务（需二次确认）' : '启动被控端解锁服务（需二次确认）';
  }

  String get statusText {
    if (!available) {
      return '会话未建立，被控端解锁服务不可用';
    }
    if (_pending && !_haveState) {
      return '正在查询被控端解锁服务…';
    }
    if (_pending) {
      return _requestIsSet
          ? '正在请求${_requestTarget ? '启动' : '停止'}被控端解锁服务…'
          : '正在查询被控端解锁服务…';
    }
    if (_errorCode == nycdeskUnlockServiceErrUnsupported) {
      return '被控端版本不支持远程解锁服务（需要更新被控端）';
    }
    if (!_haveState) {
      return '尚未查询被控端解锁服务状态';
    }
    if (_running && _unlockAvailable) {
      return '运行中（此刻可远程解锁）';
    }
    if (_running && !_unlockAvailable) {
      return '运行中，但被控端当前没有交互会话（无人登录）：此刻不能解锁，需要有人先在被控端登录一次';
    }
    if (_detail.contains('未安装')) {
      return '未安装（被控端没有远程解锁服务）';
    }
    if (_detail.contains('管理员') || _detail.contains('权限')) {
      return '已停止（被控端拒绝查询：需要管理员权限重新授权）';
    }
    return '已停止（远程解锁不可用；启动后才能在锁屏界面代输口令）';
  }

  /// 打开面板 / 点刷新时查一次真值。
  Future<bool> refresh() async {
    if (!available || _pending) {
      return false;
    }
    _pending = true;
    _requestIsSet = false;
    _requestTarget = false;
    _message = null;
    _warning = false;
    notifyListeners();
    final int rc = channel.unlockServiceGet();
    if (rc != nycdeskOk) {
      _pending = false;
      _message = rc == nycdeskErrBusy ? '已有解锁服务请求在途' : '查询解锁服务失败（FFI 错误码 $rc）';
      _warning = true;
      notifyListeners();
      return false;
    }
    _armTimeout();
    return true;
  }

  /// 二次确认之后真正发启停请求。返回 true = 请求已入队（等回包）。
  ///
  /// 界面不得在调用后直接改 [running]：回包可能失败（权限不足 / 超时），而失败时
  /// 回包仍是 SCM 真值。等 [_applySnapshot] 按回包更新。
  Future<bool> setEnabled(bool enabled) async {
    if (!available || _pending || !_haveState || _running == enabled) {
      return false;
    }
    _pending = true;
    _requestIsSet = true;
    _requestTarget = enabled;
    _message = null;
    _warning = false;
    notifyListeners();
    final int rc = channel.unlockServiceSet(enabled: enabled);
    if (rc != nycdeskOk) {
      _pending = false;
      _message = rc == nycdeskErrBusy ? '已有解锁服务请求在途' : '请求启停解锁服务失败（FFI 错误码 $rc）';
      _warning = true;
      notifyListeners();
      return false;
    }
    _armTimeout();
    return true;
  }

  void _armTimeout() {
    _pendingTimer?.cancel();
    _pendingTimer = Timer(pendingTimeout, _onTimeout);
  }

  void _onTimeout() {
    _pendingTimer = null;
    if (!_pending) {
      return;
    }
    _pending = false;
    _message = _requestIsSet
        ? '被控端没有在超时前回应启停请求（可能版本过旧或链路已断）；请刷新状态确认服务实际状态'
        : '被控端没有在超时前回应解锁服务查询（可能版本过旧或链路已断）';
    _warning = true;
    notifyListeners();
  }

  void _onEvent(UnlockServiceStateEvent event) {
    _applySnapshot(event.snapshot, event.message);
  }

  void _applySnapshot(UnlockServiceStatusSnapshot snapshot, String message) {
    // 新会话重置（FFI 在 StartClientSession 里清零并推一条全零快照）：上一场的 seq
    // 水位与「在途」不能带到新会话，否则新会话的 seq=1 会被当成迟到状态丢掉。
    if (!snapshot.haveState) {
      _resetSession();
      return;
    }
    // 按 seq 丢弃迟到/重复状态：seq 在本端会话内单调递增（TakePending 分配）。
    if (snapshot.seq <= _lastSeq) {
      return;
    }
    _lastSeq = snapshot.seq;
    _pendingTimer?.cancel();
    _pendingTimer = null;
    final bool wasSet = _requestIsSet;
    final bool target = _requestTarget;
    _pending = false;
    _haveState = true;
    _running = snapshot.running;
    _unlockAvailable = snapshot.available;
    _errorCode = snapshot.errorCode;
    _detail = message.trim();
    if (snapshot.errorCode == nycdeskUnlockServiceErrUnsupported) {
      _message = '被控端版本不支持远程解锁服务（需要更新被控端）';
      _warning = true;
    } else if (wasSet && snapshot.running != target) {
      // set 失败：回包仍是 SCM 真值，界面照回包显示（不乐观置位、不回滚旧值）。
      _message = '${target ? '启动' : '停止'}被控端解锁服务失败：'
          '${unlockServiceFailureText(targetEnabled: target, reason: message)}';
      _warning = true;
    } else if (wasSet) {
      _message = target
          ? (_unlockAvailable
              ? '已启动被控端解锁服务'
              : '已启动被控端解锁服务，但被控端当前没有交互会话（无人登录）：此刻仍不能远程解锁')
          : '已停止被控端解锁服务';
      _warning = false;
    } else {
      _message = null;
      _warning = false;
    }
    notifyListeners();
  }

  void _resetSession() {
    _pendingTimer?.cancel();
    _pendingTimer = null;
    final bool had =
        _pending || _haveState || _lastSeq != 0 || _message != null || _detail.isNotEmpty;
    _pending = false;
    _haveState = false;
    _running = false;
    _unlockAvailable = false;
    _errorCode = nycdeskUnlockServiceErrNone;
    _lastSeq = 0;
    _requestIsSet = false;
    _requestTarget = false;
    _message = null;
    _detail = '';
    _warning = false;
    if (had) {
      notifyListeners();
    }
  }

  @override
  void dispose() {
    _pendingTimer?.cancel();
    unawaited(_subscription?.cancel());
    super.dispose();
  }
}

/// 启停失败分类：把 SCM/宿主 reason 里写明的失败类别翻成用户能照做的一句。
///
/// 协议没有 error_code（回包只有 running/available/reason），分类只能从 reason 与
/// 「请求目标 vs 回包 running」得出。每一条都给下一步：权限不足要重新授权、未安装要
/// 先安装、超时要刷新确认。
String unlockServiceFailureText({required bool targetEnabled, required String reason}) {
  final String extra = reason.trim();
  final String lower = extra.toLowerCase();
  final String action = targetEnabled ? '启动' : '停止';
  if (extra.contains('管理员') ||
      extra.contains('权限') ||
      extra.contains('拒绝访问') ||
      lower.contains('access denied') ||
      lower.contains('win32=5')) {
    return '被控端权限不足（AccessDenied）：需要被控端账户在安装服务时已获授权；'
        '请在被控端以管理员重新运行一次 install-service.cmd，然后刷新状态重试'
        '${extra.isEmpty ? '' : '（$extra）'}';
  }
  if (extra.contains('未安装')) {
    return '被控端的远程解锁服务未安装：先在被控端以管理员运行 install-service.cmd 安装';
  }
  if (extra.contains('超时') || extra.contains('没有在超时前')) {
    return '被控端服务没有在超时前$action：${extra.isEmpty ? '请稍后刷新状态确认' : extra}';
  }
  if (extra.isEmpty) {
    return '被控端没有确认$action（回包仍是服务实际状态，请刷新确认）';
  }
  return '$action失败：$extra（界面以被控端回包的实际状态为准）';
}
