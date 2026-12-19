// 被控页的搭台：被控页在五六个用例文件里都要被端起来（版面、文案搬迁、状态机）。
//
// 为什么抽出来：窗口、主题、`ControlledPage` 的三四个注入口在每个文件里都写一遍，
// 改一个参数就得改五处；dup 门禁盯的正是这种复制（CREW.md 的"新测试先找 support/"）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/lan_addresses.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_page.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';

/// 把被控页端起来。[settingsStore] 为 null 时端口/配对码看得到但存不下
/// （与嵌入模式同一口径）；「画面质量」已经搬到设置页（用户 2026-12-18），不在这页。
Future<void> pumpControlledPage(
  WidgetTester tester,
  ControlledSessionController controller, {
  Future<List<LanAdapter>> Function()? lanAdapterProbe,
  SettingsStore? settingsStore,
  ValueChanged<DesktopSettings>? onSettingsChanged,
  SignalingServersController? signalingServers,
}) async {
  await tester.pumpWidget(MaterialApp(
    theme: ThemeData(colorScheme: ColorScheme.fromSeed(seedColor: const Color(0xFF2F81F7))),
    home: ControlledPage(
      controller: controller,
      lanAdapterProbe: lanAdapterProbe,
      settingsStore: settingsStore,
      onSettingsChanged: onSettingsChanged,
      signalingServers: signalingServers,
    ),
  ));
}

/// 点「开启监听」：它现在住在页面下半段的「开启监听」卡里（用户 2026-12-18），
/// 800×600 的默认测试窗口装不下整页。先滚进视口再点，用例才不该被窗口尺寸绑架。
Future<void> tapStartListening(WidgetTester tester) async {
  final Finder button = find.byKey(const Key('controlledAllowButton'));
  await tester.ensureVisible(button);
  await tester.pump();
  await tester.tap(button);
  await tester.pump();
}

/// 切到「信令服务器」那一组：被控页的字段按组显示，信令相关的断言必须先切过去。
Future<void> showControlledSignalingMode(WidgetTester tester) async {
  final Finder segment = find.byKey(const Key('controlledModeSignaling'));
  // 页面可滚：小窗口下分段控件可能在首屏之外，先滚进来再点，别让断言去猜"它在不在视口里"。
  await tester.ensureVisible(segment);
  await tester.pump();
  await tester.tap(segment);
  await tester.pump();
}

/// 展开被控页「画面质量 → 高级」（帧率 / 码率 / 最大宽度 / 捕获源）。
///
/// 已经展开时不再点：再点一次会把它收起来，断言就会莫名其妙地失败。
Future<void> expandQualityAdvanced(WidgetTester tester) async {
  final Finder section = find.byKey(const Key('controlledQualityAdvanced'));
  if (section.evaluate().isEmpty) {
    return;
  }
  if (find.byKey(const Key('controlledQualityAdvancedBody')).evaluate().isNotEmpty) {
    return;
  }
  await tester.ensureVisible(section);
  await tester.pumpAndSettle();
  await tester.tap(section);
  await tester.pumpAndSettle();
}
