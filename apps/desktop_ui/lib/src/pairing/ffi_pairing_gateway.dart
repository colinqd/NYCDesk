import 'dart:async';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart';
import '../../native/ffi_error_map.dart';
import 'pairing_gateway.dart';

/// 生产网关：把配对请求交给 `nycdesk_ffi.dll`，轮询既有会话线程的结束状态。
///
/// 为什么是轮询不是事件回调：`nycdesk_ffi.h` 的回调在原生会话线程触发，payload 只在
/// 回调期间有效；Dart 的 `NativeCallable.listener` 是异步派发，不能在回调后再读指针。
/// v1 的会话结果只有「结束/成功/错误码」三个标量，轮询 `session_running` + 错误码
/// 比跨线程回传更小、更不容易错。
class FfiPairingGateway implements PairingGateway {
  FfiPairingGateway({
    required this.native,
    this.textureWidth = 1280,
    this.textureHeight = 720,
    this.pollInterval = const Duration(milliseconds: 50),
  });

  final DesktopNative native;
  final int textureWidth;
  final int textureHeight;
  final Duration pollInterval;

  /// 每次 pair/disconnect 递增；旧轮询用捕获值判断，避免超时重试后迟到的
  /// 旧 future 创建纹理或误报成功。
  int _attempt = 0;

  @override
  Future<PairingResult> pair(PairingRequest request) async {
    final int attempt = ++_attempt;
    final int rc = native.connect(
      host: request.host,
      port: request.port,
      code: request.code,
    );
    if (rc != nycdeskOk) {
      return PairingFailure(wireForFfiError(rc));
    }
    while (native.sessionRunning) {
      if (attempt != _attempt) {
        return const PairingCancelled();
      }
      await Future<void>.delayed(pollInterval);
    }
    if (attempt != _attempt) {
      return const PairingCancelled();
    }
    final int error = native.lastErrorCode;
    if (error != 0) {
      return PairingFailure(wireForFfiError(error));
    }
    final int token = native.createTexture(
      width: textureWidth,
      height: textureHeight,
    );
    final bool hasTexture = token > 0;
    return PairingSuccess(
      SessionSummary(
        host: request.host,
        port: request.port,
        deviceName: '原生会话（FFI v1）',
        tlsVersion: '已协商',
        pinStatus: request.code.isEmpty ? '未启用' : '已校验',
        nativeBacked: true,
        textureId: hasTexture ? token : null,
        textureSharedHandle: hasTexture ? native.textureSharedHandle : 0,
        textureRegistered: false,
      ),
    );
  }

  @override
  Future<void> disconnect() async {
    _attempt++;
    native.releaseAllInput();
    native.enableInput(false);
    native.disconnect();
    native.releaseTexture();
  }

  @override
  void releaseInput() {
    native.releaseAllInput();
  }
}
