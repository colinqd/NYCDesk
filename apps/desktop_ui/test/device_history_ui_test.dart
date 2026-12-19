// 连接记录卡：在线徽标的三种答案、轮询节奏、页面不可见时停。
//
// 这一组守的是用户 2026-12-19 02:28 的那几句话：设备名/IP/端口/配对码/实时在线、
// 按最近连接排序、单条删除（防误触在页面层）、清空全部。
//
// 关于"定期探测"这类断言：用 `tester.pump(interval)` 推进 FakeAsync 的时钟，
// **不用** `Future.delayed`（它在这里是死等，见 CREW 2026-12-01 的教训）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_history.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_history_ui.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_online.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

import 'support/device_history_fakes.dart';
import 'support/expect_keys.dart';
import 'support/window.dart';

Future<void> pumpCard(
  WidgetTester tester, {
  DeviceHistory? history,
  bool visible = true,
  FakeDeviceProbe? probe,
  Future<void> Function(String dedupeKey)? onDelete,
  Future<void> Function()? onClear,
  Duration pollInterval = kDeviceProbeInterval,
}) async {
  useFixedWindow(tester, const Size(1200, 1000));
  await tester.pumpWidget(MaterialApp(
    theme: nycDeskLightTheme,
    home: Scaffold(
      body: SingleChildScrollView(
        padding: const EdgeInsets.all(16),
        child: DeviceHistoryCard(
          history: history ?? const DeviceHistory(),
          visible: visible,
          probe: probe?.call,
          pollInterval: pollInterval,
          onDelete: onDelete ?? (String _) async {},
          onClear: onClear ?? () async {},
        ),
      ),
    ),
  ));
  // 探测是异步的（一条一条探），两帧之后"打开页面就先探一次"才真的落到界面上。
  await tester.pump();
  await tester.pump();
}

