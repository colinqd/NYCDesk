// 摄像头通道的测试假实现（FFI v1.20 的 CameraChannel + 引擎纹理注册）。
//
// 抽成夹具而不是每个测试文件各写一份：CameraChannel 有 9 个成员，抄三遍之后
// 任何一次接口变化都要改三处，而漏改一处表现是「测试编译不过」——那还算好事，
// 更糟的是某个 fake 忘了记 cameraStop 的调用，于是「关窗即 stop」这条断言永远绿。
//
// 纪律：这里**不**模拟任何状态机。网关的上游是 DLL，它只说"对端回了什么"；
// 假实现只提供 `emitState` 让测试自己决定对端回什么。

import 'dart:async';

import 'package:flutter/foundation.dart';

import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/native/texture_registrar.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart' show CameraStreamParams;

class FakeCameraChannel implements CameraChannel {
  FakeCameraChannel({this.supported = true, this.available = true});

  bool supported;
  bool available;
  int starts = 0;
  int stops = 0;
  int texturesCreated = 0;
  int texturesReleased = 0;
  int sharedHandle = 4242;
  String lastCameraId = '';
  int lastWidth = 0;
  int lastHeight = 0;
  int lastFps = 0;
  int lastKbps = 0;

  /// 起流返回的错误码（0 = 已入队）。
  int startResult = nycdeskOk;

  CameraStatusSnapshot snapshot = const CameraStatusSnapshot();

  final StreamController<CameraStateEvent> _states =
      StreamController<CameraStateEvent>.broadcast();
  final StreamController<DesktopFrame> _frames =
      StreamController<DesktopFrame>.broadcast();

  @override
  bool get cameraSupported => supported;

  @override
  bool get cameraAvailable => supported && available;

  @override
  int cameraStart({
    String cameraId = '',
    int width = 640,
    int height = 480,
    int fps = 15,
    int kbps = 800,
  }) {
    starts++;
    lastCameraId = cameraId;
    lastWidth = width;
    lastHeight = height;
    lastFps = fps;
    lastKbps = kbps;
    return startResult;
  }

  @override
  int cameraStop() {
    stops++;
    return nycdeskOk;
  }

  @override
  CameraStatusSnapshot? get cameraStatus => snapshot;

  @override
  String get cameraMessage => _message;

  String _message = '';

  @override
  Stream<CameraStateEvent> get cameraStateEvents => _states.stream;

  @override
  Stream<DesktopFrame> get cameraFrameEvents => _frames.stream;

  @override
  int createCameraTexture({required int width, required int height}) {
    texturesCreated++;
    return 900 + texturesCreated;
  }

  @override
  int get cameraTextureSharedHandle => sharedHandle;

  @override
  void releaseCameraTexture() => texturesReleased++;

  /// 模拟对端回报一条状态。
  void emitState(int state,
      {String message = '', int width = 640, int height = 480, int fps = 15, bool occluded = false}) {
    _message = message;
    _states.add(CameraStateEvent(
      state: state,
      message: message,
      width: width,
      height: height,
      fps: fps,
      occluded: occluded,
    ));
  }

  void emitFrame({int width = 640, int height = 480}) =>
      _frames.add(DesktopFrame(width: width, height: height));

  Future<void> close() async {
    await _states.close();
    await _frames.close();
  }
}

/// 记录调用的纹理注册器：注册返回固定引擎 id，markFrame/unregister 全记下来。
class RecordingTextureRegistrar implements NativeTextureRegistrar {
  RecordingTextureRegistrar({this.engineId = 77});

  final int engineId;
  int registrations = 0;
  int markFrames = 0;
  int unregistrations = 0;

  @override
  Future<int?> register({
    required int token,
    required int sharedHandle,
    required int width,
    required int height,
  }) async {
    registrations++;
    return engineId;
  }

  @override
  Future<void> markFrame(int engineTextureId) async => markFrames++;

  @override
  Future<void> unregister(int engineTextureId) async => unregistrations++;
}

/// 界面层用的假网关：只记调用次数与决定结局（成功 / 对方拒绝 / 一般失败）。
class FakeCameraGateway implements CameraGateway, CameraTextureSource, CameraOcclusionSource {
  FakeCameraGateway({this.available = true, this.deny = false, this.fail = false});

  @override
  bool available;
  bool deny;
  bool fail;
  int starts = 0;
  int stops = 0;

  /// 最近一次起流拿到的参数：断言"640×480/15fps 真的一路到了网关"。
  CameraStreamParams? lastParams;

  /// 非 null 时 start 会一直等到它完成：模拟"请求已发出、对端还没回话"。
  /// 会话换代/关窗的用例靠它把旧的起流结果压到**之后**再交付。
  Completer<void>? gate;

  final ValueNotifier<int?> texture = ValueNotifier<int?>(null);
  final ValueNotifier<bool> occludedNotifier = ValueNotifier<bool>(false);

  @override
  ValueListenable<int?> get textureId => texture;

  @override
  ValueListenable<bool> get occluded => occludedNotifier;

  @override
  Future<void> start({CameraStreamParams params = const CameraStreamParams()}) async {
    starts++;
    lastParams = params;
    final Completer<void>? pending = gate;
    if (pending != null) {
      await pending.future;
    }
    if (deny) {
      throw const CameraDeniedException();
    }
    if (fail) {
      throw StateError('对端摄像头打不开');
    }
  }

  @override
  Future<void> stop() async => stops++;

  void dispose() {
    occludedNotifier.dispose();
    texture.dispose();
  }
}
