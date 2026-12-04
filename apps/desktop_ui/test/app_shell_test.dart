import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/shell/app_shell.dart';
import 'package:nycdesk_desktop_ui/src/shell/status_bar.dart';

import 'support/controlled_fakes.dart';
import 'support/expect_keys.dart';

void main() {
  late FakeLauncher launcher;
  late ControlledSessionController controlled;

  setUp(() {
    launcher = FakeLauncher();
    controlled = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
      launcher: launcher,
      fixedPairCode: () => '310002',
    );
  });

  tearDown(() => controlled.dispose());

  Future<void> pumpShell(WidgetTester tester) async {
    await tester.pumpWidget(MaterialApp(
      home: AppShell(
        gateway: const NativeUnavailablePairingGateway(),
        controlled: controlled,
      ),
    ));
    await tester.pumpAndSettle();
  }

  StatusBarSnapshot snapshotOf(WidgetTester tester) =>
      tester.widget<StatusBar>(find.byType(StatusBar)).snapshot;

  testWidgets('四个导航项都在，默认停在控制端（配对表单可见）', (WidgetTester tester) async {
    await pumpShell(tester);
    expectKey('shellNavRail');
    expectKey('navControlIcon');
    expectKey('navControlledIcon');
    expectKey('navSettingsIcon');
    expectKey('navLogsIcon');

    expectKey('pairingConnectField');
    expectKey('pairingServerSelect');
    // 嵌在壳里：不该再多出一条 AppBar 标题。
    expect(find.text('NYCDesk · 连接与配对'), findsNothing);
  });

  testWidgets('状态条：未连接 + 未被控，并说明桌面端不经信令', (WidgetTester tester) async {
    await pumpShell(tester);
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

    await tester.tap(find.byKey(const Key('navSettingsIcon')));
    await tester.pumpAndSettle();
    expectKey('settingsPage');
    // 端点/身份/信任都折在「高级」里，首屏是「常用」那张卡。
    expectKey('settingsCommonSection');

    await tester.tap(find.byKey(const Key('navLogsIcon')));
    await tester.pumpAndSettle();
    expectKey('logsPage');
    expectKey('logsCopyButton');

    await tester.tap(find.byKey(const Key('navControlledIcon')));
    await tester.pumpAndSettle();
    expectKey('controlledPhaseLabel');
  });

  testWidgets('窄窗口下也能渲染（900 宽不溢出）', (WidgetTester tester) async {
    tester.view.physicalSize = const Size(900, 640);
    tester.view.devicePixelRatio = 1.0;
    addTearDown(tester.view.reset);
    await pumpShell(tester);
    expect(tester.takeException(), isNull);
    expectKey('shellNavRail');
    expectKey('pairingConnectField');
  });
}
