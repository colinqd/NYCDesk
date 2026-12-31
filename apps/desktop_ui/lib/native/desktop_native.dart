import 'dart:async';
import 'dart:ffi';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter/foundation.dart' show visibleForTesting;

import '../src/clipboard/clipboard.dart';
import '../src/session/remote_cursor.dart';
import '../src/transfer/file_transfer_ffi.dart';
import '../src/transfer/file_manager_ffi.dart';
import 'ffi.dart';
import 'frame_pull.dart';

/// 主控端输入事件（与 `session.input` 同口径，坐标 0..10000 归一）。
///
/// `kind` / `button` 取值与 native `protocol::InputKind` / `MouseButton` 一致；
/// 由 DLL 侧做枚举越界校验，这里只做值传递。
class DesktopInputEvent {
  const DesktopInputEvent({
    required this.kind,
    this.xNorm = 0,
    this.yNorm = 0,
    this.dx = 0,
    this.dy = 0,
    this.button = 0,
    this.down = false,
    this.wheel = 0,
    this.scanCode = 0,
    this.modifiers = 0,
  });

  final int kind;
  final int xNorm;
  final int yNorm;
  final int dx;
  final int dy;
  final int button;
  final bool down;
  final int wheel;
  final int scanCode;
  final int modifiers;

  @override
  String toString() => 'DesktopInputEvent(kind: $kind, x: $xNorm, y: $yNorm, '
      'dx: $dx, dy: $dy, button: $button, down: $down, wheel: $wheel, '
      'scan: $scanCode, modifiers: $modifiers)';
}

/// 一帧已写入共享纹理的通知：携带渲染器**实际呈现**的帧宽高。
///
/// 为什么尺寸必须随帧一起传：纹理是在还不知道远端分辨率的时候按 1280×720 建的，
/// 在此之前 `remoteWidth/Height` 只能等于纹理尺寸 —— letterbox 与点击落点于是永远按
/// 16:9 算。真实帧尺寸只能从原生侧拿，而这里就是它唯一的一手来源。
class DesktopFrame {
  const DesktopFrame({required this.width, required this.height});

  final int width;
  final int height;

  @override
  String toString() => 'DesktopFrame(${width}x$height)';
}

/// 帧级失败（Present 没能把帧写进共享纹理）。
///
/// 黑屏必须能被解释：`reason` 区分「尺寸/格式不支持」「设备丢失」「其它」，
/// 会话页据此显示原因而不是让用户对着黑屏猜。
class DesktopFrameFailure {
  const DesktopFrameFailure({
    required this.reason,
    required this.frameWidth,
    required this.frameHeight,
  });

  final int reason;
  final int frameWidth;
  final int frameHeight;

  /// 给用户看的中文原因（文案属于 UI 层，native 只给原因码）。
  String get message {
    switch (reason) {
      case nycdeskFrameReasonInvalid:
        return '远端画面无法显示：帧数据不完整（尺寸或步幅与实际不符）';
      case nycdeskFrameReasonSizeUnsupported:
        return '远端画面无法显示：分辨率超出渲染上限';
      case nycdeskFrameReasonFormatUnsupported:
        return '远端画面无法显示：像素格式不受支持';
      case nycdeskFrameReasonDeviceLost:
        return '远端画面无法显示：显卡设备已丢失，请断开后重连';
      default:
        return '远端画面无法显示：渲染器内部错误';
    }
  }

  @override
  String toString() =>
      'DesktopFrameFailure(reason: $reason, frame: ${frameWidth}x$frameHeight)';
}

// InputKind（与 protocol_gen.hpp 同值）。
const int desktopInputMouseMove = 0;
const int desktopInputMouseButton = 1;
const int desktopInputMouseWheel = 2;
const int desktopInputKey = 3;
const int desktopInputReleaseAll = 4;

// MouseButton（与 protocol_gen.hpp 同值）。
const int desktopButtonNone = 0;
const int desktopButtonLeft = 1;
const int desktopButtonRight = 2;
const int desktopButtonMiddle = 3;

/// 当前平台的 FFI 原生库文件名；null = 本平台没有对应的平台层实现（macOS 等）。
///
/// 库名不能写死 `nycdesk_ffi.dll`：Linux 上是同一个 C ABI 的 `libnycdesk_ffi.so`，
/// 只是视频通道改成 CPU 拷帧（Linux embedder 没有外部纹理接口）。
String? defaultDesktopNativeLibraryName() {
  if (Platform.isWindows) {
    return 'nycdesk_ffi.dll';
  }
  if (Platform.isLinux) {
    return 'libnycdesk_ffi.so';
  }
  return null;
}

/// 原生库查找顺序：`NYCDESK_FFI_PATH` 覆盖 → 可执行文件同目录 → 系统库名。
///
/// 为什么要「可执行文件同目录」这一跳：Flutter 的 Linux bundle 把可执行文件放在
/// bundle 根、把依赖库放在 bundle/lib，而 dlopen 的搜索路径既不含 exe 目录也不含
/// 相对的 lib，所以打包后 exe 旁边那份 .so 不会被自动找到。Windows 本来就先搜 exe
/// 目录，这一跳在那边与传统行为等价。
///
/// 抽成纯函数是为了可单测：真正加载需要 .so/.dll，测试机上不一定有。
String resolveNativeLibraryPath({
  required String libraryName,
  required String? envPath,
  required String? resolvedExecutable,
  String? pathSeparator,
  bool Function(String path)? exists,
}) {
  final String separator = pathSeparator ?? Platform.pathSeparator;
  final String override = (envPath ?? '').trim();
  if (override.isNotEmpty) {
    return override;
  }
  final String executable = resolvedExecutable ?? '';
  final int cut = executable.lastIndexOf(separator);
  if (cut > 0) {
    final String candidate =
        '${executable.substring(0, cut)}$separator$libraryName';
    if (exists?.call(candidate) ?? File(candidate).existsSync()) {
      return candidate;
    }
  }
  return libraryName;
}

/// 会话生命周期事件（`nycdesk_ffi.h` 的 CONNECTED / DISCONNECTED / FAILED）。
///
/// 为什么必须有这条流：[DesktopNative.sessionRunning] 是**快照**，会话在配对成功之后
/// 才断开时，界面手里那份 `SessionSummary` 永远写着「会话进行中」。远端断开、或者握手
/// 在以失败告终之后再也没起来，只有这条流能告诉壳。
class DesktopSessionEvent {
  const DesktopSessionEvent({required this.running, this.message});

  /// 会话线程此刻是否还在跑（CONNECTED/DISCONNECTED 分别是 true/false）。
  final bool running;

  /// 失败文案（只有 FAILED 事件带；由 DLL 的 last_error 快照来，payload 指针不可读）。
  final String? message;
}

/// 会话 pin 一栏的统一文案（三端同一句，2026-12-03 方案 §P1）。
///
/// 为什么要写成常量而不是让每个页面各写一份：同一条安全承诺在 Android、桌面壳、
/// 文档里各写一遍，迟早会出现「一端说必填、另一端说可选」——用户看到的说法不一致，
/// 就没法判断留空到底意味着什么。测试按同一句字面量钉住（三端各一条）。
const String kSessionPinHint = '会话 pin（可选）：填了就严格校验，留空则由配对码认证';

/// 桌面原生桥的抽象。所有 UI/网关只依赖这个接口；真实 DLL 只在
/// [FfiDesktopNative.open] 里加载，widget 测试注入假实现即可。
abstract class DesktopNative {
  bool get isAvailable;
  String get versionText;

  /// 非阻塞：起原生会话线程后立即返回 FFI 错误码。
  int connect({required String host, required int port, required String code});

  /// v1.1 可取消常驻会话；老 DLL 不支持时返回 NYCDESK_ERR_UNSUPPORTED。
  int connectPersistent({
    required String host,
    required int port,
    required String code,
    int timeoutMs = 15000,
  });

