import 'dart:ffi';
import 'dart:io';

import 'ffi.dart';

/// 桌面原生桥的抽象。所有 UI/网关只依赖这个接口；真实 DLL 只在
/// [FfiDesktopNative.open] 里加载，widget 测试注入假实现即可。
abstract class DesktopNative {
  bool get isAvailable;
  String get versionText;

  /// 非阻塞：起原生会话线程后立即返回 FFI 错误码。
  int connect({required String host, required int port, required String code});

  bool get sessionRunning;
  int get lastErrorCode;
  String get lastError;

  /// 成功返回正纹理 token；失败返回 0 或负 FFI 错误码。
  int createTexture({required int width, required int height});
  int get textureSharedHandle;
  int resizeTexture({required int width, required int height});
  void releaseTexture();

  bool enableInput(bool enable);
  void releaseAllInput();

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
    _disposed = true;
  }

  void _ensureAlive() {
    if (_disposed) {
      throw StateError('FfiDesktopNative 已 dispose');
    }
  }
}
