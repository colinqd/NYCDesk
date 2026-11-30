// 画质预设：分辨率与码率一次给对，且旧的低画质设置只被纠正一次。
//
// 用户实测「收到的图像太差」，查出来是设置里躺着 `--max-width 640 --bitrate 300`。
// 那不是他决定的清晰度——是两个下拉框各被调了一半的结果。人对"清晰"只有一个概念，
// 所以界面也只能给他一个旋钮。

import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/settings_page.dart';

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

  group('旧设置的一次性迁移', () {
    String legacy({bool migrated = false}) => '''
{
  "schema": 1,
  "controlled": {"max_width": 640, "bitrate_kbps": 300},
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

    test('迁移只触发一次：写回后再次解析不再改', () {
      final DesktopSettings first = DesktopSettings.decode(legacy());
      final DesktopSettings second = DesktopSettings.decode(first.encode());

      expect(second.controlled.maxWidth, 1280);
      expect(second.controlled.bitrateKbps, 2000);
      expect(second.qualityMigrationNotice, isNull);
      expect(second.qualityMigrationApplied, isTrue);
    });

    test('迁移过之后用户自己调回 640/300：不许再被覆盖', () {
      final DesktopSettings settings = DesktopSettings.decode(legacy(migrated: true));

      expect(settings.controlled.maxWidth, 640);
      expect(settings.controlled.bitrateKbps, 300);
      expect(settings.qualityMigrationNotice, isNull, reason: '用户手动改的值不该每次启动都被纠正');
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
    await tester.pumpWidget(MaterialApp(
      home: Scaffold(
        body: SettingsPage(
          initialSettings: const DesktopSettings(
            controlled: ControlledSettings(maxWidth: 640, bitrateKbps: 300),
          ),
          onSettingsChanged: saved.add,
        ),
      ),
    ));

    final ChoiceChip balanced = tester.widget<ChoiceChip>(
      find.byKey(const Key('settingsQualityPreset_balanced')),
    );
    expect(balanced.selected, isFalse, reason: '640/300 不属于任何预设，应显示为自定义');

    await tester.ensureVisible(find.byKey(const Key('settingsQualityPreset_balanced')));
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('settingsQualityPreset_balanced')));
    await tester.pumpAndSettle();

    expect(
      tester.widget<Text>(find.byKey(const Key('settingsQualityEffective'))).data,
      contains('≤ 1280 宽 · ≤ 2000 kbps'),
    );
    expect(
      tester.widget<ChoiceChip>(find.byKey(const Key('settingsQualityPreset_balanced'))).selected,
      isTrue,
    );
  });

  testWidgets('设置页：迁移说明会显示出来，改档位后撤掉', (WidgetTester tester) async {
    await tester.pumpWidget(MaterialApp(
      home: Scaffold(
        body: SettingsPage(
          initialSettings: const DesktopSettings(
            controlled: ControlledSettings(maxWidth: 1280, bitrateKbps: 2000),
            qualityMigrationApplied: true,
            qualityMigrationNotice: '检测到旧的省流设置，已切到「均衡」',
          ),
        ),
      ),
    ));

    expect(find.byKey(const Key('settingsQualityMigrationNotice')), findsOneWidget);

    await tester.ensureVisible(find.byKey(const Key('settingsQualityPreset_economy')));
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('settingsQualityPreset_economy')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('settingsQualityMigrationNotice')), findsNothing);
  });

  test('load() 会把迁移结果写回文件，第二次启动不再提示', () async {
    final Directory dir = await Directory.systemTemp.createTemp('nycdesk-quality-migrate');
    addTearDown(() => dir.delete(recursive: true));
    final String path = '${dir.path}/desktop-settings.json';
    File(path).writeAsStringSync('{"schema": 1, "controlled": {"max_width": 640, "bitrate_kbps": 300}}');

    final SettingsStore store = SettingsStore(paths: SettingsPaths(path: path));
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
}
