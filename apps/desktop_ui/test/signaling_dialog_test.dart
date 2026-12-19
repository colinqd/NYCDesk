// 信令服务器对话框：服务端身份由程序填，用户只填地址（2026-12-08）。
//
// 三条判据：
//   ① 地址命中发布包 `signaling.json` → 自动带 pin，对话框里根本不出现手填框；
//   ③ 三条来源都没有 → 允许保存，但这一台在列表里「未确认身份，不能使用」、选不中；
//   ④ 编辑时地址没变 → 沿用旧 pin；地址改了 → 旧身份不跟过去。
//
// ② 「连上去取指纹」（TOFU，COL-277）：没有 pin 时保存会先握手一次，把服务器出示的
// 指纹随条目落盘；探测失败不拦保存，条目照旧是「未确认身份」。探测由 SignalingPinProbe
// 注入，这里不碰 DLL 与网络。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_pin_probe.dart';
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

/// 假探针：记录被问过哪些地址，按预设结论回答。
///
/// 为什么必须注入：真实实现会加载 nycdesk_ffi.dll 并做一次 TLS 握手 —— widget 测试里
/// 那等于引入一个真实网络依赖，CI 上必然随机红。
class FakePinProbe implements SignalingPinProbe {
  FakePinProbe(this.result);

  PinProbeResult result;
  final List<String> asked = <String>[];

  @override
  Future<PinProbeResult> probe(String host, int port,
      {Duration timeout = const Duration(seconds: 6)}) async {
    asked.add('$host:$port');
    return result;
  }
}

Future<SignalingServersController> _pumpCard(
  WidgetTester tester, {
  SignalingSuggestion? bundled,
  SignalingPinProbe? pinProbe,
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
          pinProbe: pinProbe ?? FakePinProbe(const PinProbeUnreachable('测试不联网')),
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

  testWidgets('③ 三条来源都没有：能保存，标出探测结论（连不上）且选不中',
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
    // 默认替身是「连不上」：文案必须说清是连不上，并给出下一步怎么查；
    // 还要带时间语境（人审 NYCD-297：没有时刻的结论会在服务器恢复后继续说假话）。
    expect(entry.pinStatus, contains('连不上这台服务器：请检查地址/端口是否正确、服务器是否在线'));
    expect(entry.pinStatus, matches(RegExp(r'^上次检查（\d{2}:\d{2}）')));
    expect(entry.lastProbeAt, isNotNull);
    expect(servers.list.canSelect(entry.addr), isFalse,
        reason: '没有确认过身份的一台不许被选中——绝不静默信任');
    // 行内也写着同一个结论（不是只有一个灰按钮）。
    expect(find.textContaining('连不上这台服务器'), findsWidgets);
  });

  testWidgets('③b 服务器连上了但没给身份：结论写成「未提供有效身份」而不是「连不上」',
      (WidgetTester tester) async {
    final SignalingServersController servers = await _pumpCard(
      tester,
      pinProbe: FakePinProbe(const PinProbeNoIdentity('没有证书')),
    );

    await tester.tap(find.byKey(const Key('testSignalingServerAdd')));
    await tester.pumpAndSettle();
    await tester.enterText(
        find.byKey(const Key('signalingServerAddrField')), 'not-nycdesk.example.com:443');
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();

    final SignalingServerEntry entry = servers.list.servers.single;
    expect(entry.lastProbe, SignalingProbeOutcome.noIdentity);
    expect(entry.pinStatus, contains('服务器未提供有效身份：请确认这是 NYCDesk 信令服务'));
    expect(find.textContaining('服务器未提供有效身份'), findsWidgets);
  });

  testWidgets('② 没有 pin 时自动读出服务器身份并落盘（TOFU）', (WidgetTester tester) async {
    final FakePinProbe probe = FakePinProbe(PinProbeFound(hexPin('ab')));
    final SignalingServersController servers =
        await _pumpCard(tester, pinProbe: probe);

    await tester.tap(find.byKey(const Key('testSignalingServerAdd')));
    await tester.pumpAndSettle();
    await tester.enterText(
        find.byKey(const Key('signalingServerAddrField')), '10.0.0.9:8443');
    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();

    final SignalingServerEntry entry = servers.list.servers.firstWhere(
      (SignalingServerEntry item) => item.addr == '10.0.0.9:8443',
    );
    expect(probe.asked, <String>['10.0.0.9:8443'],
        reason: '没 pin 时必须真去问一次这台服务器，而不是留空让用户手抄');
    expect(entry.pin, hexPin('ab'));
    expect(entry.pinStatus, '已固定服务端身份');
    expect(servers.list.canSelect(entry.addr), isTrue);
  });

  testWidgets('② 探测连不上：保存不被拦，条目仍是「未确认身份」', (WidgetTester tester) async {
    final FakePinProbe probe =
        FakePinProbe(const PinProbeUnreachable('超时'));
    final SignalingServersController servers =
        await _pumpCard(tester, pinProbe: probe);

    await tester.tap(find.byKey(const Key('testSignalingServerAdd')));
    await tester.pumpAndSettle();
    await tester.enterText(
        find.byKey(const Key('signalingServerAddrField')), '10.0.0.10:8443');
    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();

    final SignalingServerEntry entry = servers.list.servers.firstWhere(
      (SignalingServerEntry item) => item.addr == '10.0.0.10:8443',
    );
    expect(probe.asked, isNotEmpty);
    expect(entry.pin, isEmpty,
        reason: '探测失败不许伪造一个身份——留空就是「未确认」，此时不可选用');
    expect(servers.list.canSelect(entry.addr), isFalse);
  });

  testWidgets('编辑已保存服务器时清空旧 pin 会重新探测并替换', (WidgetTester tester) async {
    final FakePinProbe probe = FakePinProbe(PinProbeFound(hexPin('ef')));
    final SignalingServersController servers = await _pumpCard(tester, pinProbe: probe);
    await servers.upsert(kPinnedServer);
    await tester.pumpAndSettle();

    await tester.tap(find.byKey(Key('testSignalingServerEdit-${kPinnedServer.addr}')));
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('signalingServerAdvancedPin')));
    await tester.pumpAndSettle();
    await tester.enterText(find.byKey(const Key('signalingServerPinField')), '');
    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();

    expect(probe.asked, <String>[kPinnedServer.addr]);
    expect(servers.list.entryFor(kPinnedServer.addr)?.pin, hexPin('ef'),
        reason: '清空旧 pin 是明确的重新确认动作，应保存新探测到的中间 CA 指纹');
  });

  testWidgets('编辑已保存服务器时手填的新 pin 覆盖旧 pin', (WidgetTester tester) async {
    final String replacement = hexPin('ab');
    final FakePinProbe probe = FakePinProbe(PinProbeFound(hexPin('ef')));
    final SignalingServersController servers = await _pumpCard(tester, pinProbe: probe);
    await servers.upsert(kPinnedServer);
    await tester.pumpAndSettle();

    await tester.tap(find.byKey(Key('testSignalingServerEdit-${kPinnedServer.addr}')));
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('signalingServerAdvancedPin')));
    await tester.pumpAndSettle();
    await tester.enterText(find.byKey(const Key('signalingServerPinField')), replacement);
    await tester.tap(find.byKey(const Key('signalingServerSave')));
    await tester.pumpAndSettle();

    expect(probe.asked, isEmpty, reason: '显式手填 pin 不应被旧值覆盖，也不需要 TOFU 探测');
    expect(servers.list.entryFor(kPinnedServer.addr)?.pin, replacement);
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
