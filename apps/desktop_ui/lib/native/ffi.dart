import 'dart:convert';
import 'dart:ffi';
import 'dart:typed_data' show Uint8List;

import 'package:ffi/ffi.dart';

import '../src/session/remote_cursor.dart';

/// `nycdesk_ffi.h` 的逐函数 Dart 映射（薄绑定）。
///
/// 纪律：
///   * **不要在 widget 里直接 new 这个类**：由 `FfiDesktopNative` / 注入的假实现使用，
///     这样 widget 测试永远不会加载 DLL；
///   * 构造函数接受 [DynamicLibrary]，测试可传任意实现（或直接不构造）；
///   * 回调是低层接口：`NativeCallable` 由调用方持有并负责 `close()`。
///     `nycdesk_ffi.h` 的回调 payload 只在回调期间有效，**不得**把指针保存到
///     `NativeCallable.listener`（异步执行时指针已失效）。

/// ABI 主版本；Dart 侧只比较 major。
const int kNycdeskFfiVersionMajor = 1;

// 错误码（与 nycdesk_ffi.h §4 一致）。
const int nycdeskOk = 0;
const int nycdeskErrInvalidArgument = -1;
const int nycdeskErrUnsupported = -2;
const int nycdeskErrNotFound = -3;
const int nycdeskErrTimeout = -4;
const int nycdeskErrIo = -5;
const int nycdeskErrInternal = -6;
const int nycdeskErrBusy = -7;
const int nycdeskErrAuth = -8;
const int nycdeskErrAlreadyRunning = -9;
const int nycdeskErrNoInstance = -10;
// v1.10：会话通道 TLS 握手内部判定“对端身份不符”。与 nycdeskErrIo 分开是刻意的：
// IO 该重连，pin 不符重连不会变对，而且界面必须能说「证书不匹配」而不是「连接失败」。
const int nycdeskErrTlsPinMismatch = -11;
// v1.18：落盘/文件路径的两种「名字在，但不能这么用」。与 nycdeskErrNotFound 分开是刻意的：
// 把没权限报成「不存在」会让上层重来一遍或换名字覆盖用户文件（NYCD-86 的根因）；
// 与 nycdeskErrIo 也分开：IO 该重连，这两条重连不会变对。
// 仅镜像 header，Dart 侧当前未用（docs/desktop-ffi-v1.md 仍引用这两个常量）。
const int nycdeskErrAccessDenied = -12;
// 目标名字已被占用（只在「不能覆盖」的语义里出现）。处置是换下一个候选名或如实报重名。
const int nycdeskErrAlreadyExists = -13;
// v1.24：中继明确拒了本次票据（replay / superseded / expired / bad_token / role_taken）。
// 与 nycdeskErrIo 分开是用户可见的：IO 说「网络不好、可以再试」，这条要说「这张票不行」；
// 同一张票重试必然再被拒一次，处置是换票重连（协议侧对应 RELAY_REJECTED / wire 26）。
const int nycdeskErrRelayRejected = -14;

// 事件 kind（与 nycdesk_ffi.h §2.1 一致）。
const int nycdeskEventConnected = 2;
const int nycdeskEventDisconnected = 3;
const int nycdeskEventFailed = 4;

// v1.16 文件互传（schema_rev 21）：payload 只有 4 字节 id，数量与名字在快照里取。
const int nycdeskEventFileIncoming = 8;
const int nycdeskEventFileProgress = 9;
const int nycdeskEventFileResult = 10;
// v1.20 摄像头：状态变化（payload = 4 字节 state）与**摄像头纹理**落帧。
// 与 FRAME_READY 分成两个 kind 而不是加一个 stream 字段：两路帧的消费者不同，
// 共用一条事件会让 Dart 必须再查一次「这是哪一路」才能 markFrame。
const int nycdeskEventCameraState = 11;
// v1.22 声音与静音（schema_rev 29）：声音 = 被控端麦克风下行 → 本机播放；
// 静音 = **被控端本机扬声器**的开关（远端静音，不是关掉本端播放）。
// payload 一律只当"有变化"的信号用，真实值读快照（异步派发后指针已失效）。
const int nycdeskEventAudioState = 13;
const int nycdeskEventHostAudioState = 14;

/// v1.27 剪贴板状态变化（对端通知到达 / 内容拉完 / 写本机完成或失败）。
/// payload = 4 字节小端 remote_seq；真实值一律取快照。
const int nycdeskEventClipboardState = 16;

/// v1.32 隐私屏状态变化（privacy_screen_ack 到达）。payload = 12 字节小端
/// （int32 ok / enabled / capture_excluded）；真实值一律取快照。
const int nycdeskEventPrivacyScreenState = 17;

/// v1.34 锁屏结果（lock_screen_ack 到达）。payload = 12 字节小端
/// （int32 ok / int32 lock_error / uint32 seq）；真实值一律取快照。
const int nycdeskEventLockScreenState = 18;

/// v1.34 宿主推送的锁状态（lock_state / lock_share_state 到达；新会话重置也走这条）。
/// payload = 12 字节小端（int32 kind 0=lock_state 1=lock_share_state / int32 value /
/// uint32 seq）；真实值一律取快照。
const int nycdeskEventLockState = 19;

/// v1.35 解锁服务状态（unlock_service_state 到达；get 与 set 的统一回包；新会话重置
/// 也走这条）。payload = 12 字节小端（int32 running / int32 available / uint32 seq）；
/// 真实值一律取快照。
const int nycdeskEventUnlockServiceState = 20;

/// v1.36 远程解锁（unlock_ack 到达；新会话重置也走这条）。payload = 12 字节小端
/// （int32 ok / int32 error_code / uint32 seq）；真实值一律取快照。
const int nycdeskEventUnlockState = 21;

/// v1.37 录像（NYCD-498）：状态变化（新会话重置也走这条）。payload = 8 字节小端
/// （int32 kind / int32 state）；真实值一律取快照（status/message/path）。
const int nycdeskEventRecordingState = 22;

/// 录制种类（与 nycdesk_ffi.h 的 NYCDESK_RECORD_KIND_* 同值）。
const int nycdeskRecordKindDesktop = 0;
const int nycdeskRecordKindCamera = 1;

/// 录制状态（与 nycdesk_ffi.h 的 NYCDESK_RECORD_STATE_* 同值）。
const int nycdeskRecordStateIdle = 0;
const int nycdeskRecordStateWaitingKeyframe = 1;
const int nycdeskRecordStateRecording = 2;
const int nycdeskRecordStateFinalizing = 3;
const int nycdeskRecordStateFailed = 4;

const int nycdeskUnlockErrNone = 0;
const int nycdeskUnlockErrUnsupported = 1;
const int nycdeskUnlockErrWrongPassword = 2;
const int nycdeskUnlockErrNotLocked = 3;
const int nycdeskUnlockErrUnavailable = 4;
const int nycdeskUnlockErrDisabled = 5;
const int nycdeskUnlockErrFailed = 6;

const int nycdeskUnlockServiceErrNone = 0;
const int nycdeskUnlockServiceErrUnsupported = 1;
const int nycdeskUnlockServiceErrFailed = 2;

const int nycdeskLockErrNone = 0;
const int nycdeskLockErrUnsupported = 1;
const int nycdeskLockErrFailed = 2;

/// 锁屏画面共享状态（与协议 LockSharePhase 同值）。
const int nycdeskLockShareStopped = 0;
const int nycdeskLockShareSharing = 1;
const int nycdeskLockShareFailed = 2;

/// 锁屏画面共享失败原因（与协议 LockShareReason 同值）。
const int nycdeskLockShareReasonOk = 0;
const int nycdeskLockShareReasonServiceUnavailable = 1;
const int nycdeskLockShareReasonServiceBusy = 2;
const int nycdeskLockShareReasonServiceTooOld = 3;
const int nycdeskLockShareReasonLocal = 4;

const int nycdeskPrivacyErrNone = 0;
const int nycdeskPrivacyErrUnsupported = 1;
const int nycdeskPrivacyErrFailed = 2;

const int nycdeskAudioStateOff = 0;
const int nycdeskAudioStateStarting = 1;
const int nycdeskAudioStateStreaming = 2;
const int nycdeskAudioStateDenied = 3;
const int nycdeskAudioStateError = 4;

const int nycdeskAudioErrNone = 0;
const int nycdeskAudioErrNoDevice = 1;
const int nycdeskAudioErrBusy = 2;
const int nycdeskAudioErrDenied = 3;
const int nycdeskAudioErrFailed = 4;
const int nycdeskAudioErrUnsupported = 5;

const int nycdeskHostAudioErrNone = 0;
const int nycdeskHostAudioErrUnsupported = 1;
const int nycdeskEventCameraFrameReady = 12;

// 摄像头状态（与 nycdesk_ffi.h 的 NYCDESK_CAMERA_STATE_* 同值）。
// denied 与 error 必须分开：前者是对面没授权（重试不会变对），后者可以再试一次。
const int nycdeskCameraStateOff = 0;
const int nycdeskCameraStateStarting = 1;
const int nycdeskCameraStateStreaming = 2;
const int nycdeskCameraStateDenied = 3;
const int nycdeskCameraStateError = 4;
const int nycdeskEventFrameReady = 6;
const int nycdeskEventFrameFailed = 7;

// 帧级失败原因（与 nycdesk_ffi.h 的 NYCDESK_FRAME_REASON_* 同值）。
const int nycdeskFrameReasonNone = 0;
const int nycdeskFrameReasonInvalid = 1;
const int nycdeskFrameReasonSizeUnsupported = 2;
const int nycdeskFrameReasonFormatUnsupported = 3;
const int nycdeskFrameReasonDeviceLost = 4;

/// 本地输入事件（C 结构布局一致；只由 DLL 填、Dart 只读）。
final class NycdeskInputEvent extends Struct {
  @Int32()
  external int kind;

  @Uint16()
  external int xNorm;

  @Uint16()
  external int yNorm;

  @Int32()
  external int dx;

  @Int32()
  external int dy;

  @Int32()
  external int button;

  @Int32()
  external int down;

  @Int32()
  external int wheel;

  @Uint32()
  external int scanCode;

  @Uint32()
  external int modifiers;

  @Uint64()
  external int timestampUs;

  @override
  String toString() =>
      'NycdeskInputEvent(kind: $kind, x: $xNorm, y: $yNorm, dx: $dx, dy: $dy, '
      'button: $button, down: $down, wheel: $wheel, scan: $scanCode, '
      'modifiers: $modifiers, t: $timestampUs)';
}

/// v1.4 帧状态快照（`nycdesk_frame_status` 的 out 参数）。
///
/// 为什么要这个结构体而不是直接读事件 payload：回调是 `NativeCallable.listener`，
/// 在 isolate 上**异步**执行，payload 指针在回调真正执行时早已失效。异步消费者只
/// 能用这里取标量快照（docs/desktop-ffi-v1.md §2.1）。
/// 一次文件传输事件的快照（v1.16）。payload 指针在 Dart 侧早已失效，
/// 数量与字符串一律从快照 / 线程私有副本取 —— 与 FRAME_READY 同一条纪律。
final class NycdeskTransferInfo extends Struct {
  @Uint32()
  external int structSize;

  @Uint32()
  external int id;

  @Int32()
  external int event;

  @Int32()
  external int outcome;

  @Int32()
  external int outgoing;

  @Uint64()
  external int total;

  @Uint64()
  external int transferred;

  /// v1.26（schema_rev 33）：当前速率（字节/秒；0 = 未知或暂停）。
  @Uint64()
  external int rateBps;

  /// v1.26：暂停态（只有独立文件通道会填）。
  @Int32()
  external int paused;
}

/// 快照的不可变副本。
class TransferSnapshot {
  const TransferSnapshot({
    required this.id,
    required this.event,
    required this.outcome,
    required this.outgoing,
    required this.total,
    required this.transferred,
    this.rateBps = 0,
    this.paused = false,
  });

  final int id;
  final int event;
  final int outcome;
  final bool outgoing;
  final int total;
  final int transferred;
  final int rateBps;
  final bool paused;
}

/// v1.27 剪贴板状态（`NycdeskClipboardStatus`）。
final class NycdeskClipboardStatus extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int localAvailable;

  @Int32()
  external int hasRemote;

  @Uint32()
  external int remoteSeq;

  @Uint32()
  external int remoteFormats;

  @Int32()
  external int remoteSensitive;

  @Int32()
  external int pendingReady;

  @Uint32()
  external int assemblingTotal;

  @Uint32()
  external int assemblingReceived;

  @Uint32()
  external int appliedSeq;
}

/// 快照的不可变副本。
class ClipboardSnapshot {
  const ClipboardSnapshot({
    required this.localAvailable,
    required this.hasRemote,
    required this.remoteSeq,
    required this.remoteFormats,
    required this.remoteSensitive,
    required this.pendingReady,
    required this.assemblingTotal,
    required this.assemblingReceived,
    required this.appliedSeq,
  });

  final bool localAvailable;
  final bool hasRemote;
  final int remoteSeq;
  final int remoteFormats;
  final bool remoteSensitive;
  final bool pendingReady;
  final int assemblingTotal;
  final int assemblingReceived;
  final int appliedSeq;

  bool has(int formatBit) => (remoteFormats & formatBit) != 0;
}

final class NycdeskFrameStatus extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int failureReason;

  @Uint32()
  external int frameWidth;

  @Uint32()
  external int frameHeight;

  @Uint32()
  external int textureWidth;

  @Uint32()
  external int textureHeight;

  /// v1.6（schema_rev 7）：被控端采集是否把光标画进了帧。老 DLL 不会写这一项，
  /// 读到的是 0 —— 与「没画/未知」同一个语义，桌面壳据此不隐藏本地光标（失败安全）。
  @Int32()
  external int cursorBaked;
}

/// v1.22 光标状态快照（schema_rev 26，NYCD-201）。与 `nycdesk_cursor_state` 一一对应。
final class NycdeskCursorState extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int enabled;

  @Int32()
  external int visible;

  @Uint32()
  external int xNorm;

  @Uint32()
  external int yNorm;

  @Uint32()
  external int shapeId;

  @Uint32()
  external int transformVersion;

  @Uint32()
  external int displayId;

  @Int32()
  external int width;

  @Int32()
  external int height;

  @Int32()
  external int hotspotX;

  @Int32()
  external int hotspotY;

  @Uint32()
  external int pixelsLen;

  @Uint64()
  external int revision;
}

/// v1.7 注入统计快照（Q1）。全部是**累计计数**，调用方自己算增量。
final class NycdeskInputStats extends Struct {
  @Uint32()
  external int structSize;

  @Uint64()
  external int applied;

  @Uint64()
  external int droppedStale;

  @Uint64()
  external int rejected;

  @Uint64()
  external int deliveryErrors;

  @Uint64()
  external int textApplied;

  @Uint64()
  external int textRejected;

  @Uint64()
  external int releaseAllCount;

  /// v1.8（Q2）：输入往返延迟（毫秒）。0 = 还没测到样本（不是「零延迟」）。
  @Uint32()
  external int rttMs;
}

/// v1.12 一台显示器（`nycdesk_displays` 的行，来自被控端 `session.start.displays`）。
///
/// 坐标是**虚拟桌面**坐标；id 是 host 分配的真实 id（从 1 起），不是数组下标。
/// 协议里没有 `primary` 字段：主屏判定 = 虚拟桌面原点 (0,0)，三端同一口径。
final class NycdeskDisplayInfo extends Struct {
  @Uint32()
  external int id;

