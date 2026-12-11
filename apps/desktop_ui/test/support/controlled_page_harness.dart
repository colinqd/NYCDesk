// 被控页的搭台：被控页在五六个用例文件里都要被端起来（版面、文案搬迁、状态机）。
//
// 为什么抽出来：窗口、主题、`ControlledPage` 的三四个注入口在每个文件里都写一遍，
// 改一个参数就得改五处；dup 门禁盯的正是这种复制（CREW.md 的"新测试先找 support/"）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_page.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';

/// 把被控页端起来。[settingsStore] 为 null 时「画面质量」与 TLS 那一行不画
/// （没有地方存，给一个改不动的控件更糟）——所以断言这两块的用例必须注入一个 store。
Future<void> pumpControlledPage(
  WidgetTester tester,
  ControlledSessionController controller, {
  Future<List<String>> Function()? lanAddressProbe,
  SettingsStore? settingsStore,
  ValueChanged<DesktopSettings>? onSettingsChanged,
  SignalingServersController? signalingServers,
  VoidCallback? onOpenLogs,
}) async {
  await tester.pumpWidget(MaterialApp(
    theme: ThemeData(colorScheme: ColorScheme.fromSeed(seedColor: const Color(0xFF2F81F7))),
    home: ControlledPage(
      controller: controller,
      lanAddressProbe: lanAddressProbe,
      settingsStore: settingsStore,
      onSettingsChanged: onSettingsChanged,
      signalingServers: signalingServers,
      onOpenLogs: onOpenLogs,
    ),
  ));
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
