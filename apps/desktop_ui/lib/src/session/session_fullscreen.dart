// 会话页全屏/窗口切换的窗口能力（D3，NYCD-450）。
//
// 抽成接口是为了 widget 测试能注入假实现：真实实现走 window_manager 插件，
// 测试里没有插件，直接调会抛 MissingPluginException。生产路径由 main() 注入
// [WindowManagerSessionFullscreen]。
//
// 范围说明（NYCD-451 low 5）：本批只切窗口全屏，不隐藏 AppShell 的顶栏/侧栏，
// 画面仍会被壳 chrome 裁一圈；隐藏壳 chrome / 独立会话窗属于 D7（批 3），
// 不在本批范围。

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