  @Int32()
  external int x;

  @Int32()
  external int y;

  @Uint32()
  external int width;

  @Uint32()
  external int height;

  @Float()
  external double scale;

  @Int32()
  external int primary;
}

/// v1.20 摄像头状态快照（`nycdesk_camera_status` 的 out 参数）。
final class NycdeskCameraStatus extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int state;

  @Uint32()
  external int frames;

  @Uint32()
  external int width;

  @Uint32()
  external int height;

  @Uint32()
  external int fps;

  /// v1.31：画面是否被遮挡（硬件隐私开关/挡板/合盖）；0/1。
  @Int32()
  external int occluded;
}

/// v1.22 声音状态快照（`nycdesk_audio_status` 的 out 参数）。
final class NycdeskAudioStatus extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int state;

  @Int32()
  external int errorCode;
}

/// v1.22 被控端外放静音状态快照。haveState=0 表示**还没收到过**真实状态 ——
/// 界面此时必须显示"未知"，而不是默认的"未静音"（后者是猜的）。
final class NycdeskHostAudioStatus extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int haveState;

  @Int32()
  external int ok;

  @Int32()
  external int muted;

  @Int32()
  external int errorCode;
}

/// v1.32 隐私屏状态快照（`nycdesk_privacy_screen_status` 的 out 参数）。
final class NycdeskPrivacyScreenStatus extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int haveState;

  @Int32()
  external int ok;

  @Int32()
  external int enabled;

  @Int32()
  external int captureExcluded;

  @Int32()
  external int errorCode;

  @Uint32()
  external int seq;

  @Int32()
  external int pending;

  /// v1.33：本地键鼠是否实际被禁用（以 ack 为准；钩子可能装不上）。
  @Int32()
  external int inputBlocked;
}

/// v1.34 锁屏远端状态快照（`nycdesk_lock_screen_status` 的 out 参数）。
final class NycdeskLockState extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int haveState;

  @Int32()
  external int ok;

  @Int32()
  external int locked;

  @Int32()
  external int lockError;

  @Int32()
  external int errorCode;

  @Uint32()
  external int seq;

  @Int32()
  external int pending;

  @Int32()
  external int haveLockState;

  @Uint32()
  external int lockStateSeq;

  @Int32()
  external int lockShareState;

  @Int32()
  external int lockShareReason;

  @Uint32()
  external int lockShareSeq;
}

/// v1.35 解锁服务状态快照（`nycdesk_unlock_service_status` 的 out 参数）。
final class NycdeskUnlockServiceStatus extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int haveState;

  @Int32()
  external int running;

  @Int32()
  external int available;

  @Int32()
  external int errorCode;

  @Uint32()
  external int seq;

  @Int32()
  external int pending;
}

/// v1.36 远程解锁状态快照（`nycdesk_unlock_status` 的 out 参数）。
final class NycdeskUnlockState extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int haveState;

  @Int32()
  external int ok;

  @Int32()
  external int errorCode;

  @Uint32()
  external int seq;

  @Int32()
  external int pending;
}

/// v1.37 录像状态快照（`nycdesk_record_status` 的 out 参数）。
final class NycdeskRecordingStatus extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int state;

  @Uint64()
  external int frames;

  @Uint64()
  external int bytes;

  @Uint64()
  external int durationMs;
}

typedef _DisplaysNative = Int32 Function(
    Pointer<Void>, Pointer<NycdeskDisplayInfo>, Uint32, Pointer<Uint32>);
typedef _DisplaysDart = int Function(
    Pointer<Void>, Pointer<NycdeskDisplayInfo>, int, Pointer<Uint32>);

typedef _InputStatsNative = Int32 Function(Pointer<Void>, Pointer<NycdeskInputStats>);
typedef _InputStatsDart = int Function(Pointer<Void>, Pointer<NycdeskInputStats>);

typedef _ClipboardStatusNative = Int32 Function(Pointer<Void>, Pointer<NycdeskClipboardStatus>);
typedef _ClipboardStatusDart = int Function(Pointer<Void>, Pointer<NycdeskClipboardStatus>);
typedef _ClipboardFetchNative = Int32 Function(Pointer<Void>, Int32);
typedef _ClipboardFetchDart = int Function(Pointer<Void>, int);
typedef _TransferSnapshotNative = Int32 Function(Pointer<Void>, Pointer<NycdeskTransferInfo>);
typedef _TransferSnapshotDart = int Function(Pointer<Void>, Pointer<NycdeskTransferInfo>);
typedef _TransferSendNative = Int32 Function(Pointer<Void>, Pointer<Utf8>, Pointer<Uint32>);
typedef _TransferSendDart = int Function(Pointer<Void>, Pointer<Utf8>, Pointer<Uint32>);
typedef _TransferSendToNative = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Pointer<Utf8>, Pointer<Utf8>, Pointer<Uint32>);
typedef _TransferSendToDart = int Function(
    Pointer<Void>, Pointer<Utf8>, Pointer<Utf8>, Pointer<Utf8>, Pointer<Uint32>);
typedef _FileGetNative = Int32 Function(Pointer<Void>, Pointer<Utf8>, Uint64);
typedef _FileGetDart = int Function(Pointer<Void>, Pointer<Utf8>, int);
typedef _TransferAcceptNative = Int32 Function(Pointer<Void>, Uint32, Pointer<Utf8>);
typedef _TransferAcceptDart = int Function(Pointer<Void>, int, Pointer<Utf8>);
typedef _TransferIdNative = Int32 Function(Pointer<Void>, Uint32);
typedef _TransferIdDart = int Function(Pointer<Void>, int);
typedef _FrameStatusNative = Int32 Function(Pointer<Void>, Pointer<NycdeskFrameStatus>);
typedef _FrameStatusDart = int Function(Pointer<Void>, Pointer<NycdeskFrameStatus>);
typedef _CursorStateNative = Int32 Function(Pointer<Void>, Pointer<NycdeskCursorState>);
typedef _CursorStateDart = int Function(Pointer<Void>, Pointer<NycdeskCursorState>);
typedef _CursorPixelsNative = Int32 Function(
    Pointer<Void>, Pointer<Uint8>, Uint32, Pointer<Uint32>);
typedef _CursorPixelsDart = int Function(
    Pointer<Void>, Pointer<Uint8>, int, Pointer<Uint32>);

typedef EventCallbackNative = Void Function(
    Pointer<Void> ctx, Int32 kind, Pointer<Uint8> payload, Uint32 len);

// ---- C 函数签名 ----
typedef _Int32VoidNative = Int32 Function();
typedef _Int32VoidDart = int Function();

typedef _CharPtrVoidNative = Pointer<Utf8> Function();
typedef _CharPtrVoidDart = Pointer<Utf8> Function();

typedef _CreateNative = Pointer<Void> Function();
typedef _CreateDart = Pointer<Void> Function();

typedef _DestroyNative = Void Function(Pointer<Void>);
typedef _DestroyDart = void Function(Pointer<Void>);

typedef _SetEventCallbackNative = Int32 Function(
    Pointer<Void>, Pointer<NativeFunction<EventCallbackNative>>, Pointer<Void>);
typedef _SetEventCallbackDart = int Function(
    Pointer<Void>, Pointer<NativeFunction<EventCallbackNative>>, Pointer<Void>);

typedef _CharPtrInstanceNative = Pointer<Utf8> Function(Pointer<Void>);
typedef _CharPtrInstanceDart = Pointer<Utf8> Function(Pointer<Void>);

typedef _Int32InstanceNative = Int32 Function(Pointer<Void>);
typedef _Int32InstanceDart = int Function(Pointer<Void>);

typedef _ConnectNative = Int32 Function(Pointer<Void>, Pointer<Utf8>);
typedef _ConnectDart = int Function(Pointer<Void>, Pointer<Utf8>);

typedef _ConnectExNative = Int32 Function(Pointer<Void>, Pointer<Utf8>, Uint16,
    Pointer<Utf8>, Uint32, Uint32);
typedef _ConnectExDart = int Function(
    Pointer<Void>, Pointer<Utf8>, int, Pointer<Utf8>, int, int);

typedef _ConnectPersistentNative = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Uint16, Pointer<Utf8>, Uint32);
typedef _ConnectPersistentDart = int Function(
    Pointer<Void>, Pointer<Utf8>, int, Pointer<Utf8>, int);

// v1.9 会话通道 TLS：比明文入口多一个对端叶子证书的 SPKI pin（64 位 hex）。
typedef _ConnectTlsNative = Int32 Function(Pointer<Void>, Pointer<Utf8>, Uint16, Pointer<Utf8>,
    Pointer<Utf8>, Uint32, Uint32);
typedef _ConnectTlsDart = int Function(
    Pointer<Void>, Pointer<Utf8>, int, Pointer<Utf8>, Pointer<Utf8>, int, int);

typedef _ConnectViaSignalingNative = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Uint16, Pointer<Utf8>, Pointer<Utf8>, Uint32);
typedef _ConnectViaSignalingDart = int Function(
    Pointer<Void>, Pointer<Utf8>, int, Pointer<Utf8>, Pointer<Utf8>, int);

typedef _SignalingInfoNative = Int32 Function(Pointer<Void>, Pointer<NycdeskSignalingInfoC>);
typedef _SignalingInfoDart = int Function(Pointer<Void>, Pointer<NycdeskSignalingInfoC>);

/// `NycdeskSignalingInfo`（nycdesk_ffi.h v1.21）的 Dart 结构布局。
final class NycdeskSignalingInfoC extends Struct {
  @Uint32()
  external int structSize;

  @Int32()
  external int used;

  @Int32()
  external int serverPinVerified;

  @Uint32()
  external int lookupMs;

  @Int32()
  external int channel;

  @Uint32()
  external int candidates;

  @Uint32()
  external int candidatesDialable;

  @Int32()
  external int sessionPinFromLookup;
}

typedef _ConnectPersistentTlsNative = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Uint16, Pointer<Utf8>, Pointer<Utf8>, Uint32);
typedef _ConnectPersistentTlsDart = int Function(
    Pointer<Void>, Pointer<Utf8>, int, Pointer<Utf8>, Pointer<Utf8>, int);

// v1.19 对端指纹：写 64 位 hex + NUL 到调用方给的缓冲（容量至少 65）。
typedef _PeerPinNative = Int32 Function(Pointer<Void>, Pointer<Utf8>, Uint32);
typedef _PeerPinDart = int Function(Pointer<Void>, Pointer<Utf8>, int);

// v1.11 manifest 验签原语：只做 P-256 数学与编码规则，选公钥/作废/时间窗在 Dart 侧。
// 签名值、摘要、SPKI 都是裸字节（不是 hex 字符串）：这一层不该关心文本格式。
typedef _VerifyEcdsaP256Native = Int32 Function(
    Pointer<Uint8>, IntPtr, Pointer<Uint8>, Pointer<Uint8>, IntPtr);
typedef _VerifyEcdsaP256Dart = int Function(
    Pointer<Uint8>, int, Pointer<Uint8>, Pointer<Uint8>, int);

/// v1.3 主控端输入注入：参数顺序与 C 签名 nycdesk_send_input 一一对应。
typedef _SendInputNative = Int32 Function(Pointer<Void>, Int32, Uint16, Uint16, Int32, Int32,
    Int32, Int32, Int32, Uint32, Uint32);
typedef _SendInputDart = int Function(
    Pointer<Void>, int, int, int, int, int, int, int, int, int, int);

/// v1.4 主控端文本注入：与 C 签名 nycdesk_send_text 一一对应。
typedef _SendTextNative = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Uint32, Uint32, Uint32);
typedef _SendTextDart = int Function(Pointer<Void>, Pointer<Utf8>, int, int, int);

// v1.20 摄像头：起流带一组规格（空 camera_id = 让被控端选第一台）。
typedef _CameraStartNative = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Int32, Int32, Int32, Int32);
typedef _CameraStartDart = int Function(Pointer<Void>, Pointer<Utf8>, int, int, int, int);

typedef _CameraStatusNative = Int32 Function(Pointer<Void>, Pointer<NycdeskCameraStatus>);
typedef _CameraStatusDart = int Function(Pointer<Void>, Pointer<NycdeskCameraStatus>);

typedef _VideoEnableNative = Int32 Function(Pointer<Void>, Int32, Pointer<Utf8>);
typedef _VideoEnableDart = int Function(Pointer<Void>, int, Pointer<Utf8>);
typedef _AudioStartNative = Int32 Function(Pointer<Void>, Pointer<Utf8>, Int32);
typedef _AudioStartDart = int Function(Pointer<Void>, Pointer<Utf8>, int);
typedef _AudioStartExNative = Int32 Function(Pointer<Void>, Pointer<Utf8>, Int32, Int32);
typedef _AudioStartExDart = int Function(Pointer<Void>, Pointer<Utf8>, int, int);

typedef _AudioStatusNative = Int32 Function(Pointer<Void>, Pointer<NycdeskAudioStatus>);
typedef _AudioStatusDart = int Function(Pointer<Void>, Pointer<NycdeskAudioStatus>);

typedef _HostAudioSetMuteNative = Int32 Function(Pointer<Void>, Int32);
typedef _HostAudioSetMuteDart = int Function(Pointer<Void>, int);

typedef _HostAudioStatusNative = Int32 Function(Pointer<Void>, Pointer<NycdeskHostAudioStatus>);
typedef _HostAudioStatusDart = int Function(Pointer<Void>, Pointer<NycdeskHostAudioStatus>);

typedef _PrivacyScreenSetNative = Int32 Function(Pointer<Void>, Int32);
typedef _PrivacyScreenSetDart = int Function(Pointer<Void>, int);
typedef _PrivacyScreenSetExNative = Int32 Function(Pointer<Void>, Int32, Int32);
typedef _PrivacyScreenSetExDart = int Function(Pointer<Void>, int, int);
typedef _PrivacyScreenStatusNative = Int32 Function(
    Pointer<Void>, Pointer<NycdeskPrivacyScreenStatus>);
typedef _PrivacyScreenStatusDart = int Function(
    Pointer<Void>, Pointer<NycdeskPrivacyScreenStatus>);
typedef _LockScreenStatusNative = Int32 Function(Pointer<Void>, Pointer<NycdeskLockState>);
typedef _LockScreenStatusDart = int Function(Pointer<Void>, Pointer<NycdeskLockState>);
typedef _UnlockServiceStatusNative = Int32 Function(
    Pointer<Void>, Pointer<NycdeskUnlockServiceStatus>);
typedef _UnlockServiceStatusDart = int Function(
    Pointer<Void>, Pointer<NycdeskUnlockServiceStatus>);
typedef _UnlockSendNative = Int32 Function(
    Pointer<Void>, Pointer<Uint8>, Uint32, Pointer<Uint32>);
typedef _UnlockSendDart = int Function(
    Pointer<Void>, Pointer<Uint8>, int, Pointer<Uint32>);
typedef _UnlockStatusNative = Int32 Function(Pointer<Void>, Pointer<NycdeskUnlockState>);
typedef _UnlockStatusDart = int Function(Pointer<Void>, Pointer<NycdeskUnlockState>);
typedef _RecordStartNative = Int32 Function(Pointer<Void>, Int32, Pointer<Utf8>);
typedef _RecordStartDart = int Function(Pointer<Void>, int, Pointer<Utf8>);
typedef _RecordStatusNative = Int32 Function(
    Pointer<Void>, Int32, Pointer<NycdeskRecordingStatus>);
