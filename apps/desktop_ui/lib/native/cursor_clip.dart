import 'package:flutter/services.dart';

/// 「鼠标锁定」的原生一半：把本端光标限制在给定矩形内（Win32 `ClipCursor`）。
///
/// 抽象成接口而不是直接调 MethodChannel，是为了让会话页的 widget 测试拿到一个可断言的
/// 假实现（真实通道在 `flutter test` 里没有原生 handler，只会抛 MissingPluginException）。
///
/// 三条约定（对应 `docs/contracts.md` §4.2）：
///   1. 矩形是**客户端物理像素**，原点 = 窗口内容区左上角。屏幕坐标由 runner 用 HWND
///      换算 —— Dart 拿不到窗口在屏幕上的位置，让 native 去猜窗口则是安全缺口；
///   2. [set] 返回 false = 没锁上（切虚拟桌面 / UAC 安全桌面 / 无前台窗口），
///      调用方必须按「未锁定」处理，不能显示成已锁定；
///   3. [clear] 幂等，且必须在解锁、失焦、dispose、会话结束时调用：系统不会自动解除。
abstract class CursorClip {
  Future<bool> set(Rect physicalClientRect);

  Future<void> clear();
}

/// 生产实现：`nycdesk/cursor_clip` 通道，由 `windows/runner/CursorClipBridge` 处理。
class MethodChannelCursorClip implements CursorClip {
  const MethodChannelCursorClip({
    this.channel = const MethodChannel('nycdesk/cursor_clip'),
  });

  final MethodChannel channel;

  @override
  Future<bool> set(Rect rect) async {
    try {
      // 四元组按位置传：native 侧只做一次列表解包，不需要键查找
      //（少一份与 native_texture_bridge 重复的参数解析代码）。
      final bool? applied = await channel.invokeMethod<bool>(
        'setCursorClip',
        <int>[
          rect.left.round(),
          rect.top.round(),
          rect.right.round(),
          rect.bottom.round(),
        ],
      );
      return applied ?? false;
    } on MissingPluginException {
      // 非 Windows / 未编 runner 的环境没有这条通道：当作「不支持锁定」，
      // 而不是假装成功 —— 光标没被夹住却显示锁定态就是安全缺口。
      return false;
    } on PlatformException {
      return false;
    }
  }

  @override
  Future<void> clear() async {
    try {
      await channel.invokeMethod<void>('clearCursorClip');
    } on MissingPluginException {
      // 没有通道就没有夹取需要清。
    } on PlatformException {
      // 清除失败没有可做的补救：夹取随窗口失焦/销毁由 runner 兜底清。
    }
  }
}
