import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/native/ffi_error_map.dart';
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
  int textureCreates = 0;
  int textureReleases = 0;
  int inputReleases = 0;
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
  bool enableInput(bool enable) => true;

  @override
  void releaseAllInput() {
    inputReleases++;
  }

  @override
  void disconnect() {
    disconnected = true;
    running = false;
  }

  @override
  void dispose() {}
}

const PairingRequest kRequest = PairingRequest(
  host: '127.0.0.1',
  port: 3389,
  code: '123456',
);

void main() {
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
        FfiPairingGateway(native: fake, pollInterval: const Duration(milliseconds: 1));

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
        FfiPairingGateway(native: fake, pollInterval: const Duration(milliseconds: 1));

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
        FfiPairingGateway(native: fake, pollInterval: const Duration(milliseconds: 1));

    final PairingResult result = await gateway.pair(kRequest);

    expect(result, isA<PairingFailure>());
    expect((result as PairingFailure).wire, ProtocolErrorCode.networkUnreachable.wire);
    expect(fake.textureCreates, 0);
  });

  test('FFI 网关：超时取消后不创建纹理', () async {
    final FakeDesktopNative fake = FakeDesktopNative();
    final FfiPairingGateway gateway =
        FfiPairingGateway(native: fake, pollInterval: const Duration(milliseconds: 5));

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
}