typedef _RecordStatusDart = int Function(
    Pointer<Void>, int, Pointer<NycdeskRecordingStatus>);
typedef _CharPtrInstanceInt32Native = Pointer<Utf8> Function(Pointer<Void>, Int32);
typedef _CharPtrInstanceInt32Dart = Pointer<Utf8> Function(Pointer<Void>, int);

typedef _VoidInstanceNative = Void Function(Pointer<Void>);
typedef _VoidInstanceDart = void Function(Pointer<Void>);

typedef _TextureCreateNative = Int64 Function(Pointer<Void>, Int32, Int32);
typedef _TextureCreateDart = int Function(Pointer<Void>, int, int);

typedef _Uint64InstanceNative = Uint64 Function(Pointer<Void>);
typedef _Uint64InstanceDart = int Function(Pointer<Void>);

typedef _TextureResizeNative = Int32 Function(Pointer<Void>, Int32, Int32);
typedef _TextureResizeDart = int Function(Pointer<Void>, int, int);

typedef _Int32InstanceInt32Native = Int32 Function(Pointer<Void>, Int32);
typedef _Int32InstanceInt32Dart = int Function(Pointer<Void>, int);

typedef _Int32InstanceUint32Native = Int32 Function(Pointer<Void>, Uint32);
typedef _Int32InstanceUint32Dart = int Function(Pointer<Void>, int);

typedef _Int32InstanceInt64Native = Int32 Function(Pointer<Void>, Int64);
typedef _Int32InstanceInt64Dart = int Function(Pointer<Void>, int);

typedef _SimulateFrameNative = Int32 Function(Pointer<Void>, Int32, Int32);
typedef _SimulateFrameDart = int Function(Pointer<Void>, int, int);

/// 一台显示器的 Dart 视图（纯值，不持指针）。
///
/// [value] 是**选屏时该传的值**：主屏统一记 0（协议里 0 就是「主屏」别名），
/// 副屏用自己的真实 id。这样「没选过」与「选了主屏」是同一种状态，
/// 界面上不会出现两颗芯片同时点亮。
class RemoteDisplay {
  const RemoteDisplay({
    required this.id,
    required this.x,
    required this.y,
    required this.width,
    required this.height,
    required this.scale,
  });

  final int id;

  /// 虚拟桌面坐标（副屏在主屏左侧/上方时为负）。
  final int x;
  final int y;
  final int width;
  final int height;

  /// DPI 倍率（1.0 = 96dpi）。0 视为未上报 → 按 1.0 显示。
  final double scale;

  /// 主屏判定：虚拟桌面原点恒属主屏（Windows 上恒成立；协议里没有 primary 字段，
  /// 三端都用这条约定，别各自再加一套）。
  bool get isPrimary => x == 0 && y == 0;

  int get value => isPrimary ? 0 : id;

  /// 菜单里那一行：`主屏 1920×1080`、`屏2 2560×1440 · 125%`。
  String get label {
    final String name = isPrimary ? '主屏' : '屏$id';
    final int ratio = scale > 0 ? (scale * 100).round() : 100;
    final String zoom = ratio == 100 ? '' : ' · $ratio%';
    return '$name $width×$height$zoom';
  }

  @override
  bool operator ==(Object other) =>
      other is RemoteDisplay &&
      other.id == id &&
      other.x == x &&
      other.y == y &&
      other.width == width &&
      other.height == height &&
      other.scale == scale;

  @override
  int get hashCode => Object.hash(id, x, y, width, height, scale);
}

/// `NycdeskFrameStatus` 的 Dart 视图（纯值，不持指针）。
class FrameStatusSnapshot {
  const FrameStatusSnapshot({
    required this.failureReason,
    required this.frameWidth,
    required this.frameHeight,
    required this.textureWidth,
    required this.textureHeight,
    this.cursorBaked = 0,
  });

  /// 0 = 无失败；其余见 nycdeskFrameReason*。
  final int failureReason;

  /// 最近一次成功落帧的真实尺寸；0 表示还没有落过帧。
  final int frameWidth;
  final int frameHeight;

  /// 当前共享纹理尺寸（texture_create/resize 的入参）。
  final int textureWidth;
  final int textureHeight;

  /// 被控端采集是否把光标画进了帧（1=画了）。锁定态靠它决定藏不藏本地光标：
  /// 藏了而画面里又没有光标，用户一个光标都看不见。
  final int cursorBaked;

  bool get remoteCursorBaked => cursorBaked != 0;
}

/// v1.20 摄像头状态快照（`NycdeskCameraStatus` 的 Dart 视图，纯值）。
class CameraStatusSnapshot {
  const CameraStatusSnapshot({
    this.state = nycdeskCameraStateOff,
    this.frames = 0,
    this.width = 0,
    this.height = 0,
    this.fps = 0,
    this.occluded = false,
  });

  /// 见 nycdeskCameraState*。**denied 与 error 是两件事**：前者是对面没授权，
  /// 重试同一请求不会变对；后者本机/链路出错，值得再试一次。
  final int state;

  /// 已上屏的帧数（累计）。0 = 还没有画面 —— 与「对端没推流」要能分开看。
  final int frames;

  /// 对端回报的流尺寸/帧率；0 = 还没收到状态。
  final int width;
  final int height;
  final int fps;

  /// v1.31：对端画面是否被遮挡（硬件隐私开关/挡板/合盖）。
  final bool occluded;
}

/// v1.22 声音状态快照（纯值）。
class AudioStatusSnapshot {
  const AudioStatusSnapshot({
    this.state = nycdeskAudioStateOff,
    this.errorCode = nycdeskAudioErrNone,
  });

  final int state;

  /// 见 nycdeskAudioErr*。NO_DEVICE 与 BUSY 的下一步动作不同（插设备 / 关占用者）。
  final int errorCode;
}

/// v1.22 被控端外放静音状态快照（纯值）。
class HostAudioStatusSnapshot {
  const HostAudioStatusSnapshot({
    this.haveState = false,
    this.ok = false,
    this.muted = false,
    this.errorCode = nycdeskHostAudioErrNone,
  });

  /// false = 还没收到过被控端的真实状态。界面必须显示"未知"。
  final bool haveState;
  final bool ok;
  final bool muted;
  final int errorCode;
}

/// v1.32 隐私屏状态快照（纯值）。`enabled && !captureExcluded` = 降级（远端也会黑）。
class PrivacyScreenStatusSnapshot {
  const PrivacyScreenStatusSnapshot({
    this.haveState = false,
    this.ok = false,
    this.enabled = false,
    this.captureExcluded = false,
    this.inputBlocked = false,
    this.errorCode = nycdeskPrivacyErrNone,
    this.seq = 0,
    this.pending = false,
  });

  final bool haveState;
  final bool ok;
  final bool enabled;
  final bool captureExcluded;

  /// v1.33：本地键鼠是否实际被禁用（以 ack 为准，不是回显请求）。
  final bool inputBlocked;
  final int errorCode;
  final int seq;
  final bool pending;
}

/// v1.34 锁屏远端状态快照（纯值）。
///
/// `locked` 是远端此刻锁着（ack ok 或 lock_state=Locked）；`lockShareState` /
/// `lockShareReason` 是宿主推来的锁屏画面共享状态与失败原因（失败时界面必须说清
/// 「画面黑不是断线」以及下一步去哪）。
class LockScreenStatusSnapshot {
  const LockScreenStatusSnapshot({
    this.haveState = false,
    this.ok = false,
    this.locked = false,
    this.lockError = 0,
    this.errorCode = nycdeskLockErrNone,
    this.seq = 0,
    this.pending = false,
    this.haveLockState = false,
    this.lockStateSeq = 0,
    this.lockShareState = nycdeskLockShareStopped,
    this.lockShareReason = nycdeskLockShareReasonOk,
    this.lockShareSeq = 0,
  });

  /// 1 = 收到过 `lock_screen_ack`。
  final bool haveState;

  /// 最近一次 ack 是否成功。
  final bool ok;

  /// 远端此刻锁着（ack ok 或 `lock_state=Locked`）。
  final bool locked;

  /// `LockWorkStation` 失败时的 `GetLastError`；0 = 无。
  final int lockError;

  /// `nycdeskLockErr*`。
  final int errorCode;

  /// 最近一次 ack 回显的请求序号。
  final int seq;

  /// 请求已登记 / 已发出、在等 ack。
  final bool pending;

  /// 1 = 收到过 `lock_state` 推送。
  final bool haveLockState;

  /// 最近一次 `lock_state` 的 seq（宿主实例内单调，宿主重启归零）。
  final int lockStateSeq;

  /// `nycdeskLockShare*`。
  final int lockShareState;

  /// `nycdeskLockShareReason*`。
  final int lockShareReason;

  /// 最近一次 `lock_share_state` 的 seq。
  final int lockShareSeq;
}

/// v1.36 远程解锁状态快照（纯值）。
///
/// `haveState` = 本会话收到过 unlock_ack；`errorCode` 见 nycdeskUnlockErr*；
/// `pending` = 请求已登记/已发出、在等 ack。快照绝不携带口令。
class UnlockStatusSnapshot {
  const UnlockStatusSnapshot({
    this.haveState = false,
    this.ok = false,
    this.errorCode = nycdeskUnlockErrNone,
    this.seq = 0,
    this.pending = false,
  });

  final bool haveState;
  final bool ok;
  final int errorCode;
  final int seq;
  final bool pending;
}

/// v1.35 解锁服务状态快照（纯值）。
///
/// `running` 是 SCM 真值（服务跑没跑）；`available` 是此刻能不能真的解锁（在跑 + 有
/// 交互会话）。两者必须分开显示：下一步动作不同（去启动服务 / 去被控端登录）。
class UnlockServiceStatusSnapshot {
  const UnlockServiceStatusSnapshot({
    this.haveState = false,
    this.running = false,
    this.available = false,
    this.errorCode = nycdeskUnlockServiceErrNone,
    this.seq = 0,
    this.pending = false,
  });

  /// 1 = 收到过 `unlock_service_state`（或 UNSUPPORTED 失败结论）。
  final bool haveState;

  /// SCM 真值：服务是否在运行。
  final bool running;

  /// 此刻能真的解锁（在跑 + 有交互会话）。
  final bool available;

  /// `nycdeskUnlockServiceErr*`。
  final int errorCode;

  /// 最近一次回包回显的请求序号。
  final int seq;

  /// 请求已登记 / 已发出、在等回包。
  final bool pending;
}

/// v1.37 录像状态快照（纯值）。
class RecordingStatusSnapshot {
  const RecordingStatusSnapshot({
    this.state = nycdeskRecordStateIdle,
    this.frames = 0,
    this.bytes = 0,
    this.durationMs = 0,
  });

  /// 见 nycdeskRecordState*。
  final int state;

  /// 已写入的帧数。
  final int frames;

  /// 已写入的样本载荷累计字节。
  final int bytes;

  /// 首末样本区间（毫秒）。
  final int durationMs;
}

/// 注入统计（Q1）：被控端 `session.input_stats` 的快照。
///
/// 为什么是快照而不是事件流：被控端本来就按 1s/20 条节流推送，状态条 1s 读一次足够；
/// 事件回调那条路只能带一个指针（异步派发后已失效），把数字搬出来反而更绕。
class InputStatsSnapshot {
  const InputStatsSnapshot({
    this.rejected = 0,
    this.deliveryErrors = 0,
    this.rttMs = 0,
  });

  /// 被策略层/平台**拒收**的条数（非法扫描码等）。
  final int rejected;

  /// 收下了但**注入没成功**的条数（UIPI 拦截、桌面切换）。
  ///
  /// 与 [rejected] 分开：前者是「没答理」，这里是「答理了但系统不让」。
  /// 用户看到的都是「点了没反应」，只有这两个数能告诉他到底卡在哪一段。
  final int deliveryErrors;

  /// 输入往返延迟（毫秒），0 = 还没测到样本。
  ///
  /// 这是**一次真实往返**：主控端记下每条输入的发送时刻，被控端每 16 条回一条
  /// `input_ack{seq}`，回来时用本端时钟做差。不是「帧间隔」也不是「心跳」。
  final int rttMs;
}

/// 原生回写的输出长度按「本次分配容量」夹紧。
///
/// 契约上 native 应保证 `out <= capacity`，但坏 DLL / ABI 错配报大了就会按一个
/// 比 arena 更大的上界去读 native 内存（越界读）。0 / 负数一律按「没有输出」处理。
int clampedOutputLength(int reported, int capacity) {
  if (reported <= 0 || capacity <= 0) {
    return 0;
  }
  return reported > capacity ? capacity : reported;
}

/// source 路由与缺符号拒绝的唯一实现（PR-2 复核 low 7）。
///
/// 抽成独立函数是为了让 Dart 单测能直接注入两条绑定：source != 0（听扬声器）必须走
/// `nycdesk_audio_start_ex`，老 DLL 没有 `_ex` 时返回 Unsupported，绝不退回普通
/// `nycdesk_audio_start`（那会把「听扬声器」悄悄开成默认麦克风）。
int audioStartWithBindings({
  required int Function(Pointer<Void>, Pointer<Utf8>, int)? start,
  required int Function(Pointer<Void>, Pointer<Utf8>, int, int)? startEx,
  required Pointer<Void> instance,
  required String audioId,
  required int kbps,
  int source = 0,
}) {
  if (source != 0) {
    if (startEx == null) {
      return nycdeskErrUnsupported;
    }
    return using((Arena arena) {
      final Pointer<Utf8> id = audioId.toNativeUtf8(allocator: arena);
      return startEx(instance, id, kbps, source);
    });
  }
  if (start == null) {
    return nycdeskErrUnsupported;
  }
  return using((Arena arena) {
    final Pointer<Utf8> id = audioId.toNativeUtf8(allocator: arena);
    return start(instance, id, kbps);
  });
}

/// 远程解锁发送的唯一实现：把口令字节拷进 native 缓冲、调用 FFI，并在 finally 里
/// **先清零再释放**（成功/失败/异常都不留明文）。不使用 `toNativeUtf8`：它分配的缓冲
/// 无法在释放前清零。
///
/// 抽成独立函数是为了让单测注入 allocate/release，观察清零确实发生在释放之前；
/// 生产路径只传 calloc。
({int rc, int seq}) unlockSendWithBinding({
  required int Function(Pointer<Void>, Pointer<Uint8>, int, Pointer<Uint32>) bind,
  required Pointer<Void> instance,
  required Uint8List bytes,
  Pointer<Uint8> Function(int size)? allocate,
  void Function(Pointer<Uint8>)? release,
}) {
  final int len = bytes.length;
  final Pointer<Uint8> Function(int size) alloc =
      allocate ?? (int size) => calloc<Uint8>(size);
  final Pointer<Uint8> native = alloc(len == 0 ? 1 : len);
  final Pointer<Uint32> outSeq = calloc<Uint32>(1);
  try {
    if (len > 0) {
      native.asTypedList(len).setAll(0, bytes);
    }
    final int rc = bind(instance, native, len, outSeq);
    final int seq = rc == nycdeskOk ? outSeq.value : 0;
    return (rc: rc, seq: seq);
  } finally {
    if (len > 0) {
      native.asTypedList(len).fillRange(0, len, 0);
    }
    (release ?? calloc.free)(native);
    calloc.free(outSeq);
  }
}

