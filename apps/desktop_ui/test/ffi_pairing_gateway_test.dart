import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/native/ffi_error_map.dart';
import 'package:nycdesk_desktop_ui/native/texture_registrar.dart';
import 'package:nycdesk_desktop_ui/protocol/gen/errors_gen.dart';
import 'package:nycdesk_desktop_ui/src/pairing/ffi_pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

/// 不加载 DLL 的假原生桥；只模拟 FFI 返回的标量。
class FakeDesktopNative implements DesktopNative {
  bool running = false;
  int connectResult = nycdeskOk;
  int errorCode = 0;
  int textureToken = 7;
  int sharedHandle = 0xBEEF;
  int connectCalls = 0;
  int persistentCalls = 0;
  int persistentResult = nycdeskOk;
  int simulateCalls = 0;
  final StreamController<void> _frameReady = StreamController<void>.broadcast();
  int textureCreates = 0;
  int textureReleases = 0;
  int inputReleases = 0;
  final List<DesktopInputEvent> inputs = <DesktopInputEvent>[];
  int engineIdSet = 0;
  bool disconnected = false;

  @override
  bool get isAvailable => true;

  @override
  String get versionText => 'fake';

  @override
  int connect({required String host, required int port, required String code}) {
    connectCalls++;
    running = connectResult == nycdeskOk;
    return connectResult;
  }

  @override
  int connectPersistent({
    required String host,
    required int port,
    required String code,
    int timeoutMs = 15000,
  }) {
    persistentCalls++;
    running = persistentResult == nycdeskOk;
    return persistentResult;
  }

  @override
  Stream<void> get frameReadyEvents => _frameReady.stream;

  void emitFrameReady() => _frameReady.add(null);

  @override
  int simulateFrame({required int width, required int height}) {
    simulateCalls++;
    return nycdeskOk;
  }

  @override
  bool get sessionRunning => running;

  @override
  int get lastErrorCode => errorCode;

  @override
  String get lastError => '';

  @override
  int createTexture({required int width, required int height}) {
    textureCreates++;
    return textureToken;
  }

  @override
  int get textureSharedHandle => sharedHandle;

  @override
  int resizeTexture({required int width, required int height}) => nycdeskOk;

  @override
  void releaseTexture() {
    textureReleases++;
  }

  @override
  int setTextureEngineId(int engineTextureId) {
    engineIdSet = engineTextureId;
    return nycdeskOk;
  }

  @override
  bool enableInput(bool enable) => true;

  @override
  void releaseAllInput() {
    inputReleases++;
  }

  @override
  int sendInput(DesktopInputEvent event) {
    inputs.add(event);
    return nycdeskOk;
  }

  /// 文本通道的假实现：记录 (text, replaceLen) 供断言用。
  final List<({String text, int replaceLen})> texts =
      <({String text, int replaceLen})>[];

  /// 设为非零时模拟队列满（BUSY），用于验证调用方确实重试而不是静默丢弃。
  int textBusyTimes = 0;

  /// 设为 true 模拟老 DLL（无文本通道）。
  bool textUnsupported = false;

  @override
  int sendText(String text, {int replaceLen = 0}) {
    if (textUnsupported) {
      return nycdeskErrUnsupported;
    }
    if (textBusyTimes > 0) {
      textBusyTimes--;
      return nycdeskErrBusy;
    }
    texts.add((text: text, replaceLen: replaceLen));
    return nycdeskOk;
  }

  @override
  void disconnect() {
    disconnected = true;
    running = false;
  }

  @override
  void dispose() {}
}

/// 不加载 DLL 的假纹理注册器；验证 token→引擎 id 的替换与注销。
class FakeTextureRegistrar implements NativeTextureRegistrar {
  bool succeed = true;
  int registerCalls = 0;
  int unregisterCalls = 0;
  int markFrameCalls = 0;
  int? lastEngineId;
  int? lastMarkedId;
  Map<String, Object>? lastArgs;

  @override
  Future<int?> register({
    required int token,
    required int sharedHandle,
    required int width,
    required int height,
  }) async {
    registerCalls++;
    lastArgs = <String, Object>{
      'token': token,
      'sharedHandle': sharedHandle,
      'width': width,
      'height': height,
    };
    if (!succeed) {
      return null;
    }
    lastEngineId = 99;
    return 99;
  }