  /// 本 DLL 是否有会话通道 TLS（v1.9+ 的三个导出）。
  ///
  /// UI 必须在拨号前就能问这个问题：没有 TLS 能力时继续连接等于**明文**，
  /// 这件事得先说出来，而不是连上了再补一句。
  bool get supportsSessionTls;

  /// 会话通道 TLS 一次性连接；老 DLL 返回 unsupported。
  ///
  /// [peerSpkiPin] 留空（v1.19 起）= 不钉对端身份，由配对码（SRP-6a）认证两端；见
  /// [kSessionPinHint]。空 pin **且**空码时 native 直接拒绝（认证不能两头都空）。
  int connectTls({
    required String host,
    required int port,
    required String code,
    String peerSpkiPin = '',
    int messages = 1,
    int timeoutMs = 15000,
  });

  /// 会话通道 TLS 常驻连接；老 DLL 返回 unsupported。
  ///
  /// [peerSpkiPin] 语义同 [connectTls]：留空 = 交给配对码认证。
  int connectPersistentTls({
    required String host,
    required int port,
    required String code,
    String peerSpkiPin = '',
    int timeoutMs = 15000,
  });

  /// 本 DLL 有没有信令入口（v1.21 `nycdesk_connect_via_signaling`）。
  ///
  /// 默认 false：假后端（预览/测试）没有原生实例，也就不该画一个按下去只会失败的
  /// 信令按钮。界面据此说"本机库太老"，而不是把失败留给用户去猜。
  bool get supportsSignalingConnect => false;

  /// 文件管理事件（schema_rev 31，NYCD-264）。假后端与老 DLL 上永远是空流。
  Stream<FfiFileOpEvent> get fileOpEvents => const Stream<FfiFileOpEvent>.empty();

  /// 文件管理通道：null = 这个后端没有文件管理能力（假后端、老 DLL、没有会话句柄）。
  ///
  /// 会话页据此决定被控端一栏是「可浏览」还是「等待能力层」——不能等用户点了才发现。
  FileManagerChannel? get fileManagerChannel => null;

  /// 经信令服务器连接（v1.21）：先 lookup 配对码拿到被控端地址（或中继票），再建会话。
  ///
  /// 与 [connectPersistentTls] 一样不阻塞：线程起来即返回，结果靠
  /// [sessionEstablished] / [lastErrorCode] 轮询。语义差别只有一处 —— **地址从哪来**。
  /// [serverSpkiPin] 是信令服务器**中间 CA** 的 SPKI（64 位 hex），必填：没有它就没有
  /// 服务端身份，而"连不上就不校验"是本项目禁止的降级。
  int connectViaSignaling({
    required String serverHost,
    required int serverPort,
    required String code,
    required String serverSpkiPin,
    int timeoutMs = 15000,
  }) =>
      nycdeskErrUnsupported;

  /// 信令诊断快照（v1.21）；null = 本机 DLL 没有这条导出 / 没经信令。
  SignalingSnapshot? get signalingInfo => null;

  /// 这次会话的信令服务器地址（host:port）；空 = 不适用。
  String get signalingServer => '';

  /// 最终拨到的被控端地址（host:port）；空 = 未解析（中继或直连）。
  String get signalingEndpoint => '';

  /// DLL 落帧发出的通知流（带真实帧宽高；一帧一条）。
  Stream<DesktopFrame> get frameReadyEvents;

  /// DLL 帧级失败流（原因变化时一条；成功落帧后原因清零，再次失败会重新上报）。
  Stream<DesktopFrameFailure> get frameFailures;

  /// 帧状态快照（真实帧尺寸 / 纹理尺寸 / 失败原因）；老 DLL 返回 null。
  ///
  /// 与事件流的区别：事件是通知，快照是状态。异步回调里读 payload 指针是不合法的，
  /// 所以凡是需要**值**的地方都走这里。
  FrameStatusSnapshot? get frameStatus;

  /// 光标快照（schema_rev 26）。null = 本版本没有光标通道（老 DLL / 测试夹具）。
  ///
  /// 给默认实现而不是纯虚：DesktopNative 有 FFI 实现与测试夹具两套，一次能力扩展
  /// 不该变成"所有实现都得改一遍"的编译中断（与 common 侧 MediaEngine::cursor_source 同一条）。
  CursorSnapshot? get cursorSnapshot => null;

  /// 光标位图（BGRA）。空 = 没有可画的形状 / 老 DLL。
  Uint8List? cursorPixels(int length) => null;

  /// 测试/开发用模拟帧源；老 DLL 不支持时返回 NYCDESK_ERR_UNSUPPORTED。
  int simulateFrame({required int width, required int height});

  bool get sessionRunning;

  /// 会话生命周期事件流。默认空流 = 这个后端不报生命周期（假后端/预览），
  /// 调用方必须退回 [sessionRunning] 快照，而不是把「没事件」当成「已断开」。
  Stream<DesktopSessionEvent> get sessionEvents =>
      const Stream<DesktopSessionEvent>.empty();

  /// 会话是否**真的**建立（v1.13，COL-77）：通道已 Open 且（带码时）配对已通过。
  ///
  /// null = 本机 DLL 没有这条导出：调用方必须退回旧判据（固定宽限期），
  /// 不能把"不知道"当成"已建立"——那正是 COL-77 的形态。
  bool? get sessionEstablished;

  /// 本次连接观察到的对端证书 SPKI 指纹（64 位 hex，v1.19）。
  ///
  /// 它取代了桌面壳原先"先握一次手取叶子"的权宜之计：那次额外握手既要开一条 TCP，
  /// 又把同一件事做了两遍，还只在**成功**时拿得到指纹。这里成功与失败都有值——
  /// 失败时它就是「对面实际是谁」，是用户改 pin 唯一的依据。
  /// null = 本机 DLL 没有这条导出，或本次会话还没观察到对端证书。
  String? get peerPin;

  int get lastErrorCode;
  String get lastError;

  /// 成功返回正纹理 token；失败返回 0 或负 FFI 错误码。
  int createTexture({required int width, required int height});
  int get textureSharedHandle;
  int resizeTexture({required int width, required int height});
  void releaseTexture();

  /// 引擎纹理注册成功后回填给 DLL（用于诊断归属；失败不影响渲染）。
  int setTextureEngineId(int engineTextureId);

  bool enableInput(bool enable);
  void releaseAllInput();

  /// v1.5 鼠标锁定态的相对位移通道：native 采集 Raw Input，把鼠标位移按 dx/dy 直送
  /// 会话（被控端按相对位移注入），键盘事件在 native 侧丢弃。
  ///
  /// 为什么不经 Dart 转发：Raw Input 线程 → 发送队列是一跳，绕 Dart 要多一次跨 isolate
  /// 派发，锁定态下这份抖动直接变成手感；而且 `NycdeskInputEvent` 的指针只在回调期间
  /// 有效，异步派发后读它就是野指针。
  ///
  /// 返回 false = 老 DLL 没有这条通道或采集启动失败：调用方**不要**进入锁定态
  /// （光标没夹住却显示锁定就是安全缺口）。
  bool forwardRelative(bool enable);

  /// v1.7 注入统计快照（Q1）。null = 当前 DLL 没有这条导出（老版本）；
  /// 有导出但还没收到统计时返回全零快照 —— 「还没数据」不是错误。
  InputStatsSnapshot? get inputStats;

  /// v1.3 主控端输入注入：往常驻会话发一条输入，返回 FFI 错误码（0 = 已入队）。
  /// 与上面的 enableInput（被控端采集本机输入）方向相反，勿混用。
  int sendInput(DesktopInputEvent event);

  /// v1.12 对端屏表。null = 老 DLL 没有这条导出；空列表 = 老被控端/单屏/会话未建立
  /// —— 三种情况在界面上的处置相同（不给选择入口），不要为它们分支。
  List<RemoteDisplay>? get displays;

