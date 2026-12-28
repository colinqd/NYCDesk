// 真实会话上的摄像头网关（FFI v1.20）。
//
// 为什么需要它：CameraGateway 这个抽象早就在，但生产路径从来没给它传过值
// （session_shell_page 一直拿到 UnavailableCameraGateway），所以"主控端能看对端摄像头"
// 只存在于文档里 —— 界面上连按钮都不会出现。这里补的是**最后一段接线**：
//
//   Dart 按钮 → nycdesk_camera_start（入队）→ 会话线程发 session.camera_start
//   → 被控端 camera_session 判定（allowed? 有设备?）→ 回 session.camera_state
//   → 这里把 streaming / denied / error 翻译成 CameraState → 界面文案
//
// 三条不能丢的语义（都在 camera_window.dart 的契约里）：
//   1. `available == false` 时界面不显示开关，而不是给一个永远失败的按钮；
//   2. `denied` 与 `failed` 分开：前者是对面拒绝，重试同一请求不会变对；
//   3. 关窗即 `camera_stop` —— 窗口关了摄像头还开着，等于用户以为自己已经关了。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart' show nycdeskCameraStateDenied, nycdeskCameraStateStarting,
    nycdeskCameraStateError, nycdeskCameraStateOff, nycdeskCameraStateStreaming,
    nycdeskErrBusy, nycdeskErrUnsupported, nycdeskOk;
import '../../native/texture_registrar.dart';
import '../session/media_lanes.dart' show CameraStreamParams;
import 'camera_window.dart';

/// 起流要等多久才判定"对面没回话"。
///
/// 为什么是 12 秒：被控端要先枚举设备、打开 Media Foundation 源，冷启动实测在 1~3 秒；
/// 12 秒既容得下慢机器，也不会让用户对着一个转圈的窗口等到怀疑程序卡死。
const Duration kCameraStartTimeout = Duration(seconds: 12);

/// 起流被 [FfiCameraGateway.stop] / [FfiCameraGateway.dispose] 取消。
///
/// 为什么要有这个类型：`stop()` 以前只把 `_pendingStart` 置 null，那个 Completer
/// **永远不会完成**，调用方只能等 12 秒超时才能继续——而此时会话可能已经换了一条。
class CameraStartCancelledException implements Exception {
  const CameraStartCancelledException();

  @override
  String toString() => '摄像头启动已取消';
}

class FfiCameraGateway implements CameraGateway, CameraTextureSource, CameraOcclusionSource {
  FfiCameraGateway({
    required this.channel,
    this.registrar = const MethodChannelNativeTextureRegistrar(),
    this.startTimeout = kCameraStartTimeout,
  });

  final CameraChannel channel;
  final NativeTextureRegistrar registrar;
  final Duration startTimeout;

  /// 本次起流用的参数（由会话页给出）；还没起流时是默认档，纹理尺寸按它兜底。
  CameraStreamParams _params = const CameraStreamParams();

  final ValueNotifier<int?> _texture = ValueNotifier<int?>(null);
  final ValueNotifier<bool> _occluded = ValueNotifier<bool>(false);
  StreamSubscription<CameraStateEvent>? _stateSubscription;
  StreamSubscription<DesktopFrame>? _frameSubscription;
  Completer<void>? _pendingStart;
  int? _engineTextureId;
  bool _disposed = false;

  /// `_ensureTexture` 的 in-flight 守卫：重复的 streaming 事件不能各建一块纹理
  /// 并覆盖前者（前者泄漏，D-12）。
  bool _ensuring = false;

  /// native 侧是否有一块尚未释放的摄像头纹理（`createCameraTexture` 成功到
  /// `releaseCameraTexture` 之间）。用标志而不是无条件释放，避免 dispose 与
  /// 在途 `_ensureTexture` 各释放一次。
  bool _nativeTextureLive = false;

  @override
  bool get available => channel.cameraSupported;