/// 一层 Dart 类，方法名与 C 函数一一对应（去掉 `nycdesk_` 前缀）。
class NycdeskFfi {
  NycdeskFfi(DynamicLibrary library) : _library = library {
    _bind();
  }

  /// 仅在 Windows / Linux 桌面进程里调用；测试不要走这里（用注入的假实现）。
  factory NycdeskFfi.open([String name = 'nycdesk_ffi.dll']) {
    return NycdeskFfi(DynamicLibrary.open(name));
  }

  // ignore: unused_field
  final DynamicLibrary _library;

  /// 已加载的库句柄。给可选符号绑定（如 Linux 的 `nycdesk_frame_copy`）复用：
  /// 同一实例指针必须与同一份代码段配对，不能再按文件名 dlopen 一次。
  DynamicLibrary get library => _library;

  late final _Int32VoidDart _abiVersion;

  /// v1.11 验签原语；null = 本机 DLL 没有这条导出（老版本）。
  _VerifyEcdsaP256Dart? _verifyEcdsaP256;
  late final _CharPtrVoidDart _version;
  late final _CreateDart _create;
  late final _DestroyDart _destroy;
  late final _SetEventCallbackDart _setEventCallback;
  late final _CharPtrInstanceDart _lastError;
  late final _Int32InstanceDart _lastErrorCode;
  late final _ConnectDart _connect;
  late final _ConnectExDart _connectEx;
  // v1.1 新增符号；老 DLL 查找失败时降级为 unsupported，而不是整库拒绝加载。
  _ConnectPersistentDart? _connectPersistent;
  // v1.9 会话通道 TLS；老 DLL 缺失时返回 unsupported（调用方必须显式说明"走不了 TLS"，
  // 而不是悄悄退回明文）。三个符号一起绑：只绑一半的 DLL 不存在，也没法安全使用。
  _ConnectTlsDart? _connectTls;
  _ConnectPersistentTlsDart? _connectPersistentTls;
  // v1.21 信令（NYCD-178）；老 DLL 缺失 -> null，界面据此说"本机库太老"，不假装能用。
  _ConnectViaSignalingDart? _connectViaSignaling;
  _SignalingInfoDart? _signalingInfo;
  _CharPtrInstanceDart? _signalingServer;
  _CharPtrInstanceDart? _signalingEndpoint;
  late final _VoidInstanceDart _disconnect;
  late final _Int32InstanceDart _sessionRunning;
  // v1.13（COL-77）：会话是否真的建立（通道 Open + 配对通过）。老 DLL 缺失 →
  // null，调用方必须退回旧判据（固定宽限期），绝不能把"不知道"当成"已建立"。
  _Int32InstanceDart? _sessionEstablished;
  // v1.19：本次连接观察到的对端证书 SPKI（成功 = 校验过的身份，失败 = 对方实际出示的）。
  // 老 DLL 缺失 → null，调用方必须退回"先握一次手取指纹"的老办法，而不是把"没有"当成"没有身份"。
  _PeerPinDart? _peerPin;
  late final _TextureCreateDart _textureCreate;
  late final _Uint64InstanceDart _textureSharedHandle;
  late final _TextureResizeDart _textureResize;
  late final _VoidInstanceDart _textureRelease;
  late final _Int32InstanceInt64Dart _textureSetEngineId;
  // v1.2 新增；老 DLL 缺失时降级为 unsupported。
  _SimulateFrameDart? _simulateFrame;
  // v1.3 新增；老 DLL 缺失时降级为 unsupported。
  _SendInputDart? _sendInput;
  // v1.4 新增；缺失时降级为 unsupported（老 DLL 没有文本通道）。
  _SendTextDart? _sendText;
  // v1.4 新增；缺失时降级为「拿不到帧状态」（老 DLL 的 FRAME_READY 无尺寸）。
  _FrameStatusDart? _frameStatus;
  // v1.22 光标通道；老 DLL 没有 → null（界面按「画面里没有本地合成光标」处理）。
  _CursorStateDart? _cursorState;
  _CursorPixelsDart? _cursorPixels;
  // v1.16 文件互传；老 DLL 没有这些导出 → 全部为 null，界面据此显示"未接入"。
  _Int32InstanceDart? _transferAvailable;
  _TransferSendDart? _transferSend;
  // v1.28 跨机复制双向；老 DLL 没有这两个导出 → null，界面据此把跨机复制保持灰。
  _TransferSendToDart? _transferSendTo;
  _FileGetDart? _fileGet;
  _TransferAcceptDart? _transferAccept;
  _TransferIdDart? _transferReject;
  _TransferIdDart? _transferCancel;
  _TransferIdDart? _transferPause;
  _TransferIdDart? _transferResume;
  _TransferSnapshotDart? _transferSnapshot;
  _CharPtrInstanceDart? _transferName;
  _CharPtrInstanceDart? _transferPeer;
  _CharPtrInstanceDart? _transferPath;
  _CharPtrInstanceDart? _transferDetail;
  // v1.27 剪贴板；老 DLL 没有这些导出 → null，界面据此隐藏剪贴板入口。
  _Int32InstanceDart? _clipboardAvailable;
  _ClipboardStatusDart? _clipboardStatus;
  _ClipboardFetchDart? _clipboardFetch;
  _Int32InstanceDart? _clipboardApply;
  _Int32InstanceDart? _clipboardPush;
  _CharPtrInstanceDart? _clipboardHint;
  _CharPtrInstanceDart? _clipboardDetail;
  _DisplaysDart? _displays;
  _Int32InstanceUint32Dart? _selectDisplay;
  // v1.20 摄像头；老 DLL 没有这些导出 → null，界面据此说「本版本没有摄像头通道」，
  // 而不是给一个按下去必然失败的开关。
  _Int32InstanceDart? _cameraAvailable;
  _CameraStartDart? _cameraStart;
  _Int32InstanceDart? _cameraStop;
  _CameraStatusDart? _cameraStatus;
  _CharPtrInstanceDart? _cameraMessage;
  _TextureCreateDart? _cameraTextureCreate;
  _Uint64InstanceDart? _cameraTextureSharedHandle;
  _VoidInstanceDart? _cameraTextureRelease;
  // v1.22 声音与静音；老 DLL 没有这些导出 → null（界面不显示入口）。
  _Int32InstanceDart? _audioAvailable;
  _AudioStartDart? _audioStart;
  _AudioStartExDart? _audioStartEx;
  _VideoEnableDart? _videoEnable;
  _Int32InstanceDart? _audioStop;
  _AudioStatusDart? _audioStatus;
  _CharPtrInstanceDart? _audioMessage;
  _Int32InstanceDart? _hostAudioAvailable;
  _HostAudioSetMuteDart? _hostAudioSetMute;
  _HostAudioStatusDart? _hostAudioStatus;
  _CharPtrInstanceDart? _hostAudioMessage;
  // v1.32 隐私屏；老 DLL 没有这组导出 → null（界面不显示入口）。
  _Int32InstanceDart? _privacyScreenAvailable;
  _PrivacyScreenSetDart? _privacyScreenSet;
  // v1.33：带 block_input 的新导出；老 DLL 缺符号时 block_input=false 退回老 set，
  // block_input=true 返回 unsupported（不静默降级）。
  _PrivacyScreenSetExDart? _privacyScreenSetEx;
  _PrivacyScreenStatusDart? _privacyScreenStatus;
  _CharPtrInstanceDart? _privacyScreenMessage;
  // v1.34 锁屏远端；老 DLL 没有这组导出 → null（界面不显示入口）。
  _Int32InstanceDart? _lockScreenAvailable;
  _Int32InstanceDart? _lockScreenSet;
  _LockScreenStatusDart? _lockScreenStatus;
  _CharPtrInstanceDart? _lockScreenMessage;
  // v1.35 解锁服务；老 DLL 没有这组导出 → null（界面不显示入口）。
  _Int32InstanceDart? _unlockServiceAvailable;
  _Int32InstanceDart? _unlockServiceGet;
  _Int32InstanceInt32Dart? _unlockServiceSet;
  _UnlockServiceStatusDart? _unlockServiceStatus;
  _CharPtrInstanceDart? _unlockServiceMessage;
  // v1.36 远程解锁；老 DLL 没有这组导出 → null（界面不显示入口）。
  _Int32InstanceDart? _unlockAvailable;
  _UnlockSendDart? _unlockSend;
  _UnlockStatusDart? _unlockStatus;
  _CharPtrInstanceDart? _unlockMessage;
  // v1.37 录像；老 DLL 没有这组导出 → null（界面不显示录制入口）。
  _Int32InstanceDart? _recordAvailable;
  _RecordStartDart? _recordStart;
  _Int32InstanceInt32Dart? _recordStop;
  _RecordStatusDart? _recordStatus;
  _CharPtrInstanceInt32Dart? _recordMessage;
  _CharPtrInstanceInt32Dart? _recordPath;
  late final _Int32InstanceInt32Dart _inputEnable;
  late final _VoidInstanceDart _inputReleaseAll;
  // v1.7 新增；缺失时降级为 unsupported（老 DLL 没有注入统计快照）。
  _InputStatsDart? _inputStats;
  // v1.5 新增；缺失时降级为 unsupported（老 DLL 没有锁定态的位移直送）。
  _Int32InstanceInt32Dart? _inputForwardRelative;

