import 'desktop_native.dart';

/// 锁定态的「相对位移」通道：native 采集 Raw Input，把鼠标位移按 dx/dy 直送会话。
///
/// 为什么不经 Dart 转发（`nycdesk_set_input_callback` 明明能回调到 Dart）：
///   1. `NycdeskInputEvent` 的指针只在回调期间有效，而 `NativeCallable.listener` 是
///      异步派发 —— 回到 Dart 时那块内存已经没了（use-after-free）；
///   2. Raw Input 线程 → 发送队列是一跳，绕 Dart 要多一次跨 isolate 派发，
///      锁定态下这份抖动直接变成手感。
///
/// 抽成接口只有一个理由：会话页的 widget 测试不能依赖 DLL，但必须能断言
/// 「锁定 → 起通道、解锁 → 停通道」这个顺序。
abstract class RelativePointerTransport {
  /// 打开直送；false = 当前后端没有这条通道（老 DLL / 非 Windows）。
  bool start();

  /// 关闭直送，幂等。
  void stop();
}

/// 走 FFI v1.5 `nycdesk_input_forward_relative` 的生产实现。
class NativeRelativePointer implements RelativePointerTransport {
  const NativeRelativePointer(this.native);

  final DesktopNative native;

  @override
  bool start() => native.forwardRelative(true);

  @override
  void stop() => native.forwardRelative(false);
}
