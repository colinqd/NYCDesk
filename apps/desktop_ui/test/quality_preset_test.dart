// 画质预设：分辨率与码率一次给对，且旧的低画质设置只被纠正一次。
//
// 用户实测「收到的图像太差」，查出来是设置里躺着 `--max-width 640 --bitrate 300`。
// 那不是他决定的清晰度——是两个下拉框各被调了一半的结果。人对"清晰"只有一个概念，
// 所以界面也只能给他一个旋钮。
//
// 位置变更史：COL-249（2026-12-10）搬到被控端页；2026-12-18 又搬回**设置页**
// （「设备信息」下方）——被控端页只留「选方式 → 配对码 → 开启监听」三步。
// 下面几条 widget 用例因此端的是设置页，键前缀仍是 `controlledQuality*`。

import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'support/controlled_fakes.dart';
import 'support/controlled_page_harness.dart';
import 'support/expect_keys.dart';
import 'support/fake_settings_store.dart';
import 'support/settings_page_harness.dart';

void main() {
  group('三档映射', () {
    test('清晰：不缩放 + 4000 kbps', () {
      final ControlledSettings settings = const ControlledSettings()
          .withQualityPreset(QualityPreset.sharp);
      expect(settings.maxWidth, 0);
      expect(settings.bitrateKbps, 4000);
      expect(settings.qualityPreset, QualityPreset.sharp);
    });

    test('均衡：≤1280 宽 + 2000 kbps', () {
      final ControlledSettings settings = const ControlledSettings()
          .withQualityPreset(QualityPreset.balanced);
      expect(settings.maxWidth, 1280);
      expect(settings.bitrateKbps, 2000);
      expect(settings.qualityPreset, QualityPreset.balanced);
    });

    test('省流：≤960 宽 + 800 kbps', () {
      final ControlledSettings settings = const ControlledSettings()
          .withQualityPreset(QualityPreset.economy);
      expect(settings.maxWidth, 960);
      expect(settings.bitrateKbps, 800);
      expect(settings.qualityPreset, QualityPreset.economy);
    });

    test('自定义档不动现值；两个值都不等于任何预设时显示为自定义', () {
      const ControlledSettings custom = ControlledSettings(maxWidth: 640, bitrateKbps: 3000);
      expect(custom.qualityPreset, QualityPreset.custom);
      expect(custom.withQualityPreset(QualityPreset.custom).maxWidth, 640);
      expect(custom.withQualityPreset(QualityPreset.custom).bitrateKbps, 3000);
    });
  });

  group('分辨率 × 码率的地板（与宿主 ResolutionBitrateFloor 同一张表）', () {
    test('分档与边界：1080p 档 1200、720p 档 700、540p 及更小 400', () {
      expect(qualityFloorKbps(0), 1200, reason: '不缩放 = 宽度未知，按最高档');
      expect(qualityFloorKbps(1920), 1200);
      expect(qualityFloorKbps(1600), 1200);
      expect(qualityFloorKbps(1599), 700);
      expect(qualityFloorKbps(1280), 700);
      expect(qualityFloorKbps(1100), 700);
      expect(qualityFloorKbps(1099), 400);
      expect(qualityFloorKbps(960), 400);
      expect(qualityFloorKbps(640), 400);
    });

    test('每一档的最小可选码率都是码率候选里 ≥ 地板的那一档', () {
      expect(minBitrateForWidth(0), 1500);
      expect(minBitrateForWidth(1280), 800);
      expect(minBitrateForWidth(960), 800);
      expect(minBitrateForWidth(640), 800);
    });

    test('违规组合被纠正：保分辨率、抬码率', () {
      final QualityFloorFix? unscaled = fixQualityFloor(0, 300);
      expect(unscaled, isNotNull);
      expect(unscaled!.bitrateKbps, 1500);
      expect(unscaled.floorKbps, 1200);
      expect(unscaled.message, contains('不缩放'));
      expect(unscaled.message, contains('至少要 1200 kbps'));
      expect(unscaled.message, contains('已改成 1500 kbps'));

      final QualityFloorFix? wide = fixQualityFloor(1280, 300);
      expect(wide!.bitrateKbps, 800);
      expect(wide.message, contains('至少要 700 kbps'));
    });

    test('合法组合一个字都不动（含 0 = 不限制）', () {
      expect(fixQualityFloor(0, 4000), isNull);
      expect(fixQualityFloor(0, 1500), isNull);
      expect(fixQualityFloor(1280, 800), isNull);
      expect(fixQualityFloor(960, 800), isNull);
      expect(fixQualityFloor(0, 0), isNull);
    });

    test('三档预设全部合法——预设本身就是按地板定的', () {
      for (final QualityPreset preset in QualityPreset.values) {
        if (!preset.isPreset) {
          continue;
        }
        expect(
          fixQualityFloor(preset.maxWidth!, preset.bitrateKbps!),
          isNull,
          reason: '${preset.label} 必须能保存',
        );
      }
    });
  });

  group('旧设置的一次性迁移', () {
    String legacy({bool migrated = false, int maxWidth = 640}) => '''
{
  "schema": 1,
  "controlled": {"max_width": $maxWidth, "bitrate_kbps": 300},
  "quality_migration": $migrated
}
''';

    test('640 宽 / 300 kbps 且没迁移过 → 切到均衡并留一句说明', () {
      final DesktopSettings settings = DesktopSettings.decode(legacy());

      expect(settings.controlled.maxWidth, 1280);
      expect(settings.controlled.bitrateKbps, 2000);
      expect(settings.qualityMigrationApplied, isTrue);
      expect(settings.qualityMigrationNotice, contains('已切到「均衡」'));
      expect(settings.qualityMigrationNotice, contains('640'));
    });

    test('不缩放（maxWidth == 0）+ 300 kbps 也要被迁移——用户现场那一组', () {
      final DesktopSettings settings = DesktopSettings.decode(legacy(maxWidth: 0));

      expect(settings.controlled.maxWidth, 1280);
      expect(settings.controlled.bitrateKbps, 2000);
      expect(settings.qualityMigrationApplied, isTrue);
      expect(settings.qualityMigrationNotice, contains('不缩放'),
          reason: '0 宽不是「≤ 0 宽」，文案必须说人话');
    });

    test('迁移只触发一次：写回后再次解析不再改', () {
      final DesktopSettings first = DesktopSettings.decode(legacy());
      final DesktopSettings second = DesktopSettings.decode(first.encode());

      expect(second.controlled.maxWidth, 1280);
      expect(second.controlled.bitrateKbps, 2000);
      expect(second.qualityMigrationNotice, isNull);
      expect(second.qualityMigrationApplied, isTrue);
    });

    test('迁移过之后用户自己调回 640/800：不许再被覆盖', () {
      final DesktopSettings settings = DesktopSettings.decode('''
{
  "schema": 1,
  "controlled": {"max_width": 640, "bitrate_kbps": 800},
  "quality_migration": true
}
''');
      expect(settings.controlled.maxWidth, 640);
      expect(settings.controlled.bitrateKbps, 800);
      expect(settings.qualityMigrationNotice, isNull, reason: '用户手动改的合法值不该每次启动都被纠正');
    });

    test('违规组合不受迁移旗子保护：地板是硬约束，每次读到都纠正', () {
      final DesktopSettings settings = DesktopSettings.decode('''
{
  "schema": 1,
  "controlled": {"max_width": 0, "bitrate_kbps": 300},
  "quality_migration": true
}
''');
      expect(settings.controlled.maxWidth, 0, reason: '纠正方向是保分辨率');
      expect(settings.controlled.bitrateKbps, 1500);
      expect(settings.qualityMigrationApplied, isTrue);
      expect(settings.qualityMigrationNotice, contains('已改成 1500 kbps'));
    });

    test('正常设置不触发迁移', () {
      final DesktopSettings settings = DesktopSettings.decode('''
{"schema": 1, "controlled": {"max_width": 1280, "bitrate_kbps": 2000}}
''');
      expect(settings.qualityMigrationApplied, isFalse);
      expect(settings.qualityMigrationNotice, isNull);
    });
  });

  testWidgets('设置页：选均衡会把两个值一起写进去，并如实显示当前生效', (WidgetTester tester) async {
    final List<DesktopSettings> saved = <DesktopSettings>[];
    await _pumpControlledWithQuality(
      tester,
      const DesktopSettings(controlled: ControlledSettings(maxWidth: 640, bitrateKbps: 800)),
      onSettingsChanged: saved.add,
    );

    final ChoiceChip balanced = tester.widget<ChoiceChip>(
      find.byKey(const Key('controlledQualityPreset_balanced')),
    );
    expect(balanced.selected, isFalse, reason: '640/800 不属于任何预设，应显示为自定义');

    await tapVisible(tester, 'controlledQualityPreset_balanced');

    expect(saved.last.controlled.maxWidth, 1280);
    expect(saved.last.controlled.bitrateKbps, 2000);
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledQualityEffective'))).data,
      contains('≤ 1280 宽 · ≤ 2000 kbps'),
    );
    expect(
      tester.widget<ChoiceChip>(find.byKey(const Key('controlledQualityPreset_balanced'))).selected,
      isTrue,
    );
  });

  testWidgets('设置页：迁移说明会显示出来，改档位后撤掉', (WidgetTester tester) async {
    await _pumpControlledWithQuality(
      tester,
      const DesktopSettings(
        controlled: ControlledSettings(maxWidth: 1280, bitrateKbps: 2000),
        qualityMigrationApplied: true,
        qualityMigrationNotice: '检测到旧的省流设置，已切到「均衡」',
      ),
    );

    expectKey('controlledQualityMigrationNotice');

    await tapVisible(tester, 'controlledQualityPreset_economy');

    expectNoKey('controlledQualityMigrationNotice');
  });

  test('load() 会把迁移结果写回文件，第二次启动不再提示', () async {
    final (SettingsStore store, String path) = writeTempSettings(
      '{"schema": 1, "controlled": {"max_width": 640, "bitrate_kbps": 300}}',
    );
    final DesktopSettings first = await store.load();

    expect(first.controlled.maxWidth, 1280);
    expect(first.qualityMigrationNotice, isNotNull);
    final String onDisk = File(path).readAsStringSync();
    expect(onDisk, contains('"max_width": 1280'), reason: '下次启动必须直接是均衡档');
    expect(onDisk, contains('"quality_migration": true'));

    final DesktopSettings second = await SettingsStore(paths: SettingsPaths(path: path)).load();
    expect(second.qualityMigrationNotice, isNull, reason: '迁移只提示一次');
    expect(second.controlled.bitrateKbps, 2000);
  });

  test('load()：不缩放 + 300 kbps 也只剩一次提示，写回的已经是合法组合', () async {
    final (SettingsStore store, String path) = writeTempSettings(
      '{"schema": 1, "controlled": {"max_width": 0, "bitrate_kbps": 300}}',
    );
    final DesktopSettings first = await store.load();

    expect(first.controlled.maxWidth, 1280, reason: '用户现场那一组必须被迁到均衡');
    expect(first.controlled.bitrateKbps, 2000);
    expect(first.qualityMigrationNotice, contains('不缩放'));
    expect(File(path).readAsStringSync(), contains('"quality_migration": true'));

    final DesktopSettings second = await SettingsStore(paths: SettingsPaths(path: path)).load();
    expect(second.qualityMigrationNotice, isNull, reason: '第二次启动不该再提示');
    expect(second.controlled.bitrateKbps, 2000);
  });

  testWidgets('设置页：1080p 上选 300 kbps 会被当场纠正，写盘写不进 300',
      (WidgetTester tester) async {
    final List<DesktopSettings> saved = <DesktopSettings>[];
    // 单独调码率的下拉框收在「高级」里（首屏只给档位）：展开之后这一档在
    // 「不缩放（1080p）」上撑不住。
    await _pumpControlledWithQuality(
      tester,
      const DesktopSettings(
        controlled: ControlledSettings(pairCode: '123456', maxWidth: 0, bitrateKbps: 2000),
      ),
      onSettingsChanged: saved.add,
    );
    await expandQualityAdvanced(tester);

    await tapVisible(tester, 'controlledBitrateDropdown');
    await tester.tap(find.text('300 kbps').last);
    await tester.pumpAndSettle();

    expect(
      tester.widget<Text>(find.byKey(const Key('controlledQualityEffective'))).data,
      contains('1500 kbps'),
      reason: '非法组合不许留在盘上',
    );
    expect(find.textContaining('已改成 1500 kbps'), findsOneWidget,
        reason: '必须当面说清改成了什么');

    expect(saved, isNotEmpty);
    expect(saved.last.controlled.bitrateKbps, 1500);
    expect(saved.last.encode(), contains('"bitrate_kbps": 1500'));
    expect(saved.last.encode(), isNot(contains('"bitrate_kbps": 300')));
    expect(saved.last.controlled.pairCode, '123456',
        reason: '改画质不许把被控端页写下的配对码冲掉');
  });

  testWidgets('设置页：违规的设置进页面也照原样显示，改一次就被纠正', (WidgetTester tester) async {
    // 纠正只发生在 decode（`DesktopSettings.load`）与写盘（`_applyQuality`）两处；
    // 页面本身不改别人的盘 —— 直接注入一份违规值，界面如实显示，用户一动就纠正。
    await _pumpControlledWithQuality(
      tester,
      const DesktopSettings(controlled: ControlledSettings(maxWidth: 0, bitrateKbps: 300)),
    );

    expect(
      tester.widget<Text>(find.byKey(const Key('controlledQualityEffective'))).data,
      contains('300 kbps'),
    );
    await expandQualityAdvanced(tester);
    await tester.tap(find.byKey(const Key('controlledFps-60')));
    await tester.pumpAndSettle();
    expect(find.textContaining('已改成 1500 kbps'), findsOneWidget);
  });
}

