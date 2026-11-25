import 'dart:async';
import 'dart:ffi';
import 'dart:io';

import 'ffi.dart';

/// 主控端输入事件（与 `session.input` 同口径，坐标 0..10000 归一）。
///
/// `kind` / `button` 取值与 native `protocol::InputKind` / `MouseButton` 一致；
/// 由 DLL 侧做枚举越界校验，这里只做值传递。
class DesktopInputEvent {
  const DesktopInputEvent({
    required this.kind,
    this.xNorm = 0,
    this.yNorm = 0,
    this.dx = 0,
    this.dy = 0,
    this.button = 0,
    this.down = false,
    this.wheel = 0,
    this.scanCode = 0,
    this.modifiers = 0,
  });

  final int kind;
  final int xNorm;
  final int yNorm;
  final int dx;
  final int dy;
  final int button;
  final bool down;
  final int wheel;
  final int scanCode;
  final int modifiers;

  @override
  String toString() => 'DesktopInputEvent(kind: $kind, x: $xNorm, y: $yNorm, '
      'dx: $dx, dy: $dy, button: $button, down: $down, wheel: $wheel, '
      'scan: $scanCode, modifiers: $modifiers)';
}

// InputKind（与 protocol_gen.hpp 同值）。
const int desktopInputMouseMove = 0;
const int desktopInputMouseButton = 1;
const int desktopInputMouseWheel = 2;
const int desktopInputKey = 3;
const int desktopInputReleaseAll = 4;

// MouseButton（与 protocol_gen.hpp 同值）。
const int desktopButtonNone = 0;
const int desktopButtonLeft = 1;
const int desktopButtonRight = 2;
const int desktopButtonMiddle = 3;

/// 桌面原生桥的抽象。所有 UI/网关只依赖这个接口；真实 DLL 只在
/// [FfiDesktopNative.open] 里加载，widget 测试注入假实现即可。
abstract class DesktopNative {
  bool get isAvailable;
  String get versionText;

  /// 非阻塞：起原生会话线程后立即返回 FFI 错误码。
  int connect({required String host, required int port, required String code});

  /// v1.1 可取消常驻会话；老 DLL 不支持时返回 NYCDESK_ERR_UNSUPPORTED。
  int connectPersistent({
    required String host,
    required int port,
    required String code,
    int timeoutMs = 15000,
  });

  /// DLL 落帧发出的通知流（payload 为空；只表示"有一帧已写入共享纹理"）。
  Stream<void> get frameReadyEvents;

  /// 测试/开发用模拟帧源；老 DLL 不支持时返回 NYCDESK_ERR_UNSUPPORTED。
  int simulateFrame({required int width, required int height});

  bool get sessionRunning;
  int get lastErrorCode;
  String get lastError;

  /// 成功返回正纹理 token；失败返回 0 或负 FFI 错误码。
  int createTexture({required int width, required int height});
  int get textureSharedHandle;
  int resizeTexture({required int width, required int height});
  void releaseTexture();

  /// 引擎纹理注册成功后回填给 DLL（用于诊断归属；失败不影响渲染）。
  int setTextureEngineId(int engineTextureId);

  bool enableInput(bool enable);
  void releaseAllInput();

  /// v1.3 主控端输入注入：往常驻会话发一条输入，返回 FFI 错误码（0 = 已入队）。
  /// 与上面的 enableInput（被控端采集本机输入）方向相反，勿混用。
  int sendInput(DesktopInputEvent event);

  /// v1.4 主控端**文本**注入：把已上屏文本走 `session.text` 发给被控端。
  ///
  /// 为什么不能复用 [sendInput]：按键走扫描码，受被控端键盘布局约束，
  /// 物理上打不出中文。文本必须走 KEYEVENTF_UNICODE 通道。
  ///
  /// 返回 0 = 已入队；[nycdeskErrUnsupported] = 当前 DLL 无文本通道；
  /// [nycdeskErrBusy] = 队列满需重试（文本丢一次就永久缺字，不可静默丢弃）。
  int sendText(String text, {int replaceLen = 0});

  void disconnect();
  void dispose();
}

/// `nycdesk_ffi.dll` 上的实现。
class FfiDesktopNative implements DesktopNative {
  FfiDesktopNative._(this._ffi) {
    _instance = _ffi.create();
    if (_instance == nullptr) {
      throw StateError('nycdesk_create 返回 NULL');
    }
    // 复用 DLL 既有 event callback 槽：只用 kind 区分帧就绪，绝不读 payload
    // （listener 是异步派发，回调返回时 payload 指针已失效）。
    _eventCallable = NativeCallable<EventCallbackNative>.listener(_onNativeEvent);
    _ffi.setEventCallback(_instance, _eventCallable.nativeFunction, nullptr);
  }