  void _bind() {
    _verifyEcdsaP256 = null;
    try {
      _verifyEcdsaP256 = _library.lookupFunction<_VerifyEcdsaP256Native,
          _VerifyEcdsaP256Dart>('nycdesk_verify_ecdsa_p256');
    } on Object {
      // 老 DLL：保持 null，调用方据此报「本机无法验签」，绝不能当成验签通过。
    }
    _abiVersion = _library.lookupFunction<_Int32VoidNative, _Int32VoidDart>(
        'nycdesk_abi_version');
    _version = _library.lookupFunction<_CharPtrVoidNative, _CharPtrVoidDart>(
        'nycdesk_version');
    _create = _library.lookupFunction<_CreateNative, _CreateDart>(
        'nycdesk_create');
    _destroy = _library.lookupFunction<_DestroyNative, _DestroyDart>(
        'nycdesk_destroy');
    _setEventCallback = _library
        .lookupFunction<_SetEventCallbackNative, _SetEventCallbackDart>(
            'nycdesk_set_event_callback');
    _lastError = _library
        .lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>(
            'nycdesk_last_error');
    _lastErrorCode = _library
        .lookupFunction<_Int32InstanceNative, _Int32InstanceDart>(
            'nycdesk_last_error_code');
    _connect = _library.lookupFunction<_ConnectNative, _ConnectDart>(
        'nycdesk_connect');
    _connectEx = _library.lookupFunction<_ConnectExNative, _ConnectExDart>(
        'nycdesk_connect_ex');
    try {
      _connectPersistent = _library.lookupFunction<_ConnectPersistentNative,
          _ConnectPersistentDart>('nycdesk_connect_persistent');
    } on Object {
      _connectPersistent = null;
    }
    _connectTls = null;
    _connectPersistentTls = null;
    try {
      _connectTls = _library.lookupFunction<_ConnectTlsNative, _ConnectTlsDart>(
          'nycdesk_connect_tls');
      _connectPersistentTls = _library.lookupFunction<_ConnectPersistentTlsNative,
          _ConnectPersistentTlsDart>('nycdesk_connect_persistent_tls');
    } on Object {
      // 两条主控端符号要么都在要么都不在（同一次 ABI 升级加的）。缺任一就整组按"没有 TLS 能力"处理：
      // 只绑到一半时按"有 TLS"继续跑，会在真正的会话入口才发现符号缺失，那时更难解释。
      _connectTls = null;
      _connectPersistentTls = null;
    }
    // v1.21：信令入口 + 诊断快照。两个符号一起绑：只绑到一半的库不存在，
    // 而"能连但看不到这次经没经服务器"正是本轮要消灭的状态。
    _connectViaSignaling = null;
    _signalingInfo = null;
    _signalingServer = null;
    _signalingEndpoint = null;
    try {
      _connectViaSignaling = _library.lookupFunction<_ConnectViaSignalingNative,
          _ConnectViaSignalingDart>('nycdesk_connect_via_signaling');
      _signalingInfo = _library.lookupFunction<_SignalingInfoNative, _SignalingInfoDart>(
          'nycdesk_signaling_info');
      _signalingServer =
          _library.lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>(
              'nycdesk_signaling_server');
      _signalingEndpoint =
          _library.lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>(
              'nycdesk_signaling_endpoint');
    } on Object {
      // 老 DLL：整组保持 null。缺一半时报"没有信令能力"而不是"能连但不知道走哪条路"。
      _connectViaSignaling = null;
      _signalingInfo = null;
      _signalingServer = null;
      _signalingEndpoint = null;
    }
    _disconnect = _library
        .lookupFunction<_VoidInstanceNative, _VoidInstanceDart>(
            'nycdesk_disconnect');
    _sessionRunning = _library
        .lookupFunction<_Int32InstanceNative, _Int32InstanceDart>(
            'nycdesk_session_running');
    try {
      _sessionEstablished = _library
          .lookupFunction<_Int32InstanceNative, _Int32InstanceDart>(
              'nycdesk_session_established');
    } on Object {
      _sessionEstablished = null;
    }
    try {
      _peerPin = _library.lookupFunction<_PeerPinNative, _PeerPinDart>(
          'nycdesk_peer_pin');
    } on Object {
      _peerPin = null;
    }
    _textureCreate = _library
        .lookupFunction<_TextureCreateNative, _TextureCreateDart>(
            'nycdesk_texture_create');
    // v1.12 多屏：老 DLL 没有这两条导出 → null，界面按「拿不到屏表」处理
    // （不显示选择入口），与单屏路径一致，绝不猜一个屏表出来。
    try {
      _displays = _library.lookupFunction<_DisplaysNative, _DisplaysDart>(
          'nycdesk_displays');
      _selectDisplay = _library
          .lookupFunction<_Int32InstanceUint32Native, _Int32InstanceUint32Dart>(
              'nycdesk_select_display');
    } on Object {
      _displays = null;
      _selectDisplay = null;
    }
    _textureSharedHandle = _library
        .lookupFunction<_Uint64InstanceNative, _Uint64InstanceDart>(
            'nycdesk_texture_shared_handle');
    _textureResize = _library
        .lookupFunction<_TextureResizeNative, _TextureResizeDart>(
            'nycdesk_texture_resize');
    _textureRelease = _library
        .lookupFunction<_VoidInstanceNative, _VoidInstanceDart>(
            'nycdesk_texture_release');
    _textureSetEngineId = _library
        .lookupFunction<_Int32InstanceInt64Native, _Int32InstanceInt64Dart>(
            'nycdesk_texture_set_engine_id');
    try {
      _simulateFrame = _library.lookupFunction<_SimulateFrameNative,
          _SimulateFrameDart>('nycdesk_simulate_frame');
    } on Object {
      _simulateFrame = null;
    }
    try {
      _sendInput = _library
          .lookupFunction<_SendInputNative, _SendInputDart>('nycdesk_send_input');
    } on Object {
      _sendInput = null;
    }
    _sendText = null;
    try {
      _sendText = _library
          .lookupFunction<_SendTextNative, _SendTextDart>('nycdesk_send_text');
    } on Object {
      _sendText = null;
    }
    try {
      _frameStatus = _library.lookupFunction<_FrameStatusNative, _FrameStatusDart>(
          'nycdesk_frame_status');
    } on Object {
      _frameStatus = null;
    }
    // 光标通道（v1.22）：两条导出必须**成对**存在 —— 只绑到一半时按「没有光标通道」处理，
    // 半套符号能读到 shape_id 却拷不出位图，界面会画一个空指针。
    try {
      _cursorState = _library.lookupFunction<_CursorStateNative, _CursorStateDart>(
          'nycdesk_cursor_state');
      _cursorPixels = _library.lookupFunction<_CursorPixelsNative, _CursorPixelsDart>(
          'nycdesk_cursor_pixels');
    } on Object {
      _cursorState = null;
      _cursorPixels = null;
    }
    // 摄像头整组一起绑：只绑到一半时按「没有摄像头通道」处理。半套符号能让
    // start 成功、status 永远读不到 —— 用户看到的是「点了没反应」，比没有入口更糟。
    _cameraAvailable = null;
    _cameraStart = null;
    _cameraStop = null;
    _cameraStatus = null;
    _cameraMessage = null;
    _cameraTextureCreate = null;
    _cameraTextureSharedHandle = null;
    _cameraTextureRelease = null;
    try {
      final _Int32InstanceDart available = _library
          .lookupFunction<_Int32InstanceNative, _Int32InstanceDart>('nycdesk_camera_available');
      final _CameraStartDart start = _library
          .lookupFunction<_CameraStartNative, _CameraStartDart>('nycdesk_camera_start');
      final _Int32InstanceDart stop =
          _library.lookupFunction<_Int32InstanceNative, _Int32InstanceDart>('nycdesk_camera_stop');
      final _CameraStatusDart status = _library
          .lookupFunction<_CameraStatusNative, _CameraStatusDart>('nycdesk_camera_status');
      final _CharPtrInstanceDart message = _library
          .lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>('nycdesk_camera_message');
      final _TextureCreateDart textureCreate = _library
          .lookupFunction<_TextureCreateNative, _TextureCreateDart>(
              'nycdesk_camera_texture_create');
      final _Uint64InstanceDart sharedHandle = _library
          .lookupFunction<_Uint64InstanceNative, _Uint64InstanceDart>(
              'nycdesk_camera_texture_shared_handle');
      final _VoidInstanceDart release = _library
          .lookupFunction<_VoidInstanceNative, _VoidInstanceDart>('nycdesk_camera_texture_release');
      _cameraAvailable = available;
      _cameraStart = start;
      _cameraStop = stop;
      _cameraStatus = status;
      _cameraMessage = message;
      _cameraTextureCreate = textureCreate;
      _cameraTextureSharedHandle = sharedHandle;
      _cameraTextureRelease = release;
    } on Object {
      _cameraAvailable = null;
      _cameraStart = null;
      _cameraStop = null;
      _cameraStatus = null;
      _cameraMessage = null;
      _cameraTextureCreate = null;
      _cameraTextureSharedHandle = null;
      _cameraTextureRelease = null;
    }
    // 声音与静音同样整组绑：只绑到一半时按「本版本没有这条通道」处理。
    _audioAvailable = null;
    _audioStart = null;
    _audioStop = null;
    _audioStatus = null;
    _audioMessage = null;
    _hostAudioAvailable = null;
    _hostAudioSetMute = null;
    _hostAudioStatus = null;
    _hostAudioMessage = null;
    try {
      final _Int32InstanceDart audioAvailable = _library
          .lookupFunction<_Int32InstanceNative, _Int32InstanceDart>('nycdesk_audio_available');
      final _AudioStartDart audioStart = _library
          .lookupFunction<_AudioStartNative, _AudioStartDart>('nycdesk_audio_start');
      final _Int32InstanceDart audioStop = _library
          .lookupFunction<_Int32InstanceNative, _Int32InstanceDart>('nycdesk_audio_stop');
      final _AudioStatusDart audioStatus = _library
          .lookupFunction<_AudioStatusNative, _AudioStatusDart>('nycdesk_audio_status');
      final _CharPtrInstanceDart audioMessage = _library
          .lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>('nycdesk_audio_message');
      final _Int32InstanceDart hostAudioAvailable = _library.lookupFunction<_Int32InstanceNative,
          _Int32InstanceDart>('nycdesk_host_audio_available');
      final _HostAudioSetMuteDart hostAudioSetMute = _library.lookupFunction<
          _HostAudioSetMuteNative, _HostAudioSetMuteDart>('nycdesk_host_audio_set_mute');
      final _HostAudioStatusDart hostAudioStatus = _library.lookupFunction<
          _HostAudioStatusNative, _HostAudioStatusDart>('nycdesk_host_audio_status');
      final _CharPtrInstanceDart hostAudioMessage = _library.lookupFunction<
          _CharPtrInstanceNative, _CharPtrInstanceDart>('nycdesk_host_audio_message');
      _audioAvailable = audioAvailable;
      _audioStart = audioStart;
      _audioStop = audioStop;
      _audioStatus = audioStatus;
      _audioMessage = audioMessage;
      _hostAudioAvailable = hostAudioAvailable;
      _hostAudioSetMute = hostAudioSetMute;
      _hostAudioStatus = hostAudioStatus;
      _hostAudioMessage = hostAudioMessage;
    } on Object {
      _audioAvailable = null;
      _audioStart = null;
      _audioStop = null;
      _audioStatus = null;
      _audioMessage = null;
      _hostAudioAvailable = null;
      _hostAudioSetMute = null;
      _hostAudioStatus = null;
      _hostAudioMessage = null;
    }
    // v1.32 隐私屏（schema_rev 12）：**单独一组 try** —— 缺符号只让隐私屏入口消失，
    // 不牵连声音/静音/画面开关。
    _privacyScreenAvailable = null;
    _privacyScreenSet = null;
    _privacyScreenSetEx = null;
    _privacyScreenStatus = null;
    _privacyScreenMessage = null;
    try {
      final _Int32InstanceDart available = _library.lookupFunction<_Int32InstanceNative,
          _Int32InstanceDart>('nycdesk_privacy_screen_available');
      final _PrivacyScreenSetDart set = _library.lookupFunction<_PrivacyScreenSetNative,
          _PrivacyScreenSetDart>('nycdesk_privacy_screen_set');
      final _PrivacyScreenStatusDart status = _library.lookupFunction<
          _PrivacyScreenStatusNative, _PrivacyScreenStatusDart>('nycdesk_privacy_screen_status');
      final _CharPtrInstanceDart message = _library.lookupFunction<_CharPtrInstanceNative,
          _CharPtrInstanceDart>('nycdesk_privacy_screen_message');
      _privacyScreenAvailable = available;
      _privacyScreenSet = set;
      _privacyScreenStatus = status;
      _privacyScreenMessage = message;
    } on Object {
      _privacyScreenAvailable = null;
      _privacyScreenSet = null;
      _privacyScreenStatus = null;
      _privacyScreenMessage = null;
    }
    // v1.33：_ex 单独一组 try —— 老 DLL 缺符号只让「禁用本地键鼠」不可用，
    // 隐私屏本身（老 set）照常工作。
    _privacyScreenSetEx = null;
    try {
      _privacyScreenSetEx = _library.lookupFunction<_PrivacyScreenSetExNative,
          _PrivacyScreenSetExDart>('nycdesk_privacy_screen_set_ex');
    } on Object {
      _privacyScreenSetEx = null;
    }
    // v1.34 锁屏远端（schema_rev 12/13/32）：单独一组 try —— 缺符号只让锁屏入口消失，
    // 不牵连隐私屏/声音/静音。
    _lockScreenAvailable = null;
    _lockScreenSet = null;
    _lockScreenStatus = null;
    _lockScreenMessage = null;
    try {
      final _Int32InstanceDart available = _library.lookupFunction<_Int32InstanceNative,
          _Int32InstanceDart>('nycdesk_lock_screen_available');
      final _Int32InstanceDart set = _library
          .lookupFunction<_Int32InstanceNative, _Int32InstanceDart>('nycdesk_lock_screen_set');
      final _LockScreenStatusDart status = _library.lookupFunction<_LockScreenStatusNative,
          _LockScreenStatusDart>('nycdesk_lock_screen_status');
      final _CharPtrInstanceDart message = _library.lookupFunction<_CharPtrInstanceNative,
          _CharPtrInstanceDart>('nycdesk_lock_screen_message');
      _lockScreenAvailable = available;
      _lockScreenSet = set;
      _lockScreenStatus = status;
      _lockScreenMessage = message;
    } on Object {
      _lockScreenAvailable = null;
      _lockScreenSet = null;
      _lockScreenStatus = null;
      _lockScreenMessage = null;
    }
    // v1.35 解锁服务（schema_rev 14）：单独一组 try —— 缺符号只让解锁服务入口消失，
    // 不牵连锁屏/隐私屏/声音。
    _unlockServiceAvailable = null;
    _unlockServiceGet = null;
    _unlockServiceSet = null;
    _unlockServiceStatus = null;
    _unlockServiceMessage = null;
    try {
      final _Int32InstanceDart available = _library.lookupFunction<_Int32InstanceNative,
          _Int32InstanceDart>('nycdesk_unlock_service_available');
      final _Int32InstanceDart get = _library.lookupFunction<_Int32InstanceNative,
          _Int32InstanceDart>('nycdesk_unlock_service_get');
      final _Int32InstanceInt32Dart set = _library.lookupFunction<_Int32InstanceInt32Native,
          _Int32InstanceInt32Dart>('nycdesk_unlock_service_set');
      final _UnlockServiceStatusDart status = _library.lookupFunction<_UnlockServiceStatusNative,
          _UnlockServiceStatusDart>('nycdesk_unlock_service_status');
      final _CharPtrInstanceDart message = _library.lookupFunction<_CharPtrInstanceNative,
          _CharPtrInstanceDart>('nycdesk_unlock_service_message');
      _unlockServiceAvailable = available;
      _unlockServiceGet = get;
      _unlockServiceSet = set;
      _unlockServiceStatus = status;
      _unlockServiceMessage = message;
    } on Object {
      _unlockServiceAvailable = null;
      _unlockServiceGet = null;
      _unlockServiceSet = null;
      _unlockServiceStatus = null;
      _unlockServiceMessage = null;
    }
    // v1.36 远程解锁（schema_rev 14）：单独一组 try —— 缺符号只让解锁入口消失，
    // 不牵连锁屏/解锁服务/隐私屏。
    _unlockAvailable = null;
    _unlockSend = null;
    _unlockStatus = null;
    _unlockMessage = null;
    try {
      final _Int32InstanceDart available = _library.lookupFunction<_Int32InstanceNative,
          _Int32InstanceDart>('nycdesk_unlock_available');
      final _UnlockSendDart send = _library.lookupFunction<_UnlockSendNative,
          _UnlockSendDart>('nycdesk_unlock_send');
      final _UnlockStatusDart status = _library.lookupFunction<_UnlockStatusNative,
          _UnlockStatusDart>('nycdesk_unlock_status');
      final _CharPtrInstanceDart message = _library.lookupFunction<_CharPtrInstanceNative,
          _CharPtrInstanceDart>('nycdesk_unlock_message');
      _unlockAvailable = available;
      _unlockSend = send;
      _unlockStatus = status;
      _unlockMessage = message;
    } on Object {
      _unlockAvailable = null;
      _unlockSend = null;
      _unlockStatus = null;
      _unlockMessage = null;
    }
    // v1.37 录像（NYCD-498）：单独一组 try —— 缺符号只让录制入口消失，
    // 不牵连锁屏/解锁/隐私屏。
    _recordAvailable = null;
    _recordStart = null;
    _recordStop = null;
    _recordStatus = null;
    _recordMessage = null;
    _recordPath = null;
    try {
      final _Int32InstanceDart available = _library.lookupFunction<_Int32InstanceNative,
          _Int32InstanceDart>('nycdesk_record_available');
      final _RecordStartDart start = _library.lookupFunction<_RecordStartNative,
          _RecordStartDart>('nycdesk_record_start');
      final _Int32InstanceInt32Dart stop = _library.lookupFunction<_Int32InstanceInt32Native,
          _Int32InstanceInt32Dart>('nycdesk_record_stop');
      final _RecordStatusDart status = _library.lookupFunction<_RecordStatusNative,
          _RecordStatusDart>('nycdesk_record_status');
      final _CharPtrInstanceInt32Dart message = _library.lookupFunction<
          _CharPtrInstanceInt32Native, _CharPtrInstanceInt32Dart>('nycdesk_record_message');
      final _CharPtrInstanceInt32Dart path = _library.lookupFunction<
          _CharPtrInstanceInt32Native, _CharPtrInstanceInt32Dart>('nycdesk_record_path');
      _recordAvailable = available;
      _recordStart = start;
      _recordStop = stop;
      _recordStatus = status;
      _recordMessage = message;
      _recordPath = path;
    } on Object {
      _recordAvailable = null;
      _recordStart = null;
      _recordStop = null;
      _recordStatus = null;
      _recordMessage = null;
      _recordPath = null;
    }
    // v1.30 扬声器 loopback（PR-2，NYCD-433）：**单独一组 try**（同一条教训）。
    // _ex 缺符号 = 老 DLL：绑定只显示麦克风设备，不显示「听扬声器」入口。
    _audioStartEx = null;
    try {
      _audioStartEx = _library
          .lookupFunction<_AudioStartExNative, _AudioStartExDart>('nycdesk_audio_start_ex');
    } on Object {
      _audioStartEx = null;
    }
    // v1.29 画面开关（schema_rev 36，NYCD-433 任务 B）：**单独一组 try** —— v1.28 的
    // 教训（本文件 transfer v1.28 组的注释）：同一个 try 里缺一个符号会整组作废。
    // 老 DLL 没有 nycdesk_video_enable 时只让画面开关退回本地行为，声音/静音不受牵连。
    _videoEnable = null;
    try {
      _videoEnable = _library
          .lookupFunction<_VideoEnableNative, _VideoEnableDart>('nycdesk_video_enable');
    } on Object {
      _videoEnable = null;
    }
    try {
      _transferAvailable = _library.lookupFunction<_Int32InstanceNative, _Int32InstanceDart>(
          'nycdesk_transfer_available');
      _transferSend =
          _library.lookupFunction<_TransferSendNative, _TransferSendDart>('nycdesk_transfer_send');
      _transferAccept = _library.lookupFunction<_TransferAcceptNative, _TransferAcceptDart>(
          'nycdesk_transfer_accept');
      _transferReject =
          _library.lookupFunction<_TransferIdNative, _TransferIdDart>('nycdesk_transfer_reject');
      _transferCancel =
          _library.lookupFunction<_TransferIdNative, _TransferIdDart>('nycdesk_transfer_cancel');
      // v1.26：老 DLL 没有这两个导出 → null（界面隐藏暂停按钮）。
      _transferPause =
          _library.lookupFunction<_TransferIdNative, _TransferIdDart>('nycdesk_transfer_pause');
      _transferResume =
          _library.lookupFunction<_TransferIdNative, _TransferIdDart>('nycdesk_transfer_resume');
      _transferSnapshot = _library.lookupFunction<_TransferSnapshotNative, _TransferSnapshotDart>(
          'nycdesk_transfer_snapshot');
      _transferName = _library
          .lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>('nycdesk_transfer_name');
      _transferPeer = _library
          .lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>('nycdesk_transfer_peer');
      _transferPath = _library
          .lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>('nycdesk_transfer_path');
      _transferDetail = _library
          .lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>('nycdesk_transfer_detail');
    } on Object {
      _transferAvailable = null;
      _transferSend = null;
      _transferAccept = null;
      _transferReject = null;
      _transferCancel = null;
      _transferPause = null;
      _transferResume = null;
      _transferSnapshot = null;
      _transferName = null;
      _transferPeer = null;
      _transferPath = null;
      _transferDetail = null;
    }
    // v1.28 的导出单独一组：老 DLL 缺它们时只该让跨机复制不可用，不能把上面
    // 已经拿到的 v1.16 单文件收发一起清空（同一个 try 里缺一个符号会整组作废）。
    try {
      _transferSendTo = _library.lookupFunction<_TransferSendToNative, _TransferSendToDart>(
          'nycdesk_transfer_send_to');
      _fileGet = _library.lookupFunction<_FileGetNative, _FileGetDart>('nycdesk_file_get');
    } on Object {
      _transferSendTo = null;
      _fileGet = null;
    }
    // v1.27 剪贴板（schema_rev 34）。老 DLL 没有这些导出 → 全 null，
    // 界面据此隐藏剪贴板入口，而不是给一个按下去永远失败的按钮。
    try {
      _clipboardAvailable = _library.lookupFunction<_Int32InstanceNative, _Int32InstanceDart>(
          'nycdesk_clipboard_available');
      _clipboardStatus = _library.lookupFunction<_ClipboardStatusNative, _ClipboardStatusDart>(
          'nycdesk_clipboard_status');
      _clipboardFetch = _library.lookupFunction<_ClipboardFetchNative, _ClipboardFetchDart>(
          'nycdesk_clipboard_fetch');
      _clipboardApply = _library.lookupFunction<_Int32InstanceNative, _Int32InstanceDart>(
          'nycdesk_clipboard_apply');
      _clipboardPush = _library.lookupFunction<_Int32InstanceNative, _Int32InstanceDart>(
          'nycdesk_clipboard_push');
      _clipboardHint = _library.lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>(
          'nycdesk_clipboard_hint');
      _clipboardDetail = _library.lookupFunction<_CharPtrInstanceNative, _CharPtrInstanceDart>(
          'nycdesk_clipboard_detail');
    } on Object {
      _clipboardAvailable = null;
      _clipboardStatus = null;
      _clipboardFetch = null;
      _clipboardApply = null;
      _clipboardPush = null;
      _clipboardHint = null;
      _clipboardDetail = null;
    }
    _inputEnable = _library
        .lookupFunction<_Int32InstanceInt32Native, _Int32InstanceInt32Dart>(
            'nycdesk_input_enable');
    _inputReleaseAll = _library
        .lookupFunction<_VoidInstanceNative, _VoidInstanceDart>(
            'nycdesk_input_release_all');
    try {
      _inputForwardRelative = _library
          .lookupFunction<_Int32InstanceInt32Native, _Int32InstanceInt32Dart>(
              'nycdesk_input_forward_relative');
    } on Object {
      _inputForwardRelative = null;
    }
    try {
      _inputStats = _library
          .lookupFunction<_InputStatsNative, _InputStatsDart>('nycdesk_input_stats');
    } on Object {
      _inputStats = null;
    }
  }

