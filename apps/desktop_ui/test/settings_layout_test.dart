// 设置页的版面口径：首屏只放日常要调的，其余一次点击折进「高级」。
//
// 用户 2026-12-03 的反馈是"设置页太长、不需要的内容可以删"。所以这里把"短"钉成一个
// 可判定的数字，而不是靠眼睛看：
//   * 首屏（不展开任何折叠区）的设置项 ≤ 4，且在 1200×800 窗口里不用滚动就能全部看到；
//   * 首屏不存在"声明之外"的控件——多留一个下拉框也算超；
//   * 折叠区一展开，运维要的那几项必须都在（端点地址、捕获级别、单独的分辨率/码率、
//     身份、manifest 导入、诊断开关）。
//
// 为什么按这四种控件算"设置项"：它们是人会去拨的东西（开关、文本框、单选/多选、下拉）。
// 同一行的 ChoiceChip 组算一项——人是"选一档"，不是"选四个"。ExpansionTile 不算：
// 它是入口，不是设置。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/autostart.dart';

import 'support/expect_keys.dart';
import 'support/fake_commands.dart';
import 'support/settings_page_harness.dart';

/// 首屏允许出现的设置项。数量上限由本表长度决定（≤ 4）。
const List<String> kFirstScreenItemKeys = <String>[
  'settingsQualityGroup',
  'settingsPairCodeField',
  'settingsAutostartSwitch',
  'settingsUnlockServiceSwitch',
];

bool _isSettingControl(Widget widget) =>
    widget is SwitchListTile ||
    widget is SegmentedButton ||
    widget is TextField ||
    widget is DropdownButtonFormField ||
    widget is ChoiceChip;

bool _isInside(Element element, List<Finder> anchors) {
  for (final Finder anchor in anchors) {
    final Set<Element> owners = anchor.evaluate().toSet();
    if (owners.contains(element)) {
      return true;
    }
    bool found = false;
    element.visitAncestorElements((Element ancestor) {
      if (owners.contains(ancestor)) {
        found = true;
        return false;
      }
      return true;
    });
    if (found) {
      return true;
    }
  }
  return false;
}

/// 首屏设置项数：声明项（存在才算）+ 不在声明项里的控件（每个各算一项）。
///
/// 后半段是这条断言能变红的关键：删剩一个下拉框、或有人往里加一个新开关，
/// 它不在声明表里，就会被数进来。
int firstScreenItemCount(WidgetTester tester) {
  final List<Finder> declared =
      kFirstScreenItemKeys.map((String key) => find.byKey(Key(key))).toList();
  int items = declared.where((Finder finder) => finder.evaluate().isNotEmpty).length;
  for (final Element element in find.byWidgetPredicate(_isSettingControl).evaluate()) {
    if (!_isInside(element, declared)) {
      items++;
    }
  }
  return items;
}

Future<void> pumpWithStartup(WidgetTester tester, {bool withStartup = true}) {
  return pumpSettingsPage(
    tester,
    size: kSettingsWindow,
    autostart: withStartup
        ? AutostartController(
            commands: autostartRunner(),
            executablePath: r'C:\app\nycdesk_desktop_ui.exe',
            isWindows: true,
          )
        : null,
    unlockService: withStartup
        ? unlockControlWith(<CtlResponse>[
            (
              args: <String>['status', '--json'],
              code: 0,
              output: '{"service":"running","running":true,"available":true,'
                  '"reason":"正在运行"}'
            ),
          ])
        : null,
  );
}

void main() {
  testWidgets('首屏 ≤4 项，且 1200×800 里不滚动就能看完', (WidgetTester tester) async {
    await pumpWithStartup(tester);

    expect(kFirstScreenItemKeys.length, lessThanOrEqualTo(4));
    expect(
      firstScreenItemCount(tester),
      lessThanOrEqualTo(4),
      reason: '首屏只留日常要调的：画质（含帧率）、配对码、登录自启、远程解锁',
    );
    for (final String key in kFirstScreenItemKeys) {
      expectKey(key);
      final Rect rect = tester.getRect(find.byKey(Key(key)));
      expect(
        rect.bottom,
        lessThanOrEqualTo(kSettingsWindow.height),
        reason: '$key 必须整块落在首屏内（不滚动就能看到）',
      );
    }
    // 「高级」的入口也得在首屏里：折起来的东西用户看不见就等于没有。
    expect(
      tester.getRect(find.byKey(const Key('settingsAdvancedSection'))).bottom,
      lessThanOrEqualTo(kSettingsWindow.height),
      reason: '高级入口要在一屏之内，否则"一次点击看到"就不成立',
    );
  });

  testWidgets('不接线启动那两格时首屏只剩画质与配对码', (WidgetTester tester) async {
    await pumpWithStartup(tester, withStartup: false);

    expect(firstScreenItemCount(tester), 2);
    expectKey('settingsQualityGroup');
    expectKey('settingsPairCodeField');
    expectNoKey('settingsAutostartSwitch');
    expectNoKey('settingsUnlockServiceSwitch');
  });

  testWidgets('「高级」默认收起；一次点击后运维要的几项都在', (WidgetTester tester) async {
    await pumpWithStartup(tester);

    // 收起状态下连控件都不该被建出来（ExpansionTile 关着时不建子树）。
    expectNoKey('settingsHostField');
    expectNoKey('settingsCaptureDropdown');
    expectNoKey('settingsFingerprint');

    await expandAdvanced(tester);

    for (final String key in <String>[
      'settingsEndpointSource',
      'settingsHostField',
      'settingsPortField',
      'settingsSaveEndpointButton',
      'settingsCaptureDropdown',
      'settingsMaxWidthDropdown',
      'settingsBitrateDropdown',
      'settingsListenPortField',
      'settingsAllowInputSwitch',
      'settingsTlsSwitch',
      'settingsSaveControlledButton',
      'settingsFingerprint',
      'settingsResetIdentityButton',
      'settingsManifestPathField',
      'settingsImportManifestButton',
      'settingsDiagnosticsSwitch',
    ]) {
      expectKey(key);
    }
  });

  testWidgets('被删掉的东西不再出现（pin 编辑、恢复配置默认、身份内部路径、manifest 明细）',
      (WidgetTester tester) async {
    await pumpWithStartup(tester);
    await expandAdvanced(tester);

    // pin 编辑入口：用户层 pins 在生产路径上没有任何读取方（见报告与 docs）。
    expectNoKey('settingsPinField0');
    expectNoKey('settingsPinField3');
    expect(find.textContaining('不固定服务器身份'), findsNothing);
    // 「恢复配置默认」在配对页「高级」里已经有一个（endpointResetButton）。
    expectNoKey('settingsResetEndpointButton');
    // 信令服务器改由列表管（被控页 / 配对页），设置页整段删掉：
    // 三个旧字段与那段说明都不许再出现在任何折叠区里。
    expectNoKey('settingsSignalingHostField');
    expectNoKey('settingsSignalingPortField');
    expectNoKey('settingsSignalingPinField');
    expectNoKey('settingsSignalingTip');
    // 身份的内部路径与 CNG 容器名：用户无从操作，设备 ID 只是短指纹加前缀。
    expectNoKey('settingsIdentityDir');
    expectNoKey('settingsContainerName');
    expect(find.text('设备 ID'), findsNothing);
    // manifest 明细行（版本/key_id/有效期/pins）：排障看日志，不占设置页。
    expectNoKey('settingsTrustPins');
    expect(find.text('内容版本'), findsNothing);
  });
}
