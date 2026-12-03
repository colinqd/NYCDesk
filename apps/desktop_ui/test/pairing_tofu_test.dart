// 连接页的 TOFU（首次信任）行为：一个输入框 + 每台服务器记一次身份 + 身份变了要提示。
//
// 这些用例证的是"用户看到什么、发出去的是什么"，不是"TLS 真的通了"——
// 真实握手那一段由 `peer_identity_test`（指纹口径）与报告里的实测记录负责。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi_error_map.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';
import 'package:nycdesk_desktop_ui/src/trust/peer_identity.dart';

import 'support/expect_keys.dart';
import 'support/fixtures.dart';
import 'support/pairing_fakes.dart';

const SessionSummary _session = SessionSummary(
  host: 'b.example.com',
  port: 9444,
  deviceName: '测试设备',
  transport: SessionTransport.tls,
  pinSourceLabel: 'TOFU（已记录）',
  nativeBacked: true,
);

/// 一条"已记录身份"的服务器。
ServerEntry _known(String host, int port, String pin) =>
    ServerEntry(host: host, port: port, identitySpki: pin, identitySeenAt: '2026-12-01T00:00:00.000Z');

Future<void> _pump(
  WidgetTester tester, {
  required FakePairingGateway gateway,
  required FakeIdentityProbe probe,
  FakeServerBookStore? books,
  FakeEndpointStore? endpoints,
}) async {
  await tester.pumpWidget(MaterialApp(
    home: PairingPage(
      gateway: gateway,
      probe: probe,
      serverBookStore: books ?? FakeServerBookStore(),
      endpointStore: endpoints,
    ),
  ));
  await tester.pumpAndSettle();
}

Future<void> _connect(WidgetTester tester, String text) async {
  await tester.enterText(find.byKey(const Key('pairingConnectField')), text);
  await tester.pump();
  await tester.tap(find.byKey(const Key('pairingSubmitButton')));
  await tester.pumpAndSettle();
}