  /// 本机是否具备 manifest 验签能力（v1.11 起）。
  bool get supportsManifestVerify => _verifyEcdsaP256 != null;

  /// P-256 验签，语义与 `docs/desktop-ffi-v1.md` §3.6 一致：
  /// true = 签名有效；false = 签名不通过（含高 S / DER 非法）；null = 本机没有原语。
  bool? verifyEcdsaP256(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) {
    final _VerifyEcdsaP256Dart? fetch = _verifyEcdsaP256;
    if (fetch == null) {
      return null;
    }
    final Pointer<Uint8> signature = malloc<Uint8>(signatureDer.length);
    final Pointer<Uint8> digest = malloc<Uint8>(digest32.length);
    final Pointer<Uint8> spki = malloc<Uint8>(publicKeySpki.length);
    try {
      signature.asTypedList(signatureDer.length).setAll(0, signatureDer);
      digest.asTypedList(digest32.length).setAll(0, digest32);
      spki.asTypedList(publicKeySpki.length).setAll(0, publicKeySpki);
      final int code = fetch(signature, signatureDer.length, digest, spki, publicKeySpki.length);
      // 0 = NYCDESK_OK，-8 = NYCDESK_ERR_AUTH。其余（参数非法/内部错误）一律按"不通过"：
      // 验签这条路上没有"未知就算过"，把未知当通过等于把整条信任链交给一个 bug。
      return code == 0;
    } finally {
      malloc.free(signature);
      malloc.free(digest);
      malloc.free(spki);
    }
  }

  /// DLL 的 ABI 版本；major 不匹配时必须拒绝使用。
  int get abiVersion => _abiVersion();
  bool get isCompatible => (abiVersion >> 16) == kNycdeskFfiVersionMajor;

  String get version => _version().toDartString();

  Pointer<Void> create() => _create();
  void destroy(Pointer<Void> instance) => _destroy(instance);

  int setEventCallback(Pointer<Void> instance,
      Pointer<NativeFunction<EventCallbackNative>> callback, Pointer<Void> ctx) {
    return _setEventCallback(instance, callback, ctx);
  }

  String lastError(Pointer<Void> instance) => _lastError(instance).toDartString();
  int lastErrorCode(Pointer<Void> instance) => _lastErrorCode(instance);

  /// `"host:port"` 或 `"host:port:配对码"`。
  int connect(Pointer<Void> instance, String endpoint) {
    final Pointer<Utf8> text = endpoint.toNativeUtf8();
    try {
      return _connect(instance, text);
    } finally {
      malloc.free(text);
    }
  }

  int connectEx(Pointer<Void> instance,
      {required String host,
      required int port,
      required String code,
      int messages = 1,
      int timeoutMs = 15000}) {
    final Pointer<Utf8> hostText = host.toNativeUtf8();
    final Pointer<Utf8> codeText = code.toNativeUtf8();
    try {
      return _connectEx(instance, hostText, port, codeText, messages, timeoutMs);
    } finally {
      malloc.free(hostText);
      malloc.free(codeText);
    }
  }

  /// v1.1 可取消常驻会话；老 DLL 缺少符号时返回 NYCDESK_ERR_UNSUPPORTED。
  int connectPersistent(Pointer<Void> instance,
      {required String host,
      required int port,
      required String code,
      int timeoutMs = 15000}) {
    final _ConnectPersistentDart? bind = _connectPersistent;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    final Pointer<Utf8> hostText = host.toNativeUtf8();
    final Pointer<Utf8> codeText = code.toNativeUtf8();
    try {
      return bind(instance, hostText, port, codeText, timeoutMs);
    } finally {
      malloc.free(hostText);
      malloc.free(codeText);
    }
  }

  /// 本 DLL 是否有会话通道 TLS 能力（v1.9+）。
  ///
  /// 单独暴露出来是为了让调用方在**拨号前**就能判断"这次连不上 TLS 是不是因为 DLL 太老"，
  /// 而不是先连一次明文再猜。
  bool get supportsSessionTls => _connectTls != null && _connectPersistentTls != null;

  /// 会话通道 TLS 一次性连接；`peerSpkiPin` 是被控端叶子证书 SPKI 的 SHA-256（64 hex）。
  ///
  /// v1.19 起它**可以为空**（传空串）：那时不钉身份，由配对码走 SRP 认证两端；空 pin 加空码
  /// 会被 native 拒成 [nycdeskErrInvalidArgument]。老 DLL 返回 [nycdeskErrUnsupported]，
  /// 不会退回明文。
  int connectTls(Pointer<Void> instance,
      {required String host,
      required int port,
      required String code,
      required String peerSpkiPin,
      int messages = 1,
      int timeoutMs = 15000}) {
    final _ConnectTlsDart? bind = _connectTls;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    final Pointer<Utf8> hostText = host.toNativeUtf8();
    final Pointer<Utf8> codeText = code.toNativeUtf8();
    final Pointer<Utf8> pinText = peerSpkiPin.toNativeUtf8();
    try {
      return bind(instance, hostText, port, codeText, pinText, messages, timeoutMs);
    } finally {
      malloc.free(hostText);
      malloc.free(codeText);
      malloc.free(pinText);
    }
  }

  /// 会话通道 TLS 常驻连接；语义与 [connectPersistent] 相同，只多一个对端 pin。
  int connectPersistentTls(Pointer<Void> instance,
      {required String host,
      required int port,
      required String code,
      required String peerSpkiPin,
      int timeoutMs = 15000}) {
    final _ConnectPersistentTlsDart? bind = _connectPersistentTls;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    final Pointer<Utf8> hostText = host.toNativeUtf8();
    final Pointer<Utf8> codeText = code.toNativeUtf8();
    final Pointer<Utf8> pinText = peerSpkiPin.toNativeUtf8();
    try {
      return bind(instance, hostText, port, codeText, pinText, timeoutMs);
    } finally {
      malloc.free(hostText);
      malloc.free(codeText);
      malloc.free(pinText);
    }
  }

  /// 本 DLL 有没有信令入口（v1.21）。没有时界面必须说"本机库太老"，
  /// 而不是给一个按下去只会失败的信令按钮。
  bool get supportsSignalingConnect => _connectViaSignaling != null;

  /// 经信令服务器连接（v1.21）：先 lookup 配对码，再连被控端。语义与 [connectPersistentTls]
  /// 相同（不阻塞、结果靠轮询），只是"地址从哪来"不同。
  ///
  /// [serverSpkiPin] 是信令服务器**中间 CA** 的 SPKI（64 位 hex），必填；空串会被 native
  /// 拒成 [nycdeskErrInvalidArgument]。失败分类见 nycdesk_ffi.h §3.3 的注释。
  int connectViaSignaling(Pointer<Void> instance,
      {required String serverHost,
      required int serverPort,
      required String code,
      required String serverSpkiPin,
      int timeoutMs = 15000}) {
    final _ConnectViaSignalingDart? bind = _connectViaSignaling;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    final Pointer<Utf8> hostText = serverHost.toNativeUtf8();
    final Pointer<Utf8> codeText = code.toNativeUtf8();
    final Pointer<Utf8> pinText = serverSpkiPin.toNativeUtf8();
    try {
      return bind(instance, hostText, serverPort, codeText, pinText, timeoutMs);
    } finally {
      malloc.free(hostText);
      malloc.free(codeText);
      malloc.free(pinText);
    }
  }

  /// 信令诊断快照（v1.21）。null = 本机 DLL 没有这条导出。
  SignalingSnapshot? signalingInfo(Pointer<Void> instance) {
    final _SignalingInfoDart? bind = _signalingInfo;
    if (bind == null) {
      return null;
    }
    final Pointer<NycdeskSignalingInfoC> raw = malloc<NycdeskSignalingInfoC>();
    try {
      raw.ref.structSize = sizeOf<NycdeskSignalingInfoC>();
      final int rc = bind(instance, raw);
      if (rc != nycdeskOk) {
        return null;
      }
      return SignalingSnapshot(
        used: raw.ref.used != 0,
        serverPinVerified: raw.ref.serverPinVerified != 0,
        lookupMs: raw.ref.lookupMs,
        channel: SignalChannelCode.fromWire(raw.ref.channel),
        candidates: raw.ref.candidates,
        candidatesDialable: raw.ref.candidatesDialable,
        sessionPinFromLookup: raw.ref.sessionPinFromLookup != 0,
      );
    } finally {
      malloc.free(raw);
    }
  }

  /// 这次会话的信令服务器地址（host:port）；没有经信令时为空串。
  String signalingServer(Pointer<Void> instance) {
    final _CharPtrInstanceDart? bind = _signalingServer;
    if (bind == null) {
      return '';
    }
    final Pointer<Utf8> text = bind(instance);
    if (text == nullptr) {
      return '';
    }
    return text.toDartString();
  }

  /// 最终拨到的被控端地址（host:port）；中继/未解析时为空串。
  String signalingEndpoint(Pointer<Void> instance) {
    final _CharPtrInstanceDart? bind = _signalingEndpoint;
    if (bind == null) {
      return '';
    }
    final Pointer<Utf8> text = bind(instance);
    if (text == nullptr) {
      return '';
    }
    return text.toDartString();
  }

  void disconnect(Pointer<Void> instance) => _disconnect(instance);
  int sessionRunning(Pointer<Void> instance) => _sessionRunning(instance);

  /// 会话是否真的建立（v1.13+）；null = 本机 DLL 没有这条导出。
  bool? sessionEstablished(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _sessionEstablished;
    return bind == null ? null : bind(instance) != 0;
  }

  /// 本次连接观察到的对端证书 SPKI（v1.19+；64 位 hex）。
  ///
  /// null 有两种成因，调用方要分开：老 DLL 没有这条导出（应退回"先握一次手取指纹"的旧办法）、
  /// 或本次会话还没观察到对端证书（NOT_FOUND，通常意味着 TCP 都没通）。两者都**不许**凭空显示一个指纹。
  String? peerPin(Pointer<Void> instance) {
    final _PeerPinDart? bind = _peerPin;
    if (bind == null) {
      return null;
    }
    final Pointer<Utf8> buffer = malloc<Uint8>(65).cast<Utf8>();
    try {
      final int rc = bind(instance, buffer, 65);
      if (rc != nycdeskOk) {
        return null;
      }
      return buffer.toDartString();
    } finally {
      malloc.free(buffer);
    }
  }

  /// 成功返回正 token；失败返回负错误码。
  int textureCreate(Pointer<Void> instance, int width, int height) =>
      _textureCreate(instance, width, height);
  int textureSharedHandle(Pointer<Void> instance) =>
      _textureSharedHandle(instance);
  int textureResize(Pointer<Void> instance, int width, int height) =>
      _textureResize(instance, width, height);
  void textureRelease(Pointer<Void> instance) => _textureRelease(instance);
  int textureSetEngineId(Pointer<Void> instance, int engineTextureId) =>
      _textureSetEngineId(instance, engineTextureId);

