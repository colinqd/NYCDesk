import '../../protocol/gen/errors_gen.dart';
import 'pairing_gateway.dart';

/// 原生后端未加载时的固定提示（不属于协议错误码）。
const String kNativeUnavailableMessage = '原生 FFI 未加载（nycdesk_ffi.dll 缺失或 ABI 不匹配）';

/// wire 错误码 -> 用户可读文案。协议错误码一律取生成物，手写表只限本端状态。
String pairingErrorMessage(String wire) {
  if (wire == NativeUnavailablePairingGateway.unavailableWire) {
    return kNativeUnavailableMessage;
  }
  final ProtocolErrorCode? code = ProtocolErrorCode.parse(wire);
  if (code == null) {
    return '未知错误（$wire）';
  }
  return '${code.wire}：${code.description}';
}
