// 设置页几个用例文件（版面 / 表单 / 说明文字）共用的一套搭台。
//
// 为什么抽出来：窗口尺寸、外壳、按 Key 点一下这几段在每个文件里都要一字不差地写一遍；
// 改一处就得改四处，而 dup 门禁盯的正是这种复制（CREW.md 的"新测试先找 support/ 里的夹具"）。
//
// COL-249（2026-12-10）之后设置页只剩**一张「通用」卡**：角色相关的四组（被控端 /
// 主控端 / 信令服务器 / 媒体支持）已删，画质与高级折叠跟着搬到被控端页
// （夹具在 `controlled_page_harness.dart`，键前缀 `controlledQuality*`）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/identity_probe.dart';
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
  SettingsStore? settingsStore,
  DesktopTrust? trust,
  IdentityProbe? identityProbe,
  UnlockServiceControl? unlockService,
  VoidCallback? onStartPreview,
  DesktopSettings initial = const DesktopSettings(),
  ValueChanged<DesktopSettings>? onSettingsChanged,
  VoidCallback? onEndpointChanged,
  Future<ManifestInspection> Function(String path)? inspectManifest,
}) async {
  useFixedWindow(tester, size);
  await tester.pumpWidget(MaterialApp(
    home: Scaffold(
      body: SettingsPage(
        settingsStore: settingsStore,
        trust: trust,
        identityProbe: identityProbe,
        initialSettings: initial,
        onSettingsChanged: onSettingsChanged,
        onEndpointChanged: onEndpointChanged,
        inspectManifest: inspectManifest,
        unlockService: unlockService,
        onStartPreview: onStartPreview,
      ),
    ),
  ));
  await tester.pumpAndSettle();
}

Future<void> tapKey(WidgetTester tester, String key) async {
  final Finder finder = find.byKey(Key(key));
  await tester.ensureVisible(finder);
  await tester.pumpAndSettle();
  await tester.tap(finder);
  await tester.pumpAndSettle();
}

/// 假身份探针：本机没有宿主也能把「设备信息」卡渲染成"读到了"的样子。
///
/// 只在测试里用：真探针会起 `nycdesk_host.exe --print-identity`，widget 测试不能依赖本机安装。
class FakeIdentityProbe extends IdentityProbe {
  FakeIdentityProbe(this.snapshot)
      : super(appDirectory: 'C:/nycdesk-test', environment: const <String, String>{});

  final IdentitySnapshot snapshot;

  @override
  Future<IdentitySnapshot> read() async => snapshot;
}

/// 一张"读到了身份"的快照：ID / 指纹 / 容器名都在，和宿主真实输出的形状一致。
IdentitySnapshot readyIdentity() => const IdentitySnapshot(
      shortFingerprint: '0123456789abcdef',
      deviceId: 'nycdesk-host-0123456789abcdef',
      directory: r'C:\Users\x\AppData\Local\NYCDesk\identity',
      containerName: 'NYCDesk.DeviceIdentity.0123456789abcdef',
    );