  /// 测试/开发用模拟帧源；老 DLL 缺少符号时返回 NYCDESK_ERR_UNSUPPORTED。
  int simulateFrame(Pointer<Void> instance, int width, int height) {
    final _SimulateFrameDart? bind = _simulateFrame;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance, width, height);
  }

  /// v1.3 主控端运行时输入注入；老 DLL 缺少符号时返回 NYCDESK_ERR_UNSUPPORTED。
  int sendInput(Pointer<Void> instance,
      {required int kind,
      required int xNorm,
      required int yNorm,
      required int dx,
      required int dy,
      required int button,
      required bool down,
      required int wheel,
      required int scanCode,
      required int modifiers}) {
    final _SendInputDart? bind = _sendInput;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance, kind, xNorm, yNorm, dx, dy, button, down ? 1 : 0, wheel, scanCode,
        modifiers);
  }

  int transferAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _transferAvailable;
    return bind == null ? 0 : bind(instance);
  }

  /// 返回原生分配的事件 id；0 = 不可用或参数非法。
  int transferSend(Pointer<Void> instance, String path) {
    final _TransferSendDart? bind = _transferSend;
    if (bind == null) {
      return 0;
    }
    return using((Arena arena) {
      final Pointer<Utf8> encoded = path.toNativeUtf8(allocator: arena);
      final Pointer<Uint32> out = arena<Uint32>();
      out.value = 0;
      final int rc = bind(instance, encoded, out);
      return rc == nycdeskOk ? out.value : 0;
    });
  }

  /// v1.28：上传到被控端指定目录（并可指定落盘文件名）。返回原生事件 id；0 = 不可用或参数非法。
  bool get transferSupportsSendTo => _transferSendTo != null;

  int transferSendTo(Pointer<Void> instance, String path, String targetDir, String name) {
    final _TransferSendToDart? bind = _transferSendTo;
    if (bind == null) {
      return 0;
    }
    return using((Arena arena) {
      final Pointer<Utf8> encodedPath = path.toNativeUtf8(allocator: arena);
      final Pointer<Utf8> encodedDir = targetDir.toNativeUtf8(allocator: arena);
      final Pointer<Utf8> encodedName = name.toNativeUtf8(allocator: arena);
      final Pointer<Uint32> out = arena<Uint32>();
      out.value = 0;
      final int rc = bind(instance, encodedPath, encodedDir, encodedName, out);
      return rc == nycdeskOk ? out.value : 0;
    });
  }

  /// v1.28：请求被控端把一个远端文件推给本端（session.file_get）。
  bool get fileGetSupported => _fileGet != null;

  int fileGet(Pointer<Void> instance, String path, int offset) {
    final _FileGetDart? bind = _fileGet;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return using((Arena arena) {
      final Pointer<Utf8> encoded = path.toNativeUtf8(allocator: arena);
      return bind(instance, encoded, offset);
    });
  }

  int transferAccept(Pointer<Void> instance, int id, String directory) {
    final _TransferAcceptDart? bind = _transferAccept;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return using((Arena arena) {
      final Pointer<Utf8> encoded = directory.toNativeUtf8(allocator: arena);
      return bind(instance, id, encoded);
    });
  }

  int transferReject(Pointer<Void> instance, int id) {
    final _TransferIdDart? bind = _transferReject;
    return bind == null ? nycdeskErrUnsupported : bind(instance, id);
  }

  int transferCancel(Pointer<Void> instance, int id) {
    final _TransferIdDart? bind = _transferCancel;
    return bind == null ? nycdeskErrUnsupported : bind(instance, id);
  }

  /// v1.26：暂停/继续。老 DLL 没有导出 → false（界面据此隐藏按钮）。
  bool get transferSupportsPause => _transferPause != null && _transferResume != null;

  int transferPause(Pointer<Void> instance, int id) {
    final _TransferIdDart? bind = _transferPause;
    return bind == null ? nycdeskErrUnsupported : bind(instance, id);
  }

  int transferResume(Pointer<Void> instance, int id) {
    final _TransferIdDart? bind = _transferResume;
    return bind == null ? nycdeskErrUnsupported : bind(instance, id);
  }

  TransferSnapshot? transferSnapshot(Pointer<Void> instance) {
    final _TransferSnapshotDart? bind = _transferSnapshot;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskTransferInfo> out = arena<NycdeskTransferInfo>();
      out.ref.structSize = sizeOf<NycdeskTransferInfo>();
      final int rc = bind(instance, out);
      if (rc != nycdeskOk) {
        return null;
      }
      return TransferSnapshot(
        id: out.ref.id,
        event: out.ref.event,
        outcome: out.ref.outcome,
        outgoing: out.ref.outgoing != 0,
        total: out.ref.total,
        transferred: out.ref.transferred,
        rateBps: out.ref.rateBps,
        paused: out.ref.paused != 0,
      );
    });
  }

  /// 快照里的字符串（文件名 / 来源设备 / 落盘路径 / 失败原文）。
  String transferName(Pointer<Void> instance) => _readString(_transferName, instance);
  String transferPeer(Pointer<Void> instance) => _readString(_transferPeer, instance);
  String transferPath(Pointer<Void> instance) => _readString(_transferPath, instance);
  String transferDetail(Pointer<Void> instance) => _readString(_transferDetail, instance);

  // ---- v1.27 剪贴板 ----

  /// 老 DLL 没有剪贴板导出时为 false。
  bool get clipboardSupported => _clipboardStatus != null && _clipboardFetch != null;

  bool clipboardAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _clipboardAvailable;
    return bind != null && bind(instance) != 0;
  }

  ClipboardSnapshot? clipboardStatus(Pointer<Void> instance) {
    final _ClipboardStatusDart? bind = _clipboardStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskClipboardStatus> out = arena<NycdeskClipboardStatus>();
      out.ref.structSize = sizeOf<NycdeskClipboardStatus>();
      final int rc = bind(instance, out);
      if (rc != nycdeskOk) {
        return null;
      }
      return ClipboardSnapshot(
        localAvailable: out.ref.localAvailable != 0,
        hasRemote: out.ref.hasRemote != 0,
        remoteSeq: out.ref.remoteSeq,
        remoteFormats: out.ref.remoteFormats,
        remoteSensitive: out.ref.remoteSensitive != 0,
        pendingReady: out.ref.pendingReady != 0,
        assemblingTotal: out.ref.assemblingTotal,
        assemblingReceived: out.ref.assemblingReceived,
        appliedSeq: out.ref.appliedSeq,
      );
    });
  }

  /// [format] 是**位号**（0=Text 1=Png 2=Dib 3=Files），不是位掩码。
  int clipboardFetch(Pointer<Void> instance, int format) {
    final _ClipboardFetchDart? bind = _clipboardFetch;
    return bind == null ? nycdeskErrUnsupported : bind(instance, format);
  }

  int clipboardApply(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _clipboardApply;
    return bind == null ? nycdeskErrUnsupported : bind(instance);
  }

  int clipboardPush(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _clipboardPush;
    return bind == null ? nycdeskErrUnsupported : bind(instance);
  }

  String clipboardHint(Pointer<Void> instance) => _readString(_clipboardHint, instance);
  String clipboardDetail(Pointer<Void> instance) => _readString(_clipboardDetail, instance);

  String _readString(_CharPtrInstanceDart? bind, Pointer<Void> instance) {
    if (bind == null) {
      return '';
    }
    final Pointer<Utf8> text = bind(instance);
    return text == nullptr ? '' : text.toDartString();
  }

  /// 本 DLL 是否有摄像头这一组导出（v1.20）。没有就是「本版本不接入」，
  /// 界面不显示开关，而不是显示一个永远失败的按钮。
  bool get supportsCamera => _cameraStart != null && _cameraStatus != null;

  int cameraAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _cameraAvailable;
    if (bind == null) {
      return 0;
    }
    return bind(instance);
  }

  int cameraStart(Pointer<Void> instance,
      {required String cameraId,
      required int width,
      required int height,
      required int fps,
      required int kbps}) {
    final _CameraStartDart? bind = _cameraStart;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return using((Arena arena) {
      final Pointer<Utf8> id = cameraId.toNativeUtf8(allocator: arena);
      return bind(instance, id, width, height, fps, kbps);
    });
  }

  int cameraStop(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _cameraStop;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance);
  }

  CameraStatusSnapshot? cameraStatus(Pointer<Void> instance) {
    final _CameraStatusDart? bind = _cameraStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskCameraStatus> out = arena<NycdeskCameraStatus>();
      out.ref.structSize = sizeOf<NycdeskCameraStatus>();
      if (bind(instance, out) != nycdeskOk) {
        return null;
      }
      return CameraStatusSnapshot(
        state: out.ref.state,
        frames: out.ref.frames,
        width: out.ref.width,
        height: out.ref.height,
        fps: out.ref.fps,
        occluded: out.ref.occluded != 0,
      );
    });
  }

  /// 对端给的原因说明（denied 时写的是"start with --allow-camera"这类话）。
  String cameraMessage(Pointer<Void> instance) => _readString(_cameraMessage, instance);

  // ---- v1.22 声音与静音 ----

  /// 本 DLL 是否有声音这一组导出。
  bool get supportsAudio => _audioStart != null && _audioStatus != null;

  bool get supportsHostAudio => _hostAudioSetMute != null && _hostAudioStatus != null;

  int audioAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _audioAvailable;
    return bind == null ? 0 : bind(instance);
  }

  bool get supportsAudioSource => _audioStartEx != null;

  int audioStart(Pointer<Void> instance,
      {required String audioId, required int kbps, int source = 0}) {
    return audioStartWithBindings(
      start: _audioStart,
      startEx: _audioStartEx,
      instance: instance,
      audioId: audioId,
      kbps: kbps,
      source: source,
    );
  }

  int audioStop(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _audioStop;
    return bind == null ? nycdeskErrUnsupported : bind(instance);
  }

  AudioStatusSnapshot? audioStatus(Pointer<Void> instance) {
    final _AudioStatusDart? bind = _audioStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskAudioStatus> out = arena<NycdeskAudioStatus>();
      out.ref.structSize = sizeOf<NycdeskAudioStatus>();
      if (bind(instance, out) != nycdeskOk) {
        return null;
      }
      return AudioStatusSnapshot(state: out.ref.state, errorCode: out.ref.errorCode);
    });
  }

  String audioMessage(Pointer<Void> instance) => _readString(_audioMessage, instance);

  int hostAudioAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _hostAudioAvailable;
    return bind == null ? 0 : bind(instance);
  }

  /// 画面开关（schema_rev 36，NYCD-433 任务 B）。返回 nycdeskOk = 已入队。
  int videoEnable(Pointer<Void> instance, {required bool enabled, String detail = ''}) {
    final _VideoEnableDart? bind = _videoEnable;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return using((Arena arena) {
      final Pointer<Utf8> detailPtr = detail.toNativeUtf8(allocator: arena);
      return bind(instance, enabled ? 1 : 0, detailPtr);
    });
  }

  int hostAudioSetMute(Pointer<Void> instance, {required bool muted}) {
    final _HostAudioSetMuteDart? bind = _hostAudioSetMute;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance, muted ? 1 : 0);
  }

  HostAudioStatusSnapshot? hostAudioStatus(Pointer<Void> instance) {
    final _HostAudioStatusDart? bind = _hostAudioStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskHostAudioStatus> out = arena<NycdeskHostAudioStatus>();
      out.ref.structSize = sizeOf<NycdeskHostAudioStatus>();
      if (bind(instance, out) != nycdeskOk) {
        return null;
      }
      return HostAudioStatusSnapshot(
        haveState: out.ref.haveState != 0,
        ok: out.ref.ok != 0,
        muted: out.ref.muted != 0,
        errorCode: out.ref.errorCode,
      );
    });
  }

  String hostAudioMessage(Pointer<Void> instance) => _readString(_hostAudioMessage, instance);

  /// 本 DLL 是否有隐私屏导出（v1.32）。false = 界面不显示隐私屏入口。
  bool get supportsPrivacyScreen =>
      _privacyScreenAvailable != null &&
      _privacyScreenSet != null &&
      _privacyScreenStatus != null &&
      _privacyScreenMessage != null;

  /// 本 DLL 是否支持「禁用本地键鼠」开关（v1.33 的 set_ex）。false = 老 DLL，
  /// 界面应隐藏该开关或只发 blockInput=false。
  bool get supportsPrivacyScreenInputBlock => _privacyScreenSetEx != null;

  int privacyScreenAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _privacyScreenAvailable;
    return bind == null ? 0 : bind(instance);
  }

  /// 请求开启/关闭被控端隐私屏（只入队）。返回 nycdeskOk = 已入队。
  /// blockInput=true 需要 v1.33 的 set_ex；老 DLL 缺符号时返回 unsupported（不静默降级成
  /// 不禁用键鼠 —— 用户要求了禁用，静默不执行比失败更糟）。
  int privacyScreenSet(Pointer<Void> instance,
      {required bool enabled, bool blockInput = false}) {
    final _PrivacyScreenSetExDart? bindEx = _privacyScreenSetEx;
    if (bindEx != null) {
      return bindEx(instance, enabled ? 1 : 0, blockInput ? 1 : 0);
    }
    if (blockInput) {
      return nycdeskErrUnsupported;
    }
    final _PrivacyScreenSetDart? bind = _privacyScreenSet;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance, enabled ? 1 : 0);
  }

  PrivacyScreenStatusSnapshot? privacyScreenStatus(Pointer<Void> instance) {
    final _PrivacyScreenStatusDart? bind = _privacyScreenStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskPrivacyScreenStatus> out = arena<NycdeskPrivacyScreenStatus>();
      out.ref.structSize = sizeOf<NycdeskPrivacyScreenStatus>();
      if (bind(instance, out) != nycdeskOk) {
        return null;
      }
      return PrivacyScreenStatusSnapshot(
        haveState: out.ref.haveState != 0,
        ok: out.ref.ok != 0,
        enabled: out.ref.enabled != 0,
        captureExcluded: out.ref.captureExcluded != 0,
        inputBlocked: out.ref.inputBlocked != 0,
        errorCode: out.ref.errorCode,
        seq: out.ref.seq,
        pending: out.ref.pending != 0,
      );
    });
  }

  String privacyScreenMessage(Pointer<Void> instance) =>
      _readString(_privacyScreenMessage, instance);

  /// 本 DLL 是否有锁屏远端导出（v1.34）。false = 界面不显示锁屏入口。
  bool get supportsLockScreen =>
      _lockScreenAvailable != null &&
      _lockScreenSet != null &&
      _lockScreenStatus != null &&
      _lockScreenMessage != null;

  int lockScreenAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _lockScreenAvailable;
    return bind == null ? 0 : bind(instance);
  }

  /// 请求锁屏被控端（只入队）。返回 nycdeskOk = 已入队；在途/已锁屏时 DLL 回 BUSY。
  int lockScreenSet(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _lockScreenSet;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance);
  }

  LockScreenStatusSnapshot? lockScreenStatus(Pointer<Void> instance) {
    final _LockScreenStatusDart? bind = _lockScreenStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskLockState> out = arena<NycdeskLockState>();
      out.ref.structSize = sizeOf<NycdeskLockState>();
      if (bind(instance, out) != nycdeskOk) {
        return null;
      }
      return LockScreenStatusSnapshot(
        haveState: out.ref.haveState != 0,
        ok: out.ref.ok != 0,
        locked: out.ref.locked != 0,
        lockError: out.ref.lockError,
        errorCode: out.ref.errorCode,
        seq: out.ref.seq,
        pending: out.ref.pending != 0,
        haveLockState: out.ref.haveLockState != 0,
        lockStateSeq: out.ref.lockStateSeq,
        lockShareState: out.ref.lockShareState,
        lockShareReason: out.ref.lockShareReason,
        lockShareSeq: out.ref.lockShareSeq,
      );
    });
  }

  String lockScreenMessage(Pointer<Void> instance) =>
      _readString(_lockScreenMessage, instance);

  /// 本 DLL 是否有解锁服务导出（v1.35）。false = 界面不显示入口。
  bool get supportsUnlockService =>
      _unlockServiceAvailable != null &&
      _unlockServiceGet != null &&
      _unlockServiceSet != null &&
      _unlockServiceStatus != null &&
      _unlockServiceMessage != null;

  int unlockServiceAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _unlockServiceAvailable;
    return bind == null ? 0 : bind(instance);
  }

  /// 查被控端解锁服务的真值（只入队）。返回 nycdeskOk = 已入队；在途时 DLL 回 BUSY。
  int unlockServiceGet(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _unlockServiceGet;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance);
  }

  /// 请求启停被控端的解锁服务（只入队）。返回 nycdeskOk = 已入队；在途时 DLL 回 BUSY。
  int unlockServiceSet(Pointer<Void> instance, {required bool enabled}) {
    final _Int32InstanceInt32Dart? bind = _unlockServiceSet;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance, enabled ? 1 : 0);
  }

  UnlockServiceStatusSnapshot? unlockServiceStatus(Pointer<Void> instance) {
    final _UnlockServiceStatusDart? bind = _unlockServiceStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskUnlockServiceStatus> out = arena<NycdeskUnlockServiceStatus>();
      out.ref.structSize = sizeOf<NycdeskUnlockServiceStatus>();
      if (bind(instance, out) != nycdeskOk) {
        return null;
      }
      return UnlockServiceStatusSnapshot(
        haveState: out.ref.haveState != 0,
        running: out.ref.running != 0,
        available: out.ref.available != 0,
        errorCode: out.ref.errorCode,
        seq: out.ref.seq,
        pending: out.ref.pending != 0,
      );
    });
  }

  String unlockServiceMessage(Pointer<Void> instance) =>
      _readString(_unlockServiceMessage, instance);

  /// 本 DLL 是否有远程解锁导出（v1.36）。false = 界面不显示解锁入口。
  bool get supportsUnlock =>
      _unlockAvailable != null &&
      _unlockSend != null &&
      _unlockStatus != null &&
      _unlockMessage != null;

  int unlockAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _unlockAvailable;
    return bind == null ? 0 : bind(instance);
  }

  /// 发送一次远程解锁请求（只入队）。口令以 UTF-8 字节 + 显式长度传入（不是 C 字符串）；
  /// 返回 (rc, seq)，seq 只在 rc == nycdeskOk 时有意义。
  ({int rc, int seq}) unlockSend(Pointer<Void> instance, Uint8List bytes) {
    final _UnlockSendDart? bind = _unlockSend;
    if (bind == null) {
      return (rc: nycdeskErrUnsupported, seq: 0);
    }
    return unlockSendWithBinding(bind: bind, instance: instance, bytes: bytes);
  }

  UnlockStatusSnapshot? unlockStatus(Pointer<Void> instance) {
    final _UnlockStatusDart? bind = _unlockStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskUnlockState> out = arena<NycdeskUnlockState>();
      out.ref.structSize = sizeOf<NycdeskUnlockState>();
      if (bind(instance, out) != nycdeskOk) {
        return null;
      }
      return UnlockStatusSnapshot(
        haveState: out.ref.haveState != 0,
        ok: out.ref.ok != 0,
        errorCode: out.ref.errorCode,
        seq: out.ref.seq,
        pending: out.ref.pending != 0,
      );
    });
  }

  String unlockMessage(Pointer<Void> instance) => _readString(_unlockMessage, instance);

  /// 本 DLL 是否有录像导出（v1.37）。false = 界面不显示录制入口。
  bool get supportsRecording =>
      _recordAvailable != null &&
      _recordStart != null &&
      _recordStop != null &&
      _recordStatus != null &&
      _recordMessage != null &&
      _recordPath != null;

  int recordAvailable(Pointer<Void> instance) {
    final _Int32InstanceDart? bind = _recordAvailable;
    return bind == null ? 0 : bind(instance);
  }

  /// 开始录制（只入队）。[directory] 为空或 kind 非法 → INVALID_ARGUMENT；
  /// 该路已在录/封装中 → BUSY；目录建不了 → IO。0 = 已入队。
  int recordStart(Pointer<Void> instance, {required int kind, required String directory}) {
    final _RecordStartDart? bind = _recordStart;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return using((Arena arena) {
      final Pointer<Utf8> dir = directory.toNativeUtf8(allocator: arena);
      return bind(instance, kind, dir);
    });
  }

  /// 停止录制（只入队；封装结果经事件 22 回来）。
  int recordStop(Pointer<Void> instance, int kind) {
    final _Int32InstanceInt32Dart? bind = _recordStop;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance, kind);
  }

  RecordingStatusSnapshot? recordStatus(Pointer<Void> instance, int kind) {
    final _RecordStatusDart? bind = _recordStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskRecordingStatus> out = arena<NycdeskRecordingStatus>();
      out.ref.structSize = sizeOf<NycdeskRecordingStatus>();
      if (bind(instance, kind, out) != nycdeskOk) {
        return null;
      }
      return RecordingStatusSnapshot(
        state: out.ref.state,
        frames: out.ref.frames,
        bytes: out.ref.bytes,
        durationMs: out.ref.durationMs,
      );
    });
  }

  String recordMessage(Pointer<Void> instance, int kind) =>
      _readIndexedString(_recordMessage, instance, kind);

  String recordPath(Pointer<Void> instance, int kind) =>
      _readIndexedString(_recordPath, instance, kind);

  String _readIndexedString(
      _CharPtrInstanceInt32Dart? bind, Pointer<Void> instance, int kind) {
    if (bind == null) {
      return '';
    }
    final Pointer<Utf8> text = bind(instance, kind);
    return text == nullptr ? '' : text.toDartString();
  }

  /// 摄像头那块**独立**纹理。成功返回正 token；老 DLL 返回 unsupported。
  int cameraTextureCreate(Pointer<Void> instance, {required int width, required int height}) {
    final _TextureCreateDart? bind = _cameraTextureCreate;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance, width, height);
  }

  int cameraTextureSharedHandle(Pointer<Void> instance) {
    final _Uint64InstanceDart? bind = _cameraTextureSharedHandle;
    if (bind == null) {
      return 0;
    }
    return bind(instance);
  }

  void cameraTextureRelease(Pointer<Void> instance) => _cameraTextureRelease?.call(instance);

  FrameStatusSnapshot? frameStatus(Pointer<Void> instance) {
    final _FrameStatusDart? bind = _frameStatus;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskFrameStatus> out = arena<NycdeskFrameStatus>();
      out.ref.structSize = sizeOf<NycdeskFrameStatus>();
      final int rc = bind(instance, out);
      if (rc != nycdeskOk) {
        return null;
      }
      return FrameStatusSnapshot(
        failureReason: out.ref.failureReason,
        frameWidth: out.ref.frameWidth,
        frameHeight: out.ref.frameHeight,
        textureWidth: out.ref.textureWidth,
        textureHeight: out.ref.textureHeight,
        cursorBaked: out.ref.cursorBaked,
      );
    });
  }

  /// 光标快照（v1.22，schema_rev 26）。null = 老 DLL 没有这条导出。
  CursorSnapshot? cursorState(Pointer<Void> instance) {
    final _CursorStateDart? bind = _cursorState;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskCursorState> out = arena<NycdeskCursorState>();
      out.ref.structSize = sizeOf<NycdeskCursorState>();
      final int rc = bind(instance, out);
      if (rc != nycdeskOk) {
        return null;
      }
      return CursorSnapshot(
        enabled: out.ref.enabled != 0,
        visible: out.ref.visible != 0,
        xNorm: out.ref.xNorm,
        yNorm: out.ref.yNorm,
        shapeId: out.ref.shapeId,
        width: out.ref.width,
        height: out.ref.height,
        hotspotX: out.ref.hotspotX,
        hotspotY: out.ref.hotspotY,
        revision: out.ref.revision,
      );
    });
  }

  /// 光标位图（BGRA）。空 = 没有可画的形状 / 老 DLL / 缓冲不够。
  ///
  /// 为什么是按 `pixels_len` 的两段调用：形状最大 128×128×4 = 64 KB，每帧拷一次没有必要；
  /// 它只在**形状变化**时被调用（见 SessionShellPage 的缓存）。
  Uint8List? cursorPixels(Pointer<Void> instance, int length) {
    final _CursorPixelsDart? bind = _cursorPixels;
    if (bind == null || length <= 0) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<Uint8> buffer = arena<Uint8>(length);
      final Pointer<Uint32> outLen = arena<Uint32>();
      final int rc = bind(instance, buffer, length, outLen);
      final int out = clampedOutputLength(outLen.value, length);
      if (rc != nycdeskOk || out == 0) {
        return null;
      }
      return Uint8List.fromList(buffer.asTypedList(out));
    });
  }

  /// 对端屏表快照（v1.12）。空列表 = 老被控端/单屏/会话未建立 —— 三种情况在界面上
  /// 是同一种状态（不显示选择入口），调用方不需要为它们分支。
  ///
  /// 返回 null 表示老 DLL 根本没有这条导出（连「有没有屏」都问不到）。
  List<RemoteDisplay>? displays(Pointer<Void> instance) {
    final _DisplaysDart? bind = _displays;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<Uint32> count = arena<Uint32>();
      // 先问长度再按长度分配：中间屏表变了只会少写几行，不会越界（C 侧契约如此）。
      if (bind(instance, nullptr, 0, count) != nycdeskOk) {
        return null;
      }
      final int total = count.value;
      if (total == 0) {
        return const <RemoteDisplay>[];
      }
      final Pointer<NycdeskDisplayInfo> rows = arena<NycdeskDisplayInfo>(total);
      if (bind(instance, rows, total, count) != nycdeskOk) {
        return null;
      }
      // 上限夹到本次实际分配的行数：第二次调用会把**真实总数**写回 *count，而按契约
      // 它允许大于 capacity（屏表在两次调用之间变了，例如用户插了一块屏）。照 count.value
      // 循环就是按一个比 arena 更大的上界去读 —— 越界读 native 内存。
      final int rowsWritten = count.value < total ? count.value : total;
      return <RemoteDisplay>[
        for (int index = 0; index < rowsWritten; index++)
          RemoteDisplay(
            id: rows[index].id,
            x: rows[index].x,
            y: rows[index].y,
            width: rows[index].width,
            height: rows[index].height,
            scale: rows[index].scale,
          ),
      ];
    });
  }

  /// 切到 [displayId]：改输入的目标屏，并让被控端把采集目标换过去（两件事在 DLL 里
  /// 绑在一起，见 docs/desktop-ffi-v1.md §3.7）。
  ///
  /// 老 DLL 没有这条导出 → `nycdeskErrUnsupported`（界面据此不给入口）。
  int selectDisplay(Pointer<Void> instance, int displayId) {
    final _Int32InstanceUint32Dart? bind = _selectDisplay;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    return bind(instance, displayId);
  }

  /// 主控端文本注入：把一段 UTF-8 文本投入常驻会话发送队列。
  ///
  /// 返回 0 表示已入队；负数见 [ffi_error_map]。
  /// `nycdeskErrUnsupported` 表示当前 DLL 没有文本通道（老版本）。
  /// `nycdeskErrBusy` 表示队列已满，**必须重试**——文本没有配对语义，丢一次就永久缺字。
  /// [coveredKey]：这段上屏是哪个物理键的副本（set-1 扫描码；0 = 不是按键产生的）。
  /// 被控端据此丢掉「同一个键在两条通道上各来一遍」的那一份（schema_rev 18 / ABI v1.15）。
  /// 老 DLL（v1.14-）会忽略这个入参，去重退化成客户端自己丢，行为与升级前一致。
  int sendText(Pointer<Void> instance,
      {required String utf8, int replaceLen = 0, int coveredKey = 0}) {
    final _SendTextDart? bind = _sendText;
    if (bind == null) {
      return nycdeskErrUnsupported;
    }
    // 长度必须是 UTF-8 **字节数**，不是 Dart 的 String.length（那是 UTF-16 码元数，
    // 中文一个字符 1 个码元但 3 个字节）——传小了被控端会收到半截 UTF-8 并整段拒收。
    final Uint8List bytes = Uint8List.fromList(utf8Bytes(utf8));
    return using((Arena arena) {
      final Pointer<Uint8> buffer =
          arena<Uint8>(bytes.isEmpty ? 1 : bytes.length);
      if (bytes.isNotEmpty) {
        buffer.asTypedList(bytes.length).setAll(0, bytes);
      }
      return bind(instance, buffer.cast<Utf8>(), bytes.length, replaceLen, coveredKey);
    });
  }

  /// 字符串 → UTF-8 字节。抽出来是为了可单测（这是「中文会不会被截断」的唯一判据）。
  static List<int> utf8Bytes(String text) => utf8.encode(text);

  int inputEnable(Pointer<Void> instance, bool enable) =>
      _inputEnable(instance, enable ? 1 : 0);
  void inputReleaseAll(Pointer<Void> instance) => _inputReleaseAll(instance);

  /// v1.7 注入统计快照；老 DLL 没有这条导出 → null（调用方按「暂无数据」处理）。
  InputStatsSnapshot? inputStats(Pointer<Void> instance) {
    final _InputStatsDart? bind = _inputStats;
    if (bind == null) {
      return null;
    }
    return using((Arena arena) {
      final Pointer<NycdeskInputStats> out = arena<NycdeskInputStats>();
      out.ref.structSize = sizeOf<NycdeskInputStats>();
      if (bind(instance, out) != nycdeskOk) {
        return null;
      }
      return InputStatsSnapshot(
        rejected: out.ref.rejected,
        deliveryErrors: out.ref.deliveryErrors,
        rttMs: out.ref.rttMs,
      );
    });
  }

  /// v1.5 锁定态：Raw Input 的鼠标位移直送会话（键盘在 native 侧丢弃）。
  /// 老 DLL 没有这条导出 → `nycdeskErrUnsupported`，调用方据此禁用锁定。
  int inputForwardRelative(Pointer<Void> instance, bool enable) =>
      _inputForwardRelative?.call(instance, enable ? 1 : 0) ??
      nycdeskErrUnsupported;
}

