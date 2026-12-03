// 连接页的 TOFU（首次信任）行为：一个输入框 + 每台服务器记一次身份 + 身份变了要提示。
//
// 2026-12-03（方案 §P1）：首次连接**不再先握一次手取指纹**。没有 pin 时那条会话以
// 「TLS + 配对码（SRP-6a）」建立，指纹由 `nycdesk_peer_pin` 在握手后交回
// （`SessionSummary.peerPin`），页面据此把身份记进簿。所以这些用例盯的是
// "发出去的是什么 / 记下来的是什么"，而不再有"探针被调用了几次"。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi_error_map.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';

import 'support/expect_keys.dart';
import 'support/fixtures.dart';
import 'support/pairing_fakes.dart';

/// 首次连接成功的那一份摘要：带 `peerPin`（钩子交回的对端指纹）。
SessionSummary _sessionWith(String? peerPin, {SessionTransport transport = SessionTransport.tlsUnpinned}) =>
    SessionSummary(
      host: 'b.example.com',
      port: 9444,
      deviceName: '测试设备',
      transport: transport,
      pinSourceLabel: '配对码认证（首次）',
      peerPin: peerPin,
      nativeBacked: true,
    );

/// 一条"已记录身份"的服务器。
ServerEntry _known(String host, int port, String pin) =>
    ServerEntry(host: host, port: port, identitySpki: pin, identitySeenAt: '2026-12-01T00:00:00.000Z');