/// 端设置页并注入一份设置：画质卡只在有 store 时渲染（没有地方存就不给假控件）。
Future<void> _pumpControlledWithQuality(
  WidgetTester tester,
  DesktopSettings initial, {
  ValueChanged<DesktopSettings>? onSettingsChanged,
}) async {
  final FakeLauncher launcher = FakeLauncher();
  final ControlledSessionController controller = ControlledSessionController(
    hostInstances: FakeHostInstanceService(),
    launcher: launcher,
    fixedPairCode: () => '246810',
    // widget 测试里不排周期计时器：留着它只会在用例结束时变成"A Timer is still pending"。
    adoptedProbeInterval: null,
  );
  addTearDown(controller.dispose);
  await pumpSettingsPage(
    tester,
    initial: initial,
    settingsStore: FakeSettingsStore(initial: initial),
    onSettingsChanged: onSettingsChanged,
    controlled: controller,
  );
}

/// 临时设置文件：每个用例只差那份 JSON，目录与清理不该各抄一遍（dup 门禁盯着这里）。
///
/// 刻意用同步 IO：`testWidgets` 的测试体跑在 FakeAsync 里，`Directory.createTemp()` 这类
/// 真异步调用在那里永远不会 resume（症状正是 `did not complete`，见 CREW.md）。
(SettingsStore, String) writeTempSettings(String json) {
  final Directory dir = Directory.systemTemp.createTempSync('nycdesk-quality-settings');
  addTearDown(() => dir.delete(recursive: true));
  final String path = '${dir.path}/desktop-settings.json';
  File(path).writeAsStringSync(json);
  return (SettingsStore(paths: SettingsPaths(path: path)), path);
}
