import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';
import 'package:nycdesk_desktop_ui/src/shell/info_tip.dart';
import 'support/expect_keys.dart';
import 'support/fake_signaling_servers.dart';
import 'support/fixtures.dart';
import 'support/log_buffer_fixture.dart';
import 'support/pairing_fakes.dart';
import 'support/window.dart';

/// 带实时状态的假网关：能模拟「收到首帧 → 纹理重建 → 引擎 id 变化」。
class LiveFakePairingGateway extends PairingGateway {
  LiveFakePairingGateway(this.session);

  final SessionSummary session;
  final ValueNotifier<SessionLiveState> live = ValueNotifier<SessionLiveState>(const SessionLiveState());

  @override
  Future<PairingResult> pair(PairingRequest request) async => PairingSuccess(session);

  @override
  ValueListenable<SessionLiveState> get liveState => live;

  @override
  Future<void> disconnect() async {}
}

const SessionSummary kSession = SessionSummary(
  host: '127.0.0.1',
  port: 3389,
  deviceName: '测试设备',
  transport: SessionTransport.plaintext,
  plaintextReason: '测试占位（无真实连接）',
);

const SessionSummary kTexturedSession = SessionSummary(
  host: '127.0.0.1',
  port: 3389,
  deviceName: '测试设备',
  transport: SessionTransport.tls,
  pinSourceLabel: '本地配置',
  nativeBacked: true,
  textureId: 42,
  textureSharedHandle: 0x1234,
);

const SessionSummary kRegisteredSession = SessionSummary(
  host: '127.0.0.1',
  port: 3389,
  deviceName: '测试设备',
  transport: SessionTransport.tls,
  pinSourceLabel: '本地配置',
  nativeBacked: true,
  textureId: 99,
  textureSharedHandle: 0xBEEF,
  textureRegistered: true,
);

/// 首次连接里钩子交回的对端指纹（`nycdesk_peer_pin` 的观测值）。
final String kObservedPin = hexPin('ab');

Future<void> pumpPage(WidgetTester tester, PairingGateway gateway) async {
  await tester.pumpWidget(MaterialApp(
    home: PairingPage(gateway: gateway),
  ));
}

/// 进「信令服务器」分段并等动画落定：三条信令用例的前置动作一字不差，
/// 再抄几遍就成了 dup 门禁里的重复块。
Future<FakePairingGateway> pumpSignalingPage(WidgetTester tester) async {
  final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
    () async => const PairingTimeout(),
  ]);
  await pumpPage(tester, fake);
  await tester.tap(find.byKey(const Key('pairingModeSignaling')));
  await tester.pumpAndSettle();
  return fake;
}

/// 纹理编号从会话卡的正文挪进了问号（NYCD-176）：断言读气泡文字，不再要求它印在脸上。
void expectTextureTip(WidgetTester tester, String sentence) {
  final InfoTip tip = tester.widget<InfoTip>(find.byKey(const Key('sessionTextureTip')));
  expect(tip.message, contains(sentence));
}

Future<void> fillValid(WidgetTester tester) async {
  await tester.enterText(
      find.byKey(const Key('pairingConnectField')), '123456@127.0.0.1:3389');
  await tester.pump();
}

