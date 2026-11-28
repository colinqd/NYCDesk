import '../../native/ffi_error_map.dart';
import '../../protocol/gen/errors_gen.dart';
import 'pairing_gateway.dart';

/// 原生后端未加载时的固定提示（不属于协议错误码）。
const String kNativeUnavailableMessage = '原生 FFI 未加载（nycdesk_ffi.dll 缺失或 ABI 不匹配）';

/// 握手超时的固定文案。状态条与配对页共用一条：两处各写一句，用户会以为遇到了两种故障。
const String kPairingTimeoutMessage = '连接超时，请检查地址与配对码后重试';

/// wire 错误码 -> 用户可读文案。协议错误码一律取生成物，手写表只限本端状态。
///
/// `TLS_PIN_MISMATCH` 由会话通道握手内部产生（早于任何协议消息），所以它不在生成物里；
/// 文案必须点名「证书」，否则用户会去查网络，而病根是配置里的 pin 或换了服务器。
String pairingErrorMessage(String wire) {
  if (wire == NativeUnavailablePairingGateway.unavailableWire) {
    return kNativeUnavailableMessage;
  }
  if (wire == kTlsPinMismatchWire) {
    return '服务器证书不匹配（$kTlsPinMismatchWire）：对端证书公钥与配置里的 pin 不一致，'
        '已拒绝建立会话。多半是换了服务器或证书却没换 pin，或端点配置里的 pins 不是这台机器的。';
  }
  final ProtocolErrorCode? code = ProtocolErrorCode.parse(wire);
  if (code == null) {
    return '未知错误（$wire）';
  }
  return '${code.wire}：${code.description}';
}
