// 设置页的版面与去重口径（NYCD-184 第二批的"只有一个可编辑处"，COL-249 收口到全局项）。
//
// 这里钉住三件事，都是"删东西最容易删不干净、又最容易假装做到了"的：
//   1. 设置页**只剩**一张「通用」卡：角色相关的四组（被控端 / 主控端 / 信令服务器 /
//      媒体支持）连 key 都不许回来；
//   2. 被删掉的每一项都能在**归属页面**找到同一个入口（这里断言设置页没有，
//      `controlled_page_test` / `pairing_page_test` 断言那边有）；
//   3. 页面在 1200×800 下不溢出（长页面靠滚动，不靠缩字号）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';

import 'support/expect_keys.dart';
import 'support/fake_commands.dart';
import 'support/fake_settings_store.dart';
import 'support/settings_page_harness.dart';

Future<void> _pumpFull(WidgetTester tester, {Size size = kTallSettingsWindow}) async {
  await pumpSettingsPage(
    tester,
    size: size,
    // 画面质量卡住在这一页（2026-12-18）：没有设置存储就不画（没有地方存），
    // 所以"它在不在"的断言必须注入一个 store 才有意义。
    settingsStore: FakeSettingsStore(),
    unlockService: unlockControlWith(<CtlResponse>[
      (
        args: <String>['status', '--json'],
        code: 0,
        output: '{"service":"running","running":true,"available":true,'
            '"reason":"正在运行"}'
      ),
      (
        args: <String>['auto-unlock', 'status', '--json'],
        code: 0,
        output: '{"enabled":false,"learned":false,"available":true,'
            '"reason":"自动解锁已关闭"}'
      ),
    ]),
  );
}