void main() {
  testWidgets('空输入不发起连接', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingTimeout(),
    ]);
    await pumpPage(tester, fake);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pump();

    expect(find.text('请输入配对码，或「配对码@主机:端口」'), findsOneWidget);
    expect(fake.calls, 0);
  });

  testWidgets('错误配对码显示原因且不跳页', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure('PAIR_CODE_INVALID'),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.textContaining('PAIR_CODE_INVALID'), findsOneWidget);
    expect(find.textContaining('配对码无效'), findsOneWidget);
    expectNoKey('sessionShellPage');
    expect(fake.calls, 1);
  });

  // 2026-12-03（方案 §P1）：没有 pin 不再是错误，也不再预握手——首次连接以
  // 「TLS + 配对码」建立，指纹由 `nycdesk_peer_pin` 交回。这里钉住"发出去的请求不带 pin"。
  testWidgets('首次连接：不带 pin 拨号（身份交给配对码）', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(kSession),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expectKey('sessionShellPage');
    expect(fake.calls, 1);
    expect(fake.requests.single.sessionPins, isEmpty);
    expect(fake.requests.single.sessionPinSourceLabel, '配对码认证（首次）');
  });

  // 老库/老后端仍可能报"没有会话身份"：那句话必须照旧上屏，而不是被吞成"连接失败"。
  testWidgets('网关报没有会话身份时，界面给出明确错误', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure(kSessionPinMissingWire),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expectKey('pairingErrorText');
    expect(find.textContaining('本端没有该设备的会话 pin/证书'), findsOneWidget);
    expect(find.textContaining('不会退回明文'), findsOneWidget);
  });

  testWidgets('超时后重试成功', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingTimeout(),
      () async => const PairingSuccess(kSession),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.textContaining('连接超时'), findsOneWidget);
    expectKey('pairingRetryButton');

    await tester.tap(find.byKey(const Key('pairingRetryButton')));
    await tester.pumpAndSettle();

    expectKey('sessionShellPage');
    expect(fake.calls, 2);
  });

  testWidgets('成功进入会话壳', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(kSession),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expectKey('sessionShellPage');
    expect(find.text('127.0.0.1:3389'), findsOneWidget);
    expectKey('videoPlaceholder');
    expect(find.textContaining('原生纹理'), findsOneWidget);
    expectNoKey('pairingConnectField');
  });

  testWidgets('成功进入会话壳并挂载 FFI 纹理', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(kTexturedSession),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expectKey('sessionShellPage');
    expectKey('sessionTexture');
    expect(find.byType(Texture), findsOneWidget);
    expectKey('sessionTexturePending');
    expectNoKey('videoPlaceholder');
    expectTextureTip(tester, 'FFI 纹理 #42');
  });

  testWidgets('引擎注册成功后显示已注册徽标而非 PARTIAL', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(kRegisteredSession),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expectKey('sessionShellPage');
    expectKey('sessionTexture');
    expectKey('sessionTextureActive');
    expectNoKey('sessionTexturePending');
    expectTextureTip(tester, 'FFI 纹理 #99');
  });

  testWidgets('会话页在窗口尺寸变化时不溢出', (WidgetTester tester) async {
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(1280, 800);

    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(kTexturedSession),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    for (final Size size in <Size>[const Size(1280, 800), const Size(600, 700), const Size(360, 640)]) {
      tester.view.physicalSize = size;
      await tester.pumpAndSettle();
      expect(tester.takeException(), isNull, reason: '窗口 $size 不应溢出');
      final Finder texture = find.byKey(const Key('sessionTexture'));
      expect(texture, findsOneWidget);
      final Size textureSize = tester.getSize(texture);
      expect(textureSize.width, lessThanOrEqualTo(size.width));
      expect(textureSize.height, lessThanOrEqualTo(480));
      expect(textureSize.width, greaterThan(0));
    }
  });

  testWidgets('收到真实帧尺寸后画面比例与纹理 id 跟着实时状态走', (WidgetTester tester) async {
    final LiveFakePairingGateway fake = LiveFakePairingGateway(kRegisteredSession);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();
    // 配对快照里没有远端分辨率 → 按 16:9 猜；纹理 id 是 99。
    expectTextureTip(tester, 'FFI 纹理 #99');

    // 首帧告诉我们远端是 16:10（1680×1050），纹理也已重建并重新注册为 100。
    fake.live.value = const SessionLiveState(textureId: 100, remoteWidth: 1680, remoteHeight: 1050);
    await tester.pumpAndSettle();

    expectTextureTip(tester, 'FFI 纹理 #100');
    final Size texture = tester.getSize(find.byKey(const Key('sessionTexture')));
    expect(texture.width / texture.height, closeTo(1680 / 1050, 0.02));
  });

  testWidgets('帧级失败在画面上显示原因（不是黑屏）', (WidgetTester tester) async {
    final LiveFakePairingGateway fake = LiveFakePairingGateway(kRegisteredSession);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();
    expectNoKey('sessionFrameError');

    fake.live.value = const SessionLiveState(textureId: 99, frameError: '远端画面无法显示：显卡设备已丢失，请断开后重连');
    await tester.pumpAndSettle();

    expectKey('sessionFrameError');
    expect(find.textContaining('显卡设备已丢失'), findsOneWidget);
  });

  // Q2：延迟是真数据，但「还没样本」和「快到 0」必须能分开看 —— 0 显示破折号。
  testWidgets('输入延迟有样本显示毫秒，没样本显示破折号（Q2）', (WidgetTester tester) async {
    final LiveFakePairingGateway fake = LiveFakePairingGateway(kRegisteredSession);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.text('输入延迟：—'), findsOneWidget);

    // 被控端回了 input_ack，主控端算出 7ms。
    fake.live.value = const SessionLiveState(inputRttMs: 7);
    await tester.pumpAndSettle();

    expect(find.text('输入延迟：7 ms'), findsOneWidget);
  });

  testWidgets('取消后迟到成功不跳页', (WidgetTester tester) async {
    final Completer<PairingResult> pending = Completer<PairingResult>();
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[() => pending.future]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pump();

    expectKey('pairingProgress');
    await tester.tap(find.byKey(const Key('pairingCancelButton')));
    await tester.pump();
    expectNoKey('pairingProgress');

    pending.complete(const PairingSuccess(kSession));
    await tester.pumpAndSettle();

    expectKey('pairingConnectField');
    expectNoKey('sessionShellPage');
    final TextField field = tester.widget<TextField>(find.byKey(const Key('pairingConnectField')));
    expect(field.controller!.text, '123456@127.0.0.1:3389');
  });
  // 端点配置（docs/endpoint-config.md）：解析、三级优先级、持久化、页面来源展示。
  //
  // 为什么并进本文件而不是新开一个：端点解析直接决定这一页的地址/端口预填与来源标注；
  // 另外仓库的复制门禁按重复 token 绝对量设硬闸，新开测试文件的骨架会再压一截余量。
  const String pinA = '7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80';
  final String pinB = 'b' * 64;
  final DateTime endpointNow = DateTime.utc(2026, 11, 28);

  String endpointDoc(String endpoint) =>
      '{"schema":1,"version":20261126,"endpoints":[$endpoint],'
      '"valid_from":"2026-11-26T00:00:00Z","valid_until":"2027-02-26T00:00:00Z",'
      '"signing_key_id":null,"signature":null}';

  String endpointEntry(String host, Object port, List<String> pins,
      {List<String>? sessionPins}) {
    final String session = sessionPins == null
        ? ''
        : ',"session_pins":[${sessionPins.map((String p) => '"$p"').join(',')}]';
    return '{"host":"$host","port":$port,"pins":[${pins.map((String p) => '"$p"').join(',')}]$session}';
  }

  group('端点配置解析', () {
    test('合法配置归一化 pin（小写 + 去重），签名占位不参与判定', () {
      final EndpointDocument parsed = parseEndpointDocument(
        endpointDoc(endpointEntry('signal.aisvr.asia', 3000, <String>[pinB.toUpperCase(), pinA, pinA])),
      );
      expect(parsed.schema, 1);
      expect(parsed.version, 20261126);
      expect(parsed.endpoints.single.host, 'signal.aisvr.asia');
      expect(parsed.endpoints.single.port, 3000);
      expect(parsed.endpoints.single.pins, <String>[pinB, pinA]);
      expect(parsed.signingKeyId, isNull);
      checkEndpointWindow(parsed, endpointNow);
    });

    test('session_pins 与会话身份：缺失时为空，绝不拿信令的 pins 顶替', () {
      // 两张不同的证书（信令服务器 vs 被控端），跨字段回退会让"校验了身份"变成假话。
      final EndpointSpec onlySignaling = parseEndpointDocument(
        endpointDoc(endpointEntry('a.example.com', 3000, <String>[pinA])),
      ).endpoints.single;
      expect(onlySignaling.pins, <String>[pinA]);
      expect(onlySignaling.sessionPins, isEmpty);

      final EndpointSpec both = parseEndpointDocument(
        endpointDoc(endpointEntry('a.example.com', 3000, <String>[pinA],
            sessionPins: <String>[pinB])),
      ).endpoints.single;
      expect(both.pins, <String>[pinA]);
      expect(both.sessionPins, <String>[pinB]);
    });

    test('session_pins 非法（非 64 hex / 超 4 条）按字段名拒绝', () {
      expect(
        () => parseEndpointDocument(endpointDoc(endpointEntry('a.example.com', 3000, <String>[pinA],
            sessionPins: <String>['not-a-pin']))),
        throwsA(isA<EndpointConfigException>()),
      );
      expect(
        () => parseEndpointDocument(endpointDoc(endpointEntry('a.example.com', 3000, <String>[pinA],
            sessionPins: <String>[pinA, pinB, pinA, pinB, pinA]))),
        throwsA(isA<EndpointConfigException>()),
      );
    });

    test('内置默认只给地址、不给身份（W1.5：身份只能来自签名 manifest）', () {
      final ResolvedEndpoint bundled = resolveEndpoint(now: endpointNow);
      // 这条断言防的是"顺手把开发 pin 写回内置层"：那会让"没有下发配置"与
      // "下发了开发配置"在客户端眼里变成同一件事。
      expect(bundled.spec.pins, isEmpty);
      expect(bundled.spec.sessionPins, isEmpty);
      expect(bundled.spec.host, '100.27.204.28');
      expect(bundled.sessionPinSource, EndpointSource.bundled);
    });

    test('pin 超过 4 条拒绝，上限与 Go 的 MaxPins 一致', () {
      expect(kMaxPins, 4);
      expect(
        () => parseEndpointDocument(
          endpointDoc(endpointEntry('a.example.com', 3000, <String>[pinA, pinB, pinA, pinB, pinA])),
        ),
        throwsA(isA<EndpointConfigException>()),
      );
    });

    test('非法 port / 缺 host / 带 scheme 的 host / 过期窗口全部拒绝', () {
      expect(() => parseEndpointDocument(endpointDoc(endpointEntry('a.example.com', 0, <String>[pinA]))),
          throwsA(isA<EndpointConfigException>()));
      expect(() => parseEndpointDocument(endpointDoc('{"port":3000,"pins":["$pinA"]}')),
          throwsA(isA<EndpointConfigException>()));
      expect(
        () => parseEndpointDocument(endpointDoc(endpointEntry('https://signal.aisvr.asia', 3000, <String>[pinA]))),
        throwsA(isA<EndpointConfigException>()),
      );
      final EndpointDocument valid = parseEndpointDocument(endpointDoc(endpointEntry('old.example.com', 3000, <String>[pinA])));
      final EndpointDocument stale = EndpointDocument(
        schema: valid.schema,
        version: valid.version,
        endpoints: valid.endpoints,
        validUntil: DateTime.utc(2026, 11, 1),
      );
      expect(() => checkEndpointWindow(stale, endpointNow), throwsA(isA<EndpointConfigException>()));
    });
  });

  group('端点三级优先级', () {
    test('内置默认 < 本地配置 < 用户填写，用户省略 pins 时身份继承配置层', () {
      final ResolvedEndpoint bundled = resolveEndpoint(now: endpointNow);
      expect(bundled.source, EndpointSource.bundled);
      expect(bundled.spec.addr, '100.27.204.28:8443');

      final String fileText = endpointDoc(endpointEntry('file.example.com', 4000, <String>[pinB],
          sessionPins: <String>[pinB]));
      final ResolvedEndpoint fromFile = resolveEndpoint(now: endpointNow, configText: fileText);
      expect(fromFile.source, EndpointSource.file);
      expect(fromFile.spec.addr, 'file.example.com:4000');

      final ResolvedEndpoint fromUser = resolveEndpoint(
        now: endpointNow,
        configText: fileText,
        user: const EndpointSpec(host: 'user.example.com', port: 5000),
      );
      expect(fromUser.source, EndpointSource.user);
      expect(fromUser.spec.addr, 'user.example.com:5000');
      expect(fromUser.spec.pins, <String>[pinB]);
      expect(fromUser.pinSource, EndpointSource.file);
      expect(fromUser.pinFromDifferentSource, isTrue);
      // 会话身份同样按字段继承：用户层没写 session_pins 就用配置层那份，来源如实报 file。
      expect(fromUser.spec.sessionPins, <String>[pinB]);
      expect(fromUser.sessionPinSource, EndpointSource.file);
    });

    test('坏配置不静默回退到内置默认', () {
      expect(
        () => resolveEndpoint(
          now: endpointNow,
          configText: '{"schema":2,"version":1,"endpoints":[],"valid_until":"2027-01-01T00:00:00Z"}',
        ),
        throwsA(isA<EndpointConfigException>()),
      );
    });
  });

  group('端点持久化与页面来源展示', () {
    late Directory temp;
    setUp(() => temp = Directory.systemTemp.createTempSync('nycdesk-endpoint-'));
    tearDown(() => temp.deleteSync(recursive: true));

    EndpointStore storeAt(String dir) => EndpointStore(
          paths: EndpointPaths(
            configPath: '$dir/endpoint.json',
            userPath: '$dir/endpoint-user.json',
          ),
          clock: () => endpointNow,
        );

    test('用户填写的地址写盘后，新实例（重启）仍读到同一地址', () async {
      await storeAt(temp.path).saveUser(const EndpointSpec(host: 'user.example.com', port: 5000));
      final ResolvedEndpoint restored = await storeAt(temp.path).load();
      expect(restored.source, EndpointSource.user);
      expect(restored.spec.addr, 'user.example.com:5000');
      expect(restored.pinSource, EndpointSource.bundled);
      // 用户层只存地址：pins 继承配置层，才不会在运维轮换 pin 时永久压住新身份。
      final String raw = File('${temp.path}/endpoint-user.json').readAsStringSync();
      expect(raw.contains('pins'), isFalse);

      await storeAt(temp.path).clearUser();
      expect((await storeAt(temp.path).load()).source, EndpointSource.bundled);
    });

    testWidgets('配置损坏时不留一个局域网地址当兜底，且明确报错', (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore();
      await tester.pumpWidget(MaterialApp(
        home: PairingPage(
          gateway: FakePairingGateway(<Future<PairingResult> Function()>[
            () async => const PairingFailure('INTERNAL'),
          ]),
          endpointStore: FakeEndpointStore(loadError: '端点配置 x：配置里没有任何端点'),
          serverBookStore: books,
        ),
      ));
      await tester.pumpAndSettle();
      expectKey('endpointOriginError');
      final TextField field =
          tester.widget<TextField>(find.byKey(const Key('pairingConnectField')));
      expect(field.controller!.text, isEmpty);
      // 簿里也不该冒出任何地址（"其实没配置"不能表现成"连不上某台机器"）。
      expect(books.book.servers, isEmpty);
      expect(find.textContaining('192.168.110.228'), findsNothing);
    });

    testWidgets('有本地配置时按它预填，并显示「地址来源 / 身份来源」', (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore();
      await tester.pumpWidget(MaterialApp(
        home: PairingPage(
          gateway: FakePairingGateway(<Future<PairingResult> Function()>[
            () async => const PairingFailure('INTERNAL'),
          ]),
          serverBookStore: books,
          endpointStore: FakeEndpointStore(
            resolved: ResolvedEndpoint(
              spec: const EndpointSpec(host: 'signal.aisvr.asia', port: 3443,
                  pins: <String>[pinA], sessionPins: <String>[pinA]),
              source: EndpointSource.file,
              pinSource: EndpointSource.file,
              sessionPinSource: EndpointSource.file,
              version: 20261126,
            ),
          ),
        ),
      ));
      await tester.pumpAndSettle();
      // 端点层是**信令地址**，不是可直连的对端（docs/endpoint-config.md §1）。改前这里把它
      // 播种进服务器簿并当成对端去拨 —— 桌面端于是直拨信令服务器：TCP/TLS 都通、会话协议
      // 永远没回应，12s 后只剩一句「握手超时」，服务端看不到 lookup、宿主看不到 session.start
      // （2026-12-05 现场，NYCD-151）。所以：簿必须保持为空，且界面上说清那一串是什么。
      expect(books.book.servers, isEmpty);
      expect(find.textContaining('信令地址 signal.aisvr.asia:3443'), findsOneWidget);
      expect(find.textContaining('不是被控端的直连地址'), findsOneWidget);
      expect(find.textContaining('信令配置：本地配置'), findsOneWidget);
      expect(find.textContaining('身份（pin）来源：本地配置'), findsOneWidget);
      // 端点层带 session_pins → 显式 pin，严格校验，不做 TOFU。
      expect(find.textContaining('运维下发的 pin'), findsOneWidget);
    });

    testWidgets('地址与身份不同源且被证书拒绝时，错误文案点名两处来源', (WidgetTester tester) async {
      final FakePairingGateway gateway = FakePairingGateway(<Future<PairingResult> Function()>[
        () async => const PairingFailure('AUTH_FAILED'),
      ]);
      await tester.pumpWidget(MaterialApp(
        home: PairingPage(
          gateway: gateway,
          endpointStore: FakeEndpointStore(
            resolved: ResolvedEndpoint(
              spec: const EndpointSpec(host: 'signal.aisvr.asia', port: 3000,
                  pins: <String>[pinA], sessionPins: <String>[pinA]),
              source: EndpointSource.bundled,
              pinSource: EndpointSource.bundled,
              sessionPinSource: EndpointSource.bundled,
              version: 20261126,
            ),
          ),
        ),
      ));
      await tester.pumpAndSettle();
      // 用户连另一台服务器，pin 仍来自配置层 → 两处来源不同。
      await tester.enterText(
          find.byKey(const Key('pairingConnectField')), '123456@other.example.com:3000');
      await tester.pump();
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pumpAndSettle();
      expectKey('pairingErrorText');
      expect(find.textContaining('地址与身份来自不同来源'), findsOneWidget);
    });
  });


  group('角色 × 连接方式（docs/ui-ia.md §3）', () {
    testWidgets('默认是直连：字段是被控端地址 + 配对码，主操作是「连接」', (WidgetTester tester) async {
      final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
        () async => const PairingTimeout(),
      ]);
      await pumpPage(tester, fake);

      expectKey('pairingModeDirect');
      expectKey('pairingModeSignaling');
      expect(find.text('直连'), findsOneWidget);
      // 「信令服务器」会在方式按钮与详情行各出现一次。
      expect(find.text('信令服务器'), findsWidgets);
      expect(find.text('不经服务器，直接填对方地址'), findsOneWidget);

      // 直连只摆它需要的字段：被控端地址（下拉）+ 配对码，不出现「服务器」。
      expectKey('pairingServerSelect');
      expectKey('pairingConnectField');
      expect(find.text('被控端地址'), findsOneWidget);
      expect(find.text('服务器'), findsNothing);

      final FilledButton submit =
          tester.widget<FilledButton>(find.byKey(const Key('pairingSubmitButton')));
      expect(submit.onPressed, isNotNull);
      expect(
        find.descendant(
          of: find.byKey(const Key('pairingSubmitButton')),
          matching: find.text('连接'),
        ),
        findsOneWidget,
      );
      expectNoKey('pairingModeNotice');
    });

    testWidgets('切到信令服务器：字段可编辑、按钮可用、不出现「本端暂不支持」', (WidgetTester tester) async {
      await pumpSignalingPage(tester);

      // 信令（v1.21，NYCD-178）是可用的：服务器与码都能填，主操作按得动。
      expectKey('pairingSignalingServerField');
      expectKey('pairingSignalingCodeField');
      expectNoKey('pairingServerSelect');
      expectNoKey('pairingConnectField');
      expect(tester.widget<TextField>(find.byKey(const Key('pairingSignalingServerField'))).enabled,
          isTrue);
      expect(tester.widget<TextField>(find.byKey(const Key('pairingSignalingCodeField'))).enabled,
          isTrue);

      // 能力缺口不该再出现在桌面端主控的信令上。
      expectNoKey('pairingModeNotice');
      expect(find.textContaining('本端暂不支持'), findsNothing);
      expectKey('pairingSignalingStatus');
      expect(find.text('未连接'), findsOneWidget);

      final FilledButton submit =
          tester.widget<FilledButton>(find.byKey(const Key('pairingSubmitButton')));
      expect(submit.onPressed, isNotNull, reason: '可用就必须按得动');
      expect(find.text('连接'), findsWidgets);
    });

    testWidgets('信令提交：缺服务端 pin 时当场拒绝，一个请求都不发', (WidgetTester tester) async {
      final FakePairingGateway fake = await pumpSignalingPage(tester);

      await tester.enterText(find.byKey(const Key('pairingSignalingServerField')), '1.2.3.4:8443');
      await tester.enterText(find.byKey(const Key('pairingSignalingCodeField')), 'A1B2C3D4');
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pumpAndSettle();

      // 没有信任来源 = 没有服务端身份。这条必须拦在拨号之前：不校验服务端的"信令"
      // 等于让任何人都能告诉你被控端在哪。
      expect(find.text(kSignalingMissingPinReason), findsOneWidget);
      expect(fake.requests, isEmpty);
      expect(fake.signalingRequests, isEmpty);
    });

    testWidgets('信令提交：读得懂「码@主机:端口」，服务器字段跟着更新', (WidgetTester tester) async {
      await pumpSignalingPage(tester);

      await tester.enterText(
          find.byKey(const Key('pairingSignalingCodeField')), 'a1b2c3d4@signal.example.com:9443');
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pumpAndSettle();

      // 串里的主机是**信令服务器**：它要写回服务器框，而不是被当成被控端地址。
      expect(
        tester.widget<TextField>(find.byKey(const Key('pairingSignalingServerField'))).controller!.text,
        'signal.example.com:9443',
      );
      // 没有 manifest 时仍然拒绝（同一条安全前提），但"这串字读懂了"必须成立。
      expect(find.text(kSignalingMissingPinReason), findsOneWidget);
    });

    testWidgets('详情能读出「直连还是信令 / 哪台服务器 / pin 从哪来」', (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore(const ServerBook(
        servers: <ServerEntry>[ServerEntry(host: '192.168.1.20', port: 7812)],
        selectedAddress: '192.168.1.20:7812',
      ));
      await tester.pumpWidget(MaterialApp(
        home: PairingPage(
          gateway: FakePairingGateway(<Future<PairingResult> Function()>[
            () async => const PairingTimeout(),
          ]),
          serverBookStore: books,
        ),
      ));
      await tester.pumpAndSettle();

      expectKey('pairingStaticInfo');
      expect(find.text('详情'), findsOneWidget);
      expect(find.textContaining('直连 · 对端 192.168.1.20:7812'), findsOneWidget);
      expect(find.textContaining('信令服务器'), findsWidgets);
      expect(find.textContaining('身份来源'), findsOneWidget);
      expect(find.textContaining('未记录：首次连上后自动记住'), findsOneWidget);
    });

    testWidgets('详情可以收起（收起后那些行不再占屏幕）', (WidgetTester tester) async {
      final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
        () async => const PairingTimeout(),
      ]);
      await pumpPage(tester, fake);
      // 详情里的"连接方式"那一行：值形如「直连 · 对端 …」。
      expect(find.textContaining('直连 · 对端'), findsOneWidget);

      await tester.tap(find.byKey(const Key('pairingDetailsToggle')));
      await tester.pumpAndSettle();

      // 收起后那些行不再占屏幕（卡片标题还在，所以断言的是行里的值）。
      expect(find.textContaining('直连 · 对端'), findsNothing);
      expect(find.text('身份来源'), findsNothing);
      expectKey('pairingStaticInfo');
    });
  });

  group('信令服务器列表（选择器 + 手填覆盖）', () {
    Future<FakePairingGateway> pumpWithServers(
      WidgetTester tester,
      SignalingServersController servers,
    ) async {
      final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
        () async => const PairingTimeout(),
      ]);
      await tester.pumpWidget(MaterialApp(
        home: PairingPage(gateway: fake, signalingServers: servers),
      ));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('pairingModeSignaling')));
      await tester.pumpAndSettle();
      return fake;
    }

    testWidgets('列表列出/选择/删除：选中会写回服务器框，删除二次确认', (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 1400));
      final SignalingServersController servers = await loadedSignalingServers(
        list: SignalingServerList(
          servers: <SignalingServerEntry>[kPinnedServer, kPinlessServer],
        ),
      );
      await pumpWithServers(tester, servers);

      expectKey('pairingSignalingServerRow-${kPinnedServer.addr}');
      expectKey('pairingSignalingServerRow-${kPinlessServer.addr}');

      await tester.tap(find.byKey(Key('pairingSignalingServerSelect-${kPinnedServer.addr}')));
      await tester.pumpAndSettle();
      expect(servers.selectedAddress, kPinnedServer.addr);
      expect(
        tester
            .widget<TextField>(find.byKey(const Key('pairingSignalingServerField')))
            .controller!
            .text,
        kPinnedServer.addr,
        reason: '选中的那台要写回服务器框：列表与手填框说的是同一件事',
      );

      await tester.tap(find.byKey(Key('pairingSignalingServerDelete-${kPinlessServer.addr}')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('signalingServerDeleteConfirm')));
      await tester.pumpAndSettle();
      expect(servers.list.contains(kPinlessServer.addr), isFalse);
      expectNoKey('pairingSignalingServerRow-${kPinlessServer.addr}');
      servers.dispose();
    });

    testWidgets('选中一台有 pin 的服务器：连接时用它的 addr + pin（不是别的来源）',
        (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 1400));
      final SignalingServersController servers = await loadedSignalingServers(
        list: SignalingServerList(servers: <SignalingServerEntry>[kPinnedServer]),
      );
      final FakePairingGateway fake = await pumpWithServers(tester, servers);

      await tester.tap(find.byKey(Key('pairingSignalingServerSelect-${kPinnedServer.addr}')));
      await tester.pumpAndSettle();
      await tester.enterText(
          find.byKey(const Key('pairingSignalingCodeField')), 'A1B2C3D4');
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pumpAndSettle();

      expect(fake.signalingRequests, hasLength(1));
      final SignalingPairingRequest request = fake.signalingRequests.single;
      expect(request.serverHost, '100.27.204.28');
      expect(request.serverPort, 8443);
      expect(request.serverPin, kPinnedServer.pin);
      servers.dispose();
    });

    testWidgets('没有选中也没有手填：明确提示而不是静默失败', (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 1400));
      final SignalingServersController servers = await loadedSignalingServers();
      final FakePairingGateway fake = await pumpWithServers(tester, servers);

      await tester.enterText(
          find.byKey(const Key('pairingSignalingCodeField')), 'A1B2C3D4');
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pumpAndSettle();

      expect(find.textContaining('还没有选信令服务器'), findsOneWidget);
      expect(fake.signalingRequests, isEmpty);
      servers.dispose();
    });

    testWidgets('端点配置里的 pins 只是建议值：同址但列表里没有该条目 → 不发请求', (WidgetTester tester) async {
      // 2026-12-08 口径：身份只来自「列表条目自带的 pin」或「签名 manifest 为同一地址签的那条」。
      // 未签名的 endpoint.json pins 只是建议值——旧实现会拿它去连（这就是这条用例的由来）。
      useFixedWindow(tester, const Size(1200, 1400));
      final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
        () async => const PairingTimeout(),
      ]);
      final SignalingServersController servers = await loadedSignalingServers();
      addTearDown(servers.dispose);
      await tester.pumpWidget(MaterialApp(
        home: PairingPage(
          gateway: fake,
          signalingServers: servers,
          endpointStore: FakeEndpointStore(
            resolved: ResolvedEndpoint(
              spec: const EndpointSpec(
                host: 'signal.aisvr.asia',
                port: 3443,
                pins: <String>['7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80'],
                sessionPins: <String>['7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80'],
              ),
              source: EndpointSource.file,
              pinSource: EndpointSource.file,
              sessionPinSource: EndpointSource.file,
              version: 20261126,
            ),
          ),
        ),
      ));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('pairingModeSignaling')));
      await tester.pumpAndSettle();
      // 服务器框已被端点层预填成同一台；列表里没有它。
      expect(
        tester
            .widget<TextField>(find.byKey(const Key('pairingSignalingServerField')))
            .controller!
            .text,
        'signal.aisvr.asia:3443',
      );
      expect(servers.list.isEmpty, isTrue);

      await tester.enterText(
          find.byKey(const Key('pairingSignalingCodeField')), 'A1B2C3D4');
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pumpAndSettle();

      expect(find.text(kSignalingMissingPinReason), findsOneWidget);
      expect(fake.signalingRequests, isEmpty, reason: '未签名的端点层 pins 不许当身份');
    });

    testWidgets('手填「码@主机:端口」覆盖选择，但 pin 仍须来自某处（没有就拒绝）',
        (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 1400));
      final SignalingServersController servers = await loadedSignalingServers(
        list: SignalingServerList(servers: <SignalingServerEntry>[kPinnedServer]),
      );
      final FakePairingGateway fake = await pumpWithServers(tester, servers);

      await tester.enterText(
          find.byKey(const Key('pairingSignalingCodeField')), 'A1B2C3D4@other.example.com:9443');
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pumpAndSettle();

      // 手填优先：服务器框被串里那台覆盖。
      expect(
        tester
            .widget<TextField>(find.byKey(const Key('pairingSignalingServerField')))
            .controller!
            .text,
        'other.example.com:9443',
      );
      // 那台不在列表里、也没有运维下发的 pin → 拒绝，不拿别人的 pin 去校验。
      expect(find.text(kSignalingMissingPinReason), findsOneWidget);
      expect(fake.signalingRequests, isEmpty);
      servers.dispose();
    });
  });

  testWidgets('设备信息不在这页：本机设备卡已搬到设置页', (WidgetTester tester) async {
    await tester.pumpWidget(MaterialApp(
      home: PairingPage(
        gateway: FakePairingGateway(<Future<PairingResult> Function()>[
          () async => const PairingTimeout(),
        ]),
      ),
    ));
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('pairingDeviceCard')), findsNothing);
    expect(find.byKey(const Key('pairingDeviceId')), findsNothing);
    expect(find.byKey(const Key('pairingDeviceFingerprint')), findsNothing);
    expect(find.text('本机设备'), findsNothing);
  });

  testWidgets('底部连接日志：清除与「查看全部」都在这一行的标题栏上', (WidgetTester tester) async {
    final LogBuffer buffer = memoryLogBuffer();
    bool openedAll = false;
    addTearDown(buffer.dispose);
    await tester.pumpWidget(MaterialApp(
      home: PairingPage(
        gateway: FakePairingGateway(<Future<PairingResult> Function()>[
          () async => const PairingTimeout(),
        ]),
        logBuffer: buffer,
        onOpenLogs: () => openedAll = true,
      ),
    ));
    await tester.pumpAndSettle();
    buffer.add('[nycdesk] 连接开始');
    buffer.add('[nycdesk] 连接失败：timeout');
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('pairingLogClear')), findsOneWidget);

    await tester.ensureVisible(find.byKey(const Key('pairingLogClear')));
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('pairingLogClear')));
    await tester.pumpAndSettle();
    expect(buffer.lines, isEmpty);
    expect(find.text('本次运行还没有日志'), findsOneWidget);

    await tester.tap(find.byKey(const Key('pairingLogOpenAll')));
    await tester.pumpAndSettle();
    expect(openedAll, isTrue);
  });
}
