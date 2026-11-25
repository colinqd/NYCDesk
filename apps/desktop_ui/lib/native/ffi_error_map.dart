import '../protocol/gen/errors_gen.dart';
import 'ffi.dart';

/// FFI 错误码 -> 生成物 `ProtocolErrorCode` 的 wire 值。
///
/// 文案仍由 `pairingErrorMessage()` 从生成物读取；本表只做**映射**，不写业务文案
/// （docs/desktop-ffi-v1.md §4 的冻结映射）。
String wireForFfiError(int code) {
  switch (code) {
    case nycdeskErrTimeout:
      return ProtocolErrorCode.timeout.wire;
    case nycdeskErrAuth:
      return ProtocolErrorCode.pairCodeInvalid.wire;
    case nycdeskErrIo:
      return ProtocolErrorCode.networkUnreachable.wire;
    case nycdeskErrBusy:
    case nycdeskErrAlreadyRunning:
      return ProtocolErrorCode.busy.wire;
    case nycdeskErrUnsupported:
      return ProtocolErrorCode.capabilityUnsupported.wire;
    case nycdeskErrNotFound:
      return ProtocolErrorCode.deviceOffline.wire;
    case nycdeskErrInvalidArgument:
    case nycdeskErrInternal:
    case nycdeskErrNoInstance:
      return ProtocolErrorCode.internal.wire;
    default:
      return ProtocolErrorCode.internal.wire;
  }
}
