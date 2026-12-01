import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';

/// 内存版端点存储：widget 测试跑在 FakeAsync 里，页面 initState 里 await 的真实文件 IO
/// 永远不会完成（界面会停在「读取中」）。页面逻辑只依赖 [EndpointStore] 的四个方法，
/// 所以在测试里覆写它们，比包一层 `tester.runAsync` 更直接、也不需要临时目录。
class FakeEndpointStore extends EndpointStore {
  FakeEndpointStore({this.resolved, this.loadError})
      : super(paths: const EndpointPaths(configPath: 'unused', userPath: 'unused'));

  final ResolvedEndpoint? resolved;
  final String? loadError;
  EndpointSpec? savedUser;
  int clearCalls = 0;

  @override
  Future<ResolvedEndpoint> load() async {
    final String? error = loadError;
    if (error != null) {
      throw EndpointConfigException(error);
    }
    final ResolvedEndpoint base = resolved!;
    final EndpointSpec? user = savedUser;
    if (user == null) {
      return base;
    }
    // 与真实实现一致：用户层只覆盖地址，pins 继承配置层（所以两处来源会不同）。
    return ResolvedEndpoint(
      spec: user.copyWith(pins: base.spec.pins, sessionPins: base.spec.sessionPins),
      source: EndpointSource.user,
      pinSource: base.pinSource,
      sessionPinSource: base.sessionPinSource,
      version: base.version,
    );
  }

  @override
  Future<void> saveUser(EndpointSpec spec) async => savedUser = spec;

  @override
  Future<void> clearUser() async => clearCalls++;
}

/// 按调用顺序返回预设结果的假网关；超出后重复最后一条。
class FakePairingGateway extends PairingGateway {
  FakePairingGateway(this.responses);

  final List<Future<PairingResult> Function()> responses;
  int calls = 0;
  int disconnects = 0;

  @override
  Future<PairingResult> pair(PairingRequest request) {
    final int index = calls < responses.length ? calls : responses.length - 1;
    calls++;
    return responses[index]();
  }

  @override
  Future<void> disconnect() async {
    disconnects++;
  }
}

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

Future<void> pumpPage(WidgetTester tester, PairingGateway gateway) async {
  await tester.pumpWidget(MaterialApp(home: PairingPage(gateway: gateway)));
}

Future<void> fillValid(WidgetTester tester) async {
  await tester.enterText(find.byKey(const Key('pairingHostField')), '127.0.0.1');
  await tester.enterText(find.byKey(const Key('pairingPortField')), '3389');
  await tester.enterText(find.byKey(const Key('pairingCodeField')), '123456');
  await tester.pump();
}

