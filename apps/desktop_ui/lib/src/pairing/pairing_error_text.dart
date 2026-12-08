import '../../native/ffi_error_map.dart';
import '../../protocol/gen/errors_gen.dart';
import 'pairing_gateway.dart';

/// 原生后端未加载时的固定提示（不属于协议错误码）。
const String kNativeUnavailableMessage = '原生 FFI 未加载（nycdesk_ffi.dll 缺失或 ABI 不匹配）';

/// 握手超时的固定文案。状态条与配对页共用一条：两处各写一句，用户会以为遇到了两种故障。
const String kPairingTimeoutMessage = '连接超时，请检查地址与配对码后重试';

/// 本端没有该设备的会话身份时的文案（2026-12-01，NYCD-82）。
///
/// 必须点名"pin/证书"与"不会退回明文"：用户最容易的误判是把这当成网络故障去重试，
/// 而重试一万次也不会变对——缺的是配置，不是链路。
const String kSessionPinMissingMessage =
    '本端没有该设备的会话 pin/证书，也没有配对码：端点配置里的 session_pins 为空、也没有手填会话 pin，'
    '而认证不能两头都空，无法建立 TLS 会话通道。已拒绝连接（不会退回明文）。';

/// 本机 FFI 没有会话通道 TLS 能力时的文案。与 [kSessionPinMissingMessage] 分开：
/// 一个是"配置缺"，一个是"装了个老库"，处置完全不同（改配置 vs 换 DLL）。
const String kSessionTlsUnsupportedMessage =
    '本机 nycdesk_ffi.dll 没有会话通道 TLS 导出（早于 v1.9），无法校验对端身份，已拒绝连接'
    '（不会退回明文）。';

/// 本机 DLL 没有信令入口时的文案（v1.21）。与 [kSessionTlsUnsupportedMessage] 同一层：
/// 处置是换库，不是检查服务器 —— 说成"连不上服务器"会让人去查网络。
const String kSignalingUnsupportedMessage =
    '本机 nycdesk_ffi.dll 没有信令入口（早于 v1.21），无法经服务器查找被控端；'
    '请升级 nycdesk_ffi.dll，或改用直连。';

/// 连上了却拿不到对端指纹时的文案（v1.19 的 `nycdesk_peer_pin`）。
///
/// 空 pin 那条路的身份证据**只有**这个指纹：拿不到就没法记 TOFU，也没法在下次发现"换了张证书"。
/// 所以它是拒绝而不是告警——一条加密但没有任何身份判据的会话，比明文更危险。
const String kSessionPeerPinMissingMessage =
    '会话已加密，但本机拿不到对端证书指纹（原生库没有 `nycdesk_peer_pin` 导出，或握手没走到那一步），'
    '无法记录/核对对端身份，已断开。请升级 nycdesk_ffi.dll（≥ v1.19）后重试。';

/// wire 错误码 -> 用户可读文案。协议错误码一律取生成物，手写表只限本端状态。
///
/// `TLS_PIN_MISMATCH` 由会话通道握手内部产生（早于任何协议消息），所以它不在生成物里；
/// 文案必须点名「证书」，否则用户会去查网络，而病根是配置里的 pin 或换了服务器。
String pairingErrorMessage(String wire) {
  if (wire == NativeUnavailablePairingGateway.unavailableWire) {
    return kNativeUnavailableMessage;
  }
  if (wire == kSessionPinMissingWire) {
    return kSessionPinMissingMessage;
  }
  if (wire == kSessionTlsUnsupportedWire) {
    return kSessionTlsUnsupportedMessage;
  }
  if (wire == kSessionPeerPinMissingWire) {
    return kSessionPeerPinMissingMessage;
  }
  if (wire == kSignalingUnsupportedWire) {
    return kSignalingUnsupportedMessage;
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
