// 连接记录相关用例的挂载骨架（卡片 / 连接页两份）。
//
// 为什么抽到 support：三个测试文件与连接页用例各自贴一遍
// `MaterialApp(home: ...)` 的骨架之后，那些 40 token 的窗口两两相同，复制门禁会把
// 它们算成重复（2026-12-19 实测本批 +969 token 就是这么来的）。夹具不含断言。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_history.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_history_ui.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_online.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

import 'device_history_fakes.dart';
import 'pairing_fakes.dart';
import 'window.dart';

/// 挂一张连接记录卡。
///
/// 两帧之后再断言：探测是一条一条异步探的，"打开页面就先探一次"要两帧才落到界面上。
Future<void> pumpHistoryCard(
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
  await tester.pump();
  await tester.pump();
}

/// 挂一份连接页（主控端）。整份用例只有这一处 `pumpWidget`。
Future<void> pumpControllerPage(
  WidgetTester tester, {
  List<Future<PairingResult> Function()>? responses,
  FakeDeviceHistoryStore? historyStore,
  DeviceHistory? history,
  FakeServerBookStore? books,
  bool withHistoryStore = true,
}) async {
  useFixedWindow(tester, const Size(1200, 1800));
  await tester.pumpWidget(MaterialApp(
    home: PairingPage(
      gateway: FakePairingGateway(
        responses ?? <Future<PairingResult> Function()>[() async => const PairingTimeout()],
      ),
      serverBookStore: books ?? FakeServerBookStore(),
      deviceHistoryStore: withHistoryStore
          ? (historyStore ?? FakeDeviceHistoryStore(history ?? const DeviceHistory()))
          : null,
      // 真实探测要开一条 socket，而 widget 测试跑在 FakeAsync 里：socket 的超时定时器
      // 永远推不动，会留下一条卡在一半的探针污染整条用例。
      deviceProbe: FakeDeviceProbe().call,
    ),
  ));
  await tester.pumpAndSettle();
}

/// 在连接页输入「配对码@主机:端口」并提交（D6 重连闭环等用例共用）。
Future<void> submitPairingCode(
  WidgetTester tester, {
  String code = '123456',
  String host = '127.0.0.1',
  bool settle = false,
}) async {
  await tester.enterText(
    find.byKey(const Key('pairingConnectField')),
    '$code@$host:3389',
  );
  await tester.pump();
  await tester.tap(find.byKey(const Key('pairingSubmitButton')));
  if (settle) {
    await tester.pumpAndSettle();
  } else {
    await tester.pump();
    await tester.pump();
  }
}

/// 「连上之后被记下来」的那台设备（直连、明文，与真机测试占位同一形状）。
const SessionSummary kRecordedDevice = SessionSummary(
  host: '127.0.0.1',
  port: 3389,
  deviceName: '书房台机',
  transport: SessionTransport.plaintext,
  plaintextReason: '测试占位（无真实连接）',
  sessionRunning: true,
);