  /// v1.12 切到 [displayId]（0 = 主屏）：改输入目标屏 + 让被控端换采集目标。
  /// 老 DLL 返回 [nycdeskErrUnsupported]。
  int selectDisplay(int displayId);

  /// v1.4 主控端**文本**注入：把已上屏文本走 `session.text` 发给被控端。
  ///
  /// 为什么不能复用 [sendInput]：按键走扫描码，受被控端键盘布局约束，
  /// 物理上打不出中文。文本必须走 KEYEVENTF_UNICODE 通道。
  ///
  /// 返回 0 = 已入队；[nycdeskErrUnsupported] = 当前 DLL 无文本通道；
  /// [nycdeskErrBusy] = 队列满需重试（文本丢一次就永久缺字，不可静默丢弃）。
  int sendText(String text, {int replaceLen = 0, int coveredKey = 0});

  /// 文本通道能否携带 coveredKey 去重凭据（DLL ABI ≥ v1.15）。
  bool get supportsTextKeyDedup;

  void disconnect();
  void dispose();
}

/// 摄像头通道（FFI v1.20）：主控端看被控端摄像头。
///
/// 为什么单独一条接口而不是塞进 [DesktopNative]：桌面会话与摄像头是两条互不相交的
/// 能力，老 DLL 只有前者。混在一个抽象类里会让每个假后端都被迫实现一组永远用不上的
/// 方法，而「本机没有摄像头通道」这件事就没法用类型表达出来。
abstract class CameraChannel {
  /// 这个 DLL 是否带摄像头导出。false = 界面不显示开关。
  bool get cameraSupported;

  /// 现在能不能起流（常驻会话在跑）。0 = 不能：界面据此禁用入口，而不是给一个
  /// 按下去永远失败的开关。
  bool get cameraAvailable;

  /// 起流（只入队，真正的发送在会话线程）。返回 FFI 错误码，0 = 已排队。
  int cameraStart({
    String cameraId = '',
    int width = 640,
    int height = 480,
    int fps = 15,
    int kbps = 800,
  });

  /// 停流（只入队）。关窗必须调它。
  int cameraStop();

  /// 状态快照；null = 老 DLL 没有这条导出。
  CameraStatusSnapshot? get cameraStatus;

  /// 对端给的原因说明（denied 时是"start with --allow-camera"那类话）。
  String get cameraMessage;

  /// 摄像头状态变化：payload 在异步派发后已失效，所以这里带的是**快照后的 state**。
  Stream<CameraStateEvent> get cameraStateEvents;

  /// 摄像头帧已落进摄像头纹理。
  Stream<DesktopFrame> get cameraFrameEvents;

  /// 建摄像头纹理（与桌面纹理分开的一块）。正数 = token。
  int createCameraTexture({required int width, required int height});
  int get cameraTextureSharedHandle;
  void releaseCameraTexture();
}

/// 声音通道（v1.22）：被控端麦克风下行 → 本机播放。
///
/// 与摄像头同一条纪律：`supported == false`（老 DLL）或 `available == false`（会话不在跑）
/// 时界面**不显示**入口，而不是给一个按下去永远静默的按钮。
abstract class AudioChannel {
  bool get audioSupported;

  /// 现在能不能开声音（常驻会话 + 本构建有播放后端）。
  bool get audioAvailable;

  /// [source]：0 = 麦克风（既有语义）；1 = 扬声器 loopback（PR-2）。非 0 且 DLL 没有
  /// `nycdesk_audio_start_ex` 时返回 Unsupported——绝不退回普通 start（那会把
  /// 「听扬声器」悄悄开成默认麦克风）。
  int audioStart({String audioId = '', int kbps = 0, int source = 0});
  int audioStop();

  /// 状态快照；null = 老 DLL 没有这条导出。
  AudioStatusSnapshot? get audioStatus;

  /// 对端/本端给的原因（denied、本机没有播放设备都在这里）。
  String get audioMessage;

  Stream<AudioStateEvent> get audioStateEvents;
}

/// 被控端外放静音通道（v1.22）：**远端静音**，不是关掉本端播放。
///
/// 它的可用性与播放后端无关：本端没有扬声器照样可以请对面安静下来。
abstract class HostAudioChannel {
  bool get hostAudioSupported;
  bool get hostAudioAvailable;

  /// 只入队。界面**不得**在这里改按钮状态：真实状态经 hostAudioStateEvents 回来。
  int hostAudioSetMute({required bool muted});

  HostAudioStatusSnapshot? get hostAudioStatus;
  String get hostAudioMessage;
  Stream<HostAudioStateEvent> get hostAudioStateEvents;
}

/// 隐私屏通道（v1.32，schema_rev 12）：被控端本机屏幕全黑、远端画面不受影响。
///
/// 与静音同一条纪律：`set` 只入队，界面**不得**乐观置位 —— 真实状态（含降级位
/// captureExcluded）经 privacyScreenStateEvents 回来。
abstract class PrivacyScreenChannel {
  bool get privacyScreenSupported;
  bool get privacyScreenAvailable;

  /// v1.33：本 DLL 是否有 `nycdesk_privacy_screen_set_ex`（老 DLL 且 blockInput=true 会被
  /// FFI 拒成 UNSUPPORTED —— 不静默降级成只遮罩）。
  bool get privacyScreenInputBlockSupported;

  /// 只入队。返回 FFI 错误码（0 = 已排队）。
  int privacyScreenSet({required bool enabled, bool blockInput = false});

  PrivacyScreenStatusSnapshot? get privacyScreenStatus;
  String get privacyScreenMessage;
  Stream<PrivacyScreenStateEvent> get privacyScreenStateEvents;
}

/// 锁屏远端通道（v1.34，schema_rev 12/13/32）：请求被控端锁屏，并接收锁状态与
/// 锁屏画面共享状态。
///
/// 与隐私屏同一条纪律：`set` 只入队，界面**不得**乐观置位 —— 真实结果经
/// lockScreenStateEvents（ack）与 lockStateEvents（lock_state / lock_share_state）回来。
abstract class LockScreenChannel {
  bool get lockScreenSupported;
  bool get lockScreenAvailable;

  /// 请求对端锁屏（只入队）。返回 FFI 错误码（0 = 已排队）。
  int lockScreenSet();

  LockScreenStatusSnapshot? get lockScreenStatus;
  String get lockScreenMessage;

  /// `lock_screen_ack` 到达（结果）。
  Stream<LockScreenStateEvent> get lockScreenStateEvents;

  /// `lock_state` / `lock_share_state` 推送到达（含新会话重置）。
  Stream<LockScreenStateEvent> get lockStateEvents;
}

/// 一次锁屏状态变化（快照后的值 + 最近一次说明文字）。
class LockScreenStateEvent {
  const LockScreenStateEvent({required this.snapshot, this.message = ''});

  final LockScreenStatusSnapshot snapshot;
  final String message;
}

/// 解锁服务通道（v1.35，schema_rev 14）：查询 / 启停被控端的远程解锁服务。
///
/// 与隐私屏/锁屏同一条纪律：`get`/`set` 只入队，界面**不得**乐观置位 —— 真实结果经
/// unlockServiceStateEvents（unlock_service_state）回来。running 是 SCM 真值，
/// available 是此刻能不能真的解锁（在跑 + 有交互会话），两者必须分开显示。
abstract class UnlockServiceChannel {
  bool get unlockServiceSupported;
  bool get unlockServiceAvailable;

  /// 查被控端解锁服务的真值（只入队）。返回 FFI 错误码（0 = 已排队）。
  int unlockServiceGet();

  /// 请求启停被控端的解锁服务（只入队）。返回 FFI 错误码（0 = 已排队）。
  int unlockServiceSet({required bool enabled});

  UnlockServiceStatusSnapshot? get unlockServiceStatus;
  String get unlockServiceMessage;
  Stream<UnlockServiceStateEvent> get unlockServiceStateEvents;
}

/// 一次解锁服务状态变化（快照后的值 + 最近一次 SCM 说明文字）。
class UnlockServiceStateEvent {
  const UnlockServiceStateEvent({required this.snapshot, this.message = ''});

