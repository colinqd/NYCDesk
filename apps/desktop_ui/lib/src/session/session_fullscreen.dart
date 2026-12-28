// 会话页全屏/窗口切换的窗口能力（D3，NYCD-450）。
//
// 抽成接口是为了 widget 测试能注入假实现：真实实现走 window_manager 插件，
// 测试里没有插件，直接调会抛 MissingPluginException。生产路径由 main() 注入
// [WindowManagerSessionFullscreen]。

import 'package:window_manager/window_manager.dart';

abstract class SessionFullscreen {
  Future<bool> isFullscreen();
  Future<void> setFullscreen(bool value);
}

class WindowManagerSessionFullscreen implements SessionFullscreen {
  const WindowManagerSessionFullscreen();

  @override
  Future<bool> isFullscreen() => windowManager.isFullScreen();

  @override
  Future<void> setFullscreen(bool value) => windowManager.setFullScreen(value);
}