void main() {
  testWidgets('空输入不发起连接', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingTimeout(),
    ]);
    await pumpPage(tester, fake);
    await tester.enterText(find.byKey(const Key('pairingPortField')), 'abc');
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pump();

    expect(find.text('请输入主机地址'), findsOneWidget);
    expect(find.text('端口必须是数字'), findsOneWidget);
    expect(find.text('请输入 6 位配对码'), findsOneWidget);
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
    expect(find.byKey(const Key('sessionShellPage')), findsNothing);
    expect(fake.calls, 1);
  });

  // 2026-12-01（NYCD-82）：没有会话 pin 不再是"悄悄走明文"，而是一条用户看得懂的错误。
  // 网关层已经钉住"连一次都不拨"（ffi_pairing_gateway_test），这里钉住"那句话真的上了屏"。
  testWidgets('没有会话 pin：界面给出明确错误，不进入会话壳', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure(kSessionPinMissingWire),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('pairingErrorText')), findsOneWidget);
    expect(find.textContaining('本端没有该设备的会话 pin/证书'), findsOneWidget);
    expect(find.textContaining('不会退回明文'), findsOneWidget);
    expect(find.byKey(const Key('sessionShellPage')), findsNothing);
    expect(fake.calls, 1);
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
    expect(find.byKey(const Key('pairingRetryButton')), findsOneWidget);

    await tester.tap(find.byKey(const Key('pairingRetryButton')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionShellPage')), findsOneWidget);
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

    expect(find.byKey(const Key('sessionShellPage')), findsOneWidget);
    expect(find.text('127.0.0.1:3389'), findsOneWidget);
    expect(find.byKey(const Key('videoPlaceholder')), findsOneWidget);
    expect(find.textContaining('原生纹理'), findsOneWidget);
    expect(find.byKey(const Key('pairingHostField')), findsNothing);
  });

  testWidgets('成功进入会话壳并挂载 FFI 纹理', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(kTexturedSession),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionShellPage')), findsOneWidget);
    expect(find.byKey(const Key('sessionTexture')), findsOneWidget);
    expect(find.byType(Texture), findsOneWidget);
    expect(find.byKey(const Key('sessionTexturePending')), findsOneWidget);
    expect(find.byKey(const Key('videoPlaceholder')), findsNothing);
    expect(find.textContaining('FFI 纹理 #42'), findsOneWidget);
  });

  testWidgets('引擎注册成功后显示已注册徽标而非 PARTIAL', (WidgetTester tester) async {
    final FakePairingGateway fake = FakePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingSuccess(kRegisteredSession),
    ]);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionShellPage')), findsOneWidget);
    expect(find.byKey(const Key('sessionTexture')), findsOneWidget);
    expect(find.byKey(const Key('sessionTextureActive')), findsOneWidget);
    expect(find.byKey(const Key('sessionTexturePending')), findsNothing);
    expect(find.textContaining('FFI 纹理 #99'), findsOneWidget);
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
    expect(find.textContaining('FFI 纹理 #99'), findsOneWidget);

    // 首帧告诉我们远端是 16:10（1680×1050），纹理也已重建并重新注册为 100。
    fake.live.value = const SessionLiveState(textureId: 100, remoteWidth: 1680, remoteHeight: 1050);
    await tester.pumpAndSettle();

    expect(find.textContaining('FFI 纹理 #100'), findsOneWidget);
    final Size texture = tester.getSize(find.byKey(const Key('sessionTexture')));
    expect(texture.width / texture.height, closeTo(1680 / 1050, 0.02));
  });

  testWidgets('帧级失败在画面上显示原因（不是黑屏）', (WidgetTester tester) async {
    final LiveFakePairingGateway fake = LiveFakePairingGateway(kRegisteredSession);
    await pumpPage(tester, fake);
    await fillValid(tester);
    await tester.tap(find.byKey(const Key('pairingSubmitButton')));
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('sessionFrameError')), findsNothing);

    fake.live.value = const SessionLiveState(textureId: 99, frameError: '远端画面无法显示：显卡设备已丢失，请断开后重连');
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('sessionFrameError')), findsOneWidget);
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

    expect(find.byKey(const Key('pairingProgress')), findsOneWidget);
    await tester.tap(find.byKey(const Key('pairingCancelButton')));
    await tester.pump();
    expect(find.byKey(const Key('pairingProgress')), findsNothing);

    pending.complete(const PairingSuccess(kSession));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('pairingHostField')), findsOneWidget);
    expect(find.byKey(const Key('sessionShellPage')), findsNothing);
    expect(find.text('127.0.0.1'), findsOneWidget);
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

    testWidgets('配置损坏时不回填任何局域网地址，且明确报错', (WidgetTester tester) async {
      await tester.pumpWidget(MaterialApp(
        home: PairingPage(
          gateway: FakePairingGateway(<Future<PairingResult> Function()>[
            () async => const PairingFailure('INTERNAL'),
          ]),
          endpointStore: FakeEndpointStore(loadError: '端点配置 x：配置里没有任何端点'),
        ),
      ));
      await tester.pumpAndSettle();
      expect(find.byKey(const Key('endpointOriginError')), findsOneWidget);
      final TextField host = tester.widget<TextField>(find.byKey(const Key('pairingHostField')));
      expect(host.controller!.text, isEmpty);
      expect(find.textContaining('192.168.110.228'), findsNothing);
    });

    testWidgets('有本地配置时按它预填，并显示「地址来源 / 身份来源」', (WidgetTester tester) async {
      await tester.pumpWidget(MaterialApp(
        home: PairingPage(
          gateway: FakePairingGateway(<Future<PairingResult> Function()>[
            () async => const PairingFailure('INTERNAL'),
          ]),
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
      final TextField port = tester.widget<TextField>(find.byKey(const Key('pairingPortField')));
      expect(port.controller!.text, '3443');
      expect(find.textContaining('端点来源：本地配置'), findsOneWidget);
      expect(find.textContaining('身份（pin）来源：本地配置'), findsOneWidget);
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
      // 用户把地址改成另一个服务，pin 仍来自内置默认 → 两处来源不同。
      await tester.enterText(find.byKey(const Key('pairingHostField')), 'other.example.com');
      await tester.enterText(find.byKey(const Key('pairingPortField')), '3000');
      await tester.enterText(find.byKey(const Key('pairingCodeField')), '123456');
      await tester.pump();
      await tester.tap(find.byKey(const Key('pairingSubmitButton')));
      await tester.pumpAndSettle();
      expect(find.byKey(const Key('pairingErrorText')), findsOneWidget);
      expect(find.textContaining('地址与身份来自不同来源'), findsOneWidget);
    });
  });

}