/// 最终走的通道（与 `nycdesk_ffi.h` 的 NYCDESK_CHANNEL_* 同值）。
///
/// [unknown] 是**诚实的缺省**：拿不到就写它，不许猜成"直连"——用户会据此判断
/// "为什么这么慢"，猜错等于把中继的物理成本说成网络抖动。
enum SignalChannelCode {
  unknown(0, '未报告'),
  direct(1, '直连'),
  punch(2, '打洞'),
  relay(3, '中继');

  const SignalChannelCode(this.wire, this.label);

  final int wire;
  final String label;

  static SignalChannelCode fromWire(int value) {
    for (final SignalChannelCode code in SignalChannelCode.values) {
      if (code.wire == value) {
        return code;
      }
    }
    return SignalChannelCode.unknown;
  }
}

/// 一次信令解析的事实（v1.21 `nycdesk_signaling_info` 的 Dart 形态）。
class SignalingSnapshot {
  const SignalingSnapshot({
    required this.used,
    required this.serverPinVerified,
    required this.lookupMs,
    required this.channel,
    required this.candidates,
    required this.candidatesDialable,
    this.sessionPinFromLookup = false,
  });

  /// 这次会话是否经信令服务器解析。
  final bool used;

  /// 信令 TLS 是否按 pin 校验通过。false 且 [used] 为真 = 没校验成（界面必须写明）。
  final bool serverPinVerified;

  /// 配对码 lookup 的往返毫秒；0 = 没走到/未测。
  final int lookupMs;

  final SignalChannelCode channel;
  final int candidates;
  final int candidatesDialable;

  /// 被控端会话证书的 pin 是否来自服务器 lookup（= 这次确实严格校验了被控端身份）。
  final bool sessionPinFromLookup;
}