void main() {
  testWidgets('空表：一句"连上之后会记下来"，没有清空按钮', (WidgetTester tester) async {
    await pumpCard(tester);
    expectKey('deviceHistoryEmpty');
    expectNoKey('deviceHistoryClear');
  });

  testWidgets('一行事实：设备名、地址、配对码、最近连接时刻', (WidgetTester tester) async {
    await pumpCard(
      tester,
      history: const DeviceHistory().record(deviceEntry()),
      probe: FakeDeviceProbe(<DeviceOnlineState>[DeviceOnlineState.online]),
    );

    expect(find.text('设备 A'), findsOneWidget);
    expect(
      find.text('127.0.0.1:3389 · 配对码 A1B2C3D4 · 最近连接 12-19 09:41'),
      findsOneWidget,
    );
  });

  testWidgets('直连条目：探到就写「在线」，探不到写「离线」（不许永远停在检测中）',
      (WidgetTester tester) async {
    final FakeDeviceProbe probe = FakeDeviceProbe(<DeviceOnlineState>[
      DeviceOnlineState.online,
      DeviceOnlineState.offline,
    ]);
    await pumpCard(
      tester,
      history: const DeviceHistory().record(deviceEntry()),
      probe: probe,
    );
    expect(find.text('在线'), findsOneWidget);
    expect(probe.callsCount, 1, reason: '打开页面就该先探一次，不等第一个周期');

    await tester.pump(kDeviceProbeInterval);
    await tester.pump();
    expect(find.text('离线'), findsOneWidget);
    expect(probe.callsCount, 2, reason: '一个周期之后必须再探一次');
  });

  testWidgets('信令条目：没有在线徽标，只写「最近在线」+ 经哪台服务器', (WidgetTester tester) async {
    final FakeDeviceProbe probe = FakeDeviceProbe();
    await pumpCard(
      tester,
      history: const DeviceHistory().record(
        deviceEntry(viaSignaling: true, signalingServer: 'sig.example.com:9443'),
      ),
      probe: probe,
    );

    expect(find.text('在线'), findsNothing);
    expect(find.text('离线'), findsNothing);
    expect(
      find.text('127.0.0.1:3389 · 配对码 A1B2C3D4 · 最近在线 12-19 09:41 · 经 sig.example.com:9443'),
      findsOneWidget,
    );
    expect(probe.callsCount, 0, reason: '本机没有信令在线查询能力：不发这次探测');
  });

  testWidgets('页面不可见：一次都不探；重新可见立刻补探', (WidgetTester tester) async {
    final FakeDeviceProbe probe = FakeDeviceProbe();
    await pumpCard(
      tester,
      history: const DeviceHistory().record(deviceEntry()),
      probe: probe,
      visible: false,
    );
    expect(probe.callsCount, 0, reason: '切到别的页签时不许还在后台连用户的设备');

    await pumpCard(
      tester,
      history: const DeviceHistory().record(deviceEntry()),
      probe: probe,
      visible: true,
    );
    expect(probe.callsCount, 1);
  });

  testWidgets('窗口在后台（lifecycle != resumed）时停掉轮询', (WidgetTester tester) async {
    final FakeDeviceProbe probe = FakeDeviceProbe();
    await pumpCard(
      tester,
      history: const DeviceHistory().record(deviceEntry()),
      probe: probe,
    );
    expect(probe.callsCount, 1);

    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
    await tester.pump(kDeviceProbeInterval);
    await tester.pump();
    expect(probe.callsCount, 1, reason: '窗口不可见时不该再探');

    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await tester.pump();
    expect(probe.callsCount, 2, reason: '回到前台立刻补一次，别等一个周期');
  });

  testWidgets('按最近连接排序（模型排好，卡片照抄）', (WidgetTester tester) async {
    final DeviceHistory history = const DeviceHistory()
        .record(deviceEntry(deviceName: '旧机器', lastConnectedAt: DateTime(2026, 12, 17, 9)))
        .record(deviceEntry(deviceName: '新机器', lastConnectedAt: DateTime(2026, 12, 19, 9)));
    await pumpCard(tester, history: history, probe: FakeDeviceProbe());

    final double newer = tester.getTopLeft(find.text('新机器')).dy;
    final double older = tester.getTopLeft(find.text('旧机器')).dy;
    expect(newer, lessThan(older));
  });

  testWidgets('单条删除把那条的键交给页面（确认在页面层）', (WidgetTester tester) async {
    final List<String> removed = <String>[];
    await pumpCard(
      tester,
      history: const DeviceHistory().record(deviceEntry()),
      probe: FakeDeviceProbe(),
      onDelete: (String key) async => removed.add(key),
    );

    await tester.tap(find.byKey(const Key('deviceHistoryRemove-设备 A|127.0.0.1:3389')));
    await tester.pump();

    expect(removed, <String>['设备 A|127.0.0.1:3389']);
  });

  testWidgets('清空按钮只在有记录时出现，并按一次交回页面', (WidgetTester tester) async {
    int cleared = 0;
    await pumpCard(
      tester,
      history: const DeviceHistory().record(deviceEntry()),
      probe: FakeDeviceProbe(),
      onClear: () async => cleared++,
    );
    await tester.tap(find.byKey(const Key('deviceHistoryClear')));
    await tester.pump();
    expect(cleared, 1);
  });

  testWidgets('删掉一条之后，它的在线结论不会挂到别的行上', (WidgetTester tester) async {
    final FakeDeviceProbe probe = FakeDeviceProbe(<DeviceOnlineState>[
      DeviceOnlineState.online,
      DeviceOnlineState.online,
    ]);
    final DeviceHistory both = const DeviceHistory()
        .record(deviceEntry(deviceName: '甲', host: '10.0.0.1'))
        .record(deviceEntry(deviceName: '乙', host: '10.0.0.2'));
    await pumpCard(tester, history: both, probe: probe);
    expect(find.text('在线'), findsNWidgets(2));

    await pumpCard(
      tester,
      history: both.remove('甲|10.0.0.1:3389'),
      probe: probe,
    );
    expect(find.text('乙'), findsOneWidget);
    expect(find.text('甲'), findsNothing);
  });
}
