import 'dart:async';
import 'dart:ui' as ui;

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../transfer/file_manager_ffi.dart' show FileManagerChannel;
import '../transfer/file_transfer_ffi.dart' show RemoteTransferChannel;
import '../../native/ffi.dart';
import '../../native/relative_pointer.dart';
import '../session/remote_cursor.dart';

/// 本端**拒绝建立会话**时的错误码（不属于协议错误码：拒绝发生在拨号之前，没有对端可问）。
///
/// 与 `NATIVE_BACKEND_UNAVAILABLE` 同一个层级：它们描述的是"本端为什么连不了"，
/// 而不是"对端回了什么"。分成两条而不是一条，因为处置完全不同——缺配置要去补
/// `session_pins`，DLL 太老要去换库。
const String kSessionPinMissingWire = 'SESSION_PIN_MISSING';
const String kSessionTlsUnsupportedWire = 'SESSION_TLS_UNSUPPORTED';

/// 本机 DLL 没有信令入口（早于 v1.21）。与 [kSessionTlsUnsupportedWire] 同一层：
/// 它说的是"装了个老库"，不是"服务器拒绝了"——处置是换库，不是重试。
const String kSignalingUnsupportedWire = 'SIGNALING_UNSUPPORTED';

/// 连上了，但**拿不到对端身份**（本机 DLL 没有 `nycdesk_peer_pin` 导出，或它还没观测到证书）。
///
/// 为什么这必须是失败而不是"先用着"：没有 pin 的 TLS 只挡被动窃听、挡不住冒充，而它看起来
/// 是安全的。空 pin 这条路的前提就是"身份由配对码认、由对端指纹记下来"——记不下来就不该继续。
const String kSessionPeerPinMissingWire = 'SESSION_PEER_PIN_MISSING';

/// 会话通道实际用的传输。
///
/// 为什么必须是枚举而不是一串文案：旧实现的 `tlsVersion` 是写死的“已协商”，
/// 于是**明文会话在界面上也显示成加密**。传输方式只能由真正拨号的那一层如实写进来。
enum SessionTransport {
  /// 会话通道 TLS 1.3，且已按配置的 pin 校验过对端证书。
  tls,

  /// 会话通道 TLS 1.3，**没有 pin**：身份由配对码（SRP-6a）认，对端指纹由
  /// `nycdesk_peer_pin` 交出（v1.19）。与 [tls] 分开，界面才写得清"凭什么信对端"。
  tlsUnpinned,

  /// 明文 TCP。只允许出现在**显式开发开关**打开时（`NYCDESK_ALLOW_PLAINTEXT=1`），
  /// 而且界面必须把它显示出来——静默明文是本项目明令禁止的状态。
  /// 2026-12-01（NYCD-82）之前"没有 pin"会自动落到这一档，现在那是拒绝。
  plaintext,
}

/// 这次会话经信令服务器的事实（v1.21 `nycdesk_signaling_info`）。
///
/// 为什么要有它：「详情」必须能回答三件事——这次经没经服务器、服务端 pin 校验过没有、
/// 最终走的哪条通道。三件事都在建链那一层才知道，壳自己按配置猜会猜错
/// （申请了中继但服务器没给票、回落直连，就是最好猜错的一种）。
@immutable
class SignalingInfo {
  const SignalingInfo({
    this.server = '',
    this.endpoint = '',
    this.serverPinVerified = false,
    this.lookupMs = 0,
    this.channel = SignalChannelCode.unknown,
  });

  /// 信令服务器（host:port）。
  final String server;

  /// 最终拨到的被控端地址（host:port）；中继时为空。
  final String endpoint;

  /// 服务端证书是否已按 pin 校验通过。false = 没校验成，界面必须写明。
  final bool serverPinVerified;

  /// 配对码 lookup 的往返毫秒；0 = 未测量。
  final int lookupMs;

  /// 最终走的通道。取不到时是 [SignalChannelCode.unknown]（"未报告"），不是"直连"。
  final SignalChannelCode channel;

