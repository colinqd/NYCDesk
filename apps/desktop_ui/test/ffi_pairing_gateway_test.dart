import 'dart:async';
import 'dart:io';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_manager_ffi.dart';
import 'package:nycdesk_desktop_ui/src/session/remote_cursor.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/native/ffi_error_map.dart';
import 'package:nycdesk_desktop_ui/native/relative_pointer.dart';
import 'package:nycdesk_desktop_ui/native/texture_registrar.dart';
import 'package:nycdesk_desktop_ui/protocol/gen/errors_gen.dart';
import 'package:nycdesk_desktop_ui/src/pairing/ffi_pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_error_text.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/trust/dev_trust.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';

import 'support/fixtures.dart';

/// 恒通过的假验签器（空 keyring 用例里根本不会被调用，只为满足 TrustOptions 的签名）。
class _AlwaysValidVerifier implements EcdsaVerifier {
  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) => true;
}

/// 不加载 DLL 的假原生桥；只模拟 FFI 返回的标量。
class FakeDesktopNative implements DesktopNative {
  bool running = false;

  /// 光标通道（schema_rev 26）：这个替身没有原生会话，快照恒为 null
  /// —— 会话页于是整段不画本地光标，与本批改前一致。
  /// 文件管理通道（schema_rev 31）：这个替身没有原生实例，所以恒为 null ——
  /// 界面此时把被控端一栏显示成「等待能力层」，而不是一块空白。
  @override
  Stream<FfiFileOpEvent> get fileOpEvents => const Stream<FfiFileOpEvent>.empty();

  @override
  FileManagerChannel? get fileManagerChannel => null;

  @override
  CursorSnapshot? get cursorSnapshot => null;

  @override
  Uint8List? cursorPixels(int length) => null;
  int connectResult = nycdeskOk;
  int errorCode = 0;
  int textureToken = 7;
  int sharedHandle = 0xBEEF;
  int connectCalls = 0;
  int persistentCalls = 0;
  int persistentResult = nycdeskOk;
  int simulateCalls = 0;
  final StreamController<DesktopFrame> _frameReady =
      StreamController<DesktopFrame>.broadcast();
  final StreamController<DesktopFrameFailure> _frameFailed =
      StreamController<DesktopFrameFailure>.broadcast();
  int resizeCalls = 0;
  int? lastResizeWidth;
  int? lastResizeHeight;
  int resizeResult = nycdeskOk;
  FrameStatusSnapshot? status;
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

  /// ---- 会话通道 TLS 的假实现 ----
  /// 默认 true：新 DLL 一定有三个 TLS 导出；设 false 模拟 v1.9 之前的 DLL。
  bool tlsCapable = true;

  /// 期望的 pin；null = 任何 pin 都算匹配。不匹配时按真实 DLL 的行为模拟：
  /// 拨号**返回 OK**（会话线程已起），错误码异步出现在 lastErrorCode 里。
  String? expectedPin;

  int tlsConnectCalls = 0;
  int tlsPersistentCalls = 0;
  final List<String> tlsPins = <String>[];
  int? tlsUnsupportedTimes;

  /// 拨号**同步**返回的错误码（模拟 IO 立刻失败，会话线程根本没起来）。
  int tlsConnectResult = nycdeskOk;

  /// 拨号成功但会话线程**异步**上报的错误码（模拟配对码错：DLL 已经起了线程，
  /// 结论要等 SRP 跑完才出现在 lastErrorCode 里）。
  int? tlsErrorCode;

  /// 拨号后是否让会话继续"在跑"（常驻会话的用例要看这个状态）。
  bool tlsKeepRunning = false;

  int _tlsResult(String pin) {
    if (tlsUnsupportedTimes != null && tlsUnsupportedTimes! > 0) {
      tlsUnsupportedTimes = tlsUnsupportedTimes! - 1;
      return nycdeskErrUnsupported;
    }
    if (tlsConnectResult != nycdeskOk) {
      return tlsConnectResult;
    }
    tlsPins.add(pin);
    // 假实现模拟"一轮会话已经跑完"：running=false 让非常驻路径立刻读到结论，
    // 否则测试要自己去改 running，多 pin 轮换第二次就会卡在轮询里。
    running = tlsKeepRunning;
    if (expectedPin != null && pin != expectedPin) {
      errorCode = nycdeskErrTlsPinMismatch;
      return nycdeskOk;
    }
    errorCode = tlsErrorCode ?? 0;
    return nycdeskOk;
  }

  @override
  bool get supportsSessionTls => tlsCapable;

  @override
  int connectTls({
    required String host,
    required int port,
    required String code,
    String peerSpkiPin = '',
    int messages = 1,
    int timeoutMs = 15000,
  }) {
    tlsConnectCalls++;
    return _tlsResult(peerSpkiPin);
  }

  @override
  int connectPersistentTls({
    required String host,
    required int port,
    required String code,
    String peerSpkiPin = '',
    int timeoutMs = 15000,
  }) {
    tlsPersistentCalls++;
    return _tlsResult(peerSpkiPin);
  }

  @override
  Stream<DesktopFrame> get frameReadyEvents => _frameReady.stream;

  @override
  Stream<DesktopFrameFailure> get frameFailures => _frameFailed.stream;

  @override
  FrameStatusSnapshot? get frameStatus => status;

  void emitFrameReady({int width = 1280, int height = 720}) =>
      _frameReady.add(DesktopFrame(width: width, height: height));

  void emitFrameFailure(DesktopFrameFailure failure) => _frameFailed.add(failure);

  @override
  int simulateFrame({required int width, required int height}) {
    simulateCalls++;
    return nycdeskOk;
  }

  @override
  bool get sessionRunning => running;

  /// v1.13 会话建立信号。null 默认 = "老 DLL 没有这条导出"，既有用例因此仍走
  /// 旧判据（固定宽限期）；新用例显式设置它来验 COL-77。
  bool? established;

  @override
  bool? get sessionEstablished => established;

  /// v1.19 对端指纹。null = 老 DLL 或还没观察到对端证书；用例按需设值。
  String? peerPinValue;

  @override
  String? get peerPin => peerPinValue;

  @override
  int get lastErrorCode => errorCode;

  /// 原生层的具体原因（信令那一跳会用它，例如"服务器证书与配置的 pin 不匹配"）。
  String lastErrorMessage = '';

  @override
  String get lastError => lastErrorMessage;

  /// ---- v1.21 信令（NYCD-178）的假实现 ----
  /// 默认 true：新 DLL 一定有这组导出；设 false 模拟 v1.20 及更早的库。
  bool signalingCapable = true;

  /// [`connectViaSignaling`] 同步返回的错误码（模拟"线程都没起来"，例如参数被拒）。
  int signalingConnectResult = nycdeskOk;