  @override
  ValueListenable<int?> get textureId => _texture;

  @override
  ValueListenable<bool> get occluded => _occluded;

  /// 起流并等到对端确认 streaming。
  ///
  /// 只有三种结局：正常返回（已出画面）、抛 [CameraDeniedException]（对面没授权）、
  /// 抛其它异常（本机/链路失败）。**不在这里重试**：重试属于用户按第二次按钮，
  /// 不属于网关 —— 自动重试会把"对面拒绝"变成"一直在转圈"。
  @override
  Future<void> start({CameraStreamParams params = const CameraStreamParams()}) async {
    if (!available) {
      throw UnsupportedError('本机 DLL 没有摄像头通道（需要 FFI v1.20）');
    }
    if (!channel.cameraAvailable) {
      throw StateError('会话还没建立，起不了摄像头');
    }
    _params = params;
    _occluded.value = false;
    _listen();
    final Completer<void> pending = Completer<void>();
    _pendingStart = pending;
    final int rc = channel.cameraStart(
      cameraId: params.cameraId,
      width: params.width,
      height: params.height,
      fps: params.fps,
      kbps: params.kbps,
    );
    if (rc != nycdeskOk) {
      _pendingStart = null;
      throw StateError(_errorText(rc));
    }
    await pending.future.timeout(
      startTimeout,
      onTimeout: () {
        // 超时不是 denied：对面可能压根没收到这条请求。用户可以再点一次。
        _pendingStart = null;
        throw TimeoutException('对端没有在 ${startTimeout.inSeconds} 秒内回报摄像头状态',
            startTimeout);
      },
    );
  }

  @override
  Future<void> stop() async {
    // 先结算悬着的 start：不结算的话调用方要一直等到 12 秒超时，那时它属于哪条会话
    // 已经说不清了（PR #5 review）。
    _finish(const CameraStartCancelledException());
    _occluded.value = false;
    try {
      channel.cameraStop();
    } finally {
      await _releaseTexture();
    }
  }

  void _listen() {
    _stateSubscription ??= channel.cameraStateEvents.listen(_onState);
    _frameSubscription ??= channel.cameraFrameEvents.listen((_) => _onFrame());
  }

  void _onState(CameraStateEvent event) {
    // 遮挡状态只对 streaming 有意义；denied/error/off 时清掉，避免旧提示留在窗口上。
    _occluded.value = event.state == nycdeskCameraStateStreaming && event.occluded;
    switch (event.state) {
      case nycdeskCameraStateStreaming:
        unawaited(_ensureTexture(event.width, event.height));
        _finish(null);
        break;
      case nycdeskCameraStateDenied:
        // 协议把两种完全不同的成因都报成 denied（同一个 CAMERA_DENIED）：被控端**自己的**
        // 授权没开，或它给了授权、但系统/机器策略把摄像头挡住了（2026-12-21 现场就是
        // Windows 机器级隐私策略 ConsentStore 的 webcam=Deny）。桌面这一侧拿不到
        // `camera_list.allowed`（FFI 没有导出它），所以**不许替被控端下结论**说「对方未允许」——
        // 旧文案正是这么写的，用户照着去电脑端开开关，那个开关本来就是开的。
        // 只报被控端给的原话，再给一句两种成因都成立的动作。
        const String next = '请在那台电脑上确认「设置 → 通用 → 媒体支持」的授权，'
            '以及 Windows 隐私设置里的「相机」权限';
        _finish(CameraDeniedException(
          event.message.isEmpty ? '摄像头被拒绝：$next' : '摄像头被拒绝（${event.message}）：$next',
        ));
        break;
      case nycdeskCameraStateError:
        _finish(StateError(
          event.message.isEmpty ? '对端摄像头打不开' : '对端摄像头打不开：${event.message}',
        ));
        break;
      case nycdeskCameraStateOff:
        // 开始之前就 off：被控端已经把我们这条请求收敛掉了，别让界面一直转圈。
        _finish(StateError('对端已停止摄像头'));
        break;
      case nycdeskCameraStateStarting:
      default:
        break;
    }
  }