  /// 通道的中文名（"直连/打洞/中继/未报告"）。
  String get channelLabel => channel.label;
}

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
    required this.transport,
    this.plaintextReason,
    this.pinSourceLabel,
    this.pinUsed,
    this.peerPin,
    this.simulated = false,
    this.nativeBacked = false,
    this.textureId,
    this.textureSharedHandle = 0,
    this.textureRegistered = false,
    this.sessionRunning = false,
    this.persistent = false,
    this.remoteWidth,
    this.remoteHeight,
    this.signaling,
  });

  final String host;
  final int port;
  final String deviceName;

  /// 这条会话通道到底是不是加密的（来自拨号层的返回值，不是猜测）。
  final SessionTransport transport;

  /// [transport] 为明文时的原因（老 DLL / 配置里没有 pin）。TLS 时为 null。
  final String? plaintextReason;

  /// pin 来自哪一层（内置默认 / 本地配置 / 用户填写）；明文会话为 null。
  final String? pinSourceLabel;

  /// 实际通过握手校验的那条 pin（多 pin 轮换时可能与配置里的第一条不同）。
  final String? pinUsed;

  /// 这次握手**观测到的**对端证书 SPKI（64 位 hex，v1.19 `nycdesk_peer_pin`）。
  ///
  /// null = 本机 DLL 没有这条导出 / 没观测到。首次连接（没有 pin）靠它把对端身份记进簿：
  /// 以前这件事由"再握一次手"完成，现在由这条钩子给出，那次多余握手已经删掉。
  final String? peerPin;

  /// 界面一行状态：说清“加密没有、身份校验过没有”。
  ///
  /// **不带明文原因**：那条原因由会话页的「会话通道为明文」警告卡持有（那里是错误态，
  /// 有图标、有后果、有原因），拼进这一行会让同一屏出现两遍同一句话。
  String get transportLabel {
    if (transport == SessionTransport.tlsUnpinned) {
      return 'TLS 1.3 · 身份由配对码认证${peerPin == null ? '' : ' · 对端 ${peerPin!.substring(0, 8)}…'}';
    }
    if (transport == SessionTransport.tls) {
      final String source = pinSourceLabel == null ? '' : '（来源：$pinSourceLabel）';
      return 'TLS 1.3 · 服务端 pin 已校验$source';
    }
    return '明文（未加密）· pin 未校验';
  }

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

  /// 经信令服务器时的解析事实；null = 直连（或后端不报）。
  final SignalingInfo? signaling;
}

/// 配对请求（host/port 已通过表单校验）。
class PairingRequest {
  const PairingRequest({
    required this.host,
    required this.port,
    required this.code,
    this.sessionPins = const <String>[],
    this.sessionPinSourceLabel,
  });

  final String host;
  final int port;
  final String code;

  /// 端点配置 `session_pins` 解析出的**会话通道**对端证书 SPKI pin（1..kMaxPins 条）。
  ///
  /// 空 = 本端没有 pin：这时**身份由 [code]（SRP-6a）承担**，仍然走 TLS（v1.19，方案 §P1）。
  /// 它与信令的 `pins` 是两张不同的证书，**不互相回退**。
  /// 空 pin + 空码 = 没有任何身份判据 → 拒绝（"没有身份"不能自己变成"那就明文吧"）。
  /// 明文只剩一条入口：显式的开发开关（`NYCDESK_ALLOW_PLAINTEXT=1`）。
  final List<String> sessionPins;

  final String? sessionPinSourceLabel;
}

/// 经信令服务器连接的请求（server 与 code 都已通过表单校验）。
///
/// 与 [PairingRequest] 分开而不是复用它：两者的 host 是**不同对象**——
/// 直连的 host 是被控端，信令的 host 是服务器。共用一个类正是 NYCD-151 那次
/// 「把信令地址当成被控端去拨」的入口。
class SignalingPairingRequest {
  const SignalingPairingRequest({
    required this.serverHost,
    required this.serverPort,
    required this.code,
    required this.serverPin,
    this.sessionPinSourceLabel,
  });

  final String serverHost;
  final int serverPort;

  /// 规范化后的配对码（大写、无分隔符）。
  final String code;

  /// 信令服务器**中间 CA** 的 SPKI（64 位 hex）。空 = 本端没有服务端身份，必须拒绝：
  /// 不校验服务端就等于"谁都能冒充服务器并告诉你被控端在哪"。
  final String serverPin;