void main() {
  testWidgets('只剩「通用」一张卡：三张角色卡的 key 都不在树里', (WidgetTester tester) async {
    await pumpSettingsPage(tester);
    expectKey('settingsGeneralGroup');
    for (final String key in <String>[
      'settingsControlledGroup',
      'settingsControllerGroup',
      'settingsServersGroup',
    ]) {
      expectNoKey(key);
    }
  });

  testWidgets('只剩「通用」一张卡：四组的标题文字也不许留下', (WidgetTester tester) async {
    await pumpSettingsPage(tester);
    // 卡片删掉而标题还在，是最容易漏的一种"删到一半"。
    for (final String title in <String>['被控端', '主控端', '信令服务器', '媒体支持']) {
      expect(find.text(title), findsNothing, reason: '「$title」这组已经搬到它自己的页面');
    }
  });

  testWidgets('通用组的内容与顺序：设备信息 → 画面质量 → 安全与身份 → 远程解锁（界面预览已删）',
      (WidgetTester tester) async {
    await _pumpFull(tester);
    // 画面质量紧跟在设备信息下方（用户 2026-12-18）：它也是"这台机器是什么样"的一部分。
    expectVerticalOrder(tester, <String>[
      'settingsDeviceInfoCard',
      'controlledQualityCard',
      'settingsIdentitySection',
      'settingsManifestPathField',
      'settingsUnlockServiceSwitch',
    ]);
    // 2026-12-15 用户：设置页「界面预览（模拟）」卡片无用，整块删除。
    expect(find.byKey(const Key('settingsPreviewButton')), findsNothing);
    expect(find.text('关于'), findsOneWidget);
    expect(find.textContaining('Windows / Linux 桌面端'), findsOneWidget);
  });

  testWidgets('去重① 被控端相关项：端口 / 配对码 / TLS 不在设置页；画质已搬回设置页',
      (WidgetTester tester) async {
    await _pumpFull(tester);
    // 端口与配对码的唯一可编辑处仍然是被控端页（那一页才是动作发生的地方）。
    for (final String key in <String>[
      'settingsListenPortFact',
      'settingsListenPortHint',
      'settingsListenPortField',
      'settingsPairCodeField',
      'settingsTlsSwitch',
      'settingsSaveControlledButton',
    ]) {
      expectNoKey(key);
    }
    expect(find.textContaining('保存在本机'), findsNothing);
    expect(find.textContaining('在被控端页修改'), findsNothing);

    // 2026-12-18（用户）：画面质量从被控页搬回设置页、放在设备信息下方。
    // 旧的 `settingsQuality*` 那套键不复用（键名跟语义走），所以这里逐条确认它们没有回来；
    // "画质在本页"由 `controlledQualityCard` 与上面的顺序断言钉住。
    for (final String key in <String>[
      'settingsQualityGroup',
      'settingsQualityEffective',
      'settingsQualityPreset_sharp',
      'settingsQualityAdvanced',
      'settingsFpsSelector',
      'settingsBitrateDropdown',
      'settingsMaxWidthDropdown',
      'settingsCaptureDropdown',
    ]) {
      expectNoKey(key);
    }
    expectKey('controlledQualityCard');
    expectKey('controlledQualityPreset_sharp');
  });

  testWidgets('去重② 主控端相关项：默认端口说明 / 历史连接 / 选择器都不在设置页',
      (WidgetTester tester) async {
    await _pumpFull(tester);
    for (final String key in <String>[
      'settingsControllerDefaultPort',
      'settingsClearHistoryButton',
      'settingsHistoryEmpty',
      'settingsHistoryRow-192.168.1.20:7812',
      'settingsControllerSignalingSelector',
      'settingsSignalingRegistration',
      'settingsSignalingSelected',
    ]) {
      expectNoKey(key);
    }
  });

  testWidgets('去重③ 信令服务器：管理面板与「管理服务器…」入口都不在设置页',
      (WidgetTester tester) async {
    await _pumpFull(tester);
    for (final String key in <String>[
      'settingsControlledSignalingSelector',
      'settingsControlledSignalingChip-100.27.204.28:8443',
      'settingsControllerSignalingChip-100.27.204.28:8443',
      'settingsSignalingServerAdd',
      'settingsSignalingServersEmpty',
      'settingsSignalingServerRow-100.27.204.28:8443',
    ]) {
      expectNoKey(key);
    }
    expect(find.text('管理服务器…'), findsNothing);
  });

  testWidgets('去重④ 媒体与注入授权：设置项本身已删除，设置页不留任何痕迹',
      (WidgetTester tester) async {
    await _pumpFull(tester);
    for (final String key in <String>[
      'settingsMediaSupportCard',
      'settingsAllowInputSwitch',
      'settingsAllowCameraSwitch',
      'settingsAllowAudioSwitch',
      'settingsMediaRestartHint',
    ]) {
      expectNoKey(key);
    }
    expect(find.textContaining('摄像头'), findsNothing);
    expect(find.textContaining('麦克风'), findsNothing);
  });

  testWidgets('1200×800 下不溢出（长页面靠滚动）', (WidgetTester tester) async {
    await _pumpFull(tester, size: kSettingsWindow);
    expect(tester.takeException(), isNull);
    expectKey('settingsGeneralGroup');
  });

  testWidgets('被删掉的东西不再出现（pin 编辑、恢复配置默认、身份内部路径、manifest 明细）',
      (WidgetTester tester) async {
    await _pumpFull(tester);

    // pin 编辑入口：用户层 pins 在生产路径上没有任何读取方（见报告与 docs）。
    expectNoKey('settingsPinField0');
    expect(find.textContaining('不固定服务器身份'), findsNothing);
    // 「恢复配置默认」在配对页「高级」里已经有一个（endpointResetButton）。
    expectNoKey('settingsResetEndpointButton');
    // 信令服务器改由列表管（主控页 / 被控页），旧的三个字段不许出现。
    expectNoKey('settingsSignalingHostField');
    expectNoKey('settingsSignalingPortField');
    expectNoKey('settingsSignalingPinField');
    expectNoKey('settingsSignalingTip');
    // 身份的内部路径（目录）仍然不显示：用户无从操作。
    expectNoKey('settingsIdentityDir');
    // 设备 ID / 指纹 / 容器名要在设置页的「设备信息」卡里**显示**（全应用唯一一处），
    // 但只读——旧的那套可编辑 key 仍然不许回来。
    expectNoKey('settingsContainerName');
    expectKey('settingsDeviceInfoCard');
    expect(find.text('设备 ID'), findsNothing,
        reason: '没有探针时不画假 ID；有探针的读数由 settings_page_test 的用例盯');
    // manifest 明细行（版本/key_id/有效期/pins）：排障看日志，不占设置页。
    expectNoKey('settingsTrustPins');
    expect(find.text('内容版本'), findsNothing);
    // 开机自启由安装脚本注册的计划任务负责（NYCD-189），设置页不该有开关。
    expectNoKey('settingsStartupSection');
    expectNoKey('settingsAutostartSwitch');
  });
}
