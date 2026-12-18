// 启动即监听（设置页「监听自启」）：把设置里的一个布尔值翻译成**被控页三态按钮同一条链路**。
//
// 为什么单独一个函数、而不是在 main() 里写三行：
//   1. 这条规则要能被单测盯住（没开就什么都不做、开了方式真的从设置来），而 main() 在
//      widget 测试里跑不起来；
//   2. 「点按钮」与「自启」必须是同一条路。自启要是自己拼宿主参数，界面上显示的相位
//      （灰/黄/绿）就会和真实进程脱节 —— 那正是用户 2026-12-18 明确不许的「假状态」。
//
// 红线：它不生成配对码、不绕过冲突处置（盘点 → 接管/替换 → 起进程）。
// 没有配对码、端口被占这类失败，会照实落在被控页上，用户点开就能看到为什么没在监听。

import '../connect/link_mode.dart';
import '../settings/desktop_settings.dart';
import 'controlled_session_controller.dart';

/// 若设置里打开了「监听自启」，就按设置里的方式开始监听。返回这次是否真的发起了监听。
Future<bool> startAutoListen({
  required ControlledSessionController controller,
  required DesktopSettings settings,
  void Function(String message)? log,
}) async {
  if (!settings.autoListen) {
    return false;
  }
  // 页面按钮那道闸门（controlled_page.dart 的 _startListening）在这里必须同样存在：
  // 信令方式却没有可用服务器时，**不启动、也不静默降级直连**（人审 finding 3，NYCD-285）。
  // 静默降级的代价是用户以为"开机就是信令可达"，实际谁都找不到这台机器。
  if (settings.autoListenMode == LinkMode.signaling && controller.signalingAddress == null) {
    log?.call('auto_listen skipped reason=no_signaling_server');
    controller.reportAutoListenBlocked(
      '「信令服务器」方式需要先选一台已确认身份的服务器：这一轮没有自动开始监听（没有替你降级成直连）。'
      '去「连接方式 → 信令服务器」选一台并确认身份，或改成直连后再打开监听自启。',
    );
    return false;
  }
  // 先钉住这一轮的方式，再走 allow()：allow() 的 describe 与 start 都读 listenMode，
  // 分批设置会出现「按信令描述、按直连启动」这种界面看不出来的分叉。
  controller.setListenMode(settings.autoListenMode);
  log?.call('auto_listen mode=${settings.autoListenMode.name}');
  await controller.allow();
  return true;
}