Future<void> _pump(
  WidgetTester tester, {
  required FakePairingGateway gateway,
  FakeServerBookStore? books,
  FakeEndpointStore? endpoints,
}) async {
  await tester.pumpWidget(MaterialApp(
    home: PairingPage(
      gateway: gateway,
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

  testWidgets('清空配置 + 只粘连接串：不带 pin 连上，再用钩子交回的指纹记身份',
      (WidgetTester tester) async {
    final FakePairingGateway gateway =
        FakePairingGateway(<Future<PairingResult> Function()>[() async => PairingSuccess(_sessionWith(pinNew))]);
    final FakeServerBookStore books = FakeServerBookStore();
    await _pump(tester, gateway: gateway, books: books);

    await _connect(tester, 'A1B2C3D4@b.example.com:9444');

    expectKey('sessionShellPage');
    final PairingRequest request = gateway.requests.single;
    expect(request.host, 'b.example.com');
    expect(request.port, 9444);
    expect(request.code, 'A1B2C3D4');
    expect(request.sessionPins, isEmpty, reason: '首次连接不带 pin：身份交给配对码，不再预握手');
    expect(request.sessionPinSourceLabel, '配对码认证（首次）');
    // 记下来的身份来自 `peerPin`（握手观测值），不是本端自己探到的。
    expect(books.book.entryFor('b.example.com:9444')?.identitySpki, pinNew);
    expect(books.book.selectedAddress, 'b.example.com:9444');
  });

  testWidgets('钩子没给指纹（老 DLL）：连上了也不记身份，不让它冒充"已记录"',
      (WidgetTester tester) async {
    // 这就是"把钩子拔掉"的形态在页面这一侧的样子：没有 peerPin 就没有可记的身份。
    // 生产网关在这种形态下会直接报 SESSION_PEER_PIN_MISSING（见网关用例），
    // 这里钉住"页面不会凭空写一条身份记录"。
    final FakePairingGateway gateway =
        FakePairingGateway(<Future<PairingResult> Function()>[() async => PairingSuccess(_sessionWith(null))]);
    final FakeServerBookStore books = FakeServerBookStore();
    await _pump(tester, gateway: gateway, books: books);

    await _connect(tester, 'A1B2C3D4@b.example.com:9444');

    expect(books.book.entryFor('b.example.com:9444')?.identitySpki, isNull);
  });

  testWidgets('已选服务器 + 只输码：用选中的那台与已记录的 pin', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(
        <Future<PairingResult> Function()>[() async => PairingSuccess(_sessionWith(null, transport: SessionTransport.tls))]);
    await _pump(
      tester,
      gateway: gateway,
      books: FakeServerBookStore(ServerBook(
        servers: <ServerEntry>[_known('b.example.com', 9444, pinOld)],
        selectedAddress: 'b.example.com:9444',
      )),
    );

    await _connect(tester, 'abcd1234');

    expectKey('sessionShellPage');
    expect(gateway.requests.single.host, 'b.example.com');
    expect(gateway.requests.single.code, 'ABCD1234');
    expect(gateway.requests.single.sessionPins, <String>[pinOld]);
    expect(gateway.requests.single.sessionPinSourceLabel, 'TOFU（已记录）');
  });

  testWidgets('换证书后第二次连接：提示身份变化（新旧指纹），点「继续」用新指纹连上',
      (WidgetTester tester) async {
    // 失败那一次就把对端指纹带回来了（nycdesk_peer_pin 成功失败都有），不要再拨一次号去看。
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => PairingFailure(kTlsPinMismatchWire, peerPin: pinNew),
      () async => PairingSuccess(_sessionWith(pinNew, transport: SessionTransport.tls)),
    ]);
    final FakeServerBookStore books = FakeServerBookStore(ServerBook(
      servers: <ServerEntry>[_known('b.example.com', 9444, pinOld)],
      selectedAddress: 'b.example.com:9444',
    ));
    await _pump(tester, gateway: gateway, books: books);

    await _connect(tester, 'A1B2C3D4');

    expect(gateway.calls, 1, reason: '看一眼新指纹不该再拨一次号');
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
      () async => PairingFailure(kTlsPinMismatchWire, peerPin: pinNew),
      () async => PairingSuccess(_sessionWith(pinNew, transport: SessionTransport.tls)),
    ]);
    final FakeServerBookStore books = FakeServerBookStore(ServerBook(
      servers: <ServerEntry>[_known('b.example.com', 9444, pinOld)],
      selectedAddress: 'b.example.com:9444',
    ));
    await _pump(tester, gateway: gateway, books: books);

    await _connect(tester, 'A1B2C3D4');
    await tester.tap(find.byKey(const Key('pairingIdentityChangedCancel')));
    await tester.pumpAndSettle();

    expect(gateway.calls, 1, reason: '人说了停，就不许再拨');
    expect(books.book.entryFor('b.example.com:9444')?.identitySpki, pinOld);
    expectNoKey('sessionShellPage');
  });

  testWidgets('显式 pin：不提供「继续」，拒绝文案带新旧两个指纹', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(
        <Future<PairingResult> Function()>[() async => PairingFailure(kTlsPinMismatchWire, peerPin: pinNew)]);
    await _pump(
      tester,
      gateway: gateway,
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

  testWidgets('失败时拿不到对端指纹：如实说清"升级 DLL"，不猜也不重试',
      (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure(kTlsPinMismatchWire),
    ]);
    await _pump(
      tester,
      gateway: gateway,
      books: FakeServerBookStore(ServerBook(
        servers: <ServerEntry>[_known('b.example.com', 9444, pinOld)],
        selectedAddress: 'b.example.com:9444',
      )),
    );

    await _connect(tester, 'A1B2C3D4');

    expectNoKey('pairingIdentityChangedDialog');
    expect(find.textContaining('拿不到对端现在的指纹'), findsOneWidget);
    expect(gateway.calls, 1);
  });

  testWidgets('指纹没变但握手仍拒绝：如实报错，不弹"身份变了"', (WidgetTester tester) async {
    final FakePairingGateway gateway = FakePairingGateway(
        <Future<PairingResult> Function()>[() async => PairingFailure(kTlsPinMismatchWire, peerPin: pinOld)]);
    await _pump(
      tester,
      gateway: gateway,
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
    final FakePairingGateway gateway =
        FakePairingGateway(<Future<PairingResult> Function()>[() async => PairingSuccess(_sessionWith(pinNew))]);
    final FakeServerBookStore books = FakeServerBookStore();
    await _pump(tester, gateway: gateway, books: books);

    await _connect(tester, 'A1B2C3D4@b.example.com:9444');

    expect(books.book.servers.map((ServerEntry e) => e.address), <String>['b.example.com:9444']);
    expect(books.book.selectedAddress, 'b.example.com:9444');
  });

  testWidgets('输入读不懂：就地报错，不拨号', (WidgetTester tester) async {
    final FakePairingGateway gateway =
        FakePairingGateway(<Future<PairingResult> Function()>[() async => PairingSuccess(_sessionWith(pinNew))]);
    await _pump(tester, gateway: gateway);

    await _connect(tester, 'A1B2C3D4@b.example.com');

    expect(find.textContaining('要带端口'), findsOneWidget);
    expect(gateway.calls, 0);
  });

  testWidgets('还没有服务器又只输码：说清该怎么做', (WidgetTester tester) async {
    final FakePairingGateway gateway =
        FakePairingGateway(<Future<PairingResult> Function()>[() async => PairingSuccess(_sessionWith(pinNew))]);
    await _pump(tester, gateway: gateway);

    await _connect(tester, 'A1B2C3D4');

    expect(find.textContaining('请按「配对码@主机:端口」填写'), findsOneWidget);
    expect(gateway.calls, 0);
  });

  testWidgets('添加服务器：解析 host:port 并选中', (WidgetTester tester) async {
    final FakeServerBookStore books = FakeServerBookStore();
    await _pump(
      tester,
      gateway: FakePairingGateway(
          <Future<PairingResult> Function()>[() async => PairingSuccess(_sessionWith(pinNew))]),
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
