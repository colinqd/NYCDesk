import 'dart:async';
import 'dart:ui' show Rect;

import '../../native/cursor_clip.dart';
import '../../native/relative_pointer.dart';

/// 鼠标锁定的状态机（纯 Dart，可单测）。
///
/// 为什么不把这几行写在会话页里：锁定有四个终止路径（Esc、解锁按钮、失焦、dispose）
/// 和两个启动前提（相对位移通道、夹取成功），散在 build/回调里必然漏一条；漏掉的
/// 后果是光标被永久夹在窗口里 —— 比不做锁定更严重。
///
/// 三条不变量：
///   1. **先起位移通道，再上夹取**：反过来的话，夹取成功而通道没起，光标被关在窗口里
///      而远端指针纹丝不动，用户只觉得「鼠标坏了」；
///   2. 任一步失败 → 退回未锁定，并把已生效的部分撤掉，绝不留半个锁定态；
///   3. 清除是无条件的（[unlock] 幂等）：即使从未进入过锁定也清一次，因为只有
///      `ClipCursor(NULL)` 能救回一个残留的夹取。
///
/// 异步交错（D-06）：`clip.set/clear` 是异步的，`lock` 的 `set` 可能在 `unlock` 的
/// `clear` 之后才返回。每次操作入口自增 [_epoch]，await 返回后若代次已变，说明这次
/// 结果已被更新的操作作废，必须撤销（停通道 + 清夹取），否则会出现「光标被夹着、
/// UI 却显示未锁定」——看门狗因 `locked == false` 不再补救。
class MouseLock {
  MouseLock({
    required this.clip,
    required this.transport,
    this.onChanged,
  });

  final CursorClip clip;
  final RelativePointerTransport transport;

  /// 锁定态变化通知（UI 据此隐藏本地光标、显示提示）。
  final void Function(bool locked)? onChanged;

  bool _locked = false;
  Rect? _rect;
  bool _disposed = false;

  /// 操作代次：lock/unlock/updateRect/dispose 入口自增。
  int _epoch = 0;

  /// 正在等 `clip.set` 的 lock 调用数：多个 lock 并发时，先返回的那个不能把
  /// 后一个刚夹上的结果清掉（后一个会负责最终状态）。
  int _pendingLocks = 0;

  bool get locked => _locked;

  /// 是否处于锁定态或有一次 lock 正在等 `clip.set` 返回。
  ///
  /// 页面用它决定失焦/切页签时要不要发 unlock：只看 [locked] 会漏掉「lock 在途」
  /// 那一拍，后到的夹取就会在页面已经不可见时生效（D-06）。
  bool get active => _locked || _pendingLocks > 0;

  /// 进入锁定。返回 false = 没锁上，调用方**不要**切到锁定 UI。
  Future<bool> lock(Rect physicalClientRect) async {
    if (_disposed) {
      return false;
    }
    if (_locked) {
      return true;
    }
    if (physicalClientRect.isEmpty) {
      // 退化矩形（窗口最小化时视频区可能算出 0 宽高）：锁了等于把光标钉在一个点上。
      return false;
    }
    if (!transport.start()) {
      return false;
    }
    final int epoch = ++_epoch;
    _pendingLocks++;
    final bool applied;
    try {
      applied = await clip.set(physicalClientRect);
    } finally {
      _pendingLocks--;
    }
    if (epoch != _epoch || _disposed) {
      // 这次夹取已被 unlock/dispose/新的 lock 作废：没有更新的锁定态接手时，
      // 把可能后到的夹取清掉并停掉通道。
      if (!_locked && _pendingLocks == 0) {
        transport.stop();
        await clip.clear();
      }
      return false;
    }
    if (!applied) {
      transport.stop();
      return false;
    }
    _rect = physicalClientRect;
    _setLocked(true);
    return true;
  }

  /// 退出锁定。幂等；即使当前不在锁定态也清一次夹取。
  Future<void> unlock() async {
    final int epoch = ++_epoch;
    transport.stop();
    await clip.clear();
    if (epoch != _epoch) {
      // 更新的操作（例如新的 lock）已经接手：不要把它刚设的状态改回未锁定。
      return;
    }
    _rect = null;
    _setLocked(false);
  }

  /// 窗口/画面布局变化后重新夹取。夹不上就整体退出锁定，不留半个状态。
  Future<void> updateRect(Rect physicalClientRect) async {
    if (_disposed || !_locked || physicalClientRect == _rect) {
      return;
    }
    if (physicalClientRect.isEmpty) {
      await unlock();
      return;
    }
    final int epoch = ++_epoch;
    final bool applied = await clip.set(physicalClientRect);
    if (epoch != _epoch || _disposed) {
      if (!_locked && _pendingLocks == 0) {
        transport.stop();
        await clip.clear();
      }
      return;
    }
    if (!applied) {
      await unlock();
      return;
    }
    _rect = physicalClientRect;
  }

  /// 前台探针：应用不在前台时必须解除锁定（Win32 不会替我们清夹取）。
  /// 单独暴露成方法而不是内部定时器，是为了让测试可以确定性地驱动它。
  Future<void> checkForeground({required bool isForeground}) async {
    if (!isForeground && active) {
      await unlock();
    }
  }

  void dispose() {
    // dispose 是同步路径：能发的都发出去，剩下的由 native 侧兜底
    //（runner 窗口销毁时会无条件 ClipCursor(NULL)）。
    _disposed = true;
    _epoch++;
    unawaited(unlock());
  }

  void _setLocked(bool value) {
    if (_locked == value) {
      return;
    }
    _locked = value;
    onChanged?.call(value);
  }
}