  /// 身份来源标签（"运维下发 / TOFU"等），只用于会话摘要上那一行。
  final String? sessionPinSourceLabel;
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
  const PairingFailure(this.wire, {this.peerPin, this.detail});

  final String wire;

  /// 原生库给的**具体**原因（例如"信令服务器证书与配置的 pin 不匹配"、
  /// "配对码不对或已失效（服务器：PAIR_CODE_INVALID）"）。
  ///
  /// 为什么不能只靠 [wire]：ABI 的错误码只有十来个，而信令这一跳的失败态有五种以上；
  /// 折叠成一句固定文案就等于把"码错/服务器没了/被控端下线"说成同一件事。
  final String? detail;

  /// 失败时对端**实际出示**的指纹（v1.19）：错 pin / 身份变化时，这是用户改配置唯一的依据。
  /// null = 拿不到（本机 DLL 没有这条导出，或握手没走到能看到证书那一步）。
  final String? peerPin;
}

class PairingTimeout extends PairingResult {
  const PairingTimeout();
}

class PairingCancelled extends PairingResult {
  const PairingCancelled();
}

/// 光标的只读来源（schema_rev 26）。null 实现 = 本版本没有光标通道（老 DLL / 测试夹具）。
///
/// 为什么单独抽一个接口而不是塞进 [PairingGateway]：会话页每 16 ms 轮询一次光标快照 ——
/// 60 Hz 的连续状态不能被"帧到了"这种事件驱动（视频掉到 3 fps 时光标就冻住了，
/// 那正是 NYCD-200 的病灶）。网关实现它只需要两条转发。
abstract class CursorSource {
  CursorSnapshot? get cursorSnapshot;

  Uint8List? cursorPixels(int length);
}

/// 会话进行中的实时状态。
///
/// 为什么配对成功之后还需要它：`SessionSummary` 是配对那一刻的快照，而远端的分辨率
/// 只有收到首帧才知道，纹理也要随之重建（重建后引擎纹理 id 会变）。这些变化只能走
/// 实时通道，否则会话页永远拿 1280×720 的比例与一个已经失效的纹理 id。
@immutable
class SessionLiveState {
  const SessionLiveState({
    this.textureId,
    this.remoteWidth,
    this.remoteHeight,
    this.frameError,
    this.remoteCursorBaked = false,
    this.inputRejected = 0,
    this.inputDeliveryErrors = 0,
    this.inputRttMs = 0,
    this.receivedFps = 0,
    this.displays = const <RemoteDisplay>[],
    this.selectedDisplayId = 0,
    this.sessionRunning,
    this.sessionError,
  });

  /// 当前的引擎纹理 id（resize 后重新注册会变）；null 表示沿用配对时的值。
  final int? textureId;

  /// 远端真实帧尺寸（来自 DLL 的 FRAME_READY）；null 表示还没收到帧。
  final int? remoteWidth;
  final int? remoteHeight;

  /// 帧级失败原因文案；null 表示画面正常（或还没收到失败）。
  final String? frameError;

  /// 被控端采集是否把**光标**画进了帧（schema_rev 7）。锁定态据此决定藏不藏本地光标：
  /// 藏了而画面里又没有光标，用户一个光标都看不见。
  ///
  /// 默认 false = 未上报/不画；宁可多一个本地光标，也不能让用户失去唯一的视觉反馈。
  final bool remoteCursorBaked;

  /// 被控端**拒收**的输入条数（累计，Q1）。
  final int inputRejected;

  /// 被控端收下了但**注入没成功**的条数（累计；UIPI 拦截、桌面切换）。
  final int inputDeliveryErrors;

  /// 输入往返延迟（毫秒，Q2）；0 = 还没测到样本。
  final int inputRttMs;

  /// 本端**实际收到**的帧率（整数，按统计轮询间隔折算）。与"被控端编码帧率"不是一回事：
  /// 它把链路丢帧、解码失败都算进去，正好是用户看到的那个数。
  /// 0 = 还没测到（首个采样窗口未满）。
  final int receivedFps;