  /// 拨号成功后会话线程**异步**上报的错误码（服务器不可达 / pin 不符 / 码不对 / 未注册 / 超时）。
  int? signalingErrorCode;

  /// 拨号后会话是否继续"在跑"（与 [_tlsResult] 同一条：不跑就等于结论已经出了）。
  bool signalingKeepRunning = false;

  int signalingCalls = 0;
  final List<({String host, int port, String code, String pin})> signalingRequests =
      <({String host, int port, String code, String pin})>[];

  /// 解析完成后 DLL 给出的诊断快照（网关把它抄进会话摘要）。
  SignalingSnapshot? signalingSnapshot;
  String signalingServerValue = '';
  String signalingEndpointValue = '';

  @override
  bool get supportsSignalingConnect => signalingCapable;

  @override
  int connectViaSignaling({
    required String serverHost,
    required int serverPort,
    required String code,
    required String serverSpkiPin,
    int timeoutMs = 15000,
  }) {
    signalingCalls++;
    signalingRequests.add((host: serverHost, port: serverPort, code: code, pin: serverSpkiPin));
    if (signalingConnectResult != nycdeskOk) {
      errorCode = signalingConnectResult;
      return signalingConnectResult;
    }
    running = signalingKeepRunning;
    errorCode = signalingErrorCode ?? 0;
    return nycdeskOk;
  }

  @override
  SignalingSnapshot? get signalingInfo => signalingSnapshot;

  @override
  String get signalingServer => signalingServerValue;

  @override
  String get signalingEndpoint => signalingEndpointValue;

  @override
  int createTexture({required int width, required int height}) {
    textureCreates++;
    return textureToken;
  }

  @override
  int get textureSharedHandle => sharedHandle;

  @override
  int resizeTexture({required int width, required int height}) {
    resizeCalls++;
    lastResizeWidth = width;
    lastResizeHeight = height;
    return resizeResult;
  }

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

  /// 注入统计快照（Q1）：网关 1s 轮询读它。
  InputStatsSnapshot? stats;

  @override
  InputStatsSnapshot? get inputStats => stats;

  /// 锁定态直送：记录每次开关（FfiPairingGateway 只把它包成 transport）。
  bool forwardResult = true;
  final List<bool> forwardCalls = <bool>[];

  @override
  bool forwardRelative(bool enable) {
    forwardCalls.add(enable);
    return forwardResult;
  }

  @override
  int sendInput(DesktopInputEvent event) {
    inputs.add(event);
    return nycdeskOk;
  }

  /// 对端屏表（v1.12）。null = 老 DLL；空 = 单屏/未收到。
  @override
  List<RemoteDisplay>? displays;

  /// 选屏调用记录（网关只转发一次，不发请求）。
  final List<int> selectedDisplays = <int>[];
  int selectResult = nycdeskOk;

  @override
  int selectDisplay(int displayId) {
    if (selectResult != nycdeskOk) {
      return selectResult;
    }
    selectedDisplays.add(displayId);
    return nycdeskOk;
  }

  /// 文本通道的假实现：记录 (text, replaceLen) 供断言用。
  final List<({String text, int replaceLen, int coveredKey})> texts =
      <({String text, int replaceLen, int coveredKey})>[];

  /// 模拟 DLL 的诊断能力：ABI ≥ v1.15 才支持把去重凭据交给被控端。
  @override
  bool supportsTextKeyDedup = true;

  /// 设为非零时模拟队列满（BUSY），用于验证调用方确实重试而不是静默丢弃。
  int textBusyTimes = 0;

  /// 设为 true 模拟老 DLL（无文本通道）。
  bool textUnsupported = false;

  @override
  int sendText(String text, {int replaceLen = 0, int coveredKey = 0}) {
    if (textUnsupported) {
      return nycdeskErrUnsupported;
    }
    if (textBusyTimes > 0) {
      textBusyTimes--;
      return nycdeskErrBusy;
    }
    texts.add((text: text, replaceLen: replaceLen, coveredKey: coveredKey));
    return nycdeskOk;
  }

  /// 生命周期事件（CONNECTED / DISCONNECTED / FAILED）。真 DLL 由原生线程投递，
  /// 这里由用例显式 emit —— 网关只该把它们兑现成 live 状态，不该自己猜。
  final StreamController<DesktopSessionEvent> _sessionEvents =
      StreamController<DesktopSessionEvent>.broadcast();

  @override
  Stream<DesktopSessionEvent> get sessionEvents => _sessionEvents.stream;

  void emitSessionEvent({required bool running, String? message}) =>
      _sessionEvents.add(DesktopSessionEvent(running: running, message: message));

