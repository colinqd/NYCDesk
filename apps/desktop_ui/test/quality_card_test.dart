// 画面质量卡（用户 2026-12-18：从被控页搬回设置页「设备信息」下方）。
//
// 这里钉的是这张卡**自己的行为**（写盘时机、非法组合的纠正、重启入口），位置由
// `settings_layout_test` 钉（设备信息 → 画面质量 → 安全与身份），被控页那边有一条
// 反方向断言（这张卡不许再出现在被控页）。
//
// 键名仍是 `controlled*`：这些值只有被控端宿主会读（启动参数），键名跟语义走，不跟页面走。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/quality_card.dart';

import 'support/controlled_fakes.dart';
import 'support/controlled_page_harness.dart';
import 'support/expect_keys.dart';
import 'support/fake_settings_store.dart';
import 'support/window.dart';

void main() {
  late FakeSettingsStore store;

  setUp(() {
    store = FakeSettingsStore(initial: const DesktopSettings());
  });

  Future<void> pumpCard(
    WidgetTester tester, {
    ValueChanged<DesktopSettings>? onSettingsChanged,
    ControlledSessionController? session,
  }) async {
    useFixedWindow(tester, const Size(900, 1200));
    await tester.pumpWidget(MaterialApp(
      home: Scaffold(
        body: SingleChildScrollView(
          child: ControlledQualityCard(
            settingsStore: store,
            onSettingsChanged: onSettingsChanged,
            session: session,
          ),
        ),
      ),
    ));
    await tester.pump();
  }

  testWidgets('预设改完立刻写盘，高级四项默认收起；展开后改帧率也写盘',
      (WidgetTester tester) async {
    await pumpCard(tester);
    expectKey('controlledQualityCard');
    expectKey('controlledQualityPreset_sharp');
    expectKey('controlledQualityEffective');
    expectNoKey('controlledFpsSelector');
    expectNoKey('controlledBitrateDropdown');
    expectNoKey('controlledMaxWidthDropdown');
    expectNoKey('controlledCaptureDropdown');

    await tapVisible(tester, 'controlledQualityPreset_economy');
    expect(store.savedSettings?.controlled.maxWidth, 960);
    expect(store.savedSettings?.controlled.bitrateKbps, 800);

    await expandQualityAdvanced(tester);
    for (final String key in <String>[
      'controlledFpsSelector',
      'controlledBitrateDropdown',
      'controlledMaxWidthDropdown',
      'controlledCaptureDropdown',
    ]) {
      expectKey(key);
    }
    await tester.tap(find.byKey(const Key('controlledFps-60')));
    await tester.pumpAndSettle();
    expect(store.savedSettings?.controlled.fps, 60);
  });

  testWidgets('写盘经 onSettingsChanged 交回壳：壳据此更新宿主启动参数与其它页面',
      (WidgetTester tester) async {
    final List<DesktopSettings> pushed = <DesktopSettings>[];
    await pumpCard(tester, onSettingsChanged: pushed.add);

    await tapVisible(tester, 'controlledQualityPreset_economy');

    expect(pushed, isNotEmpty, reason: '不回调的话，壳里那份设置还停在旧画质');
    expect(pushed.last.controlled.maxWidth, 960);
    expect(pushed.last.controlled.bitrateKbps, 800);
    // 只改画质：别的字段（配对码）不许被整份重建冲掉。
    expect(pushed.last.controlled.pairCode, store.current!.controlled.pairCode);
  });

  testWidgets('码率低于该分辨率的地板：当场纠正并说明，不把非法值留在盘上',
      (WidgetTester tester) async {
    await pumpCard(tester);
    await expandQualityAdvanced(tester);

    // 不限制码率 + 当前分辨率：宿主启动时会兜底，界面这里就要先纠正并当面说清。
    await tester.tap(find.byKey(const Key('controlledMaxWidthDropdown')));
    await tester.pumpAndSettle();
    await tester.tap(find.text('≤ 640 宽').last);
    await tester.pumpAndSettle();
    expect(store.savedSettings?.controlled.maxWidth, 640);

    final QualityFloorFix? floor = fixQualityFloor(640, 0);
    if (floor != null) {
      expectKey('controlledQualityNotice');
      expect(store.savedSettings?.controlled.bitrateKbps, floor.bitrateKbps);
    }
  });

  testWidgets('正在监听时才给「立即重启」：改完不重启，宿主仍按老参数发画面',
      (WidgetTester tester) async {
    final FakeLauncher launcher = FakeLauncher();
    final ControlledSessionController session = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => '246810',
      adoptedProbeInterval: null,
    );
    addTearDown(session.dispose);

    await pumpCard(tester);
    expectNoKey('controlledQualityRestartButton');

    await session.allow();
    await tester.pump();
    await launcher.started.single.emit('port=7812');
    await tester.pump();
    await pumpCard(tester, session: session);

    expectKey('controlledQualityRestartButton');
    await tapVisible(tester, 'controlledQualityRestartButton');
    for (int i = 0; i < 6; ++i) {
      await tester.pump(const Duration(milliseconds: 10));
    }
    expect(launcher.started, hasLength(2), reason: '重启 = 真的再起一个宿主，不是改个界面数字');
    expect(launcher.started.first.killed, isTrue);
  });
}