  /// 对端屏表（schema_rev 10，来自被控端 `session.start.displays`）。
  ///
  /// 空列表 = 旧被控端未上报 / 单屏 / 还没收到 START —— 三种情况界面处置相同：
  /// **不给**选屏入口，输入 `display_id` 恒 0，与多屏支持之前完全一致。
  final List<RemoteDisplay> displays;

  /// 当前选中的目标屏（0 = 主屏）。只可能在 [displays] 多于一块时非 0。
  final int selectedDisplayId;

  /// 会话线程此刻是否还在跑（来自 CONNECTED / DISCONNECTED / FAILED 事件）。
  ///
  /// null = 这条流还没报过（老 DLL / 假后端）—— 调用方必须退回 [SessionSummary] 的
  /// 快照值。为什么摘要不够：摘要是**配对那一刻**拍的，远端断开以后它永远写着「进行中」。
  final bool? sessionRunning;

  /// 「连上了」的**事实**判据（COL-248）。
  ///
  /// 为什么不用本端计时：现场是「界面报连接失败，画面其实已经出来了」—— 一次本地等待
  /// 的结论不能否定一个已经存在的事实。两条都算：原生报告会话已跑起来（srp_ok 之后），
  /// 或者已经解出远端帧（首帧）。
  bool get indicatesConnected => (sessionRunning ?? false) || remoteWidth != null;

  /// 会话级失败文案（FAILED 事件）。null = 这一轮没有失败。
  final String? sessionError;

  SessionLiveState copyWith({
    int? textureId,
    int? remoteWidth,
    int? remoteHeight,
    String? frameError,
    bool clearFrameError = false,
    bool? remoteCursorBaked,
    int? inputRejected,
    int? inputDeliveryErrors,
    int? inputRttMs,
    int? receivedFps,
    List<RemoteDisplay>? displays,
    int? selectedDisplayId,
    bool? sessionRunning,
    String? sessionError,
    bool clearSessionError = false,
  }) {
    return SessionLiveState(
      textureId: textureId ?? this.textureId,
      remoteWidth: remoteWidth ?? this.remoteWidth,
      remoteHeight: remoteHeight ?? this.remoteHeight,
      frameError: clearFrameError ? null : (frameError ?? this.frameError),
      remoteCursorBaked: remoteCursorBaked ?? this.remoteCursorBaked,
      inputRejected: inputRejected ?? this.inputRejected,
      inputDeliveryErrors: inputDeliveryErrors ?? this.inputDeliveryErrors,
      inputRttMs: inputRttMs ?? this.inputRttMs,
      receivedFps: receivedFps ?? this.receivedFps,
      displays: displays ?? this.displays,
      selectedDisplayId: selectedDisplayId ?? this.selectedDisplayId,
      sessionRunning: sessionRunning ?? this.sessionRunning,
      sessionError: clearSessionError ? null : (sessionError ?? this.sessionError),
    );
  }
}

/// 恒定不变的实时状态（预览/测试网关用），不分配、不通知。
class _StaticLiveState extends ValueListenable<SessionLiveState> {
  const _StaticLiveState();

  @override
  SessionLiveState get value => const SessionLiveState();

  @override
  void addListener(VoidCallback listener) {}

  @override
  void removeListener(VoidCallback listener) {}
}

/// 配对网关。生产实现是 `FfiPairingGateway`；预览/未接入实现保留给测试与降级。
abstract class PairingGateway {
  const PairingGateway();

  Future<PairingResult> pair(PairingRequest request);

  /// 经信令服务器连接（v1.21）。默认不支持：预览/未接入实现没有信令能力，
  /// 界面据 [signalingCapable] 决定画不画入口。
  Future<PairingResult> pairViaSignaling(SignalingPairingRequest request) async =>
      const PairingFailure(kSignalingUnsupportedWire);

  /// 本网关能不能经信令服务器连接。false = 界面必须说"本端连不了"，不画假入口。
  bool get signalingCapable => false;

  /// 文件管理通道（schema_rev 31，NYCD-264）。默认 null：预览/测试网关没有原生文件通道，
  /// 界面据此把被控端一栏显示成「等待能力层」而不是一块空白。
  FileManagerChannel? get fileManagerChannel => null;

