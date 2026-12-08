// 信令服务器对话框：服务端身份由程序填，用户只填地址（2026-12-08）。
//
// 三条判据：
//   ① 地址命中发布包 `signaling.json` → 自动带 pin，对话框里根本不出现手填框；
//   ③ 三条来源都没有 → 允许保存，但这一台在列表里「未确认身份，不能使用」、选不中；
//   ④ 编辑时地址没变 → 沿用旧 pin；地址改了 → 旧身份不跟过去。
//
// ② 「连上去取指纹再弹确认」（TOFU）这条**没有实现**：桌面端没有"不带 pin 也能拨通并
// 报出对端 SPKI"的原生能力（见报告），本文件不假装测过它。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_ui.dart';

import 'support/fake_signaling_servers.dart';
import 'support/fixtures.dart';
import 'support/window.dart';

const String kBundledAddr = 'signal.example.com:8443';
final String kBundledPin = hexPin('cd');

SignalingSuggestion bundledConfig() =>
    SignalingSuggestion(addr: kBundledAddr, pin: kBundledPin);

Future<SignalingServersController> _pumpCard(
  WidgetTester tester, {
  SignalingSuggestion? bundled,
}) async {
  useFixedWindow(tester, const Size(1000, 900));
  // 内置配置走控制器（与产品同一条路：main() 把 signaling.json 读成 suggestion），
  // 卡片不再自己收 bundledAddr/bundledPin —— 否则同一份配置有两个来源。
  final SignalingServersController servers =
      await loadedSignalingServers(suggestion: bundled);
  addTearDown(servers.dispose);
  await tester.pumpWidget(MaterialApp(
    home: Scaffold(
      body: SingleChildScrollView(
        child: SignalingServerListCard(
          controller: servers,
          keyPrefix: 'test',
        ),
      ),
    ),
  ));
  await tester.pumpAndSettle();
  return servers;
}

void main() {
  testWidgets('① 命中内置配置：自动带 pin，手填框默认收起', (WidgetTester tester) async {
    final SignalingServersController servers =
        await _pumpCard(tester, bundled: bundledConfig());

    await tester.tap(find.byKey(const Key('testSignalingServerAdd')));
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('signalingServerDialog')), findsOneWidget);
    // 手填框在「高级」里，默认不出现。
    expect(find.byKey(const Key('signalingServerPinField')), findsNothing);
    expect(find.byKey(const Key('signalingServerAdvancedPin')), findsOneWidget);

    await tester.enterText(find.byKey(const Key('signalingServerAddrField')), kBundledAddr);
    await tester.pumpAndSettle();
    expect(find.text('服务端身份：内置配置（无需手填）'), findsOneWidget);

    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();
    final SignalingServerEntry entry = servers.list.servers.single;
    expect(entry.addr, kBundledAddr);
    expect(entry.pin, kBundledPin, reason: '内置配置签发的身份应当自动带上，不用用户手打');
    expect(entry.hasPin, isTrue);
  });

  testWidgets('③ 三条来源都没有：能保存，但标「未确认身份，不能使用」且选不中',
      (WidgetTester tester) async {
    final SignalingServersController servers = await _pumpCard(tester);

    await tester.tap(find.byKey(const Key('testSignalingServerAdd')));
    await tester.pumpAndSettle();
    await tester.enterText(
        find.byKey(const Key('signalingServerAddrField')), 'new.example.com:9443');
    await tester.pumpAndSettle();
    expect(find.textContaining('还没确认这台服务器的身份'), findsOneWidget);

    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();
    final SignalingServerEntry entry = servers.list.servers.firstWhere(
      (SignalingServerEntry item) => item.addr == 'new.example.com:9443',
    );
    expect(entry.pin, isEmpty);
    expect(entry.pinStatus, '未确认身份，不能使用');
    expect(servers.list.canSelect(entry.addr), isFalse,
        reason: '没有确认过身份的一台不许被选中——绝不静默信任');
    // 行内也写着同一个结论（不是只有一个灰按钮）。
    expect(find.textContaining('未确认身份，不能使用'), findsWidgets);
  });

  testWidgets('④ 编辑时地址没变 → 沿用旧 pin；改了地址 → 旧身份不跟过去',
      (WidgetTester tester) async {
    final SignalingServersController servers = await _pumpCard(tester);
    await servers.upsert(kPinnedServer);
    await tester.pumpAndSettle();

    // 只改名字：地址没变，身份沿用。
    await tester.tap(find.byKey(Key('testSignalingServerEdit-${kPinnedServer.addr}')));
    await tester.pumpAndSettle();
    await tester.enterText(find.byKey(const Key('signalingServerNameField')), '生产（改名）');
    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();
    expect(servers.list.entryFor(kPinnedServer.addr)?.pin, kPinnedServer.pin,
        reason: '只改名字不该把已经固定过的身份冲掉');

    // 改地址 = 换了一台机器：旧身份不许跟过去（它也不会被当成"手填的指纹"）。
    await tester.tap(find.byKey(Key('testSignalingServerEdit-${kPinnedServer.addr}')));
    await tester.pumpAndSettle();
    await tester.enterText(
        find.byKey(const Key('signalingServerAddrField')), 'other.example.com:9443');
    await tester.pumpAndSettle();
    expect(find.textContaining('还没确认这台服务器的身份'), findsOneWidget);
    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();
    final SignalingServerEntry? moved = servers.list.entryFor('other.example.com:9443');
    expect(moved, isNotNull);
    expect(moved!.pin, isEmpty, reason: '换了地址，旧 pin 必须清掉');
  });
}
