import '../protocol/gen/errors_gen.dart';
import 'ffi.dart';

/// 会话通道 TLS 的身份失败码（不是协议错误码：它产生在握手内部，早于任何协议消息）。
///
/// 与 Go 服务端 `wire.FailurePinMismatch`、Android `TlsPin` 的异常前缀、native stderr 的
/// `TLS_PIN_MISMATCH` 同一个字符串，三端日志可以直接对照。
const String kTlsPinMismatchWire = 'TLS_PIN_MISMATCH';

/// FFI 错误码 -> 生成物 `ProtocolErrorCode` 的 wire 值（或本端的 [kTlsPinMismatchWire]）。
///
/// 文案仍由 `pairingErrorMessage()` 从生成物读取；本表只做**映射**，不写业务文案
/// （docs/desktop-ffi-v1.md §4 的冻结映射）。
String wireForFfiError(int code) {
  switch (code) {
    case nycdeskErrTlsPinMismatch:
      return kTlsPinMismatchWire;
    case nycdeskErrTimeout:
      return ProtocolErrorCode.timeout.wire;
    case nycdeskErrAuth:
      return ProtocolErrorCode.pairCodeInvalid.wire;
    case nycdeskErrIo:
      return ProtocolErrorCode.networkUnreachable.wire;
    case nycdeskErrRelayRejected:
      // v1.24：中继拒票。不能并进 networkUnreachable —— 用户的下一步不同（换票/重连一次
      // 拿到新票，而不是"检查网络"），文案也不同（见生成物里 RELAY_REJECTED 的说明）。
      return ProtocolErrorCode.relayRejected.wire;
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
      // v1.18 的 -12/-13（ACCESS_DENIED / ALREADY_EXISTS）只在落盘/文件路径上产生，
      // 不经过配对流程；这里不给它们编一个 wire 码 —— 协议里没有这两条，
      // 自造一个只会让"这条错误从哪来"更难查。
      return ProtocolErrorCode.internal.wire;
  }
}