  @override
  void disconnect() {
    disconnected = true;
    running = false;
    // 与 nycdesk_ffi 的契约一致（显式断开清掉上一次失败原因）：谁在断开之后才读
    // lastError 就会拿到空串，逼着调用方在 disconnect 之前把原文抄走。
    lastErrorMessage = '';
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
    lastEngineId = 99 + (registerCalls - 1);
    return lastEngineId;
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

/// 会话通道对端证书的 SPKI pin（64 hex，假值）。
const String kTestSessionPin =
    'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa';

/// 会话生命周期用例的请求。
///
/// 2026-12-01（NYCD-82）起"没有 session_pins"不再等于"走明文"，而是**拒绝**——所以这些
/// 验会话/纹理/输入的用例统一带上一条 pin，走真实的 TLS 拨号路径。明文只剩显式开关
/// （`allowInsecurePlaintext`），由下面三条专门的身份策略用例钉住。
const PairingRequest kRequest = PairingRequest(
  host: '127.0.0.1',
  port: 3389,
  code: '123456',
  sessionPins: <String>[kTestSessionPin],
);

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  test('FFI 网关的锁定通道：start/stop 落到 native.forwardRelative', () {
    final FakeDesktopNative native = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(native: native);
    final RelativePointerTransport? transport = gateway.relativePointer;
    expect(transport, isNotNull, reason: '生产网关必须给出锁定通道，否则会话页隐藏锁定入口');
    expect(transport!.start(), isTrue);
    transport.stop();
    expect(native.forwardCalls, <bool>[true, false]);
  });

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
    // v1.10：证书身份失败必须映射成可区分的 wire 值，而不是落到 INTERNAL/NETWORK。
    expect(wireForFfiError(nycdeskErrTlsPinMismatch), kTlsPinMismatchWire);
    expect(kTlsPinMismatchWire, 'TLS_PIN_MISMATCH');
    // v1.24：中继拒票自成一码，且**不能**并进「网络不好」—— 用户的下一步不同
    // （换票/重连一次拿新票，而"检查网络"对死票毫无用处）。
    expect(wireForFfiError(nycdeskErrRelayRejected), ProtocolErrorCode.relayRejected.wire);
    expect(wireForFfiError(nycdeskErrRelayRejected), isNot(ProtocolErrorCode.networkUnreachable.wire));
    expect(wireForFfiError(nycdeskErrRelayRejected), isNot(ProtocolErrorCode.internal.wire));
  });

  test('证书不匹配的用户文案先给结论「服务器身份变了」，再点名证书与下一步', () {
    final String message = pairingErrorMessage(kTlsPinMismatchWire);
    // 2026-12-08：用户要先知道"对面不是上次那台"，而不是去查网络。
    expect(message, contains('服务器身份变了'));
    expect(message, contains('证书'));
    expect(message, contains('高级'));
    expect(message, isNot(contains('未知错误')));
  });

  // 会话通道 TLS：pin 来自端点配置，必须真的进到拨号那一跳，而且摘要如实反映传输方式。
  test('会话通道 TLS：pin 命中即加密，摘要写明身份来源与所用 pin', () async {
    const String pin = 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa';
    final FakeDesktopNative fake = FakeDesktopNative()..expectedPin = pin;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(
        const PairingRequest(host: '127.0.0.1', port: 3389, code: '123456',
            sessionPins: <String>[pin], sessionPinSourceLabel: '本地配置'));
    fake.running = false;
    final PairingResult result = await future;

    expect(fake.tlsConnectCalls, 1);
    expect(fake.connectCalls, 0, reason: '有 pin 就绝不能再走明文入口');
    expect(fake.tlsPins, <String>[pin]);
    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.transport, SessionTransport.tls);
    expect(session.pinUsed, pin);
    expect(session.pinSourceLabel, '本地配置');
    expect(session.transportLabel, contains('TLS 1.3'));
  });

  test('会话通道 TLS：错 pin 被拒，错误可区分且不留下"已加密"的假象', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..expectedPin = 'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb';
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(
        const PairingRequest(host: '127.0.0.1', port: 3389, code: '123456',
            sessionPins: <String>['cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc']));
    fake.running = false;
    final PairingResult result = await future;

    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, kTlsPinMismatchWire);
    expect(fake.textureCreates, 0);
  });

  test('会话通道 TLS：多 pin 轮换时逐条试，命中的那条被记住', () async {
    const String oldPin = '1111111111111111111111111111111111111111111111111111111111111111';
    const String newPin = '2222222222222222222222222222222222222222222222222222222222222222';
    final FakeDesktopNative fake = FakeDesktopNative()..expectedPin = newPin;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(
        const PairingRequest(host: '127.0.0.1', port: 3389, code: '123456',
            sessionPins: <String>[oldPin, newPin]));
    fake.running = false;
    final PairingResult result = await future;

    expect(fake.tlsPins, <String>[oldPin, newPin]);
    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.pinUsed, newPin);
  });

  // COL-78：本机构建没有内置验签公钥（builtinKeySet 为空），devtrust 是唯一能给出
  // session_pins 的来源。这条把"信任取值 → 拨号那一跳"连起来验：取到 devtrust 的
  // 身份后必须走 TLS，而不是降级明文。
  test('COL-78：空 keyring 下 devtrust 的 session_pins 真的进到 TLS 拨号', () async {
    final Directory dir = tempDirForTest('nycd-col78-');
    final ResolvedTrust trust = resolveTrust(
      DateTime.now(),
      TrustOptions(
        manifestPath: '${dir.path}${Platform.pathSeparator}endpoint.json',
        storePath: '${dir.path}${Platform.pathSeparator}last-good.json',
        keys: ManifestKeySet(<ManifestKey>[]),
        // 空 keyring 下验签器根本不会被调用；给一个"恒通过"的假实现也不改变结论。
        verifier: _AlwaysValidVerifier(),
        devTrust: true,
        devDocument: kDevDocument,
      ),
    );
    expect(trust.source, TrustSource.devTrust);

    final FakeDesktopNative fake = FakeDesktopNative()..expectedPin = trust.sessionPins.first;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(PairingRequest(
      host: '127.0.0.1',
      port: 3389,
      code: '123456',
      sessionPins: trust.sessionPins,
      sessionPinSourceLabel: trust.source.label,
    ));
    fake.running = false;
    final PairingResult result = await future;

    expect(fake.tlsConnectCalls, 1);
    expect(fake.connectCalls, 0, reason: '有 devtrust 的 session_pins 就不该退回明文');
    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.transport, SessionTransport.tls);
    expect(session.pinSourceLabel, contains('开发信任值'));
  });

  test('会话通道 TLS：老 DLL 缺导出 → 拒绝（不再静默退回明文）', () async {
    final FakeDesktopNative fake = FakeDesktopNative()..tlsCapable = false;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final PairingResult result = await gateway.pair(kRequest);

    // 连一次都不许拨：没有 TLS 就没有身份校验，而"没身份"不能自己变成"那就明文吧"。
    expect(fake.tlsConnectCalls, 0);
    expect(fake.connectCalls, 0);
    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, kSessionTlsUnsupportedWire);
    expect(pairingErrorMessage(result.wire), contains('不会退回明文'));
  });

  test('会话通道：没有 session_pins 也没有配对码 → 拒绝，文案点名缺 pin/证书', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final PairingResult result =
        await gateway.pair(const PairingRequest(host: '127.0.0.1', port: 3389, code: ''));

    expect(fake.tlsConnectCalls, 0);
    expect(fake.connectCalls, 0, reason: '两头都空时绝不能再走明文入口');
    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, kSessionPinMissingWire);
    final String message = pairingErrorMessage(result.wire);
    expect(message, contains('pin'));
    expect(message, contains('无法建立 TLS'));
    expect(message, contains('不会退回明文'));
  });

  // v1.19（方案 §P1）：空 pin 不再等于拒绝，也不再等于明文——身份交给配对码（SRP-6a），
  // 对端指纹由 `nycdesk_peer_pin` 交出。这条用例钉住"产品路径真的用了吗"。
  test('会话通道：空 pin + 配对码 → 走 TLS 拨号，摘要写明配对码认证并交出对端指纹', () async {
    const String observed = 'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb';
    final FakeDesktopNative fake = FakeDesktopNative()..peerPinValue = observed;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(const PairingRequest(
        host: '127.0.0.1', port: 3389, code: '123456', sessionPinSourceLabel: '配对码认证（首次）'));
    fake.running = false;
    final PairingResult result = await future;

    expect(fake.tlsConnectCalls, 1, reason: '空 pin 也必须走 TLS 入口，绝不能退回明文');
    expect(fake.connectCalls, 0);
    expect(fake.tlsPins, <String>[''], reason: '空 pin 要原样交给 native（那是"不钉身份"的写法）');
    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.transport, SessionTransport.tlsUnpinned);
    expect(session.peerPin, observed);
    expect(session.transportLabel, contains('配对码认证'));
    expect(session.transportLabel, isNot(contains('pin 已校验')));
  });

  test('会话通道：空 pin 拨通了却拿不到 peer_pin → 立刻断开并报错（钩子不在就不许当没身份）', () async {
    // 这就是"把钩子拔掉"的形态：老 DLL / 没观测到证书。加密但没有身份判据的会话
    // 比明文更危险，因为它看起来是安全的 —— 必须红，不许静默继续。
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future =
        gateway.pair(const PairingRequest(host: '127.0.0.1', port: 3389, code: '123456'));
    fake.running = false;
    final PairingResult result = await future;

    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, kSessionPeerPinMissingWire);
    expect(fake.disconnected, isTrue, reason: '拿不到身份就必须断开，不留一条无身份的加密会话');
    expect(pairingErrorMessage(result.wire), contains('拿不到对端证书指纹'));
  });

  test('会话通道：错 pin 失败时把对端实际指纹带出来（身份变化对话框靠它）', () async {
    const String observed = 'cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc';
    final FakeDesktopNative fake = FakeDesktopNative()..peerPinValue = observed;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    fake.tlsErrorCode = nycdeskErrTlsPinMismatch;
    final Future<PairingResult> future = gateway.pair(const PairingRequest(
        host: '127.0.0.1', port: 3389, code: '123456', sessionPins: <String>[kTestSessionPin]));
    fake.running = false;
    final PairingResult result = await future;

    expect((result as PairingFailure).wire, kTlsPinMismatchWire);
    expect(result.peerPin, observed);
  });

  test('会话通道 TLS：原生失败明细透传给 PairingFailure（disconnect 前抄走）', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..tlsErrorCode = nycdeskErrAuth
      ..lastErrorMessage = '会话握手失败：配对码不对';
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    final PairingResult result = await future;

    expect(result, isA<PairingFailure>());
    final PairingFailure failure = result as PairingFailure;
    expect(failure.wire, wireForFfiError(nycdeskErrAuth));
    expect(failure.detail, '会话握手失败：配对码不对');
  });

  test('会话通道 TLS：同步失败也带原生明细', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..tlsConnectResult = nycdeskErrBusy
      ..lastErrorMessage = '会话线程已在运行';
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
    );

    final PairingResult result = await gateway.pair(kRequest);

    expect(result, isA<PairingFailure>());
    final PairingFailure failure = result as PairingFailure;
    expect(failure.wire, wireForFfiError(nycdeskErrBusy));
    expect(failure.detail, '会话线程已在运行');
  });

  test('会话通道：显式 allowInsecurePlaintext 时才走明文，并带上原因', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      allowInsecurePlaintext: true,
    );

    // 明文只剩"既没 pin 也没码"这一格：v1.19 之后"没 pin 但有码"必须走 TLS + SRP。
    final Future<PairingResult> future = gateway.pair(
        const PairingRequest(host: '127.0.0.1', port: 3389, code: ''));
    fake.running = false;
    final PairingResult result = await future;

    expect(fake.tlsConnectCalls, 0);
    expect(fake.connectCalls, 1, reason: '显式开关打开才允许明文');
    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.transport, SessionTransport.plaintext);
    expect(session.plaintextReason, contains('session_pins'));
    expect(session.transportLabel, contains('明文'));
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

    expect(fake.tlsConnectCalls, 1);
    expect(fake.connectCalls, 0, reason: '有 pin 就必须走 TLS 拨号');
    expect(fake.textureCreates, 1);
    expect(result, isA<PairingSuccess>());
    final SessionSummary session = (result as PairingSuccess).session;
    expect(session.nativeBacked, isTrue);
    expect(session.textureId, 7);
    expect(session.textureSharedHandle, 0xBEEF);
    expect(session.textureRegistered, isFalse);
  });

  // Q1：注入统计必须真的被网关**消费**并冒到 live 状态（不是「加了个字段就算通」）。
  // 用真实小间隔而不是 testWidgets：pair 的异步链依赖真实 Timer，widget 假时钟会把它冻住。
  test('FFI 网关：注入统计轮询进入 live 状态（Q1）', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
      statsPollInterval: const Duration(milliseconds: 1),
    );
    addTearDown(gateway.disconnect);

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    final PairingResult result = await future;
    expect(result, isA<PairingSuccess>());
    expect(registrar.registerCalls, 1, reason: '前提：引擎纹理注册成功，轮询才会启动');

    // 被控端推来「拒收 3 条、投递失败 1 条」。
    fake.stats = const InputStatsSnapshot(
        rejected: 3, deliveryErrors: 1, rttMs: 7);
    await Future<void>.delayed(const Duration(milliseconds: 30));

    expect(gateway.liveState.value.inputRejected, 3);
    expect(gateway.liveState.value.inputDeliveryErrors, 1);
    expect(gateway.liveState.value.inputRttMs, 7,
        reason: 'Q2：rtt_ms 也要真的搬到 live 状态，界面才有数字可显示');
  });

  // v1.12：屏表必须真的被网关消费（而不是「加了个字段就算通」），并且选屏真的下发到原生。
  test('FFI 网关：屏表轮询进入 live 状态，选屏下发到原生', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
      statsPollInterval: const Duration(milliseconds: 1),
    );
    addTearDown(gateway.disconnect);

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    expect(await future, isA<PairingSuccess>());
    expect(registrar.registerCalls, 1, reason: '前提：注册成功，轮询才会启动');

    // 被控端在 START 里回报了一块主屏 + 一块 125% 的副屏。
    fake.displays = const <RemoteDisplay>[
      RemoteDisplay(id: 1, x: 0, y: 0, width: 1920, height: 1080, scale: 1.0),
      RemoteDisplay(id: 2, x: 1920, y: 0, width: 2560, height: 1440, scale: 1.25),
    ];
    await Future<void>.delayed(const Duration(milliseconds: 30));
    expect(gateway.liveState.value.displays.length, 2);
    expect(gateway.liveState.value.selectedDisplayId, 0);

    expect(gateway.selectDisplay(2), nycdeskOk);
    expect(fake.selectedDisplays, <int>[2]);
    expect(gateway.liveState.value.selectedDisplayId, 2,
        reason: '选中态要立刻反映到界面（采集切换失败会被控端回 CAPTURE_FAILED）');

    // 副屏不在了（拔屏/换了被控端）：选择必须回到主屏，而不是继续发一个不存在的 id。
    fake.displays = const <RemoteDisplay>[
      RemoteDisplay(id: 1, x: 0, y: 0, width: 1920, height: 1080, scale: 1.0),
    ];
    await Future<void>.delayed(const Duration(milliseconds: 30));
    expect(gateway.liveState.value.displays.length, 1);
    expect(gateway.liveState.value.selectedDisplayId, 0);
  });

  // 重建纹理不能清掉「当前在看哪块屏」。
  //
  // 用户路径：多屏主机上选 B 屏（输入目标），远端随后换了一次分辨率（窗口缩放/切屏）
  // → 网关按真实帧尺寸 unregister/resize/register 重建纹理。旧实现用
  // `_live.value = SessionLiveState(...)` **整体替换**，屏表与选中屏一起被清回默认值，
  // 于是界面回到主屏、输入也悄悄发到主屏：「看 A 屏点 B 屏」。
  test('FFI 网关：按真实帧尺寸重建纹理后，屏表与选中屏保持不变', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
      statsPollInterval: const Duration(milliseconds: 1),
    );
    addTearDown(gateway.disconnect);

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    expect(await future, isA<PairingSuccess>());

    fake.displays = const <RemoteDisplay>[
      RemoteDisplay(id: 1, x: 0, y: 0, width: 1920, height: 1080, scale: 1.0),
      RemoteDisplay(id: 2, x: 1920, y: 0, width: 2560, height: 1440, scale: 1.25),
    ];
    await Future<void>.delayed(const Duration(milliseconds: 30));
    expect(gateway.selectDisplay(2), nycdeskOk);
    expect(gateway.liveState.value.selectedDisplayId, 2);

    // 远端换分辨率：FRAME_READY 带新尺寸 → 重建纹理（register 第二次）。
    fake.emitFrameReady(width: 2560, height: 1440);
    for (int i = 0; i < 50 && registrar.registerCalls < 2; ++i) {
      await Future<void>.delayed(const Duration(milliseconds: 5));
    }
    expect(registrar.registerCalls, greaterThanOrEqualTo(2),
        reason: '前提：真实走了「注销 + 改尺寸 + 重新注册」这条路径');
    expect(gateway.liveState.value.selectedDisplayId, 2,
        reason: '重建纹理后选中屏必须还是 B 屏（否则输入落到主屏）');
    expect(gateway.liveState.value.displays.length, 2,
        reason: '屏表不能被重建纹理清空（清空 = 界面不给选屏入口）');
  });

  // 生命周期事件必须兑现到 live 状态：远端断开/握手失败，界面不能继续写「会话进行中」。
  //
  // 摘要里的 sessionRunning 是**配对那一刻**的快照：远端掉了以后它还是 true，
  // 状态条照样写「会话进行中」，输入也继续往一个已经关掉的通道里发。
  test('FFI 网关：CONNECTED/DISCONNECTED/FAILED 兑现到 live 状态', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: FakeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      statsPollInterval: const Duration(milliseconds: 1),
    );
    addTearDown(gateway.disconnect);

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    expect(await future, isA<PairingSuccess>());
    await Future<void>.delayed(Duration.zero);

    // 远端断开：live 必须立刻变成「不在跑」。
    fake.emitSessionEvent(running: false);
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(gateway.liveState.value.sessionRunning, isFalse,
        reason: '断开事件必须覆盖配对时的快照，否则界面永远写「会话进行中」');

    // 握手失败：文案也要到（用户在界面上要看到原因，而不是只有「已结束」）。
    fake.emitSessionEvent(running: false, message: '配对认证失败');
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(gateway.liveState.value.sessionError, '配对认证失败');

    // 重连成功：文案必须清掉，不能把上一轮的失败一直挂在界面上。
    fake.emitSessionEvent(running: true);
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(gateway.liveState.value.sessionRunning, isTrue);
    expect(gateway.liveState.value.sessionError, isNull);
  });

  // NYCD-451 high：原生失败序列是 FAILED（带原因）→ DISCONNECTED（message=null）。
  // DISCONNECTED 只是会话线程结束，不能把失败原因洗掉；否则控制器会当成普通断线
  // 自动重连，TLS_PIN_MISMATCH/AUTH_FAILED 会被无限重试。
  test('FFI 网关：FAILED 后紧跟 DISCONNECTED，失败原因保留到成功连接/用户断开', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: FakeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      statsPollInterval: const Duration(milliseconds: 1),
    );
    addTearDown(gateway.disconnect);

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    expect(await future, isA<PairingSuccess>());
    await Future<void>.delayed(Duration.zero);

    fake.emitSessionEvent(running: false, message: 'TLS_PIN_MISMATCH：服务器证书与 pin 不匹配');
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(gateway.liveState.value.sessionError, contains('TLS_PIN_MISMATCH'));

    fake.emitSessionEvent(running: false);
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(gateway.liveState.value.sessionRunning, isFalse);
    expect(gateway.liveState.value.sessionError, contains('TLS_PIN_MISMATCH'),
        reason: 'DISCONNECTED 不能把 FAILED 的原因洗掉');

    fake.emitSessionEvent(running: true);
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(gateway.liveState.value.sessionError, isNull, reason: '成功连接才清失败原因');

    fake.emitSessionEvent(running: false, message: 'AUTH_FAILED：配对认证失败');
    await Future<void>.delayed(const Duration(milliseconds: 10));
    await gateway.disconnect();
    expect(gateway.liveState.value.sessionError, isNull, reason: '用户主动断开才清失败原因');
  });

  // NYCD-451 high 的端到端判据：真实 FFI 网关 + 控制器，FAILED→DISCONNECTED 不进自动重连。
  test('FFI 网关 + 控制器：FAILED→DISCONNECTED 不进入自动重连', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..established = true
      ..tlsKeepRunning = true
      ..peerPinValue = 'observed-pin';
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: FakeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      statsPollInterval: const Duration(milliseconds: 1),
    );
    addTearDown(gateway.disconnect);
    final PairingController controller = PairingController(
      gateway: gateway,
      host: '127.0.0.1',
      port: '3389',
      code: '123456',
      timeout: const Duration(milliseconds: 50),
      retryBackoff: const <Duration>[Duration(milliseconds: 10)],
    );
    addTearDown(controller.dispose);

    await controller.submit();
    expect(controller.phase, PairingPhase.connected);
    expect(controller.reconnecting, isFalse);

    fake.emitSessionEvent(running: false, message: 'TLS_PIN_MISMATCH：服务器证书与 pin 不匹配');
    await Future<void>.delayed(const Duration(milliseconds: 10));
    fake.emitSessionEvent(running: false);
    await Future<void>.delayed(const Duration(milliseconds: 10));

    expect(controller.reconnecting, isFalse,
        reason: '认证类失败不许被 DISCONNECTED 洗成自动重连');
    expect(controller.reconnectError, isNull);
    expect(gateway.liveState.value.sessionError, contains('TLS_PIN_MISMATCH'));
    await Future<void>.delayed(const Duration(milliseconds: 50));
    expect(controller.reconnecting, isFalse);
  });

  // NYCD-451 R2 medium：真实 FFI 先发 CONNECTED 再返回 PairingSuccess；重连成功必须
  // 把新摘要（新 textureId）装上，否则旧纹理已 unregister，首帧前会黑屏。
  test('FFI 网关 + 控制器：重连成功后 controller.session 换成新摘要（textureId 新值）', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..established = true
      ..tlsKeepRunning = true
      ..peerPinValue = 'observed-pin';
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
      statsPollInterval: const Duration(milliseconds: 1),
    );
    addTearDown(gateway.disconnect);
    final PairingController controller = PairingController(
      gateway: gateway,
      host: '127.0.0.1',
      port: '3389',
      code: '123456',
      timeout: const Duration(milliseconds: 50),
      retryBackoff: const <Duration>[Duration(milliseconds: 10)],
    );
    addTearDown(controller.dispose);

    await controller.submit();
    expect(controller.phase, PairingPhase.connected);
    expect(controller.session?.textureId, 99, reason: '前置：首次连接注册的引擎纹理');

    fake.emitSessionEvent(running: false);
    await Future<void>.delayed(const Duration(milliseconds: 20));
    for (int i = 0; i < 200 && controller.reconnecting; ++i) {
      await Future<void>.delayed(const Duration(milliseconds: 5));
    }
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(controller.reconnecting, isFalse);
    expect(controller.phase, PairingPhase.connected);
    expect(controller.session?.textureId, 100,
        reason: '重连成功必须装上新的 SessionSummary（旧 textureId 99 已 unregister）');
    expect(registrar.registerCalls, 2);
  });

  test('FFI 网关：老 DLL 没有屏表导出时不给数据、也不假装成功', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FakeTextureRegistrar registrar = FakeTextureRegistrar();
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: registrar,
      pollInterval: const Duration(milliseconds: 1),
      statsPollInterval: const Duration(milliseconds: 1),
    );
    addTearDown(gateway.disconnect);

    final Future<PairingResult> future = gateway.pair(kRequest);
    fake.running = false;
    expect(await future, isA<PairingSuccess>());
    // displays 保持 null（老 DLL 没有这条导出）→ 界面拿不到屏表 → 不给选屏入口。
    fake.selectResult = nycdeskErrUnsupported;
    await Future<void>.delayed(const Duration(milliseconds: 20));
    expect(gateway.liveState.value.displays, isEmpty);
    expect(gateway.selectDisplay(2), nycdeskErrUnsupported);
    expect(gateway.liveState.value.selectedDisplayId, 0,
        reason: '下发失败时界面不能显示成「已经切过去了」');
  });

  test('FFI 网关：原生认证失败映射为 PAIR_CODE_INVALID', () async {
    final FakeDesktopNative fake = FakeDesktopNative()..tlsErrorCode = nycdeskErrAuth;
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
    final FakeDesktopNative fake = FakeDesktopNative()..tlsConnectResult = nycdeskErrIo;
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
    final FakeDesktopNative fake = FakeDesktopNative()..tlsKeepRunning = true;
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
    expect(fake.tlsPersistentCalls, 1);
    expect(fake.persistentCalls, 0, reason: '有 pin 就必须走 TLS 常驻拨号');
    expect(fake.connectCalls, 0);
    expect(fake.running, isTrue);
    expect(session.sessionRunning, isTrue);
    expect(session.persistent, isTrue);
    expect(fake.textureCreates, 1);
  });

  // COL-77：握手结果驱动连接判定。
  test('COL-77：握手失败（配对码错/超时）不再显示已连接，状态机拿到原因与错误码', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..running = true
      ..established = false;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      handshakeTimeout: const Duration(milliseconds: 200),
      persistentSession: true,
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    // 模拟真实时序：拨号已返回、会话线程在跑，SRP 几拍之后才失败。
    await Future<void>.delayed(const Duration(milliseconds: 20));
    fake.errorCode = nycdeskErrAuth;
    final PairingResult result = await future;

    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, ProtocolErrorCode.pairCodeInvalid.wire);
    expect(fake.textureCreates, 0, reason: '握手失败绝不能建纹理/进入会话页');
  });

  test('COL-77：会话建立信号为真才算连上（不等宽限期结束）', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..running = true
      ..established = false;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      handshakeTimeout: const Duration(seconds: 5),
      // 宽限期远大于本次耗时：成功路径必须由 establish 信号给出，而不是宽限期。
      handshakeGrace: const Duration(seconds: 30),
      persistentSession: true,
    );

    final Future<PairingResult> future = gateway.pair(kRequest);
    await Future<void>.delayed(const Duration(milliseconds: 20));
    fake.established = true;
    final PairingResult result = await future;

    expect(result, isA<PairingSuccess>());
    expect(fake.textureCreates, 1);
  });

  test('COL-77：握手期内既没连上也没失败 → 明确超时并收掉会话线程', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..running = true
      ..established = false;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      handshakeTimeout: const Duration(milliseconds: 40),
      persistentSession: true,
    );

    final PairingResult result = await gateway.pair(kRequest);

    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, ProtocolErrorCode.timeout.wire);
    expect(fake.disconnected, isTrue, reason: '超时后必须收掉会话线程，不能留下一个在跑的句柄');
    expect(fake.textureCreates, 0);
  });

  test('常驻模式：宽限期内捕获原生早期错误', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..tlsErrorCode = nycdeskErrAuth;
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

  test('常驻模式：DLL 不支持常驻 TLS -> 明确失败（不退回一轮、也不退回明文）', () async {
    final FakeDesktopNative fake = FakeDesktopNative()..tlsUnsupportedTimes = 1;
    final FfiPairingGateway gateway = FfiPairingGateway(
      native: fake,
      textureRegistrar: const NoopNativeTextureRegistrar(),
      pollInterval: const Duration(milliseconds: 1),
      handshakeGrace: const Duration(milliseconds: 10),
      persistentSession: true,
    );

    final PairingResult result = await gateway.pair(kRequest);

    // 明文路径有"常驻不支持就退回一轮"的兼容分支；TLS 路径刻意没有：退回一轮意味着
    // 这次会话的加密/身份口径与用户以为的不同，而"少一层保护"不该是自动发生的事。
    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, ProtocolErrorCode.capabilityUnsupported.wire);
    expect(fake.tlsPersistentCalls, 1);
    expect(fake.tlsConnectCalls, 0);
    expect(fake.connectCalls, 0);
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

  group('0.2/0.3 帧尺寸成为单一事实源', () {
    Future<FfiPairingGateway> paired(FakeDesktopNative fake, FakeTextureRegistrar registrar) async {
      final FfiPairingGateway gateway = FfiPairingGateway(
        native: fake,
        textureRegistrar: registrar,
        pollInterval: const Duration(milliseconds: 1),
      );
      final Future<PairingResult> future = gateway.pair(kRequest);
      fake.running = false;
      await future;
      return gateway;
    }

    test('首帧尺寸与纹理不同 → 重建纹理并重新注册引擎纹理', () async {
      final FakeDesktopNative fake = FakeDesktopNative();
      final FakeTextureRegistrar registrar = FakeTextureRegistrar();
      final FfiPairingGateway gateway = await paired(fake, registrar);
      expect(fake.resizeCalls, 0);

      fake.emitFrameReady(width: 1920, height: 1080);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);

      expect(fake.resizeCalls, 1);
      expect(fake.lastResizeWidth, 1920);
      expect(fake.lastResizeHeight, 1080);
      // 先注销旧引擎纹理，再按新尺寸重新注册：旧句柄在 resize 时已被 DLL 关掉。
      expect(registrar.unregisterCalls, 1);
      expect(registrar.registerCalls, 2);
      expect(registrar.lastArgs!['width'], 1920);
      expect(registrar.lastArgs!['height'], 1080);
      // 引擎 id 变了 → 会话页必须用新 id 画纹理，否则挂在一个已注销的纹理上。
      expect(gateway.liveState.value.textureId, 100);
      expect(gateway.liveState.value.remoteWidth, 1920);
      expect(gateway.liveState.value.remoteHeight, 1080);
      expect(fake.engineIdSet, 100);
    });

    test('尺寸不变的后续帧不再重建（避免每帧一次 unregister/register）', () async {
      final FakeDesktopNative fake = FakeDesktopNative();
      final FakeTextureRegistrar registrar = FakeTextureRegistrar();
      final FfiPairingGateway gateway = await paired(fake, registrar);

      fake.emitFrameReady(width: 1920, height: 1080);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);
      fake.emitFrameReady(width: 1920, height: 1080);
      await Future<void>.delayed(Duration.zero);

      expect(fake.resizeCalls, 1);
      expect(gateway.liveState.value.remoteWidth, 1920);
    });

    test('每帧仍让引擎重绘当前纹理（重建后用的是新引擎 id）', () async {
      final FakeDesktopNative fake = FakeDesktopNative();
      final FakeTextureRegistrar registrar = FakeTextureRegistrar();
      final FfiPairingGateway gateway = await paired(fake, registrar);

      fake.emitFrameReady(width: 1680, height: 1050);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);
      fake.emitFrameReady(width: 1680, height: 1050);
      await Future<void>.delayed(Duration.zero);

      expect(registrar.markFrameCalls, 2);
      expect(registrar.lastMarkedId, 100);
      expect(gateway.liveState.value.remoteHeight, 1050);
    });

    test('纹理重建失败时把原因放进实时状态（不是静默黑屏）', () async {
      final FakeDesktopNative fake = FakeDesktopNative()..resizeResult = nycdeskErrInternal;
      final FakeTextureRegistrar registrar = FakeTextureRegistrar();
      final FfiPairingGateway gateway = await paired(fake, registrar);

      fake.emitFrameReady(width: 1920, height: 1080);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);

      expect(gateway.liveState.value.frameError, contains('纹理重建失败'));
      expect(registrar.registerCalls, 1); // 没重建成功就不该再注册
    });

    test('帧级失败进入实时状态，成功帧后自动清除', () async {
      final FakeDesktopNative fake = FakeDesktopNative();
      final FakeTextureRegistrar registrar = FakeTextureRegistrar();
      final FfiPairingGateway gateway = await paired(fake, registrar);

      fake.emitFrameFailure(const DesktopFrameFailure(
        reason: nycdeskFrameReasonDeviceLost,
        frameWidth: 1920,
        frameHeight: 1080,
      ));
      await Future<void>.delayed(Duration.zero);
      expect(gateway.liveState.value.frameError, contains('显卡设备已丢失'));

      fake.emitFrameReady(width: 1920, height: 1080);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);
      expect(gateway.liveState.value.frameError, isNull);
    });

    test('断开后不再按帧重建纹理', () async {
      final FakeDesktopNative fake = FakeDesktopNative();
      final FakeTextureRegistrar registrar = FakeTextureRegistrar();
      final FfiPairingGateway gateway = await paired(fake, registrar);
      await gateway.disconnect();

      fake.emitFrameReady(width: 1920, height: 1080);
      await Future<void>.delayed(Duration.zero);

      expect(fake.resizeCalls, 0);
      expect(gateway.liveState.value.remoteWidth, isNull);
    });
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

  test('会话 pin 留空也走 TLS：空串原样交给 native（v1.19 §P1）', () {
    final FakeDesktopNative fake = FakeDesktopNative();
    // 不给 peerSpkiPin：接口的默认值就是空串。空串**不是**"退回明文"，native 会按
    // "不钉身份、由配对码认证"处理；这条断言钉的是"桌面壳不替用户编一个 pin"。
    expect(fake.connectTls(host: '127.0.0.1', port: 8443, code: '123456'), nycdeskOk);
    expect(fake.tlsPins.single, '');
    expect(fake.connectPersistentTls(host: '127.0.0.1', port: 8443, code: '123456'), nycdeskOk);
    expect(fake.tlsPins.last, '');
  });

  test('对端指纹入口：有值时原样给出，没有时是 null（不许编）', () {
    final FakeDesktopNative fake = FakeDesktopNative();
    expect(fake.peerPin, isNull);
    fake.peerPinValue = 'a' * 64;
    expect(fake.peerPin, 'a' * 64);
  });

  // ---- 经信令服务器连接（v1.21，NYCD-178）----
  //
  // 五种失败态必须能分开：把它们折叠成一句"连接失败"，用户就不知道下一步是改 pin、
  // 要新码、还是等服务器起来。这里钉的是**网关给出的 wire 码 + 具体原因**，
  // 文案表在 pairing_error_text.dart。

  SignalingPairingRequest signalingRequest() => const SignalingPairingRequest(
        serverHost: '100.27.204.28',
        serverPort: 8443,
        code: 'A1B2C3D4',
        serverPin: 'b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f',
      );

  test('信令：服务器地址、码、服务器 pin 原样交给 native，成功后有诊断快照', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..running = true
      ..established = true
      ..signalingSnapshot = const SignalingSnapshot(
        used: true,
        serverPinVerified: true,
        lookupMs: 42,
        channel: SignalChannelCode.direct,
        candidates: 1,
        candidatesDialable: 1,
        sessionPinFromLookup: true,
      )
      ..signalingServerValue = '100.27.204.28:8443'
      ..signalingEndpointValue = '192.168.110.228:7812'
      ..peerPinValue = 'c' * 64;
    final FfiPairingGateway gateway = FfiPairingGateway(native: fake);

    final PairingResult result = await gateway.pairViaSignaling(signalingRequest());

    expect(result, isA<PairingSuccess>());
    expect(fake.signalingRequests.single.host, '100.27.204.28');
    expect(fake.signalingRequests.single.port, 8443);
    expect(fake.signalingRequests.single.code, 'A1B2C3D4');
    expect(fake.signalingRequests.single.pin, signalingRequest().serverPin);
    final SessionSummary summary = (result as PairingSuccess).session;
    // 会话身份来自 lookup：摘要必须说"服务端已校验"，而不是笼统的 TLS。
    expect(summary.transport, SessionTransport.tls);
    expect(summary.pinSourceLabel, contains('lookup'));
    final SignalingInfo? info = summary.signaling;
    expect(info, isNotNull);
    expect(info!.server, '100.27.204.28:8443');
    expect(info.endpoint, '192.168.110.228:7812');
    expect(info.serverPinVerified, isTrue);
    expect(info.lookupMs, 42);
    expect(info.channel, SignalChannelCode.direct);
    // 摘要里的对端是**被控端**（不是服务器）：详情那一行说的是"这次连到了谁"。
    expect(summary.host, '192.168.110.228');
    expect(summary.port, 7812);
  });

  test('信令：服务器不可达 → IO/NETWORK_UNREACHABLE，原因照抄原生层', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..signalingConnectResult = nycdeskErrIo
      ..lastErrorMessage = '连不上信令服务器：地址或端口不对，或服务器没在运行';
    final FfiPairingGateway gateway = FfiPairingGateway(native: fake);
    final PairingResult result = await gateway.pairViaSignaling(signalingRequest());
    expect(result, isA<PairingFailure>());
    final PairingFailure failure = result as PairingFailure;
    expect(failure.wire, ProtocolErrorCode.networkUnreachable.wire);
    expect(failure.detail, contains('连不上信令服务器'));
    expect(fake.textureCreates, 0, reason: '没连上就绝不建纹理');
  });

  test('信令：服务端 pin 不匹配 → TLS_PIN_MISMATCH，不被重试洗成超时', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..signalingErrorCode = nycdeskErrTlsPinMismatch
      ..lastErrorMessage = '信令服务器证书与配置的 pin 不匹配';
    final FfiPairingGateway gateway = FfiPairingGateway(native: fake);
    final PairingResult result = await gateway.pairViaSignaling(signalingRequest());
    expect(result, isA<PairingFailure>());
    final PairingFailure failure = result as PairingFailure;
    expect(failure.wire, kTlsPinMismatchWire);
    expect(failure.detail, contains('pin'));
    expect(fake.signalingCalls, 1, reason: '身份类失败重试一万次也不会变对');
  });

  test('信令：配对码不对/已失效 → PAIR_CODE_INVALID，文案覆盖"那台被控端不在"', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..signalingErrorCode = nycdeskErrAuth
      ..lastErrorMessage = '配对码不对或已失效（被控端重启后码会变，也可能是那台被控端已不在服务器上）'
          '（服务器：PAIR_CODE_INVALID）';
    final FfiPairingGateway gateway = FfiPairingGateway(native: fake);
    final PairingResult result = await gateway.pairViaSignaling(signalingRequest());
    final PairingFailure failure = result as PairingFailure;
    expect(failure.wire, ProtocolErrorCode.pairCodeInvalid.wire);
    expect(failure.detail, contains('PAIR_CODE_INVALID'));
    expect(failure.detail, contains('不在服务器上'));
  });

  test('信令：被控端未注册/没有地址 → DEVICE_OFFLINE，与码错分开', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..signalingErrorCode = nycdeskErrNotFound
      ..lastErrorMessage = '配对码有效，但被控端没有向这台服务器上报可用地址';
    final FfiPairingGateway gateway = FfiPairingGateway(native: fake);
    final PairingResult result = await gateway.pairViaSignaling(signalingRequest());
    final PairingFailure failure = result as PairingFailure;
    expect(failure.wire, ProtocolErrorCode.deviceOffline.wire);
    expect(failure.wire, isNot(ProtocolErrorCode.pairCodeInvalid.wire));
    expect(failure.detail, contains('没有向这台服务器上报可用地址'));
  });

  test('信令：服务器没在预算内回话 → TIMEOUT', () async {
    final FakeDesktopNative fake = FakeDesktopNative()
      ..signalingErrorCode = nycdeskErrTimeout
      ..lastErrorMessage = '信令服务器在预算时间内没有回应';
    final FfiPairingGateway gateway = FfiPairingGateway(native: fake);
    final PairingResult result = await gateway.pairViaSignaling(signalingRequest());
    expect((result as PairingFailure).wire, ProtocolErrorCode.timeout.wire);
  });

  test('信令：本机库没有入口 → 明确说不支持，不假装连过', () async {
    final FakeDesktopNative fake = FakeDesktopNative()..signalingCapable = false;
    final FfiPairingGateway gateway = FfiPairingGateway(native: fake);
    expect(gateway.signalingCapable, isFalse);
    final PairingResult result = await gateway.pairViaSignaling(signalingRequest());
    expect((result as PairingFailure).wire, kSignalingUnsupportedWire);
    expect(fake.signalingCalls, 0);
    expect(pairingErrorMessage(kSignalingUnsupportedWire), contains('nycdesk_ffi.dll'));
  });

  test('信令：没有服务器 pin 就拒绝（不校验服务端等于谁都能冒充）', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway = FfiPairingGateway(native: fake);
    const SignalingPairingRequest noPin = SignalingPairingRequest(
      serverHost: '100.27.204.28',
      serverPort: 8443,
      code: 'A1B2C3D4',
      serverPin: '',
    );
    final PairingResult result = await gateway.pairViaSignaling(noPin);
    expect((result as PairingFailure).detail, contains('不会退回不校验'));
    expect(fake.signalingCalls, 0, reason: '没有身份就一个字节都不发出去');
  });

  test('会话 pin 文案三端同一句', () {
    // 与 Kotlin 的 SESSION_PIN_HINT、native 头文件里的说明必须是同一句话。
    expect(kSessionPinHint, '会话 pin（可选）：填了就严格校验，留空则由配对码认证');
  });
}