  /// 起流等待只结算一次：先到的那条状态说了算。
  void _finish(Object? error) {
    final Completer<void>? pending = _pendingStart;
    if (pending == null || pending.isCompleted) {
      return;
    }
    _pendingStart = null;
    if (error == null) {
      pending.complete();
    } else {
      pending.completeError(error);
    }
  }

  void _onFrame() {
    final int? engineId = _engineTextureId;
    if (engineId == null) {
      // 纹理还没注册好：丢掉这一帧比 markFrame 一个不存在的 id 好。
      return;
    }
    unawaited(registrar.markFrame(engineId));
  }

  Future<void> _ensureTexture(int width, int height) async {
    if (_engineTextureId != null || _disposed || _ensuring) {
      return;
    }
    _ensuring = true;
    try {
      _listen();
      final int token = channel.createCameraTexture(
        width: width > 0 ? width : _params.width,
        height: height > 0 ? height : _params.height,
      );
      if (token <= 0) {
        // 建不出纹理不是致命错：状态是 streaming，界面会显示"画面由对端推送"占位。
        debugPrint('[nycdesk] 摄像头纹理创建失败 rc=$token');
        return;
      }
      _nativeTextureLive = true;
      final int sharedHandle = channel.cameraTextureSharedHandle;
      if (sharedHandle == 0) {
        // 平台没有共享纹理（Linux 主控）：没有画面通道，运行日志说清楚而不是静默黑块。
        debugPrint('[nycdesk] 摄像头纹理没有共享句柄：本平台暂无画面通道');
        _releaseNativeTexture();
        return;
      }
      final int? engineId = await registrar.register(
        token: token,
        sharedHandle: sharedHandle,
        width: width > 0 ? width : _params.width,
        height: height > 0 ? height : _params.height,
      );
      if (engineId == null || engineId <= 0) {
        _releaseNativeTexture();
        return;
      }
      if (_disposed) {
        // 注册期间被销毁：注销刚注册的引擎纹理（否则引擎侧泄漏），native 纹理由
        // `_releaseNativeTexture` 幂等释放。
        await registrar.unregister(engineId);
        _releaseNativeTexture();
        return;
      }
      _engineTextureId = engineId;
      _texture.value = engineId;
    } finally {
      _ensuring = false;
    }
  }

  Future<void> _releaseTexture() async {
    final int? engineId = _engineTextureId;
    _engineTextureId = null;
    if (!_disposed) {
      _texture.value = null;
    }
    if (engineId != null) {
      await registrar.unregister(engineId);
    }
    _releaseNativeTexture();
  }

  void _releaseNativeTexture() {
    if (!_nativeTextureLive) {
      return;
    }
    _nativeTextureLive = false;
    channel.releaseCameraTexture();
  }

  String _errorText(int rc) {
    if (rc == nycdeskErrUnsupported) {
      return '摄像头通道未接入（需要常驻会话 + FFI v1.20）';
    }
    if (rc == nycdeskErrBusy) {
      return '摄像头请求队列忙，请稍后再试';
    }
    return '摄像头请求没有发出去（错误码 $rc）';
  }

  void dispose() {
    if (_disposed) {
      return;
    }
    _disposed = true;
    _finish(const CameraStartCancelledException());
    _stateSubscription?.cancel();
    _frameSubscription?.cancel();
    _stateSubscription = null;
    _frameSubscription = null;
    // 会话页销毁（断开/切页）时摄像头若还在 streaming：必须停流并释放引擎/native 纹理，
    // 否则每次带摄像头的会话都累积泄漏（D-12）。
    channel.cameraStop();
    unawaited(_releaseTexture());
    _occluded.value = false;
    _occluded.dispose();
    _texture.dispose();
  }
}