  @override
  Future<void> markFrame(int engineTextureId) async {
    markFrameCalls++;
    lastMarkedId = engineTextureId;
  }

  @override
  Future<void> unregister(int engineTextureId) async {
    unregisterCalls++;
    lastEngineId = engineTextureId;
  }
}

const PairingRequest kRequest = PairingRequest(
  host: '127.0.0.1',
  port: 3389,
  code: '123456',
);

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  test('FFI 错误码映射到生成物 wire 值', () {
    expect(wireForFfiError(nycdeskErrTimeout), ProtocolErrorCode.timeout.wire);
    expect(wireForFfiError(nycdeskErrAuth), ProtocolErrorCode.pairCodeInvalid.wire);
    expect(wireForFfiError(nycdeskErrIo), ProtocolErrorCode.networkUnreachable.wire);
    expect(wireForFfiError(nycdeskErrBusy), ProtocolErrorCode.busy.wire);
    expect(wireForFfiError(nycdeskErrAlreadyRunning), ProtocolErrorCode.busy.wire);
    expect(wireForFfiError(nycdeskErrUnsupported),
        ProtocolErrorCode.capabilityUnsupported.wire);
    expect(wireForFfiError(nycdeskErrNotFound), ProtocolErrorCode.deviceOffline.wire);
    expect(wireForFfiError(nycdeskErrInternal), ProtocolErrorCode.internal.wire);
    expect(wireForFfiError(-9999), ProtocolErrorCode.internal.wire);
  });

  test('FFI 网关：会话结束后创建纹理', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway =
        FfiPairingGateway(
        native: fake,
        textureRegistrar: const NoopNativeTextureRegistrar(),
        pollInterval: const Duration(milliseconds: 1));

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    final PairingResult result = await future;

    expect(fake.connectCalls, 1);
    expect(fake.textureCreates, 1);
    expect(result, isA<PairingSuccess>());
    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.nativeBacked, isTrue);
    expect(session.textureId, 7);
    expect(session.textureSharedHandle, 0xBEEF);
    expect(session.textureRegistered, isFalse);
  });

  test('FFI 网关：原生认证失败映射为 PAIR_CODE_INVALID', () async {
    final FakeDesktopNative fake = FakeDesktopNative()..errorCode = nycdeskErrAuth;
    final FfiPairingGateway gateway =
        FfiPairingGateway(
        native: fake,
        textureRegistrar: const NoopNativeTextureRegistrar(),
        pollInterval: const Duration(milliseconds: 1));

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    final PairingResult result = await future;

    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, ProtocolErrorCode.pairCodeInvalid.wire);
    expect(fake.textureCreates, 0);
  });

  test('FFI 网关：connect 同步失败不再轮询', () async {
    final FakeDesktopNative fake = FakeDesktopNative()..connectResult = nycdeskErrIo;
    final FfiPairingGateway gateway =
        FfiPairingGateway(
        native: fake,
        textureRegistrar: const NoopNativeTextureRegistrar(),
        pollInterval: const Duration(milliseconds: 1));

    final PairingResult result = await gateway.pair(kRequest);

    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, ProtocolErrorCode.networkUnreachable.wire);
    expect(fake.textureCreates, 0);
  });

  test('FFI 网关：超时取消后不创建纹理', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway =
        FfiPairingGateway(
        native: fake,
        textureRegistrar: const NoopNativeTextureRegistrar(),
        pollInterval: const Duration(milliseconds: 5));

    final Future<PairingResult> future = gateway.pair(kRequest);
    await gateway.disconnect();
    fake.running = false;
    final PairingResult result = await future;

    expect(result, isA<PairingCancelled>());
    expect(fake.textureCreates, 0);
    expect(fake.disconnected, isTrue);
    expect(fake.textureReleases, 1);
    expect(fake.inputReleases, 1);
  });

  test('FFI 网关：引擎注册成功后 Texture 用引擎 id', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    final PairingResult result = await future;

    expect(result, isA<PairingSuccess>());
    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.textureId, 99);
    expect(session.textureRegistered, isTrue);
    expect(registrar.registerCalls, 1);
    expect(registrar.lastArgs!['token'], 7);
    expect(registrar.lastArgs!['sharedHandle'], 0xBEEF);
    expect(fake.engineIdSet, 99);
  });

  test('FFI 网关：注册失败回退 token 并保留 PARTIAL', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar()..succeed = false;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    final PairingResult result = await future;

    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.textureId, 7);
    expect(session.textureRegistered, isFalse);
    expect(fake.engineIdSet, 0);
  });

  test('FFI 网关：断开时先注销引擎纹理再释放 native 纹理', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    await future;
    await gateway.disconnect();

    expect(registrar.unregisterCalls, 1);
    expect(registrar.lastEngineId, 99);
    expect(fake.textureReleases, 1);
  });

  test('常驻模式：会话仍在运行时即返回成功', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      handshakeGrace: const Duration(milliseconds: 10),
      persistentSession: true,
    );

    final PairingResult result = await gateway.pair(kRequest);

    expect(result, isA<PairingSuccess>());
    final SessionSummary session = (result as PairingSuccess).session;
    expect(fake.persistentCalls, 1);
    expect(fake.connectCalls, 0);
    expect(fake.running, isTrue);
    expect(session.sessionRunning, isTrue);
    expect(session.persistent, isTrue);
    expect(fake.textureCreates, 1);
  });

  test('常驻模式：宽限期内捕获原生早期错误', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..errorCode = nycdeskErrAuth;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      handshakeGrace: const Duration(milliseconds: 20),
      persistentSession: true,
    );

    final PairingResult result = await gateway.pair(kRequest);

    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, ProtocolErrorCode.pairCodeInvalid.wire);
    expect(fake.textureCreates, 0);
  });

  test('常驻模式：老 DLL 不支持时降级为一轮会话', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..persistentResult = nycdeskErrUnsupported;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      handshakeGrace: const Duration(milliseconds: 10),
      persistentSession: true,
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    final PairingResult result = await future;

    expect(result, isA<PairingSuccess>());
    expect(fake.persistentCalls, 1);
    expect(fake.connectCalls, 1);
    expect((result as PairingSuccess).session.persistent, isTrue);
  });

  test('常驻模式：断开会取消原生会话', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      handshakeGrace: const Duration(milliseconds: 10),
      persistentSession: true,
    );

    await gateway.pair(kRequest);
    await gateway.disconnect();

    expect(fake.disconnected, isTrue);
    expect(fake.running, isFalse);
    expect(fake.textureReleases, 1);
  });

  test('帧就绪通知触发引擎 markFrame（带引擎纹理 id）', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    await future;
    expect(registrar.markFrameCalls, 0);

    fake.emitFrameReady();
    await Future<void>.delayed(Duration.zero);

    expect(registrar.markFrameCalls, 1);
    expect(registrar.lastMarkedId, 99);
  });

  test('断开后不再把帧就绪通知送到引擎', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    await future;
    await gateway.disconnect();

    fake.emitFrameReady();
    await Future<void>.delayed(Duration.zero);

    expect(registrar.markFrameCalls, 0);
  });

  test('模拟帧源入口可用', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    expect(fake.simulateFrame(width: 8, height: 8), nycdeskOk);
    expect(fake.simulateCalls, 1);
  });

  test('FFI 网关：sendInput 原样转发到原生桥', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
    );

    const DesktopInputEvent move = DesktopInputEvent(
      kind: desktopInputMouseMove,
      xNorm: 5000,
      yNorm: 5000,
    );
    const DesktopInputEvent key = DesktopInputEvent(
      kind: desktopInputKey,
      scanCode: 0x1E,
      down: true,
    );
    expect(gateway.sendInput(move), nycdeskOk);
    expect(gateway.sendInput(key), nycdeskOk);

    expect(fake.inputs, <DesktopInputEvent>[move, key]);
  });

  test('MethodChannel markFrame 调用 runner 同名方法', () async {
    final List<MethodCall> calls = <MethodCall>[];
    const MethodChannel channel = MethodChannel('nycdesk/native_texture');
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async {
      calls.add(call);
      return null;
    });
    addTearDown(() {
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
          .setMockMethodCallHandler(channel, null);
    });

    await const MethodChannelNativeTextureRegistrar().markFrame(99);

    expect(calls, hasLength(1));
    expect(calls.single.method, 'markFrame');
    expect(calls.single.arguments, <String, Object>{'engineTextureId': 99});
  });
}
