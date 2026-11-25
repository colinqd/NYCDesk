import 'dart:async';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart';

/// 会话摘要。
///
/// `simulated == true` 表示界面预览；`nativeBacked == true` 表示 FFI v1 会话
/// （既有 runner 跑完一轮握手/配对后返回，长驻视频流为 DEFERRED，见
/// `docs/desktop-ffi-v1.md` §8）。
class SessionSummary {
  const SessionSummary({
    required this.host,
    required this.port,
    required this.deviceName,
    required this.tlsVersion,
    required this.pinStatus,
    this.simulated = false,
    this.nativeBacked = false,
    this.textureId,
    this.textureSharedHandle = 0,
    this.textureRegistered = false,
    this.sessionRunning = false,
    this.persistent = false,
    this.remoteWidth,
    this.remoteHeight,
  });

  final String host;
  final int port;
  final String deviceName;
  final String tlsVersion;
  final String pinStatus;

  /// true 表示界面预览数据，未建立真实连接。
  final bool simulated;

  /// true 表示来自 `nycdesk_ffi.dll` 的真实会话。
  final bool nativeBacked;

  /// FFI 渲染器给出的纹理 token；null = 没有原生纹理（预览/后端不可用）。
  final int? textureId;

  /// NT 共享句柄（0 = 无）。引擎侧注册需要它，见 docs §8。
  final int textureSharedHandle;

  /// 是否已把共享句柄注册给 Flutter 引擎：true 时 [textureId] 是引擎 id，
  /// false 时 [textureId] 是 DLL token（仅占位，界面显示 PARTIAL）。
  final bool textureRegistered;

  /// 原生会话线程是否仍在运行（进入会话壳时的快照）。
  final bool sessionRunning;

  /// 是否为可取消的常驻会话（nycdesk_connect_persistent）。
  final bool persistent;

  /// 远端画面分辨率（来自 `session.start` / `session.config`）；未知时 null。
  ///
  /// 用途只有一个：让画面按真实比例 letterbox，并让点击坐标相对画面内容矩形
  /// 归一化。为 null 时退回 16:9 —— 画面仍不变形，只是黑边宽窄可能与实际不符。
  final int? remoteWidth;
  final int? remoteHeight;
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

/// 配对网关。生产实现是 `FfiPairingGateway`；预览/未接入实现保留给测试与降级。
abstract class PairingGateway {
  const PairingGateway();

  Future<PairingResult> pair(PairingRequest request);

  /// 释放原生会话资源（断开、释放纹理、抬起按键）。默认无操作。
  Future<void> disconnect() async {}

  /// 抬起本端按下的全部键（不结束会话）。默认无操作。
  void releaseInput() {}

  /// 主控端输入注入（v1.3 常驻会话）；默认不支持，生产网关覆写为转发到 native。
  int sendInput(DesktopInputEvent event) => nycdeskErrUnsupported;

  /// 主控端文本注入（v1.4 `session.text`）；默认不支持。
  ///
  /// 与 [sendInput] 是两条不同通道：按键走扫描码（受远端布局约束，打不出中文），
  /// 文本走 Unicode 注入。输入法必须用这一条。
  int sendText(String text, {int replaceLen = 0}) => nycdeskErrUnsupported;
}

/// 生产默认：原生配对后端尚未接入。
class NativeUnavailablePairingGateway extends PairingGateway {
  const NativeUnavailablePairingGateway();

  static const String unavailableWire = 'NATIVE_BACKEND_UNAVAILABLE';

  @override
  Future<PairingResult> pair(PairingRequest request) async {
    return const PairingFailure(unavailableWire);
  }
}

/// 界面预览：返回模拟数据，不建立任何连接。
class DemoPairingGateway extends PairingGateway {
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