  final UnlockServiceStatusSnapshot snapshot;
  final String message;
}

/// 远程解锁通道（v1.36，schema_rev 14）：把被控端 Windows 口令送过去解锁其锁屏会话。
///
/// 口令只以 UTF-8 字节进 FFI（Uint8List + 显式长度），控制器用后清零；`unlockAvailable`
/// 已包含 FFI 的 TLS 门禁（明文会话恒 0）。真实结论经 unlockStateEvents 回来，界面不乐观置位。
abstract class UnlockChannel {
  bool get unlockSupported;
  bool get unlockAvailable;

  /// 发送一次解锁请求（只入队）。返回 (rc, seq)，seq 只在 rc == nycdeskOk 时有意义。
  ({int rc, int seq}) unlockSend(Uint8List bytes);

  UnlockStatusSnapshot? get unlockStatus;
  String get unlockMessage;
  Stream<UnlockStateEvent> get unlockStateEvents;
}

/// 一次远程解锁状态变化（快照后的值 + 最近一次 ack/本地说明文字；绝不含口令）。
class UnlockStateEvent {
  const UnlockStateEvent({required this.snapshot, this.message = ''});

  final UnlockStatusSnapshot snapshot;
  final String message;
}

/// 录制种类（FFI v1.37 的 NYCDESK_RECORD_KIND_* 同值）。
enum RecordingKind {
  desktop(0, 'screen'),
  camera(1, 'camera');

  const RecordingKind(this.wire, this.fileTag);

  final int wire;

  /// 文件名里的种类标记（`NYCDesk-{screen,camera}-<epochMs>.mp4`）。
  final String fileTag;
}

/// 一次录制状态变化（快照后的值 + 最近说明/保存路径，不是指针）。
class RecordingStateEvent {
  const RecordingStateEvent({
    required this.kind,
    required this.snapshot,
    this.message = '',
    this.path = '',
  });

  final RecordingKind kind;
  final RecordingStatusSnapshot snapshot;
  final String message;
  final String path;
}

/// 录像通道（v1.37）：把主控端收到的压缩帧旁路写成 MP4。
///
/// 与隐私屏/锁屏同一条纪律：`recordStart`/`recordStop` 只入队，界面**不得**乐观置位 ——
/// 真实状态经 [recordingStateEvents]（快照后）回来；老 DLL 缺符号时 [recordingSupported]
/// 为 false，界面不显示入口。
abstract class RecordingChannel {
  bool get recordingSupported;

  /// 常驻会话在跑且原生侧挂了录制控制。
  bool get recordingAvailable;

  /// 开始录制（只入队）。[directory] 是落盘目录（不存在由原生创建）。
  /// 返回 FFI 错误码：0 = 已入队；BUSY / INVALID_ARGUMENT / UNSUPPORTED / IO 见 ffi.dart。
  int recordStart({required RecordingKind kind, required String directory});

  /// 停止录制（只入队；封装结果经事件回来）。
  int recordStop(RecordingKind kind);

  /// 状态快照；null = 老 DLL 没有这条导出。
  RecordingStatusSnapshot? recordStatus(RecordingKind kind);

  /// 最近一次失败/提示文案（线程私有副本）。
  String recordMessage(RecordingKind kind);

  /// 最近一次保存的文件路径；空 = 还没有保存过。
  String recordPath(RecordingKind kind);

  Stream<RecordingStateEvent> get recordingStateEvents;
}

/// 画面开关通道（schema_rev 36，NYCD-433 任务 B）：会话页「远程桌面」lane 的开关
/// 走到被控端。`videoEnable` 只入队；video_enable 没有应答消息（开关是幂等的
/// 事实，被控端照单执行），所以这里没有状态流 —— 界面的 lane 状态就是唯一真相。
/// 老 DLL 没有这条导出时 [videoEnable] 返回 Unsupported，lane 退回本地行为。
abstract class VideoControlChannel {
  /// [detail] 是给被控端日志的来源标记（"session lane off" / "session start lane off"），
  /// 排障时用来区分是谁关的画面（443 ⑨）。
  int videoEnable({required bool enabled, String detail = ''});
}

/// 一次声音状态变化（快照后的值，不是指针）。
class AudioStateEvent {
  const AudioStateEvent({required this.state, required this.errorCode, required this.message});

  final int state;
  final int errorCode;
  final String message;
}

/// 一次被控端外放静音状态变化。`haveState == false` 表示被控端还没报过真实状态。
class HostAudioStateEvent {
  const HostAudioStateEvent({
    required this.haveState,
    required this.ok,
    required this.muted,
    required this.errorCode,
    required this.message,
    required this.pending,
  });

  final bool haveState;
  final bool ok;
  final bool muted;
  final int errorCode;
  final String message;

  /// 界面是否点了还没等到回包。用它做"请求中"的视觉（而不是改 muted）。
  final bool pending;
}

/// 一次隐私屏状态变化（快照后的值，不是指针）。
class PrivacyScreenStateEvent {
  const PrivacyScreenStateEvent({
    required this.haveState,
    required this.ok,
    required this.enabled,
    required this.captureExcluded,
    required this.inputBlocked,
    required this.errorCode,
    required this.message,
    required this.seq,
    required this.pending,
  });

  final bool haveState;
  final bool ok;
  final bool enabled;
  final bool captureExcluded;

  /// v1.33：本地键鼠是否**实际**被禁用（以 ack 为准；钩子可能装不上）。
  final bool inputBlocked;
  final int errorCode;
  final String message;
  final int seq;
  final bool pending;
}

/// 一次摄像头状态变化（快照后的值，不是指针）。
class CameraStateEvent {
  const CameraStateEvent({
    required this.state,
    required this.message,
    this.width = 0,
    this.height = 0,
    this.fps = 0,
    this.occluded = false,
  });

  final int state;
  final String message;
  final int width;
  final int height;
  final int fps;

  /// v1.31：对端画面是否被遮挡（硬件隐私开关/挡板/合盖）。
  final bool occluded;
}

