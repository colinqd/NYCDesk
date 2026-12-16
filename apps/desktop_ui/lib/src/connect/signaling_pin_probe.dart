import 'dart:ffi';
import 'dart:isolate';

import 'package:ffi/ffi.dart';

import '../../native/ffi.dart' show nycdeskErrUnsupported;

/// 一台信令服务器「我是谁」的探测结果。
///
/// 只有三种结论，且必须能分开：拿到了指纹 / 服务器在但没给能用的身份 / 连不上。
/// 合成一句「失败」会让用户去改一台根本没问题的服务器地址。
sealed class PinProbeResult {
  const PinProbeResult();
}

/// 拿到了指纹（64 位小写十六进制）。**不代表已信任**：信任由用户点确认决定。
final class PinProbeFound extends PinProbeResult {
  const PinProbeFound(this.pin);

  final String pin;
}

/// 连上了但没拿到可用的身份（不是 TLS / 没出示证书 / 指纹形状不对）。
final class PinProbeNoIdentity extends PinProbeResult {
  const PinProbeNoIdentity(this.reason);

  final String reason;
}

/// 连不上（地址错、端口没开、超时、被防火墙挡住）。
final class PinProbeUnreachable extends PinProbeResult {
  const PinProbeUnreachable(this.reason);

  final String reason;
}

/// 读一台信令服务器实际出示的证书指纹（TOFU 的取证动作）。
///
/// 为什么要这一层接口：真实实现要加载 DLL 并做一次 TLS 握手（会阻塞几百毫秒到几秒），
/// 而界面与单测都不该被这件事绑住。测试注入假实现，界面只认「拿到/没身份/连不上」三态。
abstract class SignalingPinProbe {
  /// [addr] 是 `host:port`；调用方已经校验过形状。
  Future<PinProbeResult> probe(String host, int port, {Duration timeout = const Duration(seconds: 6)});
}

/// 真实实现：调用 `nycdesk_probe_signaling_pin`。
///
/// 为什么放在独立 isolate：那条导出会阻塞到握手完成或超时（最多 6 秒），在 UI isolate
/// 上调它等于把窗口冻住 6 秒 —— 用户看到的是「点了没反应」，比报错更糟。
class NativeSignalingPinProbe implements SignalingPinProbe {
  const NativeSignalingPinProbe({this.libraryName = 'nycdesk_ffi.dll'});

  final String libraryName;

  @override
  Future<PinProbeResult> probe(String host, int port,
      {Duration timeout = const Duration(seconds: 6)}) {
    return Isolate.run(() => _probeSync(libraryName, host, port, timeout));
  }
}

/// 同步探测（在后台 isolate 里跑）。抽成顶层函数是为了能被 `Isolate.run` 直接捕获。
PinProbeResult _probeSync(String libraryName, String host, int port, Duration timeout) {
  const int kCapacity = 128;
  DynamicLibrary library;
  try {
    library = DynamicLibrary.open(libraryName);
  } on Object catch (error) {
    return PinProbeNoIdentity('本机没有 $libraryName（$error）');
  }
  final _ProbeDart? native = _lookupProbe(library);
  if (native == null) {
    return const PinProbeNoIdentity('这版 nycdesk_ffi.dll 没有指纹探测导出（需要 0.5.15 及以上）');
  }
  final Pointer<Utf8> hostPtr = host.toNativeUtf8();
  final Pointer<Utf8> outPtr = calloc<Uint8>(kCapacity).cast<Utf8>();
  try {
    final int rc = native(hostPtr, port, timeout.inMilliseconds, outPtr, kCapacity);
    if (rc == nycdeskErrUnsupported) {
      // 原生探测器用这个码明确表示：服务器没有发送可验证的中间 CA 链。
      // 这不是地址不可达，也绝不能退回把叶子证书当信令 CA。
      return const PinProbeNoIdentity('服务器没有随叶子证书发送可验证的中间 CA，无法确认信令身份');
    }
    if (rc != 0) {
      // 0 才是成功。参数/形状问题由调用方保证不会发生，其余状态属于连接或 TLS 探测失败。
      return PinProbeUnreachable('探测失败（错误码 $rc）');
    }
    final String pin = outPtr.toDartString().trim().toLowerCase();
    if (!RegExp(r'^[0-9a-f]{64}$').hasMatch(pin)) {
      return PinProbeNoIdentity('服务器没有出示可用的证书身份');
    }
    return PinProbeFound(pin);
  } finally {
    calloc.free(hostPtr);
    calloc.free(outPtr);
  }
}

typedef _ProbeNative = Int32 Function(
    Pointer<Utf8> host, Uint16 port, Uint32 timeoutMs, Pointer<Utf8> out, Uint32 capacity);
typedef _ProbeDart = int Function(
    Pointer<Utf8> host, int port, int timeoutMs, Pointer<Utf8> out, int capacity);

_ProbeDart? _lookupProbe(DynamicLibrary library) {
  try {
    return library.lookupFunction<_ProbeNative, _ProbeDart>('nycdesk_probe_signaling_pin');
  } on Object {
    return null;
  }
}
