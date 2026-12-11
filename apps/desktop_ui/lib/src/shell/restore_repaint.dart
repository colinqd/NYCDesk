// 恢复后强制重绘（Flutter Windows 引擎缺陷的补偿）。
//
// 现场（2026-12-11，用户报「主控端无法显示被控端桌面图像，只能显示窗口，窗口内空白」）：
// 手机主控端**正常**收到了画面并解码——它显示的就是被控端的真实桌面；空白的那个窗口
// 是被控端上运行的 NYCDesk 自己：从最小化恢复后 Flutter Windows 合成器不重绘，整片留白
// （本机实测：恢复后截图 luma=253.7 纯白，对窗口做一次 1px 收缩再还原后 luma=16.4，
// 内容全部回来）。这是引擎层的缺陷，应用层修不了根，但可以在恢复的时机补一刀：
// 一次 1px 的尺寸变化会强制 DWM 按新表面重画，画面立即回来。
//
// 为什么只在「最小化→恢复/获得焦点」后补，而不是每次获得焦点都补：三问里的"必须"
// 只覆盖这条路径——普通点一下窗口不闪一下，用户会当成新的毛病。
//
// 为什么补偿放在恢复事件之后再等一小拍：恢复事件到达时窗口布局还没落定，太早的
// SetWindowPos 可能被吞掉；150ms 足够布局完成，又远小于用户察觉到白屏的时间。
import 'package:flutter/foundation.dart' show debugPrint;
import 'package:flutter/widgets.dart' show Size;
import 'package:window_manager/window_manager.dart';

/// 「该不该补重绘」的状态机：只认事实（发生过最小化），不猜。
/// 纯 Dart、零窗口依赖，单测直接钉行为。
class RestoreRepaintGate {
  bool _minimized = false;

  /// 有最小化发生、还没消费掉（测试与诊断用）。
  bool get pending => _minimized;

  /// 窗口被最小化：记住，等待恢复。
  void onMinimize() => _minimized = true;

  /// 恢复或获得焦点：如果此前最小化过，返回 true（需要补一次重绘）并清掉标记——
  /// 一次恢复只补一刀，restore 与 focus 接踵而至时第二个人拿到 false。
  bool consumeRepaintNeeded() {
    final bool needed = _minimized;
    _minimized = false;
    return needed;
  }
}

/// 把 [RestoreRepaintGate] 接到 window_manager 的回调上。
///
/// [nudge] 是补偿动作本身，[schedule] 是它的调度方式：运行时给 150ms 延迟，
/// 测试里给同步执行——判据（何时补）与动作（怎么补）分开，两头都能各自钉死。
class RestoreRepaintListener extends WindowListener {
  RestoreRepaintListener({
    required RestoreRepaintGate gate,
    required Future<void> Function() nudge,
    void Function(Future<void> Function()) schedule = _defaultSchedule,
  }) : _gate = gate,
       _nudge = nudge,
       _schedule = schedule;

  final RestoreRepaintGate _gate;
  final Future<void> Function() _nudge;
  final void Function(Future<void> Function()) _schedule;

  static void _defaultSchedule(Future<void> Function() task) {
    Future<void>.delayed(const Duration(milliseconds: 150), task);
  }

  @override
  void onWindowMinimize() => _gate.onMinimize();

  @override
  void onWindowRestore() {
    if (_gate.consumeRepaintNeeded()) {
      _schedule(_nudge);
    }
  }

  @override
  void onWindowFocus() {
    if (_gate.consumeRepaintNeeded()) {
      _schedule(_nudge);
    }
  }
}

/// 补偿动作：1px 收缩再还原，强制合成器按新表面重画。
///
/// 最大化/全屏时不动：那两种状态下改尺寸会破坏窗口状态，而且从最大化状态进来的
/// 恢复本来就会触发完整的重新布局，不需要这一刀。
Future<void> forceRepaintAfterRestore() async {
  try {
    if (await windowManager.isMaximized() || await windowManager.isFullScreen()) {
      return;
    }
    final Size size = await windowManager.getSize();
    await windowManager.setSize(Size(size.width - 1, size.height));
    await Future<void>.delayed(const Duration(milliseconds: 60));
    await windowManager.setSize(size);
  } on Object catch (error) {
    // 补偿失败不拦任何东西：最坏结果还是那个白窗口，与没有这段代码一样。
    debugPrint('恢复后重绘补偿失败：$error');
  }
}
