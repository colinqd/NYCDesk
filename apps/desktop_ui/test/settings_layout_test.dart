// 设置页的版面与去重口径（NYCD-184 第二批，规格 `nycd-settings-ia-spec.md`）。
//
// 这里钉住三件事，都是"重排最容易改坏、又最容易假装做到了"的：
//   1. 四组的**顺序**：被控端 → 主控端 → 信令服务器 → 通用；
//   2. 每个设置**只有一个可编辑的地方**：被删掉的五个 key 在设置页 findsNothing，
//      而它们的新家（被控端页的端口 / 媒体授权卡、信令服务器管理面板）存在；
//   3. 页面在 1200×800 下不溢出（长页面靠滚动，不靠缩字号）。
//
// 旧口径「首屏 ≤4 项 + 一次点击折进高级」随 IA 一起作废：新结构是"按角色分区、每组一次看全"，
// 首屏项数不再是判据，"同一设置只有一个可编辑处"才是。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/controlled/autostart.dart';

import 'support/expect_keys.dart';
import 'support/fake_commands.dart';
import 'support/fake_signaling_servers.dart';
import 'support/settings_page_harness.dart';

Future<void> _pumpFull(WidgetTester tester, {Size size = kTallSettingsWindow}) async {
  await pumpSettingsPage(
    tester,
    size: size,
    autostart: AutostartController(
      commands: autostartRunner(),
      executablePath: r'C:\app\nycdesk_desktop_ui.exe',
      isWindows: true,
    ),
    unlockService: unlockControlWith(<CtlResponse>[
      (
        args: <String>['status', '--json'],
        code: 0,
        output: '{"service":"running","running":true,"available":true,'
            '"reason":"正在运行"}'
      ),
    ]),
    // 列表里放一台有 pin 的服务器：两处选择器与唯一的管理面板说的是同一份数据。
    signalingServers: await loadedSignalingServers(
      list: SignalingServerList(servers: <SignalingServerEntry>[kPinnedServer]),
    ),
  );
}

