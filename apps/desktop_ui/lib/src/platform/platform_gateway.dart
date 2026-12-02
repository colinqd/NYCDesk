import '../../native/desktop_native.dart';
import '../pairing/ffi_pairing_gateway.dart';
import '../pairing/pairing_gateway.dart';
import '../trust/dev_trust.dart';

/// 生产入口：Windows/Linux 上尝试加载对应平台的原生库（`nycdesk_ffi.dll` /
/// `libnycdesk_ffi.so`）；失败则降级为显式的「原生后端未接入」网关
/// （页面会显示 `NATIVE_BACKEND_UNAVAILABLE`，不伪造成功）。
///
/// [libraryName] 只用于测试/特殊部署注入准确路径；缺省按平台给库名。
/// 这个函数只在 `main()` 调用，widget 测试不要调用它。
PairingGateway createPlatformPairingGateway({String? libraryName}) {
  final DesktopNative? native = FfiDesktopNative.tryOpen(libraryName);
  if (native == null) {
    return const NativeUnavailablePairingGateway();
  }
  // 生产用可取消的常驻会话；老 DLL 缺少新符号时网关自动降级到一轮会话。
  //
  // 明文只由显式开发请求打开（`NYCDESK_ALLOW_PLAINTEXT=1`，且 release 构建里恒为 false）。
  // 默认 false 时"没有会话 pin"是**拒绝**——与 Android 的 `SessionTransport.Refused` 同口径。
  return FfiPairingGateway(
    native: native,
    persistentSession: true,
    allowInsecurePlaintext: allowInsecurePlaintext(),
  );
}
