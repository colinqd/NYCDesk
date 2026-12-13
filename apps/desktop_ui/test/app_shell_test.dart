// 应用壳的版面与导航口径（规格 §2）。
//
// 这里钉住四件事，都是"用户每天要用、又最容易被重排改坏"的：
//   * 侧栏五项的顺序 = 视觉顺序 = Tab 顺序，且选中项有主色底；
//   * 第一屏是首页，两张卡点下去真的切页；上次停在哪一页会写回设置；
//   * 底部状态栏三段（连接 · 被控 · 版本）都在；
//   * 状态条的数据源仍然只有那两个控制器（快照断言不变）；
//   * **状态词只在这里**：被控页页头不再挂徽标（2026-12-13 去重）。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';
import 'package:nycdesk_desktop_ui/src/shell/app_shell.dart';
import 'package:nycdesk_desktop_ui/src/shell/status_bar.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

import 'support/controlled_fakes.dart';
import 'support/expect_keys.dart';
import 'support/fake_settings_store.dart';
import 'support/log_buffer_fixture.dart';

void main() {
  late FakeLauncher launcher;
  late ControlledSessionController controlled;

  setUp(() {
    launcher = FakeLauncher();
    controlled = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => '310002',
    );
  });

  tearDown(() => controlled.dispose());

  Future<void> pumpShell(
    WidgetTester tester, {
    ShellTab? initialTab,
    DesktopSettings initial = const DesktopSettings(),
    SettingsStore? settingsStore,
    LogBuffer? logBuffer,
  }) async {
    await tester.pumpWidget(MaterialApp(
      theme: nycDeskLightTheme,
      home: AppShell(
        gateway: const NativeUnavailablePairingGateway(),
        controlled: controlled,
        initialTab: initialTab,
        initialSettings: initial,
        settingsStore: settingsStore,
        logBuffer: logBuffer,
      ),
    ));
    await tester.pumpAndSettle();
  }

  StatusBarSnapshot snapshotOf(WidgetTester tester) =>
      tester.widget<StatusBar>(find.byType(StatusBar)).snapshot;

  /// 当前 IndexedStack 停在哪一页：`ShellTab.values` 的顺序就是 children 的顺序。
  int visibleTabIndex(WidgetTester tester) =>
      tester.widget<IndexedStack>(find.byKey(const Key('shellPages'))).index!;

  Color? navItemColor(WidgetTester tester, String tab) {
    final Finder container = find.descendant(
      of: find.byKey(Key('navItem-$tab')),
      matching: find.byType(AnimatedContainer),
    );
    final AnimatedContainer widget = tester.widget<AnimatedContainer>(container.first);
    final Decoration? decoration = widget.decoration;
    return decoration is BoxDecoration ? decoration.color : null;
  }

  testWidgets('侧栏五项：顺序 = 视觉顺序，默认停在首页', (WidgetTester tester) async {
    await pumpShell(tester);

    expectKey('shellNavRail');
    expectKey('navRoleIcon');
    expectKey('navControlledIcon');
    expectKey('navControlIcon');
    expectKey('navSettingsIcon');
    expectKey('navLogsIcon');

    // 视觉顺序：五项的中心 y 递增（设置/日志被底部区隔开，但仍在它们下面）。
    final List<double> ys = <String>[
      'navRoleIcon',
      'navControlledIcon',
      'navControlIcon',
      'navSettingsIcon',
      'navLogsIcon',
    ].map((String key) => tester.getCenter(find.byKey(Key(key))).dy).toList();
    for (int i = 1; i < ys.length; ++i) {
      expect(ys[i], greaterThan(ys[i - 1]), reason: '第 ${i + 1} 项必须在第 $i 项下面');
    }

    // 第一屏是首页（不是连接表单）。标题就叫「首页」（用户 2026-12-10，COL-249）。
    expect(visibleTabIndex(tester), ShellTab.role.index);
    expectKey('roleCardController');
    expectKey('roleCardControlled');
    expect(find.text('首页'), findsOneWidget);
    expect(find.text('角色选择'), findsNothing, reason: '旧标签不许留在侧栏里');
    // 选中态：首页那一项是主色底。
    expect(navItemColor(tester, 'role'), kSidebarActive);
    expect(navItemColor(tester, 'control'), isNot(kSidebarActive));
    // 嵌在壳里：不该再多出一条 AppBar 标题。
    expect(find.text('NYCDesk · 连接与配对'), findsNothing);
  });

  testWidgets('首页：点「主控端」切到主控端，点「被控端」切到被控端', (WidgetTester tester) async {
    await pumpShell(tester);

    await tester.tap(find.byKey(const Key('roleCardController')));
    await tester.pumpAndSettle();
    expect(visibleTabIndex(tester), ShellTab.control.index);
    expectKey('pairingConnectField');
    expectKey('pairingServerSelect');
    expect(navItemColor(tester, 'control'), kSidebarActive);

    await tester.tap(find.byKey(const Key('navItem-role')));
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('roleCardControlled')));
    await tester.pumpAndSettle();
    expect(visibleTabIndex(tester), ShellTab.controlled.index);
    expectKey('controlledStatusCard');
    // 状态词在被控页上只出现一次，且那一次是底部状态栏的（不是页头徽标）。
    expectNoKey('controlledPhaseBadge');
    expect(find.text('未启动'), findsOneWidget,
        reason: '同一屏两个「未启动」正是用户报的重复');
  });

  testWidgets('上次停在哪一页会被记住：读设置 + 切页后写回设置', (WidgetTester tester) async {
    final FakeSettingsStore store = FakeSettingsStore();
    await pumpShell(
      tester,
      settingsStore: store,
      initial: const DesktopSettings(lastTab: 'settings'),
    );
    // 有记录就直接落在那一页（首次启动才落在首页）。
    expect(visibleTabIndex(tester), ShellTab.settings.index);

    await tester.tap(find.byKey(const Key('navItem-logs')));
    await tester.pumpAndSettle();
    expect(store.savedSettings?.lastTab, ShellTab.logs.name,
        reason: '切页要把"停在哪"写回既有设置文件（不另开一份）');
  });

  testWidgets('状态栏三段：连接状态 · 被控状态 · 版本', (WidgetTester tester) async {
    await pumpShell(tester);

    expectKey('statusLinkChip');
    expectKey('statusControlledChip');
    expectKey('statusVersion');
    expect(find.text('未连接'), findsWidgets);
    expect(find.text('未启动'), findsWidgets);
    // 2026-12-08 修：这里曾经显示 pubspec 的 1.0.0，而产品版本是仓库根 VERSION（当前 0.6.2）。
    expect(find.text('v0.6.2'), findsOneWidget,
        reason: '状态栏的版本必须是产品版本（VERSION），不是 pubspec 那套');
    // 三段按视觉顺序排：连接在最左，版本在最右。
    final double linkX = tester.getCenter(find.byKey(const Key('statusLinkChip'))).dx;
    final double controlledX =
        tester.getCenter(find.byKey(const Key('statusControlledChip'))).dx;
    final double versionX = tester.getCenter(find.byKey(const Key('statusVersion'))).dx;
    expect(controlledX, greaterThan(linkX));
    expect(versionX, greaterThan(controlledX));
  });

  testWidgets('状态条：未连接 + 未被控，并说明桌面端不经信令', (WidgetTester tester) async {
    await pumpShell(tester, initialTab: ShellTab.control);
    final StatusBarSnapshot snapshot = snapshotOf(tester);
    expect(snapshot.linkPhase, LinkPhase.idle);
    expect(snapshot.linkValue, '未连接');
    expect(snapshot.controlledValue, '未启动');
    expect(snapshot.pairCode, isNull);
  });

  testWidgets('被控等待配对：状态条出现大字号配对码', (WidgetTester tester) async {
    await pumpShell(tester);
    await controlled.allow();
    // 不能用 pumpAndSettle：starting 阶段的 CircularProgressIndicator 会一直转。
    await tester.pump();
    final FakeHostProcess host = launcher.started.single;
    await host.emit('port=47000');
    await tester.pump();
    await tester.pump();

    final StatusBarSnapshot snapshot = snapshotOf(tester);
    expect(snapshot.controlledValue, '等待配对');
    expect(snapshot.pairCode, '310002');
    expectKey('statusPairCode');
    // 三位一组便于口头念。
    expect(find.text('310 002'), findsOneWidget);
  });

  testWidgets('导航到设置与日志：内容区切换而不是 push 新页', (WidgetTester tester) async {
    await pumpShell(tester);

    await tester.tap(find.byKey(const Key('navItem-settings')));
    await tester.pumpAndSettle();
    expectKey('settingsPage');
    // COL-249：设置页只剩「通用」一张卡（四张角色卡已删）。
    expectKey('settingsGeneralGroup');

    await tester.tap(find.byKey(const Key('navItem-logs')));
    await tester.pumpAndSettle();
    expectKey('logsPage');
    expectKey('logsCopyButton');

    await tester.tap(find.byKey(const Key('navItem-controlled')));
    await tester.pumpAndSettle();
    expectKey('controlledStatusCard');
    expectNoKey('controlledPhaseBadge');
  });

  testWidgets('侧栏每一项都能用键盘到达并激活（Tab 顺序 = 视觉顺序）', (WidgetTester tester) async {
    await pumpShell(tester);

    /// 一路按 Tab 直到焦点落在某个导航项上（沿途可能经过滚动容器、角色卡）。
    Future<void> tabUntil(String label) async {
      for (int i = 0; i < 16; ++i) {
        if (FocusManager.instance.primaryFocus?.debugLabel == label) {
          return;
        }
        await tester.sendKeyEvent(LogicalKeyboardKey.tab);
        await tester.pump();
      }
      fail('Tab 到不了 $label（当前焦点：${FocusManager.instance.primaryFocus?.debugLabel}）');
    }

    // 记下 Tab 经过的导航项顺序：必须等于视觉顺序。
    final List<String> visited = <String>[];
    for (int i = 0; i < 16; ++i) {
      await tester.sendKeyEvent(LogicalKeyboardKey.tab);
      await tester.pump();
      final String? label = FocusManager.instance.primaryFocus?.debugLabel;
      if (label != null && label.startsWith('nav-') && !visited.contains(label)) {
        visited.add(label);
      }
    }
    expect(visited, <String>['nav-role', 'nav-controlled', 'nav-control', 'nav-settings', 'nav-logs'],
        reason: 'Tab 顺序必须等于视觉顺序（侧栏从上到下）');

    // 键盘激活：Tab 到「设置」，Enter 切页。
    await tabUntil('nav-settings');
    await tester.sendKeyEvent(LogicalKeyboardKey.enter);
    await tester.pumpAndSettle();
    expect(visibleTabIndex(tester), ShellTab.settings.index);
  });

  testWidgets('窄窗口下也能渲染（900 宽不溢出）', (WidgetTester tester) async {
    tester.view.physicalSize = const Size(900, 640);
    tester.view.devicePixelRatio = 1.0;
    addTearDown(tester.view.reset);
    await pumpShell(tester, initialTab: ShellTab.control);
    expect(tester.takeException(), isNull);
    expectKey('shellNavRail');
    expectKey('pairingConnectField');
  });

  testWidgets('顶栏不放日志入口；被控端底部日志的「查看全部」跳整页日志',
      (WidgetTester tester) async {
    final LogBuffer buffer = memoryLogBuffer();
    addTearDown(buffer.dispose);
    await pumpShell(tester, initialTab: ShellTab.controlled, logBuffer: buffer);

    // 顶栏只剩品牌：日志入口只有"页底 + 侧栏"两处，顶栏不许再出现任何按钮。
    expect(
      find.descendant(of: find.byKey(const Key('appTopBar')), matching: find.byType(IconButton)),
      findsNothing,
    );
    expect(
      find.descendant(of: find.byKey(const Key('appTopBar')), matching: find.byType(TextButton)),
      findsNothing,
    );

    final Finder openAll = find.byKey(const Key('controlledLogOpenAll'));
    expect(openAll, findsOneWidget);
    await tester.ensureVisible(openAll);
    await tester.pumpAndSettle();
    await tester.tap(openAll);
    await tester.pumpAndSettle();
    expect(visibleTabIndex(tester), ShellTab.logs.index);
    expect(find.byKey(const Key('logsPage')), findsOneWidget);
  });

  testWidgets('主控端底部日志的「查看全部」走同一个跳转', (WidgetTester tester) async {
    final LogBuffer buffer = memoryLogBuffer();
    addTearDown(buffer.dispose);
    await pumpShell(tester, initialTab: ShellTab.control, logBuffer: buffer);

    final Finder openAll = find.byKey(const Key('pairingLogOpenAll'));
    expect(openAll, findsOneWidget);
    await tester.ensureVisible(openAll);
    await tester.pumpAndSettle();
    await tester.tap(openAll);
    await tester.pumpAndSettle();
    expect(visibleTabIndex(tester), ShellTab.logs.index);
  });
}
