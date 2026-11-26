import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart';
import '../../native/ffi_error_map.dart';
import '../../native/relative_pointer.dart';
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
    this.statsPollInterval = const Duration(seconds: 1),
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

  /// 注入统计轮询间隔（Q1）。被控端本身按 1s/20 条节流推送，产品用 1s 足够；
  /// 测试注入更短的间隔以便确定性断言。
  final Duration statsPollInterval;

  /// 每次 pair/disconnect 递增；旧轮询用捕获值判断，避免超时重试后迟到的
  /// 旧 future 创建纹理或误报成功。
  int _attempt = 0;

  /// 已注册到引擎的纹理 id；disconnect 时先注销再释放 native 纹理。
  int? _engineTextureId;

  /// DLL 返回的纹理 token（重建引擎纹理时 register 需要它，token 本身不变）。
  int _lastTextureToken = 0;

  /// 注入统计轮询（Q1）。被控端本身按 1s/20 条节流推送，1s 拉一次刚好，
  /// 也不会因为「没有帧」而停更（画面卡住时用户更需要知道输入有没有被拦住）。
  Timer? _statsTimer;

  /// 帧就绪订阅：DLL 每写完一帧就通知引擎重绘该纹理。
  StreamSubscription<DesktopFrame>? _frameSubscription;
  StreamSubscription<DesktopFrameFailure>? _frameFailureSubscription;

  /// 会话实时状态（远端帧尺寸 / 引擎纹理 id / 帧级失败）。
  final ValueNotifier<SessionLiveState> _live =
      ValueNotifier<SessionLiveState>(const SessionLiveState());

  @override
  ValueListenable<SessionLiveState> get liveState => _live;

  @override
  RelativePointerTransport? get relativePointer => NativeRelativePointer(native);

  /// 已知的真实帧尺寸；null = 还没收到帧。与纹理尺寸分开记：两者的差值就必须触发重建。
  int? _frameWidth;
  int? _frameHeight;

  /// 纹理尺寸变化是串行的：重建期间再来的帧只记最新一次，避免并发 unregister/register。
  bool _resizing = false;
  ({int width, int height})? _pendingResize;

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
    _lastTextureToken = hasTexture ? token : 0;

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
          // 帧就绪 → 让 runner 调 MarkTextureFrameAvailable，并在帧尺寸变化时重建纹理。
          // 同一实例只有一个纹理，所以直接带上刚拿到的引擎 id（重建后会更新它）。
          _frameSubscription?.cancel();
          _frameSubscription = native.frameReadyEvents.listen(_onFrameReady);
          _startStatsPolling();
          _frameFailureSubscription?.cancel();
          _frameFailureSubscription = native.frameFailures.listen(_onFrameFailure);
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
        // 已知真实帧尺寸就用它；还没收到帧时退回纹理尺寸（比例可能是猜的，
        // 收到首帧后 _onFrameReady 会立刻用真实尺寸覆盖并重建纹理）。
        remoteWidth: _frameWidth ?? (hasTexture ? textureWidth : null),
        remoteHeight: _frameHeight ?? (hasTexture ? textureHeight : null),
      ),
    );
  }

  /// 起注入统计轮询；已有轮询先停掉（重连后不要留两个）。
  void _startStatsPolling() {
    _statsTimer?.cancel();
    _pollInputStats();
    _statsTimer = Timer.periodic(
      statsPollInterval,
      (Timer _) => _pollInputStats(),
    );
  }

  /// 拉一次快照，只有数字变了才通知（否则每秒都会重建整块状态条）。
  void _pollInputStats() {
    final InputStatsSnapshot? stats = native.inputStats;
    if (stats == null) {
      return; // 老 DLL 没有这条导出：状态条按「暂无数据」显示
    }
    if (stats.rejected == _live.value.inputRejected &&
        stats.deliveryErrors == _live.value.inputDeliveryErrors &&
        stats.rttMs == _live.value.inputRttMs) {
      return;
    }
    _live.value = _live.value.copyWith(
      inputRejected: stats.rejected,
      inputDeliveryErrors: stats.deliveryErrors,
      inputRttMs: stats.rttMs,
    );
  }

  void _stopStatsPolling() {
    _statsTimer?.cancel();
    _statsTimer = null;
  }

  void _onFrameReady(DesktopFrame frame) {
    final int? engineId = _engineTextureId;
    if (engineId != null) {
      unawaited(textureRegistrar.markFrame(engineId));
    }
    if (frame.width <= 0 || frame.height <= 0) {
      return;
    }
    // 画面恢复了：先把失败提示清掉，再决定要不要重建纹理。
    if (_live.value.frameError != null) {
      _live.value = _live.value.copyWith(clearFrameError: true);
    }
    // schema_rev 7：被控端采集是否把光标画进了帧。每帧读一次快照（一次 FFI 调用，
    // 与下面的尺寸判断无关），变化才通知 —— 锁定态靠它决定藏不藏本地光标。
    final bool baked = native.frameStatus?.remoteCursorBaked ?? false;
    if (baked != _live.value.remoteCursorBaked) {
      _live.value = _live.value.copyWith(remoteCursorBaked: baked);
    }
    if (frame.width == _frameWidth && frame.height == _frameHeight) {
      return;
    }
    _frameWidth = frame.width;
    _frameHeight = frame.height;
    unawaited(_resizeToFrame(frame.width, frame.height));
  }

  void _onFrameFailure(DesktopFrameFailure failure) {
    _live.value = _live.value.copyWith(frameError: failure.message);
  }

  /// 按真实帧尺寸重建纹理并重新注册引擎纹理。
  ///
  /// 顺序不能换：引擎纹理绑的是**共享句柄**，`resizeTexture` 会 CloseHandle 旧句柄，
  /// 所以必须先 unregister 再 resize 再 register（docs/desktop-ffi-v1.md §7）。
  /// 重建期间 DLL 侧仍在落帧；渲染器按「等比内缩」把帧放进旧尺寸纹理，画面不会断，
  /// 只是短暂有一点黑边 —— 这比丢掉这段时间的帧好。
  Future<void> _resizeToFrame(int width, int height) async {
    if (_engineTextureId == null) {
      return; // 没注册过引擎纹理：没有可失效的句柄，留着让外层按 token 降级显示
    }
    if (_resizing) {
      _pendingResize = (width: width, height: height);
      return;
    }
    _resizing = true;
    final int generation = _attempt;
    try {
      final int? oldEngineId = _engineTextureId;
      _engineTextureId = null;
      if (oldEngineId != null) {
        await textureRegistrar.unregister(oldEngineId);
      }
      if (generation != _attempt) {
        return;
      }
      final int rc = native.resizeTexture(width: width, height: height);
      if (rc != nycdeskOk) {
        _live.value = _live.value.copyWith(
          frameError: '远端画面无法显示：纹理重建失败（错误码 $rc）',
        );
        return;
      }
      final int sharedHandle = native.textureSharedHandle;
      final int? engineId = sharedHandle == 0
          ? null
          : await textureRegistrar.register(
              token: _lastTextureToken,
              sharedHandle: sharedHandle,
              width: width,
              height: height,
            );
      if (generation != _attempt) {
        return;
      }
      if (engineId != null && engineId > 0) {
        native.setTextureEngineId(engineId);
        _engineTextureId = engineId;
      }
      _live.value = SessionLiveState(
        textureId: engineId ?? _live.value.textureId,
        remoteWidth: width,
        remoteHeight: height,
        frameError: _live.value.frameError,
      );
    } finally {
      _resizing = false;
      final ({int width, int height})? pending = _pendingResize;
      _pendingResize = null;
      if (pending != null && (pending.width != width || pending.height != height)) {
        unawaited(_resizeToFrame(pending.width, pending.height));
      }
    }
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
    await _frameFailureSubscription?.cancel();
    _frameFailureSubscription = null;
    _stopStatsPolling();
    _frameWidth = null;
    _frameHeight = null;
    _live.value = const SessionLiveState();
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