  /// 跨机复制通道（v1.28，NYCD-416）。默认 null：预览/测试网关没有原生传输通道，
  /// 文件管理器据此把跨机复制保持灰并说明缺哪一段。
  RemoteTransferChannel? get transferChannel => null;

  /// 释放原生会话资源（断开、释放纹理、抬起按键）。默认无操作。
  Future<void> disconnect() async {}

  /// 抬起本端按下的全部键（不结束会话）。默认无操作。
  void releaseInput() {}

  /// 主控端输入注入（v1.3 常驻会话）；默认不支持，生产网关覆写为转发到 native。
  int sendInput(DesktopInputEvent event) => nycdeskErrUnsupported;

  /// 切到 [displayId] 这块屏（v1.12）。默认不支持：预览/测试网关没有对端屏表，
  /// 也就永远不该给出选择入口。
  int selectDisplay(int displayId) => nycdeskErrUnsupported;

  /// 会话进行中的实时状态（远端帧尺寸 / 引擎纹理 id / 帧级失败）。
  /// 默认恒定不变：预览与测试网关不需要真实帧反馈。
  ValueListenable<SessionLiveState> get liveState => const _StaticLiveState();

  /// 主控端文本注入（v1.4 `session.text`）；默认不支持。
  ///
  /// 与 [sendInput] 是两条不同通道：按键走扫描码（受远端布局约束，打不出中文），
  /// 文本走 Unicode 注入。输入法必须用这一条。
  /// [coveredKey]：这段上屏是哪个物理键的副本（set-1 扫描码；0 = 不是按键产生的）。
  /// 被控端据此丢掉「同一物理键在两条通道上各来一遍」的重复（见 schema_rev 18）。
  int sendText(String text, {int replaceLen = 0, int coveredKey = 0}) => nycdeskErrUnsupported;

  /// 文本通道能否携带 [sendText] 的 coveredKey 去重凭据（DLL ABI ≥ v1.15）。
  ///
  /// 不能时不发凭据、由客户端自己丢副本 —— 换句话说，这时 [sendText] 的 coveredKey
  /// 必须当成 0 处理，否则同一个字符会在远端出现两次。
  bool get supportsTextKeyDedup => false;

  /// 鼠标锁定态的相对位移通道（FFI v1.5）。
  ///
  /// null = 当前网关没有原生后端（预览/测试）或 DLL 太老：会话页据此**隐藏**锁定入口，
  /// 而不是给一个按下去只会失败的按钮。
  RelativePointerTransport? get relativePointer => null;

  /// Linux 的 CPU 上屏帧（Flutter Linux embedder 没有外部纹理接口）。
  ///
  /// null = 当前平台/后端不走 CPU 路径：Windows 用共享纹理，预览网关没有画面。
  /// 会话页据此回落到原有纹理/占位行为，Windows 的渲染路径不受影响。
  ValueListenable<ui.Image?>? get cpuFrames => null;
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

  /// 预览也要能切到信令那一组字段：否则"这个方式长什么样"只能靠想象。
  @override
  bool get signalingCapable => true;

  @override
  Future<PairingResult> pairViaSignaling(SignalingPairingRequest request) async {
    await Future<void>.delayed(const Duration(milliseconds: 300));
    return PairingSuccess(
      SessionSummary(
        host: request.serverHost,
        port: request.serverPort,
        deviceName: '预览设备（模拟）',
        transport: SessionTransport.plaintext,
        plaintextReason: '界面预览：没有建立任何连接',
        simulated: true,
        signaling: SignalingInfo(
          server: '${request.serverHost}:${request.serverPort}',
          serverPinVerified: true,
        ),
      ),
    );
  }

  @override
  Future<PairingResult> pair(PairingRequest request) async {
    await Future<void>.delayed(const Duration(milliseconds: 300));
    return PairingSuccess(
      SessionSummary(
        host: request.host,
        port: request.port,
        deviceName: '预览设备（模拟）',
        transport: SessionTransport.plaintext,
        plaintextReason: '界面预览：没有建立任何连接',
        simulated: true,
      ),
    );
  }
}