  void _onNativeEvent(Pointer<Void> ctx, int kind, Pointer<Uint8> payload, int len) {
    if (kind == nycdeskEventFrameReady) {
      _frameReady.add(null);
    }
  }

  /// 只在 Windows 桌面进程里成功；DLL 缺失、ABI 不匹配都会抛异常。
  factory FfiDesktopNative.open([String name = 'nycdesk_ffi.dll']) {
    if (!Platform.isWindows) {
      throw UnsupportedError('nycdesk_ffi.dll 仅支持 Windows');
    }
    final NycdeskFfi ffi = NycdeskFfi.open(name);
    if (!ffi.isCompatible) {
      throw UnsupportedError(
          'nycdesk_ffi.dll ABI ${ffi.abiVersion} 与 Dart 绑定的主版本 $kNycdeskFfiVersionMajor 不匹配');
    }
    return FfiDesktopNative._(ffi);
  }

  /// UI 启动时的容错入口：任何失败都返回 null，由调用方回退到「后端未接入」。
  static FfiDesktopNative? tryOpen([String name = 'nycdesk_ffi.dll']) {
    if (!Platform.isWindows) {
      return null;
    }
    try {
      return FfiDesktopNative.open(name);
    } catch (_) {
      return null;
    }
  }

  final NycdeskFfi _ffi;
  late final Pointer<Void> _instance;
  late final NativeCallable<EventCallbackNative> _eventCallable;
  final StreamController<void> _frameReady = StreamController<void>.broadcast();
  bool _disposed = false;

  @override
  bool get isAvailable => !_disposed;

  @override
  String get versionText => _ffi.version;

  @override
  int connect({required String host, required int port, required String code}) {
    _ensureAlive();
    return _ffi.connectEx(_instance, host: host, port: port, code: code);
  }

  @override
  int connectPersistent({
    required String host,
    required int port,
    required String code,
    int timeoutMs = 15000,
  }) {
    _ensureAlive();
    return _ffi.connectPersistent(
      _instance,
      host: host,
      port: port,
      code: code,
      timeoutMs: timeoutMs,
    );
  }

  @override
  Stream<void> get frameReadyEvents => _frameReady.stream;

  @override
  int simulateFrame({required int width, required int height}) {
    _ensureAlive();
    return _ffi.simulateFrame(_instance, width, height);
  }

  @override
  bool get sessionRunning {
    _ensureAlive();
    return _ffi.sessionRunning(_instance) != 0;
  }

  @override
  int get lastErrorCode {
    _ensureAlive();
    return _ffi.lastErrorCode(_instance);
  }

  @override
  String get lastError {
    _ensureAlive();
    return _ffi.lastError(_instance);
  }

  @override
  int createTexture({required int width, required int height}) {
    _ensureAlive();
    return _ffi.textureCreate(_instance, width, height);
  }

  @override
  int get textureSharedHandle {
    _ensureAlive();
    return _ffi.textureSharedHandle(_instance);
  }

  @override
  int resizeTexture({required int width, required int height}) {
    _ensureAlive();
    return _ffi.textureResize(_instance, width, height);
  }

  @override
  void releaseTexture() {
    _ensureAlive();
    _ffi.textureRelease(_instance);
  }

  @override
  int setTextureEngineId(int engineTextureId) {
    _ensureAlive();
    return _ffi.textureSetEngineId(_instance, engineTextureId);
  }

  @override
  bool enableInput(bool enable) {
    _ensureAlive();
    return _ffi.inputEnable(_instance, enable) == nycdeskOk;
  }

  @override
  void releaseAllInput() {
    _ensureAlive();
    _ffi.inputReleaseAll(_instance);
  }

  @override
  int sendInput(DesktopInputEvent event) {
    _ensureAlive();
    return _ffi.sendInput(
      _instance,
      kind: event.kind,
      xNorm: event.xNorm,
      yNorm: event.yNorm,
      dx: event.dx,
      dy: event.dy,
      button: event.button,
      down: event.down,
      wheel: event.wheel,
      scanCode: event.scanCode,
      modifiers: event.modifiers,
    );
  }

  @override
  int sendText(String text, {int replaceLen = 0}) {
    _ensureAlive();
    return _ffi.sendText(_instance, utf8: text, replaceLen: replaceLen);
  }

  @override
  void disconnect() {
    _ensureAlive();
    _ffi.disconnect(_instance);
  }

  @override
  void dispose() {
    if (_disposed) {
      return;
    }
    _ffi.inputReleaseAll(_instance);
    _ffi.inputEnable(_instance, false);
    _ffi.textureRelease(_instance);
    _ffi.disconnect(_instance);
    _ffi.destroy(_instance);
    _eventCallable.close();
    unawaited(_frameReady.close());
    _disposed = true;
  }

  void _ensureAlive() {
    if (_disposed) {
      throw StateError('FfiDesktopNative 已 dispose');
    }
  }
}
