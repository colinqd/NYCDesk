// 设置页三个用例文件（版面 / 表单 / 画质）共用的一套搭台。
//
// 为什么抽出来：窗口尺寸、外壳、展开「高级」、按 Key 点一下这四段，在每个文件里都要
// 一字不差地写一遍；改一处就得改三处，而 dup 门禁盯的正是这种复制（CREW.md 的
// "新测试先找 support/ 里的夹具"）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/autostart.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/manifest_import.dart';
import 'package:nycdesk_desktop_ui/src/settings/settings_page.dart';
import 'package:nycdesk_desktop_ui/src/settings/unlock_service_control.dart';
import 'package:nycdesk_desktop_ui/src/trust/desktop_trust.dart';

import 'window.dart';

/// 一屏之内看完的窗口：1280×800 笔记本扣掉任务栏与本应用的导航条。
const Size kSettingsWindow = Size(1200, 800);

/// 只关心内容的用例给一个足够高的窗口，免得 `ensureVisible` 把断言变成"能不能滚"。
const Size kTallSettingsWindow = Size(1200, 2400);

Future<void> pumpSettingsPage(
  WidgetTester tester, {
  Size size = kTallSettingsWindow,
  EndpointStore? endpointStore,
  SettingsStore? settingsStore,
  DesktopTrust? trust,
  AutostartController? autostart,
  UnlockServiceControl? unlockService,
  DesktopSettings initial = const DesktopSettings(),
  ValueChanged<DesktopSettings>? onSettingsChanged,
  VoidCallback? onEndpointChanged,
  Future<ManifestInspection> Function(String path)? inspectManifest,
  bool advanced = false,
}) async {
  useFixedWindow(tester, size);
  await tester.pumpWidget(MaterialApp(
    home: Scaffold(
      body: SettingsPage(
        endpointStore: endpointStore,
        settingsStore: settingsStore,
        trust: trust,
        initialSettings: initial,
        onSettingsChanged: onSettingsChanged,
        onEndpointChanged: onEndpointChanged,
        inspectManifest: inspectManifest,
        autostart: autostart,
        unlockService: unlockService,
      ),
    ),
  ));
  await tester.pumpAndSettle();
  if (advanced) {
    await expandAdvanced(tester);
  }
}

/// 展开「高级」：先把折叠区滚进视口再点（窗口高度不同，不该让断言去管这个）。
Future<void> expandAdvanced(WidgetTester tester) async {
  final Finder tile = find.byKey(const Key('settingsAdvancedSection'));
  await tester.ensureVisible(tile);
  await tester.pumpAndSettle();
  await tester.tap(tile);
  await tester.pumpAndSettle();
}

Future<void> tapKey(WidgetTester tester, String key) async {
  final Finder finder = find.byKey(Key(key));
  await tester.ensureVisible(finder);
  await tester.pumpAndSettle();
  await tester.tap(finder);
  await tester.pumpAndSettle();
}
