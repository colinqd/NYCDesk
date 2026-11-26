import 'dart:async';

/// 长按重复的**首次延迟**：按下之后多久开始连发。
///
/// 取 500ms，与 Windows 控制面板的默认「重复延迟」一致——用户按住的体感最接近原生键盘。
const Duration kKeyRepeatInitialDelay = Duration(milliseconds: 500);

/// 长按重复的**间隔**：连发时每两次之间隔多久。
///
/// 33ms ≈ 30 次/秒，等于 Windows 的最快重复率；再快只会放大控制通道的流量，
/// 而远端看到的速度不会更细腻。
const Duration kKeyRepeatInterval = Duration(milliseconds: 33);

/// 长按重复的**本地**发生器（R-05）。
///
/// 为什么自己按固定节奏补发，而不是转发系统给的重复消息：
///   * 远端收到的每一条按键都是 `SendInput` 注入的一次 KEYDOWN，注入路径里没有
///     键盘驱动的重复定时器（`WinInput::Key` 每次调用只发一条 INPUT）；
///   * 「操作系统会不会对注入的 KEYDOWN 补重复」取决于驱动与输入队列的实现，三端不一致，
///     也无法在主控端测试——把长按行为押在一个没有测试覆盖的系统行为上，是最坏的赌法。
///   自己做之后，重复节奏由 [initialDelay] / [interval] 两个常量决定：确定、可测、三端一致。
///
/// 待验证项（不阻塞本实现）：Windows 是否会对 `SendInput` 注入的 KEYDOWN 生成重复消息。
/// 若会，远端会同时看到「本机补发 + 系统重复」两套节奏，届时把 [interval] 调大或停止补发即可。
/// 这条记在 `docs/contracts.md` §4。
class KeyRepeat {
  KeyRepeat({
    required this.onRepeat,
    this.initialDelay = kKeyRepeatInitialDelay,
    this.interval = kKeyRepeatInterval,
  });

  /// 该补发一次按下时调用；调用方负责把它变成一条 `session.input`。
  final void Function(int scanCode) onRepeat;

  final Duration initialDelay;
  final Duration interval;

  /// 扫描码 → 该键的重复定时器（首次是一次性定时器，之后换成周期定时器）。
  final Map<int, Timer> _timers = <int, Timer>{};

  bool get isEmpty => _timers.isEmpty;

  /// 按下时调用：先等 [initialDelay]，之后每 [interval] 补发一次按下。
  ///
  /// 同一个键重复调用等于重新开始（先 [stop] 再排），不会叠出两个定时器。
  void start(int scanCode) {
    stop(scanCode);
    _timers[scanCode] = Timer(initialDelay, () {
      // 首次延迟期间可能已经抬起：stop 之后这里不能再补发。
      if (!_timers.containsKey(scanCode)) {
        return;
      }
      onRepeat(scanCode);
      // onRepeat 里可能已经把键抬起了（例如上层收到断开），同样不能再排周期定时器。
      if (!_timers.containsKey(scanCode)) {
        return;
      }
      _timers[scanCode] = Timer.periodic(interval, (_) => onRepeat(scanCode));
    });
  }

  /// 抬起时调用：停掉这个键的重复。
  void stop(int scanCode) {
    _timers.remove(scanCode)?.cancel();
  }

  /// 断开/失焦/销毁时调用：停掉所有键的重复。
  void clear() {
    for (final Timer timer in _timers.values) {
      timer.cancel();
    }
    _timers.clear();
  }
}