void main() {
  final String pinOld = hexPin('a1');
  final String pinNew = hexPin('b2');

  testWidgets('清空配置 + 只粘连接串：先取指纹，再用它连上，并把服务器与身份记下来',
      (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(_session),
    ]);
    final FakeIdentityProbe probe = FakeIdentityProbe(<Object>[pinNew]);
    final FakeServerBookStore books = FakeServerBookStore();
    await _pump(tester, gateway: gateway, probe: probe, books: books);

    await _connect(tester, 'A1B2C3D4@b.example.com:9444');

    expectKey('sessionShellPage');
    expect(probe.calls, <String>['b.example.com:9444']);
    final PairingRequest request = gateway.requests.single;
    expect(request.host, 'b.example.com');
    expect(request.port, 9444);
    expect(request.code, 'A1B2C3D4');
    expect(request.sessionPins, <String>[pinNew]);
    // 记住：下次只剩下输入码这一步，且身份已经有记录（不会再探一次）。
    expect(books.saves, greaterThanOrEqualTo(1));
    expect(books.book.entryFor('b.example.com:9444')?.identitySpki, pinNew);
    expect(books.book.selectedAddress, 'b.example.com:9444');
  });

  testWidgets('已选服务器 + 只输码：用选中的那台，且不再探指纹', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(_session),
    ]);
    final FakeIdentityProbe probe = FakeIdentityProbe(<Object>[pinNew]);
    await _pump(
      tester,
      gateway: gateway,
      probe: probe,
      books: FakeServerBookStore(ServerBook(
        servers: <ServerEntry>[_known('b.example.com', 9444, pinOld)],
        selectedAddress: 'b.example.com:9444',
      )),
    );

    await _connect(tester, 'abcd1234');

    expectKey('sessionShellPage');
    expect(probe.calls, isEmpty, reason: '已有记录就不该再握一次手');
    expect(gateway.requests.single.host, 'b.example.com');
    expect(gateway.requests.single.code, 'ABCD1234');
    expect(gateway.requests.single.sessionPins, <String>[pinOld]);
    expect(gateway.requests.single.sessionPinSourceLabel, 'TOFU（已记录）');
  });

  testWidgets('换证书后第二次连接：提示身份变化（新旧指纹），点「继续」用新指纹连上',
      (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure(kTlsPinMismatchWire),
      () async => const PairingSuccess(_session),
    ]);
    final FakeIdentityProbe probe = FakeIdentityProbe(<Object>[pinNew]);
    final FakeServerBookStore books = FakeServerBookStore(ServerBook(
      servers: <ServerEntry>[_known('b.example.com', 9444, pinOld)],
      selectedAddress: 'b.example.com:9444',
    ));
    await _pump(tester, gateway: gateway, probe: probe, books: books);

    await _connect(tester, 'A1B2C3D4');

    // 第一次拨号被拒 → 取到新指纹 → 弹窗把新旧并列。
    expect(gateway.calls, 1);
    expectKey('pairingIdentityChangedDialog');
    expect(find.textContaining('之前：a1a1a1a1…a1a1'), findsOneWidget);
    expect(find.textContaining('现在：b2b2b2b2…b2b2'), findsOneWidget);

    await tester.tap(find.byKey(const Key('pairingIdentityChangedContinue')));
    await tester.pumpAndSettle();

    expect(gateway.calls, 2);
    expect(gateway.requests.last.sessionPins, <String>[pinNew]);
    expect(books.book.entryFor('b.example.com:9444')?.identitySpki, pinNew);
    expectKey('sessionShellPage');
  });

  testWidgets('身份变化时点「停下」：不重拨，记录仍是旧的', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure(kTlsPinMismatchWire),
      () async => const PairingSuccess(_session),
    ]);
    final FakeIdentityProbe probe = FakeIdentityProbe(<Object>[pinNew]);
    final FakeServerBookStore books = FakeServerBookStore(ServerBook(
      servers: <ServerEntry>[_known('b.example.com', 9444, pinOld)],
      selectedAddress: 'b.example.com:9444',
    ));
    await _pump(tester, gateway: gateway, probe: probe, books: books);

    await _connect(tester, 'A1B2C3D4');
    await tester.tap(find.byKey(const Key('pairingIdentityChangedCancel')));
    await tester.pumpAndSettle();

    expect(gateway.calls, 1, reason: '人说了停，就不许再拨');
    expect(books.book.entryFor('b.example.com:9444')?.identitySpki, pinOld);
    expectNoKey('sessionShellPage');
  });

  testWidgets('显式 pin：不探指纹、不提供「继续」，拒绝文案带新旧两个指纹',
      (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure(kTlsPinMismatchWire),
    ]);
    final FakeIdentityProbe probe = FakeIdentityProbe(<Object>[pinNew]);
    await _pump(
      tester,
      gateway: gateway,
      probe: probe,
      endpoints: FakeEndpointStore(
        resolved: ResolvedEndpoint(
          spec: EndpointSpec(
              host: 'b.example.com', port: 9444, pins: <String>[pinOld], sessionPins: <String>[pinOld]),
          source: EndpointSource.file,
          pinSource: EndpointSource.file,
          sessionPinSource: EndpointSource.file,
          version: 1,
        ),
      ),
    );

    await _connect(tester, 'A1B2C3D4@b.example.com:9444');

    expect(gateway.requests.single.sessionPins, <String>[pinOld]);
    expectNoKey('pairingIdentityChangedDialog');
    expect(gateway.calls, 1);
    expect(find.textContaining(pinNew), findsOneWidget);
    expect(find.textContaining(pinOld), findsOneWidget);
    expect(find.textContaining('不会自动更新'), findsOneWidget);
  });

  testWidgets('取不到指纹：不拨号，并说清原因', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(_session),
    ]);
    final FakeIdentityProbe probe =
        FakeIdentityProbe(<Object>[PeerIdentityException('连不上 b.example.com:9444（连接被拒绝）')]);
    await _pump(tester, gateway: gateway, probe: probe);

    await _connect(tester, 'A1B2C3D4@b.example.com:9444');

    expect(gateway.calls, 0);
    expect(find.textContaining('无法取得服务器证书指纹'), findsOneWidget);
    expect(find.textContaining('连接被拒绝'), findsOneWidget);
  });

  testWidgets('指纹没变但握手仍拒绝：如实报错，不弹"身份变了"', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure(kTlsPinMismatchWire),
    ]);
    final FakeIdentityProbe probe = FakeIdentityProbe(<Object>[pinOld]);
    await _pump(
      tester,
      gateway: gateway,
      probe: probe,
      books: FakeServerBookStore(ServerBook(
        servers: <ServerEntry>[_known('b.example.com', 9444, pinOld)],
        selectedAddress: 'b.example.com:9444',
      )),
    );

    await _connect(tester, 'A1B2C3D4');

    expectNoKey('pairingIdentityChangedDialog');
    expect(find.textContaining('两次拨号之间证书变过'), findsOneWidget);
    expect(gateway.calls, 1);
  });

  testWidgets('连接的服务器记进簿并选中（下次只输码就够）', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(_session),
    ]);
    final FakeServerBookStore books = FakeServerBookStore();
    await _pump(
      tester,
      gateway: gateway,
      probe: FakeIdentityProbe(<Object>[pinNew]),
      books: books,
    );

    await _connect(tester, 'A1B2C3D4@b.example.com:9444');

    expect(books.book.servers.map((ServerEntry e) => e.address), <String>['b.example.com:9444']);
    expect(books.book.selectedAddress, 'b.example.com:9444');
  });

  testWidgets('输入读不懂：就地报错，不探指纹也不拨号', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(_session),
    ]);
    final FakeIdentityProbe probe = FakeIdentityProbe(<Object>[pinNew]);
    await _pump(tester, gateway: gateway, probe: probe);

    await _connect(tester, 'A1B2C3D4@b.example.com');

    expect(find.textContaining('要带端口'), findsOneWidget);
    expect(probe.calls, isEmpty);
    expect(gateway.calls, 0);
  });

  testWidgets('还没有服务器又只输码：说清该怎么做', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(_session),
    ]);
    await _pump(tester, gateway: gateway, probe: FakeIdentityProbe(<Object>[pinNew]));

    await _connect(tester, 'A1B2C3D4');

    expect(find.textContaining('请按「配对码@主机:端口」填写'), findsOneWidget);
    expect(gateway.calls, 0);
  });

  testWidgets('添加服务器：解析 host:port 并选中', (WidgetTester tester) async {
    final FakeServerBookStore books = FakeServerBookStore();
    await _pump(
      tester,
      gateway: FakePairingGateway(<Future<PairingResult> Function()>[
        () async => const PairingSuccess(_session),
      ]),
      probe: FakeIdentityProbe(<Object>[pinNew]),
      books: books,
    );

    await tester.tap(find.byKey(const Key('pairingAddServerButton')));
    await tester.pumpAndSettle();
    expectKey('pairingAddServerDialog');
    await tester.enterText(find.byKey(const Key('pairingAddServerField')), 'c.example.com:8443');
    await tester.tap(find.byKey(const Key('pairingAddServerConfirm')));
    await tester.pumpAndSettle();

    expect(books.book.servers.map((ServerEntry e) => e.address), <String>['c.example.com:8443']);
    expect(books.book.selectedAddress, 'c.example.com:8443');
  });
}
