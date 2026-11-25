import 'dart:async';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart';
import '../../native/ffi_error_map.dart';
import '../../native/texture_registrar.dart';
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
    this.textureRegistrar = const MethodChannelNativeTextureRegistrar(),
    this.textureWidth = 1280,
    this.textureHeight = 720,
    this.pollInterval = const Duration(milliseconds: 50),
    this.timeout = const Duration(seconds: 15),
    this.persistentSession = false,
    this.handshakeGrace = const Duration(milliseconds: 400),
  });

  final DesktopNative native;
  final NativeTextureRegistrar textureRegistrar;
  final int textureWidth;
  final int textureHeight;
  final Duration pollInterval;
  final Duration timeout;

  /// true：用可取消的常驻会话连接（nycdesk_connect_persistent）；false：既有
  /// 一轮握手 runner（nycdesk_connect_ex）。默认 false 保持既有行为与测试。
  final bool persistentSession;

  /// 常驻模式下等待原生报出早期错误（如配对码错误）的宽限期。
  final Duration handshakeGrace;

  /// 每次 pair/disconnect 递增；旧轮询用捕获值判断，避免超时重试后迟到的
  /// 旧 future 创建纹理或误报成功。
  int _attempt = 0;

  /// 已注册到引擎的纹理 id；disconnect 时先注销再释放 native 纹理。
  int? _engineTextureId;

  /// 帧就绪订阅：DLL 每写完一帧就通知引擎重绘该纹理。
  StreamSubscription<void>? _frameSubscription;

  @override
  Future<PairingResult> pair(PairingRequest request) async {
    final int attempt = ++_attempt;
    int rc;
    if (persistentSession) {
      rc = native.connectPersistent(
        host: request.host,
        port: request.port,
        code: request.code,
        timeoutMs: timeout.inMilliseconds,
      );
      if (rc == nycdeskErrUnsupported) {
        // 老 DLL：退回一轮会话，不伪造常驻能力。
        rc = native.connect(
          host: request.host,
          port: request.port,
          code: request.code,
        );
      }
    } else {
      rc = native.connect(
        host: request.host,
        port: request.port,
        code: request.code,
      );
    }
    if (rc != nycdeskOk) {
      return PairingFailure(wireForFfiError(rc));
    }
    if (persistentSession) {
      // 常驻会话不会自然结束：只在短宽限期内抓早期失败（如配对码错误）。
      // 真正的运行中错误由会话页的状态轮询呈现，不在这里阻塞 15 秒。
      final DateTime deadline = DateTime.now().add(handshakeGrace);
      while (DateTime.now().isBefore(deadline)) {
        if (attempt != _attempt) {
          return const PairingCancelled();
        }
        final int early = native.lastErrorCode;
        if (early != 0) {
          return PairingFailure(wireForFfiError(early));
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
    }
    while (!persistentSession && native.sessionRunning) {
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
    if (attempt != _attempt) {
      return const PairingCancelled();
    }
    final int token = native.createTexture(
      width: textureWidth,
      height: textureHeight,
    );
    final bool hasTexture = token > 0;

    // 引擎注册：把 DLL 的共享 NT 句柄交给 windows/runner 打开为 D3D11 纹理，
    // 成功后 Texture(textureId:) 必须用引擎 id，而不是 DLL 的 token。
    int? engineId;
    if (hasTexture) {
      final int sharedHandle = native.textureSharedHandle;
      if (sharedHandle != 0) {
        engineId = await textureRegistrar.register(
          token: token,
          sharedHandle: sharedHandle,
          width: textureWidth,
          height: textureHeight,
        );
        if (engineId != null && engineId > 0) {
          native.setTextureEngineId(engineId);
          _engineTextureId = engineId;
          // 帧就绪 → 让 runner 调 MarkTextureFrameAvailable；无 payload，
          // 同一实例只有一个纹理，直接带上刚拿到的引擎 id。
          _frameSubscription?.cancel();
          final int registeredId = engineId;
          _frameSubscription = native.frameReadyEvents.listen((_) {
            unawaited(textureRegistrar.markFrame(registeredId));
          });
        } else {
          engineId = null;
        }
      }
    }
    if (attempt != _attempt) {
      return const PairingCancelled();
    }
    final bool registered = engineId != null;
    return PairingSuccess(
      SessionSummary(
        host: request.host,
        port: request.port,
        deviceName: '原生会话（FFI v1）',
        tlsVersion: '已协商',
        pinStatus: request.code.isEmpty ? '未启用' : '已校验',
        nativeBacked: true,
        textureId: registered ? engineId : (hasTexture ? token : null),
        textureSharedHandle: hasTexture ? native.textureSharedHandle : 0,
        textureRegistered: registered,
        sessionRunning: native.sessionRunning,
        persistent: persistentSession,
        // 画面比例取纹理缓冲区尺寸：纹理就是远端帧的落地尺寸，它的宽高比
        // 就是用户真正看到的画面比例。远端若按别的分辨率编码，帧已被缩放到
        // 这个缓冲区，比例仍一致。
        remoteWidth: hasTexture ? textureWidth : null,
        remoteHeight: hasTexture ? textureHeight : null,
      ),
    );
  }

  @override
  Future<void> disconnect() async {
    _attempt++;
    native.releaseAllInput();
    native.enableInput(false);
    native.disconnect();
    // 先停帧通知，避免对已释放纹理调用 markFrame。
    await _frameSubscription?.cancel();
    _frameSubscription = null;
    // 先注销引擎纹理，再让 DLL 关闭共享句柄，避免引擎仍持有失效 handle。
    final int? engineId = _engineTextureId;
    _engineTextureId = null;
    if (engineId != null) {
      await textureRegistrar.unregister(engineId);
    }
    native.releaseTexture();
  }

  @override
  void releaseInput() {
    native.releaseAllInput();
  }

  @override
  int sendInput(DesktopInputEvent event) => native.sendInput(event);

  @override
  int sendText(String text, {int replaceLen = 0}) =>
      native.sendText(text, replaceLen: replaceLen);
}