/// `nycdesk_ffi.dll` 上的实现。
class FfiDesktopNative
    implements
        DesktopNative,
        TransferChannel,
        RemoteTransferChannel,
        CameraChannel,
        AudioChannel,
        HostAudioChannel,
        PrivacyScreenChannel,
        LockScreenChannel,
        UnlockServiceChannel,
        UnlockChannel,
        RecordingChannel,
        VideoControlChannel,
        ClipboardChannel {
  FfiDesktopNative._(this._ffi) {
    _instance = _ffi.create();
    if (_instance == nullptr) {
      throw StateError('nycdesk_create 返回 NULL');
    }
    // 复用 DLL 既有 event callback 槽：只用 kind 区分帧就绪，绝不读 payload
    // （listener 是异步派发，回调返回时 payload 指针已失效）。
    _eventCallable = NativeCallable<EventCallbackNative>.listener(_onNativeEvent);
    _ffi.setEventCallback(_instance, _eventCallable.nativeFunction, nullptr);
  }

  /// 单测用：不加载 DLL，直接注入假的 [NycdeskFfi] 验证生命周期与事件守卫。
  @visibleForTesting
  factory FfiDesktopNative.forTesting(NycdeskFfi ffi) => FfiDesktopNative._(ffi);

  // 回调在 isolate 上异步执行：绝不能读 payload 指针（回调返回后它就失效了），
  // 需要的数据一律用 nycdesk_frame_status 取快照。

  /// 文件通道是否可用（常驻会话 + 会话线程在跑）。0/false 时界面禁用入口。
  @override
  bool get transferAvailable => _ffi.transferAvailable(_instance) != 0;

  /// 发起发送；返回原生事件 id（0 = 失败，原因在 lastError）。
  @override
  int transferSend(String path) => _ffi.transferSend(_instance, path);

  /// v1.28：上传到被控端指定目录（可指定落盘文件名）。
  @override
  bool get transferSupportsSendTo => _ffi.transferSupportsSendTo;

  @override
  int transferSendTo(String path, String targetDir, String name) =>
      _ffi.transferSendTo(_instance, path, targetDir, name);

  /// v1.28：请求被控端把远端文件推给本端。
  @override
  bool get fileGetSupported => _ffi.fileGetSupported;

  @override
  int fileGet(String path, int offset) => _ffi.fileGet(_instance, path, offset);

  @override
  int transferAccept(int id, String directory) => _ffi.transferAccept(_instance, id, directory);

  @override
  int transferReject(int id) => _ffi.transferReject(_instance, id);

  @override
  int transferCancel(int id) => _ffi.transferCancel(_instance, id);

  @override
  bool get transferSupportsPause => _ffi.transferSupportsPause;

  @override
  bool transferPause(int id) => _ffi.transferPause(_instance, id) == nycdeskOk;

  @override
  bool transferResume(int id) => _ffi.transferResume(_instance, id) == nycdeskOk;

  // ---- v1.27 剪贴板 ----

  @override
  bool get clipboardAvailable => _ffi.clipboardSupported && _ffi.clipboardAvailable(_instance);

  @override
  bool get clipboardLocalAvailable => _ffi.clipboardStatus(_instance)?.localAvailable ?? false;

  @override
  RemoteClipboard get clipboardRemote => _clipboardSnapshot();

  @override
  bool clipboardFetch(ClipboardFormat format) =>
      _ffi.clipboardFetch(_instance, format.wireIndex) == nycdeskOk;

  @override
  bool clipboardApply() => _ffi.clipboardApply(_instance) == nycdeskOk;

  @override
  bool clipboardPush() => _ffi.clipboardPush(_instance) == nycdeskOk;

  RemoteClipboard _clipboardSnapshot() {
    final ClipboardSnapshot? snapshot = _ffi.clipboardStatus(_instance);
    if (snapshot == null) {
      return const RemoteClipboard();
    }
    return RemoteClipboard(
      hasContent: snapshot.hasRemote,
      seq: snapshot.remoteSeq,
      formats: snapshot.remoteFormats,
      hint: _ffi.clipboardHint(_instance),
      sensitive: snapshot.remoteSensitive,
      pendingReady: snapshot.pendingReady,
      assemblingTotal: snapshot.assemblingTotal,
      assemblingReceived: snapshot.assemblingReceived,
      detail: _ffi.clipboardDetail(_instance),
    );
  }

  // ---- v1.20 摄像头 ----

  @override
  bool get cameraSupported => _ffi.supportsCamera;

  @override
  bool get cameraAvailable => cameraSupported && _ffi.cameraAvailable(_instance) != 0;

  @override
  int cameraStart({
    String cameraId = '',
    int width = 640,
    int height = 480,
    int fps = 15,
    int kbps = 800,
  }) =>
      _ffi.cameraStart(_instance,
          cameraId: cameraId, width: width, height: height, fps: fps, kbps: kbps);

  @override
  int cameraStop() => _ffi.cameraStop(_instance);

  @override
  CameraStatusSnapshot? get cameraStatus => _ffi.cameraStatus(_instance);

  @override
  String get cameraMessage => _ffi.cameraMessage(_instance);

  @override
  Stream<CameraStateEvent> get cameraStateEvents => _cameraStates.stream;

  @override
  Stream<DesktopFrame> get cameraFrameEvents => _cameraFrames.stream;

  @override
  int createCameraTexture({required int width, required int height}) =>
      _ffi.cameraTextureCreate(_instance, width: width, height: height);

  @override
  int get cameraTextureSharedHandle => _ffi.cameraTextureSharedHandle(_instance);

  @override
  void releaseCameraTexture() => _ffi.cameraTextureRelease(_instance);

  // ---- v1.22 声音与静音 ----

  @override
  bool get audioSupported => _ffi.supportsAudio;

  @override
  bool get audioAvailable => audioSupported && _ffi.audioAvailable(_instance) != 0;

  @override
  int audioStart({String audioId = '', int kbps = 0, int source = 0}) =>
      _ffi.audioStart(_instance, audioId: audioId, kbps: kbps, source: source);

  @override
  int audioStop() => _ffi.audioStop(_instance);

  @override
  AudioStatusSnapshot? get audioStatus => _ffi.audioStatus(_instance);

  @override
  String get audioMessage => _ffi.audioMessage(_instance);

  @override
  Stream<AudioStateEvent> get audioStateEvents => _audioStates.stream;

  @override
  bool get hostAudioSupported => _ffi.supportsHostAudio;

  @override
  bool get hostAudioAvailable => hostAudioSupported && _ffi.hostAudioAvailable(_instance) != 0;

  @override
  int hostAudioSetMute({required bool muted}) =>
      _ffi.hostAudioSetMute(_instance, muted: muted);

  @override
  int videoEnable({required bool enabled, String detail = ''}) =>
      _ffi.videoEnable(_instance, enabled: enabled, detail: detail);

  @override
  HostAudioStatusSnapshot? get hostAudioStatus => _ffi.hostAudioStatus(_instance);

  @override
  String get hostAudioMessage => _ffi.hostAudioMessage(_instance);

  @override
  Stream<HostAudioStateEvent> get hostAudioStateEvents => _hostAudioStates.stream;

  // ---- v1.32 隐私屏 ----

  @override
  bool get privacyScreenSupported => _ffi.supportsPrivacyScreen;

  @override
  bool get privacyScreenInputBlockSupported => _ffi.supportsPrivacyScreenInputBlock;

  @override
  bool get privacyScreenAvailable =>
      privacyScreenSupported && _ffi.privacyScreenAvailable(_instance) != 0;

  @override
  int privacyScreenSet({required bool enabled, bool blockInput = false}) =>
      _ffi.privacyScreenSet(_instance, enabled: enabled, blockInput: blockInput);

  @override
  PrivacyScreenStatusSnapshot? get privacyScreenStatus =>
      _ffi.privacyScreenStatus(_instance);

  @override
  String get privacyScreenMessage => _ffi.privacyScreenMessage(_instance);

  @override
  Stream<PrivacyScreenStateEvent> get privacyScreenStateEvents =>
      _privacyScreenStates.stream;

  // ---- v1.34 锁屏远端 ----

  @override
  bool get lockScreenSupported => _ffi.supportsLockScreen;

  @override
  bool get lockScreenAvailable =>
      lockScreenSupported && _ffi.lockScreenAvailable(_instance) != 0;

  @override
  int lockScreenSet() => _ffi.lockScreenSet(_instance);

  @override
  LockScreenStatusSnapshot? get lockScreenStatus => _ffi.lockScreenStatus(_instance);

  @override
  String get lockScreenMessage => _ffi.lockScreenMessage(_instance);

  @override
  Stream<LockScreenStateEvent> get lockScreenStateEvents => _lockScreenStates.stream;

  @override
  Stream<LockScreenStateEvent> get lockStateEvents => _lockStateEvents.stream;

  // ---- v1.35 解锁服务 ----

  @override
  bool get unlockServiceSupported => _ffi.supportsUnlockService;

  @override
  bool get unlockServiceAvailable =>
      unlockServiceSupported && _ffi.unlockServiceAvailable(_instance) != 0;

  @override
  int unlockServiceGet() => _ffi.unlockServiceGet(_instance);

  @override
  int unlockServiceSet({required bool enabled}) =>
      _ffi.unlockServiceSet(_instance, enabled: enabled);

  @override
  UnlockServiceStatusSnapshot? get unlockServiceStatus =>
      _ffi.unlockServiceStatus(_instance);

  @override
  String get unlockServiceMessage => _ffi.unlockServiceMessage(_instance);

  @override
  Stream<UnlockServiceStateEvent> get unlockServiceStateEvents =>
      _unlockServiceStates.stream;

  // ---- v1.36 远程解锁 ----

  @override
  bool get unlockSupported => _ffi.supportsUnlock;

  @override
  bool get unlockAvailable => unlockSupported && _ffi.unlockAvailable(_instance) != 0;

  @override
  ({int rc, int seq}) unlockSend(Uint8List bytes) {
    if (!unlockSupported) {
      return (rc: nycdeskErrUnsupported, seq: 0);
    }
    return _ffi.unlockSend(_instance, bytes);
  }

  @override
  UnlockStatusSnapshot? get unlockStatus => _ffi.unlockStatus(_instance);

  @override
  String get unlockMessage => _ffi.unlockMessage(_instance);

  @override
  Stream<UnlockStateEvent> get unlockStateEvents => _unlockStates.stream;

  // ---- v1.37 录像 ----

  @override
  bool get recordingSupported => _ffi.supportsRecording;

  @override
  bool get recordingAvailable => recordingSupported && _ffi.recordAvailable(_instance) != 0;

  @override
  int recordStart({required RecordingKind kind, required String directory}) =>
      _ffi.recordStart(_instance, kind: kind.wire, directory: directory);

  @override
  int recordStop(RecordingKind kind) => _ffi.recordStop(_instance, kind.wire);

  @override
  RecordingStatusSnapshot? recordStatus(RecordingKind kind) =>
      _ffi.recordStatus(_instance, kind.wire);

  @override
  String recordMessage(RecordingKind kind) => _ffi.recordMessage(_instance, kind.wire);

  @override
  String recordPath(RecordingKind kind) => _ffi.recordPath(_instance, kind.wire);

  @override
  Stream<RecordingStateEvent> get recordingStateEvents => _recordingStates.stream;

  final StreamController<AudioStateEvent> _audioStates =
      StreamController<AudioStateEvent>.broadcast();
  final StreamController<HostAudioStateEvent> _hostAudioStates =
      StreamController<HostAudioStateEvent>.broadcast();
  final StreamController<PrivacyScreenStateEvent> _privacyScreenStates =
      StreamController<PrivacyScreenStateEvent>.broadcast();
  final StreamController<LockScreenStateEvent> _lockScreenStates =
      StreamController<LockScreenStateEvent>.broadcast();
  final StreamController<LockScreenStateEvent> _lockStateEvents =
      StreamController<LockScreenStateEvent>.broadcast();
  final StreamController<UnlockServiceStateEvent> _unlockServiceStates =
      StreamController<UnlockServiceStateEvent>.broadcast();
  final StreamController<UnlockStateEvent> _unlockStates =
      StreamController<UnlockStateEvent>.broadcast();
  final StreamController<RecordingStateEvent> _recordingStates =
      StreamController<RecordingStateEvent>.broadcast();

  final StreamController<CameraStateEvent> _cameraStates =
      StreamController<CameraStateEvent>.broadcast();
  final StreamController<DesktopFrame> _cameraFrames =
      StreamController<DesktopFrame>.broadcast();

  /// 单测用：模拟一条原生事件进入回调（生产路径由 `NativeCallable.listener` 投递）。
  @visibleForTesting
  void debugOnNativeEvent(int kind) => _onNativeEvent(nullptr, kind, nullptr, 0);

  void _onNativeEvent(Pointer<Void> ctx, int kind, Pointer<Uint8> payload, int len) {
    if (_disposed) {
      return;
    }
    if (kind == nycdeskEventFrameReady) {
      final FrameStatusSnapshot? snapshot = _ffi.frameStatus(_instance);
      if (snapshot == null || snapshot.frameWidth == 0 || snapshot.frameHeight == 0) {
        return; // 老 DLL 或还没有帧尺寸：没有可用信息就别发半真半假的提示
      }
      _frameReady.add(DesktopFrame(
        width: snapshot.frameWidth,
        height: snapshot.frameHeight,
      ));
    } else if (kind == nycdeskEventFileIncoming ||
        kind == nycdeskEventFileProgress ||
        kind == nycdeskEventFileResult) {
      final TransferSnapshot? snapshot = _ffi.transferSnapshot(_instance);
      if (snapshot == null) {
        return; // 老 DLL 没有这套导出：不发半真半假的进度。
      }
      _transferEvents.add(FfiTransferEvent(
        id: snapshot.id,
        incoming: kind == nycdeskEventFileIncoming,
        outgoing: snapshot.outgoing,
        total: snapshot.total,
        transferred: snapshot.transferred,
        outcome: snapshot.outcome,
        name: _ffi.transferName(_instance),
        peer: _ffi.transferPeer(_instance),
        path: _ffi.transferPath(_instance),
        detail: _ffi.transferDetail(_instance),
        rateBps: snapshot.rateBps,
        paused: snapshot.paused,
      ));
    } else if (kind == nycdeskEventClipboardState) {
      // 真实值一律取快照：payload 是 DLL 内的固定缓冲，异步派发后已失效。
      if (_ffi.clipboardSupported) {
        _clipboardEvents.add(_clipboardSnapshot());
      }
    } else if (kind == nycdeskEventFileOp) {
      // 文件管理事件：消息原文在原生侧的线程私有副本里，必须**在这个回调线程上**取走。
      final FfiFileOpEvent? event = fileOps.pollEvent(_instance);
      if (event != null) {
        _fileOpEvents.add(event);
      }
    } else if (kind == nycdeskEventAudioState) {
      // 真实值一律取快照：payload 是 DLL 内的固定缓冲，异步派发后已失效。
      final AudioStatusSnapshot? status = _ffi.audioStatus(_instance);
      if (status == null) {
        return;
      }
      _audioStates.add(AudioStateEvent(
        state: status.state,
        errorCode: status.errorCode,
        message: _ffi.audioMessage(_instance),
      ));
    } else if (kind == nycdeskEventHostAudioState) {
      final HostAudioStatusSnapshot? status = _ffi.hostAudioStatus(_instance);
      if (status == null) {
        return;
      }
      _hostAudioStates.add(HostAudioStateEvent(
        haveState: status.haveState,
        ok: status.ok,
        muted: status.muted,
        errorCode: status.errorCode,
        message: _ffi.hostAudioMessage(_instance),
        pending: false,
      ));
    } else if (kind == nycdeskEventPrivacyScreenState) {
      final PrivacyScreenStatusSnapshot? status = _ffi.privacyScreenStatus(_instance);
      if (status == null) {
        return;
      }
      _privacyScreenStates.add(PrivacyScreenStateEvent(
        haveState: status.haveState,
        ok: status.ok,
        enabled: status.enabled,
        captureExcluded: status.captureExcluded,
        inputBlocked: status.inputBlocked,
        errorCode: status.errorCode,
        message: _ffi.privacyScreenMessage(_instance),
        seq: status.seq,
        pending: status.pending,
      ));
    } else if (kind == nycdeskEventLockScreenState) {
      // 真实值一律取快照：payload 是 DLL 内的固定缓冲，异步派发后已失效。
      final LockScreenStatusSnapshot? status = _ffi.lockScreenStatus(_instance);
      if (status == null) {
        return;
      }
      _lockScreenStates.add(LockScreenStateEvent(
        snapshot: status,
        message: _ffi.lockScreenMessage(_instance),
      ));
    } else if (kind == nycdeskEventLockState) {
      final LockScreenStatusSnapshot? status = _ffi.lockScreenStatus(_instance);
      if (status == null) {
        return;
      }
      _lockStateEvents.add(LockScreenStateEvent(
        snapshot: status,
        message: _ffi.lockScreenMessage(_instance),
      ));
    } else if (kind == nycdeskEventUnlockServiceState) {
      final UnlockServiceStatusSnapshot? status = _ffi.unlockServiceStatus(_instance);
      if (status == null) {
        return;
      }
      _unlockServiceStates.add(UnlockServiceStateEvent(
        snapshot: status,
        message: _ffi.unlockServiceMessage(_instance),
      ));
    } else if (kind == nycdeskEventUnlockState) {
      // 真实值一律取快照：payload 是 DLL 内的固定缓冲，异步派发后已失效。
      final UnlockStatusSnapshot? status = _ffi.unlockStatus(_instance);
      if (status == null) {
        return;
      }
      _unlockStates.add(UnlockStateEvent(
        snapshot: status,
        message: _ffi.unlockMessage(_instance),
      ));
    } else if (kind == nycdeskEventRecordingState) {
      // 真实值一律取快照：payload 是 DLL 内的固定缓冲，异步派发后已失效。
      // 读不到 payload 里的 kind，两路都按快照派发（没变的那一路控制器幂等应用）。
      if (!_ffi.supportsRecording) {
        return;
      }
      for (final RecordingKind recordingKind in RecordingKind.values) {
        final RecordingStatusSnapshot? status =
            _ffi.recordStatus(_instance, recordingKind.wire);
        if (status == null) {
          continue;
        }
        _recordingStates.add(RecordingStateEvent(
          kind: recordingKind,
          snapshot: status,
          message: _ffi.recordMessage(_instance, recordingKind.wire),
          path: _ffi.recordPath(_instance, recordingKind.wire),
        ));
      }
    } else if (kind == nycdeskEventCameraState) {
      // 状态与尺寸一律取快照：payload 是 DLL 内的固定缓冲，异步派发后已失效。
      final CameraStatusSnapshot? status = _ffi.cameraStatus(_instance);
      if (status == null) {
        return; // 老 DLL：不发半真半假的状态
      }
      _cameraStates.add(CameraStateEvent(
        state: status.state,
        message: _ffi.cameraMessage(_instance),
        width: status.width,
        height: status.height,
        fps: status.fps,
        occluded: status.occluded,
      ));
    } else if (kind == nycdeskEventCameraFrameReady) {
      final CameraStatusSnapshot? status = _ffi.cameraStatus(_instance);
      if (status == null) {
        return;
      }
      // 帧尺寸在 CAMERA_FRAME_READY 的 payload 里，同样只能靠快照/上报尺寸：
      // 这里用上一次成功落帧的流尺寸（纹理按它建、引擎按它 markFrame）。
      _cameraFrames.add(DesktopFrame(
        width: status.width,
        height: status.height,
      ));
    } else if (kind == nycdeskEventConnected ||
        kind == nycdeskEventDisconnected ||
        kind == nycdeskEventFailed) {
      // FAILED 的文案只能取快照：payload 指针在异步派发后已失效（见本方法顶部的注释）。
      _sessionEvents.add(DesktopSessionEvent(
        running: kind == nycdeskEventConnected,
        message: kind == nycdeskEventFailed ? _ffi.lastError(_instance) : null,
      ));
    } else if (kind == nycdeskEventFrameFailed) {
      final FrameStatusSnapshot? snapshot = _ffi.frameStatus(_instance);
      if (snapshot == null || snapshot.failureReason == nycdeskFrameReasonNone) {
        // 原因已被后续成功帧清掉：此刻画面其实恢复了，不必再吓用户。
        return;
      }
      _frameFailed.add(DesktopFrameFailure(
        reason: snapshot.failureReason,
        frameWidth: snapshot.frameWidth,
        frameHeight: snapshot.frameHeight,
      ));
    }
  }

  /// 只在 Windows / Linux 桌面进程里成功；库缺失、ABI 不匹配都会抛异常。
  /// macOS 等平台仍拒绝：那边的 FFI 平台层没有对应实现，假装加载只会拖到运行期。
  factory FfiDesktopNative.open([String? name]) {
    final String? library = name ?? defaultDesktopNativeLibraryName();
    if (library == null) {
      throw UnsupportedError(
          'nycdesk_ffi 仅支持 Windows/Linux（当前平台：${Platform.operatingSystem}）');
    }
    // 显式传入名字（测试/特殊部署）时按给定值打开，不再套查找链：调用方给了准确路径，
    // 环境变量就不该偷偷把它换掉。
    final String path = name != null
        ? library
        : resolveNativeLibraryPath(
            libraryName: library,
            envPath: Platform.environment['NYCDESK_FFI_PATH'],
            resolvedExecutable: Platform.resolvedExecutable,
          );
    final NycdeskFfi ffi = NycdeskFfi.open(path);
    if (!ffi.isCompatible) {
      throw UnsupportedError(
          '$library ABI ${ffi.abiVersion} 与 Dart 绑定的主版本 $kNycdeskFfiVersionMajor 不匹配');
    }
    return FfiDesktopNative._(ffi);
  }

  /// UI 启动时的容错入口：任何失败都返回 null，由调用方回退到「后端未接入」。
  static FfiDesktopNative? tryOpen([String? name]) {
    try {
      return FfiDesktopNative.open(name);
    } catch (_) {
      return null;
    }
  }

  /// Linux 的 CPU 上屏通道；Windows 走共享纹理，返回 null。
  ///
  /// 必须复用**已加载的同一个库句柄**：按文件名再 dlopen 一次，Linux 上可能解析到
  /// 另一个路径下的同名 .so，实例指针来自 A 库而代码段来自 B 库，是最难查的一类崩溃。
  FramePull? createCpuFramePull({Duration interval = FramePull.defaultInterval}) {
    if (!Platform.isLinux) {
      return null;
    }
    final FfiFrameSource source = FfiFrameSource(_ffi.library, _instance);
    if (!source.available) {
      // 老库没有 nycdesk_frame_copy：保持「没有 CPU 帧源」，界面回落到占位，不伪造画面。
      return null;
    }
    return FramePull(source: source, interval: interval);
  }

  /// manifest 验签原语（v1.11）；老 DLL 没有这条导出时返回 null。
  ///
  /// 与配对/文件通道共用同一个 `NycdeskFfi` 实例，不再另开一份 DLL（D-14）。
  bool? Function(Uint8List, Uint8List, Uint8List)? get manifestVerifier =>
      _ffi.supportsManifestVerify ? _ffi.verifyEcdsaP256 : null;

  final NycdeskFfi _ffi;

  /// 文件管理写操作（schema_rev 31）。老 DLL 缺符号时 [FfiFileManager.supported] 为 false。
  late final FfiFileManager fileOps = FfiFileManager(_ffi.library);

  final StreamController<FfiFileOpEvent> _fileOpEvents =
      StreamController<FfiFileOpEvent>.broadcast();

  @override
  Stream<FfiFileOpEvent> get fileOpEvents => _fileOpEvents.stream;

  /// 通道只在 DLL 认这套导出时才给：旧库里这些符号不存在，`supported` 为 false。
  ///
  /// 是否「这一刻能发」由 [FileManagerChannel.available] 现问（会话没挂上时是 false），
  /// 所以这里不缓存会话状态。
  @override
  late final FileManagerChannel? fileManagerChannel = fileOps.supported
      ? FileManagerChannel(
          manager: fileOps,
          instance: _instance,
          events: fileOpEvents,
        )
      : null;
  late final Pointer<Void> _instance;
  late final NativeCallable<EventCallbackNative> _eventCallable;
  final StreamController<DesktopFrame> _frameReady =
      StreamController<DesktopFrame>.broadcast();
  final StreamController<DesktopFrameFailure> _frameFailed =
      StreamController<DesktopFrameFailure>.broadcast();

  /// 会话生命周期（CONNECTED / DISCONNECTED / FAILED）。broadcast：网关重连后会重新订阅，
  /// 单订阅流第二次 listen 会直接抛异常。
  final StreamController<DesktopSessionEvent> _sessionEvents =
      StreamController<DesktopSessionEvent>.broadcast();

  @override
  Stream<DesktopSessionEvent> get sessionEvents => _sessionEvents.stream;

  /// 文件互传事件（真实字节进度 / 对端请求 / 结局）。原生线程只投递事件，
  /// 这里的流在 Dart isolate 上派发 —— 与帧流同一条路。
  final StreamController<FfiTransferEvent> _transferEvents =
      StreamController<FfiTransferEvent>.broadcast();
  @override
  Stream<FfiTransferEvent> get transferEvents => _transferEvents.stream;

  /// 剪贴板状态变化（v1.27）。原生只在快照真的变了时才发事件，这里不再节流。
  final StreamController<RemoteClipboard> _clipboardEvents =
      StreamController<RemoteClipboard>.broadcast();
  @override
  Stream<RemoteClipboard> get clipboardEvents => _clipboardEvents.stream;
  bool _disposed = false;

  @override
  bool get isAvailable => !_disposed;

  @override
  String get versionText => _ffi.version;

  @override
  int connect({required String host, required int port, required String code}) {
    _ensureAlive();
    return _ffi.connectEx(_instance, host: host, port: port, code: code);
  }

  @override
  int connectPersistent({
    required String host,
    required int port,
    required String code,
    int timeoutMs = 15000,
  }) {
    _ensureAlive();
    return _ffi.connectPersistent(
      _instance,
      host: host,
      port: port,
      code: code,
      timeoutMs: timeoutMs,
    );
  }

  @override
  bool get supportsSessionTls => _ffi.supportsSessionTls;

  @override
  int connectTls({
    required String host,
    required int port,
    required String code,
    String peerSpkiPin = '',
    int messages = 1,
    int timeoutMs = 15000,
  }) {
    _ensureAlive();
    return _ffi.connectTls(
      _instance,
      host: host,
      port: port,
      code: code,
      peerSpkiPin: peerSpkiPin,
      messages: messages,
      timeoutMs: timeoutMs,
    );
  }

  @override
  int connectPersistentTls({
    required String host,
    required int port,
    required String code,
    String peerSpkiPin = '',
    int timeoutMs = 15000,
  }) {
    _ensureAlive();
    return _ffi.connectPersistentTls(
      _instance,
      host: host,
      port: port,
      code: code,
      peerSpkiPin: peerSpkiPin,
      timeoutMs: timeoutMs,
    );
  }

  @override
  bool get supportsSignalingConnect => _ffi.supportsSignalingConnect;

  @override
  int connectViaSignaling({
    required String serverHost,
    required int serverPort,
    required String code,
    required String serverSpkiPin,
    int timeoutMs = 15000,
  }) {
    _ensureAlive();
    return _ffi.connectViaSignaling(
      _instance,
      serverHost: serverHost,
      serverPort: serverPort,
      code: code,
      serverSpkiPin: serverSpkiPin,
      timeoutMs: timeoutMs,
    );
  }

  @override
  SignalingSnapshot? get signalingInfo {
    _ensureAlive();
    return _ffi.signalingInfo(_instance);
  }

  @override
  String get signalingServer {
    _ensureAlive();
    return _ffi.signalingServer(_instance);
  }

  @override
  String get signalingEndpoint {
    _ensureAlive();
    return _ffi.signalingEndpoint(_instance);
  }

  @override
  Stream<DesktopFrame> get frameReadyEvents => _frameReady.stream;

  @override
  Stream<DesktopFrameFailure> get frameFailures => _frameFailed.stream;

  @override
  CursorSnapshot? get cursorSnapshot {
    _ensureAlive();
    return _ffi.cursorState(_instance);
  }

  @override
  Uint8List? cursorPixels(int length) {
    _ensureAlive();
    return _ffi.cursorPixels(_instance, length);
  }

  @override
  FrameStatusSnapshot? get frameStatus {
    _ensureAlive();
    return _ffi.frameStatus(_instance);
  }

  @override
  int simulateFrame({required int width, required int height}) {
    _ensureAlive();
    return _ffi.simulateFrame(_instance, width, height);
  }

  @override
  bool get sessionRunning {
    _ensureAlive();
    return _ffi.sessionRunning(_instance) != 0;
  }

  @override
  bool? get sessionEstablished {
    _ensureAlive();
    return _ffi.sessionEstablished(_instance);
  }

  @override
  String? get peerPin {
    _ensureAlive();
    return _ffi.peerPin(_instance);
  }

  @override
  int get lastErrorCode {
    _ensureAlive();
    return _ffi.lastErrorCode(_instance);
  }

  @override
  String get lastError {
    _ensureAlive();
    return _ffi.lastError(_instance);
  }

  @override
  int createTexture({required int width, required int height}) {
    _ensureAlive();
    return _ffi.textureCreate(_instance, width, height);
  }

  @override
  int get textureSharedHandle {
    _ensureAlive();
    return _ffi.textureSharedHandle(_instance);
  }

  @override
  int resizeTexture({required int width, required int height}) {
    _ensureAlive();
    return _ffi.textureResize(_instance, width, height);
  }

  @override
  void releaseTexture() {
    _ensureAlive();
    _ffi.textureRelease(_instance);
  }

  @override
  int setTextureEngineId(int engineTextureId) {
    _ensureAlive();
    return _ffi.textureSetEngineId(_instance, engineTextureId);
  }

  @override
  bool enableInput(bool enable) {
    _ensureAlive();
    return _ffi.inputEnable(_instance, enable) == nycdeskOk;
  }

  @override
  void releaseAllInput() {
    _ensureAlive();
    _ffi.inputReleaseAll(_instance);
  }

  @override
  bool forwardRelative(bool enable) {
    _ensureAlive();
    return _ffi.inputForwardRelative(_instance, enable) == nycdeskOk;
  }

  @override
  InputStatsSnapshot? get inputStats {
    _ensureAlive();
    return _ffi.inputStats(_instance);
  }

  @override
  List<RemoteDisplay>? get displays {
    _ensureAlive();
    return _ffi.displays(_instance);
  }

  @override
  int selectDisplay(int displayId) {
    _ensureAlive();
    return _ffi.selectDisplay(_instance, displayId);
  }

  @override
  int sendInput(DesktopInputEvent event) {
    _ensureAlive();
    return _ffi.sendInput(
      _instance,
      kind: event.kind,
      xNorm: event.xNorm,
      yNorm: event.yNorm,
      dx: event.dx,
      dy: event.dy,
      button: event.button,
      down: event.down,
      wheel: event.wheel,
      scanCode: event.scanCode,
      modifiers: event.modifiers,
    );
  }

  @override
  int sendText(String text, {int replaceLen = 0, int coveredKey = 0}) {
    _ensureAlive();
    return _ffi.sendText(_instance,
        utf8: text, replaceLen: replaceLen, coveredKey: coveredKey);
  }

  @override
  bool get supportsTextKeyDedup => _ffi.abiVersion >= 0x0001000F;

  @override
  void disconnect() {
    _ensureAlive();
    _ffi.disconnect(_instance);
  }

  @override
  void dispose() {
    if (_disposed) {
      return;
    }
    // 先停回调再释放原生实例：已入队的 listener 事件若在 destroy 之后才执行，
    // 会拿已释放的 _instance 调快照函数（use-after-free）。
    _disposed = true;
    _eventCallable.close();
    _ffi.inputReleaseAll(_instance);
    _ffi.inputEnable(_instance, false);
    _ffi.textureRelease(_instance);
    _ffi.disconnect(_instance);
    _ffi.destroy(_instance);
    unawaited(_frameReady.close());
    unawaited(_frameFailed.close());
    unawaited(_sessionEvents.close());
    unawaited(_transferEvents.close());
    unawaited(_clipboardEvents.close());
    unawaited(_fileOpEvents.close());
    unawaited(_cameraStates.close());
    unawaited(_cameraFrames.close());
    unawaited(_audioStates.close());
    unawaited(_hostAudioStates.close());
    unawaited(_privacyScreenStates.close());
    unawaited(_lockScreenStates.close());
    unawaited(_lockStateEvents.close());
    unawaited(_unlockServiceStates.close());
    unawaited(_unlockStates.close());
    unawaited(_recordingStates.close());
  }

  void _ensureAlive() {
    if (_disposed) {
      throw StateError('FfiDesktopNative 已 dispose');
    }
  }
}
