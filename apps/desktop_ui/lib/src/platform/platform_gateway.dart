import '../../native/desktop_native.dart';
import '../camera/camera_ffi_gateway.dart';
import '../camera/camera_window.dart';
import '../pairing/ffi_pairing_gateway.dart';
import '../pairing/pairing_gateway.dart';
import '../transfer/file_transfer.dart';
import '../clipboard/clipboard.dart';
import '../transfer/file_transfer_ffi.dart';
import '../trust/desktop_trust.dart' show VerifySignature;
import '../trust/dev_trust.dart';

/// 一套生产网关：配对与会话外设共用**同一个** FFI 实例。
///
/// 为什么必须共用：文件通道挂在会话线程上（`ClientConfig.file_transfer`），
/// 另开一个 `FfiDesktopNative` 就是第二个会话、第二个 `nycdesk_create`，
/// 传的既不是这条会话也不是这条链路。
class PlatformGateways {
  const PlatformGateways({
    required this.pairing,
    this.fileTransfer,
    this.camera,
    this.audioChannel,
    this.videoChannel,
    this.hostAudioChannel,
    this.privacyScreenChannel,
    this.lockScreenChannel,
    this.unlockServiceChannel,
    this.unlockChannel,
    this.recordingChannel,
    this.clipboardChannel,
    this.manifestVerifier,
  });

  final PairingGateway pairing;

  /// manifest 验签原语（v1.11），来自同一个 `NycdeskFfi` 实例；null = 老 DLL / 未加载。
  final VerifySignature? manifestVerifier;

  /// 原生库缺失或 ABI 太老（没有 v1.16 的 transfer 导出）时为 null：
  /// 界面据此禁用「发送文件…」，而不是给一个按下去必失败的按钮。
  final FileTransferGateway? fileTransfer;

  /// 原生库没有 v1.20 的摄像头导出时为 null：界面据此不显示摄像头入口，
  /// 而不是给一个按下去必失败的按钮（NYCD-140 之前这里恒为 null，
  /// 于是「主控端有摄像头功能」只是文档里的话）。
  final CameraGateway? camera;

  /// 声音通道（v1.22）：本机播放后端 + audio_* 导出都在时为非 null。
  /// null = 本版本没有声音能力（Linux 桌面壳 / 老 DLL），界面不显示入口。
  final AudioChannel? audioChannel;

  /// 画面开关通道（schema_rev 36，NYCD-433 任务 B）。老 DLL 为 null（lane 退回本地行为）。
  final VideoControlChannel? videoChannel;

  /// 被控端外放静音通道（v1.22）。与声音通道**独立**：本端没有播放设备照样能请对端静音。
  final HostAudioChannel? hostAudioChannel;

  /// 隐私屏通道（v1.32，schema_rev 12）。null = 老 DLL 没有这组导出，界面不显示入口。
  final PrivacyScreenChannel? privacyScreenChannel;

  /// 锁屏远端通道（v1.34，schema_rev 12/13/32）。null = 老 DLL 没有这组导出，界面不显示入口。
  final LockScreenChannel? lockScreenChannel;

  /// 被控端解锁服务通道（v1.35，schema_rev 14）。null = 老 DLL 没有这组导出，界面不显示入口。
  final UnlockServiceChannel? unlockServiceChannel;

  /// 远程解锁通道（v1.36，schema_rev 14）：把被控端 Windows 口令送过去解锁其锁屏会话。
  /// null = 老 DLL 没有这组导出，界面不显示解锁入口。
  final UnlockChannel? unlockChannel;

  /// 录像通道（v1.37）：把主控端收到的压缩帧旁路写成 MP4。null = 老 DLL 没有这组导出，
  /// 界面不显示录制入口。
  final RecordingChannel? recordingChannel;

  /// 剪贴板通道（v1.27，schema_rev 34）。null = 老 DLL 没有这组导出，界面不显示剪贴板区。
  /// 与文件通道**独立**：剪贴板里可能有密码，而"能传文件"不等于"同意同步剪贴板"。
  final ClipboardChannel? clipboardChannel;
}

/// 生产入口：Windows/Linux 上尝试加载对应平台的原生库（`nycdesk_ffi.dll` /
/// `libnycdesk_ffi.so`）；失败则降级为显式的「原生后端未接入」网关
/// （页面会显示 `NATIVE_BACKEND_UNAVAILABLE`，不伪造成功）。
///
/// [libraryName] 只用于测试/特殊部署注入准确路径；缺省按平台给库名。
/// 这个函数只在 `main()` 调用，widget 测试不要调用它。
PlatformGateways createPlatformGateways({String? libraryName}) {
  final FfiDesktopNative? native = FfiDesktopNative.tryOpen(libraryName);
  if (native == null) {
    return const PlatformGateways(pairing: NativeUnavailablePairingGateway());
  }
  // 生产用可取消的常驻会话；老 DLL 缺少新符号时网关自动降级到一轮会话。
  //
  // 明文只由显式开发请求打开（`NYCDESK_ALLOW_PLAINTEXT=1`，且 release 构建里恒为 false）。
  // 默认 false 时"没有会话 pin"是**拒绝**——与 Android 的 `SessionTransport.Refused` 同口径。
  return PlatformGateways(
    pairing: FfiPairingGateway(
      native: native,
      persistentSession: true,
      allowInsecurePlaintext: allowInsecurePlaintext(),
    ),
    fileTransfer: FfiFileTransferGateway(native),
    // 摄像头与文件通道一样是**挂在会话线程上的另一条能力**：没有导出就没有入口。
    camera: FfiCameraGateway(channel: native),
    // 声音与静音各是一条独立能力：没有导出（老 DLL）就没有入口。
    audioChannel: native,
    videoChannel: native,
    hostAudioChannel: native,
    privacyScreenChannel: native,
    lockScreenChannel: native,
    unlockServiceChannel: native,
    unlockChannel: native,
    recordingChannel: native,
    clipboardChannel: native,
    manifestVerifier: native.manifestVerifier,
  );
}