void main() {
  testWidgets('四组顺序固定：被控端 → 主控端 → 信令服务器 → 通用', (WidgetTester tester) async {
    await pumpSettingsPage(tester);
    // 位置按 y 递增；组标题与组内的第一项都要在。
    final List<double> ys = <String>[
      'settingsControlledGroup',
      'settingsControllerGroup',
      'settingsServersGroup',
      'settingsGeneralGroup',
    ].map((String key) => tester.getTopLeft(find.byKey(Key(key))).dy).toList();
    for (int i = 1; i < ys.length; ++i) {
      expect(ys[i], greaterThan(ys[i - 1]), reason: '第 ${i + 1} 组必须在第 $i 组下面');
    }
    expect(find.text('被控端'), findsOneWidget);
    expect(find.text('主控端'), findsOneWidget);
    expect(find.text('信令服务器'), findsWidgets);
    expect(find.text('通用'), findsOneWidget);
  });

  testWidgets('被控端组：配对码 + 直连（端口事实 / TLS / 画面质量）+ 信令服务器选择器',
      (WidgetTester tester) async {
    await _pumpFull(tester);

    expectKey('settingsPairCodeField');
    // 同一句"保存在本机…"只出现一次（规格 §3）。
    expect(find.textContaining('保存在本机'), findsOneWidget);

    // 历史与建议值：这一组里能看到端口**事实**与去哪改，而不是一个输入框。
    expectKey('settingsListenPortFact');
    expectKey('settingsListenPortHint');
    expectKey('settingsTlsSwitch');
    expectKey('settingsQualityGroup');
    expectKey('settingsQualityEffective');
    expectKey('settingsQualityPreset_sharp');

    // 服务端选择器（被控端模式）与注册状态：只读。
    expectKey('settingsControlledSignalingSelector');
    expectKey('settingsSignalingRegistration');
    expectKey('settingsSaveControlledButton');
  });

  testWidgets('主控端组：默认端口说明 + 历史连接 + 同一个选择器', (WidgetTester tester) async {
    await _pumpFull(tester);
    expectKey('settingsControllerGroup');
    expectKey('settingsControllerDefaultPort');
    expectKey('settingsClearHistoryButton');
    // 历史为空时明说"连过之后才会出现"。
    expectKey('settingsHistoryEmpty');
    expectKey('settingsControllerSignalingSelector');
    // 同一个选择器组件、同一份数据：两处都能选中同一台，管理面板只有一份。
    expectKey('settingsControlledSignalingChip-${kPinnedServer.addr}');
    expectKey('settingsControllerSignalingChip-${kPinnedServer.addr}');
    expectKey('settingsSignalingServerRow-${kPinnedServer.addr}');
  });

  testWidgets('信令服务器：唯一的管理面板（列表 + 添加 / 编辑 / 删除）', (WidgetTester tester) async {
    final page = await loadedSignalingServers();
    await pumpSettingsPage(tester, signalingServers: page);
    expectKey('settingsServersGroup');
    expectKey('settingsSignalingServerAdd');
    // 管理面板的空表说明也在（它是"添加之后才能用"的入口）。
    expectKey('settingsSignalingServersEmpty');
  });

  testWidgets('通用组：启动 / 安全与身份 / 远程解锁 / 诊断 / 关于', (WidgetTester tester) async {
    await _pumpFull(tester);
    expectKey('settingsGeneralGroup');
    expectKey('settingsStartupSection');
    expectKey('settingsAutostartSwitch');
    expectKey('settingsUnlockServiceSwitch');
    expectKey('settingsDiagnosticsSwitch');
    expectKey('settingsFingerprint');
    expectKey('settingsResetIdentityButton');
    expectKey('settingsManifestPathField');
    expectKey('settingsImportManifestButton');
    expectKey('settingsTrustSection');
    expect(find.text('关于'), findsOneWidget);
    expect(find.textContaining('Windows / Linux 桌面端'), findsOneWidget);
  });

  testWidgets('去重：与角色页重复的五项不再出现在设置页（且新位置有入口）',
      (WidgetTester tester) async {
    await _pumpFull(tester);

    // ① 监听端口：可编辑的那一处在被控端页（controlledDirectPortField）。
    expectNoKey('settingsListenPortField');
    // ② 允许远程输入 / 摄像头 / 麦克风：只在被控端页的媒体授权卡里。
    expectNoKey('settingsAllowInputSwitch');
    expectNoKey('settingsAllowCameraSwitch');
    expectNoKey('settingsAllowAudioSwitch');
    // ③ 端点配置（host/port 手填）：整段删除，被信令服务器管理面板取代。
    expectNoKey('settingsEndpointSection');
    expectNoKey('settingsHostField');
    expectNoKey('settingsPortField');
    expectNoKey('settingsSaveEndpointButton');
    // 界面上要能读到"它们去哪了"，而不是无声消失。
    expectKey('settingsMediaMovedNote');
    expect(find.textContaining('在被控端页修改'), findsOneWidget);
  });

  testWidgets('画面质量四项合成一张卡：预设在外、高级默认收起、一次点击后四项都在',
      (WidgetTester tester) async {
    await pumpSettingsPage(tester, advanced: false);
    expectKey('settingsQualityGroup');
    expectKey('settingsQualityPreset_balanced');
    // 高级四项默认不在树里（收起）。
    expectNoKey('settingsFpsSelector');
    expectNoKey('settingsBitrateDropdown');
    expectNoKey('settingsMaxWidthDropdown');
    expectNoKey('settingsCaptureDropdown');

    await expandAdvanced(tester);
    for (final String key in <String>[
      'settingsFpsSelector',
      'settingsBitrateDropdown',
      'settingsMaxWidthDropdown',
      'settingsCaptureDropdown',
    ]) {
      expectKey(key);
    }
  });

  testWidgets('1200×800 下不溢出（长页面靠滚动）', (WidgetTester tester) async {
    await _pumpFull(tester, size: kSettingsWindow);
    expect(tester.takeException(), isNull);
    expectKey('settingsControlledGroup');
  });

  testWidgets('被删掉的东西不再出现（pin 编辑、恢复配置默认、身份内部路径、manifest 明细）',
      (WidgetTester tester) async {
    await _pumpFull(tester);

    // pin 编辑入口：用户层 pins 在生产路径上没有任何读取方（见报告与 docs）。
    expectNoKey('settingsPinField0');
    expect(find.textContaining('不固定服务器身份'), findsNothing);
    // 「恢复配置默认」在配对页「高级」里已经有一个（endpointResetButton）。
    expectNoKey('settingsResetEndpointButton');
    // 信令服务器改由列表管（设置 → 信令服务器 / 被控页 / 主控页），旧的三个字段不许出现。
    expectNoKey('settingsSignalingHostField');
    expectNoKey('settingsSignalingPortField');
    expectNoKey('settingsSignalingPinField');
    expectNoKey('settingsSignalingTip');
    // 身份的内部路径与 CNG 容器名：用户无从操作。
    expectNoKey('settingsIdentityDir');
    expectNoKey('settingsContainerName');
    expect(find.text('设备 ID'), findsNothing);
    // manifest 明细行（版本/key_id/有效期/pins）：排障看日志，不占设置页。
    expectNoKey('settingsTrustPins');
    expect(find.text('内容版本'), findsNothing);
  });
}
