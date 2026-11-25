import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

/// 把 FFI 渲染器的 legacy DXGI 共享句柄注册进 Flutter 引擎纹理表。
///
/// 引擎侧 id 与 FFI 纹理 token 不是一回事：token 是 DLL 内的归属标记，
/// 引擎 id 才是 `Texture(textureId:)` 真正认识的值。注册失败时返回 null，
/// 调用方回退到 token 并显示 PARTIAL 提示（docs/desktop-ffi-v1.md §8）。
abstract class NativeTextureRegistrar {
  const NativeTextureRegistrar();

  /// 成功返回引擎纹理 id（>0）；平台端未接入/注册失败返回 null。
  Future<int?> register({
    required int token,
    required int sharedHandle,
    required int width,
    required int height,
  });

  /// 通知引擎该纹理有新帧可绘制（runner 侧调用 MarkTextureFrameAvailable）。
  Future<void> markFrame(int engineTextureId);

  /// 注销引擎纹理（幂等）。
  Future<void> unregister(int engineTextureId);
}

/// 走 `nycdesk/native_texture` MethodChannel，由 windows/runner 的
/// NativeTextureBridge 处理。任何平台异常都降级为 null，不抛到 UI。
class MethodChannelNativeTextureRegistrar implements NativeTextureRegistrar {
  const MethodChannelNativeTextureRegistrar({
    this.channel = const MethodChannel('nycdesk/native_texture'),
  });

  final MethodChannel channel;

  @override
  Future<int?> register({
    required int token,
    required int sharedHandle,
    required int width,
    required int height,
  }) async {
    try {
      final Object? result = await channel.invokeMethod<int>('register', <String, Object>{
        'token': token,
        'sharedHandle': sharedHandle,
        'width': width,
        'height': height,
      });
      if (result is int && result > 0) {
        return result;
      }
      debugPrint('NativeTextureRegistrar.register 返回非正 id: $result');
      return null;
    } on PlatformException catch (e) {
      // 不静默吞：runner 的 result->Error code（如 D3D11_DEVICE_FAILED /
      // OPEN_SHARED_RESOURCE_FAILED / NO_TEXTURE_REGISTRAR / BAD_ARGUMENT）
      // 现在会出现在运行时日志，便于定位注册链在哪一步失败。
      debugPrint('NativeTextureRegistrar.register 平台失败: ${e.code} ${e.message}');
      return null;
    } on Object catch (e) {
      // 平台端未接入（测试/MissingPlugin）等仍降级，但留下诊断线索。
      debugPrint('NativeTextureRegistrar.register 异常: $e');
      return null;
    }
  }

  @override
  Future<void> markFrame(int engineTextureId) async {
    try {
      await channel.invokeMethod<void>('markFrame', <String, Object>{
        'engineTextureId': engineTextureId,
      });
    } on Object {
      // 通知丢失只影响这一帧；后续帧仍会再次通知。
    }
  }

  @override
  Future<void> unregister(int engineTextureId) async {
    try {
      await channel.invokeMethod<void>('unregister', <String, Object>{
        'engineTextureId': engineTextureId,
      });
    } on Object {
      // 注销失败不该阻断断开流程；native 侧仍会释放纹理。
    }
  }
}

/// 测试/无引擎环境：不注册，调用方保持 PARTIAL 行为。
class NoopNativeTextureRegistrar implements NativeTextureRegistrar {
  const NoopNativeTextureRegistrar();

  @override
  Future<int?> register({
    required int token,
    required int sharedHandle,
    required int width,
    required int height,
  }) async =>
      null;

  @override
  Future<void> markFrame(int engineTextureId) async {}

  @override
  Future<void> unregister(int engineTextureId) async {}
}
