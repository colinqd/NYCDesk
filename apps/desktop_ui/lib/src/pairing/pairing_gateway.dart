import 'dart:async';

/// 会话摘要。本阶段只由网关/预览产生，不代表已建立真实连接。
class SessionSummary {
  const SessionSummary({
    required this.host,
    required this.port,
    required this.deviceName,
    required this.tlsVersion,
    required this.pinStatus,
    this.simulated = false,
  });

  final String host;
  final int port;
  final String deviceName;
  final String tlsVersion;
  final String pinStatus;

  /// true 表示界面预览数据，未建立真实连接。
  final bool simulated;
}

/// 配对请求（host/port 已通过表单校验）。
class PairingRequest {
  const PairingRequest({
    required this.host,
    required this.port,
    required this.code,
  });

  final String host;
  final int port;
  final String code;
}

/// 配对结果。失败时只带 wire 错误码，文案由 UI 层映射。
sealed class PairingResult {
  const PairingResult();
}

class PairingSuccess extends PairingResult {
  const PairingSuccess(this.session);

  final SessionSummary session;
}

class PairingFailure extends PairingResult {
  const PairingFailure(this.wire);

  final String wire;
}

class PairingTimeout extends PairingResult {
  const PairingTimeout();
}

class PairingCancelled extends PairingResult {
  const PairingCancelled();
}

/// 配对网关。P2-A 静态阶段只有「未接入」与「预览」两种实现；
/// W1.5/W2.1/W2.2 冻结后再接真实原生后端。
abstract class PairingGateway {
  Future<PairingResult> pair(PairingRequest request);
}

/// 生产默认：原生配对后端尚未接入。
class NativeUnavailablePairingGateway implements PairingGateway {
  const NativeUnavailablePairingGateway();

  static const String unavailableWire = 'NATIVE_BACKEND_UNAVAILABLE';

  @override
  Future<PairingResult> pair(PairingRequest request) async {
    return const PairingFailure(unavailableWire);
  }
}

/// 界面预览：返回模拟数据，不建立任何连接。
class DemoPairingGateway implements PairingGateway {
  const DemoPairingGateway();

  @override
  Future<PairingResult> pair(PairingRequest request) async {
    await Future<void>.delayed(const Duration(milliseconds: 300));
    return PairingSuccess(
      SessionSummary(
        host: request.host,
        port: request.port,
        deviceName: '预览设备（模拟）',
        tlsVersion: '未协商',
        pinStatus: '未设置',
        simulated: true,
      ),
    );
  }
}
