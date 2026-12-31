import 'dart:async';
import 'dart:io' show Platform;
import 'dart:math' as math;
import 'dart:ui' as ui;

import 'package:flutter/foundation.dart' show ValueListenable, kDebugMode;
import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../native/cursor_clip.dart';
import 'remote_cursor.dart';
import '../../native/desktop_native.dart';
import '../../native/local_ime.dart';
import '../../native/relative_pointer.dart';
import '../../native/ffi.dart';
import '../../protocol/gen/errors_gen.dart';
import '../camera/camera_window.dart';
import '../file_manager/file_manager_binding.dart';
import '../file_manager/file_manager_window_host.dart';
import '../media/audio_player_win.dart';
import '../pairing/pairing_gateway.dart';
import '../theme/desktop_theme.dart';
import '../clipboard/clipboard.dart';
import '../clipboard/clipboard_ffi.dart';
import '../transfer/file_picker.dart';
import '../transfer/file_transfer.dart';
import '../transfer/file_transfer_ui.dart';
import 'control_panel.dart';
import 'ime_text_forwarder.dart';
import 'shared_modifier_state.dart';
import 'key_repeat.dart';
import 'letterbox_fit.dart';
import 'lock_screen_controller.dart';
import 'remote_unlock_controller.dart';
import 'unlock_service_availability.dart';
import 'unlock_service_controller.dart';
import 'media_lanes.dart';
import 'mouse_lock.dart';
import 'privacy_mute_link.dart';
import 'privacy_screen_controller.dart';
import 'recording_controller.dart';
import 'scan_code_map.dart';
import 'session_fullscreen.dart';

/// 文本通道 BUSY 重试的**次数上限**（不含首次发送）。
///
/// 为什么必须有上限：`retryPending()` 由帧回调驱动，而帧回调每帧都会来。
/// 队列一直满（远端卡死/通道坏了）时无限重试就是每帧一次 FFI 调用 + 一次
/// `setState`，界面会被自己拖死。上限到了就停手并打日志——用户至少能从日志
/// 看出「这段字没送到」，而不是对着一个卡住的窗口猜。
const int kImeRetryMaxAttempts = 5;

/// 重试的退避起点：第 n 次重试等 `kImeRetryFirstBackoff * 2^(n-1)`，封顶 [kImeRetryMaxBackoff]。
///
/// 为什么不在下一帧立刻重试：BUSY 是「队列满」，填满它的是一次注入洪峰，
/// 一帧之内不会排空；隔一帧重试只会把同一个 BUSY 再拿一遍。
const Duration kImeRetryFirstBackoff = Duration(milliseconds: 16);

/// 单次退避的上限。
const Duration kImeRetryMaxBackoff = Duration(milliseconds: 256);

/// 会话页启动即打开哪几路媒体，由**编译期** define 决定
/// （`--dart-define=NYCDESK_INITIAL_LANES=desktop`，逗号分隔）。
///
/// 为什么需要它：验收要在真实窗口里截「某一路已打开」的样子（工具栏的绿色、纹理徽标
/// 的圆点、面板里的通道开关），而点那枚图标 = 往用户桌面投递输入 —— 2026-11-30 事故
/// 之后一律禁止。编译期常量在发布包里没有值，行为与没有这段代码时完全一致，也改不了
/// 已发布二进制（与 `NYCDESK_INITIAL_TAB` / `NYCDESK_INITIAL_LINK_MODE` 同一个约定）。
///
/// 它走的是**用户点图标同一条路**（[_SessionShellPageState._toggleLane]），
/// 不是"初始已打开"这种旁路：截图里看到的必须是真实路径跑出来的样子。
const String kInitialLanesDefine = String.fromEnvironment('NYCDESK_INITIAL_LANES');

List<MediaLane> initialLanesFromDefine(String value) {
  final List<MediaLane> lanes = <MediaLane>[];
  for (final String name in value.split(',')) {
    for (final MediaLane lane in MediaLane.values) {
      if (lane.name == name.trim()) {
        lanes.add(lane);
      }
    }
  }
  return lanes;
}

/// 会话只读展示壳：无会话状态机。
///
/// 视频区在 `textureId != null` 时挂载真实 `Texture(textureId:)`：
/// `textureRegistered == true` 时 id 来自引擎注册，`false` 时是 DLL token 占位并显示
/// PARTIAL 提示（注册失败/平台端未接入，docs/desktop-ffi-v1.md §8）。
class SessionShellPage extends StatefulWidget {
  const SessionShellPage({
    super.key,
    required this.session,
    required this.onDisconnect,
    this.live,
    this.onInput,
    this.onText,
    this.initialLocalImeEnabled = false,
    this.supportsTextKeyDedup = false,
    this.modifierState,
    this.cursorClip,
    this.cursorSource,
    this.relativePointer,
    this.onSelectDisplay,
    this.embedded = false,
    this.cpuFrames,
    this.panelLayoutStore,
    this.transferGateway,
    this.clipboardChannel,
    this.remoteFiles,
    this.fileManagerLauncher,
    this.cameraGateway,
    this.media,
    this.cameraParams = const CameraStreamParams(),
    this.audioChannel,
    this.hostAudioChannel,
    this.privacyScreenChannel,
    this.lockScreenChannel,
    this.unlockServiceChannel,
    this.unlockChannel,
    this.recordingChannel,
    this.videoChannel,
    this.visible = true,
    this.reconnecting = false,
    this.reconnectAttempt = 0,
    this.reconnectIn,
    this.reconnectError,
    this.onReconnect,
    this.fullscreen,
  });

  /// 所在页签当前是否可见（壳用 IndexedStack 保活，切走时页面仍在树里）。
  ///
  /// 不可见时必须退出键盘捕获并解除鼠标锁定：`ExcludeFocus` 只挡焦点，挡不住
  /// `ClipCursor` 与远端仍按着的键（D-04）。
  final bool visible;

  /// 文件互传后端（NYCD-74 落地后接线）。null = 本版本未接入，面板如实说明而不是给一个必失败的按钮。
  final FileTransferGateway? transferGateway;

  /// 剪贴板通道（schema_rev 34）。null = 本版本未接入，整块不显示
  /// —— 不给一个按下去永远失败的入口。
  final ClipboardChannel? clipboardChannel;

  /// 文件管理窗口里「被控端」那一栏的注入点（能力层 NYCD-264）。null = 本版本未接入：
  /// 「文件」窗口照常打开，本机栏可用，被控端栏写明原因、跨机按钮变灰。
  final RemoteFilesBinding? remoteFiles;

  /// 打开文件窗口的那一步。null = 生产路径（`OsFileManagerWindowLauncher`，
  /// 由 main() 装配好挂在 [OsFileManagerWindowLauncher.instance] 上）。
  ///
  /// 为什么要在这一层注入：真窗口是**第二个 Flutter 引擎 + 一扇原生 Win32 窗口**，
  /// 靠插件才能开出来。widget 测试里没有插件，注入一个假的就能断言「点文件走的是
  /// 窗口通道、而不是往本页面 push 一层面板」—— 那条断言正是用户抱怨的那件事。
  final FileManagerWindowLauncher? fileManagerLauncher;

  /// 摄像头后端（NYCD-75 落地后接线）。null 同上。
  final CameraGateway? cameraGateway;

  /// 四路媒体/功能开关（COL-254）。null = 没有 lane 的旧路径（预览/测试）：
  /// 画面、输入与小窗按"都已打开"处理，行为与改前逐字节相同。
  final MediaLanes? media;

  /// 摄像头起流参数：由调用方从会话上下文给出（默认 640×480 / 15 fps）。
  final CameraStreamParams cameraParams;

  /// 声音通道（v1.22）。null = 本版本没有播放能力（Linux 桌面壳 / 老 DLL）。
  final AudioChannel? audioChannel;

  /// 被控端外放静音通道（v1.22）。与声音**独立**：本端没有扬声器照样能请对端静音。
  final HostAudioChannel? hostAudioChannel;

  /// 隐私屏通道（v1.32，schema_rev 12）。null = 老 DLL 没有这组导出，界面不显示入口。
  final PrivacyScreenChannel? privacyScreenChannel;

  /// 锁屏远端通道（v1.34，schema_rev 12/13/32）。null = 老 DLL 没有这组导出，界面不显示入口。
  final LockScreenChannel? lockScreenChannel;

  /// 被控端解锁服务通道（v1.35，schema_rev 14）。null = 老 DLL 没有这组导出，界面不显示入口。
  final UnlockServiceChannel? unlockServiceChannel;

  /// 远程解锁通道（v1.36，schema_rev 14）。null = 老 DLL 没有这组导出，界面不显示解锁入口。
  final UnlockChannel? unlockChannel;

  /// 录像通道（v1.37，NYCD-498）。null = 老 DLL 没有这组导出，界面不显示录制入口。
  final RecordingChannel? recordingChannel;

  /// 画面开关通道（schema_rev 36，NYCD-433 任务 B）。「远程桌面」lane 的开/关走到
  /// 被控端：关 = 停采停编停发（键鼠不受影响）；开 = 恢复。null = 老 DLL
  /// （lane 退回纯本地行为：只切换本端视图，对端照采照编）。
  final VideoControlChannel? videoChannel;

  /// 嵌在应用壳里：不画自己的 Scaffold/AppBar（壳负责导航与状态条）。
  final bool embedded;

  /// 浮动控制面板的布局（位置/收起）落盘；null = 只活在这一次页面里（测试默认）。
  final ControlPanelLayoutStore? panelLayoutStore;

  final SessionSummary session;

  /// 会话进行中的实时状态；null 时全部退回 [session] 的快照值（预览/测试）。
  final SessionLiveState? live;

  final VoidCallback onDisconnect;

  /// 主控端输入注入回调；null（模拟会话/测试）时输入整体禁用（画面只读）。
  final int Function(DesktopInputEvent)? onInput;

  /// 主控端**文本**注入回调（`session.text`）；null 时输入法通道整体禁用。
  ///
  /// 与 [onInput] 是两条不相同的通道：按键走扫描码（受远端键盘布局约束，打不出
  /// 中文），文本走 Unicode 注入。输入法必须用这一条。
  final int Function(String text, int replaceLen, int coveredKey)? onText;

  /// 文本通道能否携带 coveredKey 去重凭据（DLL ABI ≥ v1.15）。
  ///
  /// false 时退回老做法：物理键在落点里产生的那一份由客户端自己丢（[_takePhysicalKeyMark]
  /// 返回 null 的替代路径见 [_physicalKeyMarksSupported]）。
  final bool supportsTextKeyDedup;

  /// 本机输入法在页面挂载时是否已启用。生产默认 false（物理按键原样下发）；
  /// widget 测试验文本通道时显式传 true，避免测试去点面板开关。
  final bool initialLocalImeEnabled;

  /// 两条输入通道共用的修饰键状态。
  ///
  /// 由调用方注入以便在页面重建、重连之间保持连续；不传时本页自己持有一份
  /// （见 [_SessionShellPageState._modifiers]：它必须活过 build，不能是 build 的局部量）。
  final SharedModifierState? modifierState;

  /// 鼠标锁定的原生夹取（`ClipCursor`）。与 [relativePointer] 同时给出才启用锁定入口：
  /// 只夹取不给位移，光标被关在窗口里而远端指针不动，用户只会觉得鼠标坏了。
  final CursorClip? cursorClip;

  /// 光标通道的只读来源（schema_rev 26）。null = 本版本没有光标通道 / 测试夹具：
  /// 本地合成层整段不出现（指针仍来自画面像素，行为与改前逐字节相同）。
  ///
  /// 为什么是「轮询来源」而不是事件流：光标是 60 Hz 的连续状态，靠帧事件驱动就等于让它
  /// 跟着视频帧率走 —— 视频掉到 3 fps 时光标冻住，正是这一批要修的病。
  final CursorSource? cursorSource;

  /// 锁定态的相对位移通道（FFI v1.5 Raw Input 直送）。
  final RelativePointerTransport? relativePointer;

  /// 选屏入口（FFI v1.12）。null = 当前网关没有多屏通道（预览/测试/老 DLL）：
  /// 会话页据此**不显示**选择入口，而不是给一个按下去只会失败的菜单。
  final int Function(int displayId)? onSelectDisplay;

  /// Linux 的 CPU 上屏帧（`FramePull.frames`）。
  ///
  /// null = 走原有纹理/占位路径：Windows 的共享纹理行为一个字节都不变。
  /// Linux embedder 没有外部纹理接口，只能把解码后的 [ui.Image] 画进 RawImage。
  final ValueListenable<ui.Image?>? cpuFrames;

  /// D6（NYCD-450）：会话断开后控制器是否正在自动重连。
  final bool reconnecting;

  /// 已经发起过的重连次数（0 = 还在等第一次倒计时）。
  final int reconnectAttempt;

  /// 距下一次自动重连还有多久；null = 不在倒计时（正在拨号或没在重连）。
  final Duration? reconnectIn;

  /// 最近一次重连失败的原因；null = 没有失败（或已经成功）。
  final String? reconnectError;

  /// 用户点「重新连接」：立即发起一次重连（不等倒计时）。
  final VoidCallback? onReconnect;

  /// D3（NYCD-450）：全屏/窗口切换的窗口能力；null = 不提供入口（测试/旧环境）。
  final SessionFullscreen? fullscreen;

  @override
  State<SessionShellPage> createState() => _SessionShellPageState();
}

bool _localImeDefaultEnabled() {
  if (!Platform.isWindows) {
    return false;
  }
  return Platform.environment['NYCDESK_LOCAL_IME'] == '1';
}

class _SessionShellPageState extends State<SessionShellPage>
    with WidgetsBindingObserver {
  /// 两条输入通道共用的修饰键状态。
  ///
  // 合并说明（2026-11-26）：0.3 把本页改成「优先取实时状态」，0.10 把它改成 StatefulWidget，
  // 两处同时成立后 State 里要读 widget 上的字段。这里用同名只读转发，避免在 30 余处调用点
  // 逐个补 widget. 时漏改一处（Flutter 里 State 转发宿主字段是常规写法）。
  SessionSummary get session => widget.session;
  SessionLiveState? get live => widget.live;
  int Function(DesktopInputEvent)? get onInput => widget.onInput;
  int Function(String text, int replaceLen, int coveredKey)? get onText => widget.onText;
  VoidCallback get onDisconnect => widget.onDisconnect;

  /// 断开前先把隐私屏联动静音恢复掉（会话关了就没通道可发了）。
  void _handleDisconnect() {
    _privacyMuteLink?.restoreForSessionEnd();
    _remoteUnlock?.onSessionEnded();
    widget.onDisconnect();
  }

  /// 为什么不能写成 `modifierState ?? SharedModifierState()` 放在 build 里：那样每次
  /// 重建都会 new 一个新对象，[KeyboardForwarder.didUpdateWidget] 随之把内部状态换成
  /// 新对象，按住中的 Shift/Ctrl 位当场丢失——下一次按键就会声明「没按修饰键」，
  /// 远端据此给真实按着的 Ctrl 补一条 KEYUP，用户的 Ctrl+A 变成纯 A（R-01）。
  /// 所以状态必须有生命周期：initState 建一次，只随本页销毁而消失。
  late SharedModifierState _modifiers;

  /// 鼠标锁定的状态机；调用方没给原生接口时为 null（预览/测试里的锁定入口禁用）。
  MouseLock? _mouseLock;

  /// 互传与摄像头：生命周期跟着会话页，断开即销毁（传输不应该活过一次会话）。
  late final FileTransferController _transfer = FileTransferController(
    gateway: widget.transferGateway ?? const UnavailableFileTransferGateway(),
    picker: pickFileWithSystemDialog,
  );
  /// 剪贴板：生命周期跟着会话页（断开即销毁）。通道为 null 时整块不进界面。
  late final ClipboardController? _clipboard = widget.clipboardChannel == null
      ? null
      : ClipboardController(gateway: FfiClipboardGateway(widget.clipboardChannel!));
  late final CameraController _camera = CameraController(
    gateway: widget.cameraGateway ?? const UnavailableCameraGateway(),
  );

  /// 声音与被控端外放静音：生命周期跟着会话页（断开即销毁）。
  /// 通道为 null 时控制器不进界面 —— 不给没有实现的入口。
  late final AudioController? _audio =
      widget.audioChannel == null ? null : AudioController(channel: widget.audioChannel!);
  late final HostAudioController? _hostAudio = widget.hostAudioChannel == null
      ? null
      : HostAudioController(channel: widget.hostAudioChannel!);
  /// 隐私屏：生命周期跟着会话页（断开即销毁）。
  late final PrivacyScreenController? _privacyScreen = widget.privacyScreenChannel == null
      ? null
      : PrivacyScreenController(channel: widget.privacyScreenChannel!);

  /// 隐私屏 ↔ 被控端外放静音联动（NYCD-468）：两条通道都在时才建。
  PrivacyMuteLink? _privacyMuteLink;
  /// 锁屏远端：生命周期跟着会话页（断开即销毁）。
  late final LockScreenController? _lockScreen = widget.lockScreenChannel == null
      ? null
      : LockScreenController(channel: widget.lockScreenChannel!);
  /// 被控端解锁服务：生命周期跟着会话页（断开即销毁）。
  late final UnlockServiceController? _unlockService = widget.unlockServiceChannel == null
      ? null
      : UnlockServiceController(channel: widget.unlockServiceChannel!);
  /// 录像：生命周期跟着会话页（断开即销毁）。通道为 null 时不显示录制入口。
  late final RecordingController? _recording = widget.recordingChannel == null
      ? null
      : RecordingController(channel: widget.recordingChannel!);
  StreamSubscription<RecordingNotice>? _recordingNotices;
  /// 远程解锁：依赖锁屏通道（锁态真值）与解锁通道（v1.36），缺一不进界面。
  RemoteUnlockController? _remoteUnlock;
  StreamSubscription<IncomingFileRequest>? _incoming;

  /// 对端发来的文件：先问人再收。收文件是往用户磁盘上写东西，不问就收等于让远端决定本机存什么。
  void _watchIncoming() {
    _incoming = _transfer.gateway.incomingRequests.listen((IncomingFileRequest request) {
      // 文件管理器自己发起的下载（file_get）已经选好了落盘目录：这条 offer 是它的应答，
      // 不能再弹一次「要不要接收」—— 用户刚在文件管理器里点过下载。
      final Object? remote = widget.remoteFiles;
      if (remote is IncomingOfferClaimer && remote.claimIncoming(request)) {
        return;
      }
      _transfer.handleIncoming(request);
      if (!mounted) {
        return;
      }
      unawaited(showIncomingFileDialog(context, request).then((String? directory) async {
        if (!mounted) {
          return;
        }
        if (directory != null && directory.isNotEmpty) {
          await _transfer.accept(request.id, directory: directory);
        } else {
          // 默认拒绝：点关、按 Esc、按「拒绝」都是这一条。
          await _transfer.decline(request.id);
        }
      }));
    });
  }

  /// 当前是否处于锁定态（来自 [MouseLock.onChanged]，只驱动 UI）。
  bool _mouseLocked = false;

  /// D3（NYCD-450）：当前是否处于全屏（由 [SessionFullscreen] 回报）。
  bool _fullscreen = false;

  /// 全屏切换的串行链：快速连按两次时，后一次必须等前一次落定再读最新
  /// [_fullscreen]，否则两次都读到旧值、第二次退不出全屏（NYCD-451 low）。
  Future<void> _fullscreenToggle = Future<void>.value();

  /// 排队/在途的全屏切换数：dispose 时即使 `_fullscreen` 还没翻成 true，也要发
  /// `setFullscreen(false)` 把窗口收回来（NYCD-451 R2 low）。
  int _fullscreenPending = 0;

  /// 键盘捕获是否开着：点画面进入，`Esc` / 失焦 / 断开 / 离开页面退出。
  ///
  /// 为什么要有这个状态，而不是「页面有焦点就把按键发出去」：那样用户在本机别的窗口
  /// 打字（或点一下本页面上的按钮）时，按键会悄悄落到远端，而界面上没有任何东西告诉
  /// 他键盘现在归谁。捕获态让这件事**可见、可退出**：画面底部有一条提示，`Esc` 一定
  /// 退得出来，退出时补一条 `ReleaseAll` 把远端按住的键全抬掉。
  ///
  /// 鼠标不需要这个门槛：点击落点就是用户面前看到的那个位置，转发不会产生歧义；
  /// 而且点画面这个动作本身既是捕获入口，也是一次正常点击（否则用户会点两次）。
  bool _capturing = false;

  /// 会话线程此刻还在不在（CONNECTED/DISCONNECTED/FAILED 事件优先于配对时的快照）。
  ///
  /// 摘要里的 [SessionSummary.sessionRunning] 是**配对那一刻**拍的：远端断开以后它仍然
  /// 是 true，于是状态条一直写着「会话进行中」，输入也继续往一个死通道里发。
  bool get _sessionRunning {
    // 重连中/重连失败时 live 可能被网关 disconnect() 重置成 null；此时不能回退到
    // 配对时的旧摘要（它永远写着 true），否则拨号期间胶囊显示「已连接」、卡片消失
    // （NYCD-451 R2 medium）。
    if (widget.reconnecting || widget.reconnectError != null) {
      return false;
    }
    return live?.sessionRunning ?? widget.session.sessionRunning;
  }

  /// 打开文件管理窗口。
  ///
  /// 开的是**一扇真的 OS 顶层窗口**（第二个 Flutter 引擎），不是往本页面 push 一层面板：
  /// 用户要的是「一边等传输、一边还能看远端画面」，而 push 出来的面板在任务栏里没有
  /// 自己的一格、拖不到另一块屏、也不能被单独切到 —— 那不是窗口，只是画得像。
  ///
  /// controller 由子窗口自己建（它那边是代理过的被控端通道）：每次打开都是新的一份状态，
  /// 两栏的路径/选区/排序都属于「这一次搬文件」，跨会话留着只会让下一次落回老目录。
  Future<void> _openFileManager() async {
    final FileManagerWindowLauncher? launcher =
        widget.fileManagerLauncher ?? OsFileManagerWindowLauncher.instance;
    if (launcher == null) {
      // 生产路径由 main() 装配；走到这里说明有人只手搓了会话页（测试忘了注入）。
      assert(false, '没有装配文件管理窗口 launcher');
      return;
    }
    try {
      await launcher.open(widget.remoteFiles);
    } on Object catch (error) {
      // 开窗失败（插件缺失/原生 createWindow 抛错）不能只留日志：用户点了按钮
      // 却什么都没发生，会以为程序卡了。
      debugPrint('[nycdesk] 打开文件管理窗口失败：$error');
      if (!mounted) {
        return;
      }
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(
          key: const Key('sessionFileManagerFailed'),
          content: Text('无法打开文件管理窗口：$error'),
        ),
      );
    }
  }

  /// 会话级失败文案（握手失败/远端断开的原因）；null = 这一轮没有失败。
  String? get _sessionError => live?.sessionError;

  /// 会话此刻能不能注入输入（模拟会话/未连上/没有通道时为 false，画面只读）。
  ///
  /// 不再要求「远程桌面」lane 开着（NYCD-433 任务 B）：输入是会话的**常驻能力**
  /// （用户 12-10 的默认开启原则），画面才是可开关的一路——「不开画面也能控制」
  /// 是本任务的验收项（lane off 后键照发的负对照用例钉着）。老语义（输入跟随
  /// 画面）撤于批 1 的 COL-254 口径。画面关着时鼠标是盲控（看不到指针落点），
  /// 键盘照常；要不要给盲控加辅助落点提示，批 2 再议。
  bool get _inputReady =>
      !widget.session.simulated &&
      widget.session.nativeBacked &&
      _sessionRunning &&
      widget.onInput != null;

  MediaLanes? get _lanes => widget.media;

  /// 对端屏表（来自被控端 START）。空 = 单屏/老被控端/还没收到 —— 界面不给入口。
  List<RemoteDisplay> get _displays => live?.displays ?? const <RemoteDisplay>[];

  /// 当前选中的目标屏；0 = 主屏（也是没有屏表时唯一合法的值）。
  int get _selectedDisplayId => live?.selectedDisplayId ?? 0;

  /// 画面内容矩形的**客户端物理像素**矩形，由视频区在布局后上报。
  Rect? _surfaceRect;

  /// 前台看门狗：Win32 不会在别的窗口拿到焦点时替我们清 `ClipCursor`，
  /// 所以锁定期间必须自己按固定节奏确认应用仍在前台。
  Timer? _focusWatchdog;

  /// IME 落点的 State 句柄：BUSY 重试必须由页面排程（见 [_armImeRetry]）。
  /// 最近一次文本下发失败的错误码；null = 没有失败。
  ///
  /// 为什么要有它：`send_text` 的返回值以前被整条链路丢掉了——用户敲字、远端没反应，
  /// 界面上什么都不显示（Linux 宿主缺 Text() 时就是这样被瞒了一整天）。文本是整段下发的，
  /// 失败就是整段没到，必须看得见。
  int? _textErrorCode;

  /// 本机输入法是否启用。默认 false：物理按键原样下发，远端用自己的输入法。
  ///
  /// `NYCDESK_LOCAL_IME=1` 只给自动化验收用（与 `NYCDESK_AUTOCONNECT` 同一个约定）：
  /// 面板里的开关要靠点，脚本点不到时用它把初始态摆成「用户打开了本机输入法」。
  late bool _localImeEnabled =
      widget.initialLocalImeEnabled || _localImeDefaultEnabled();

  /// 本机输入法切换是否可用；false = 平台做不到（非 Windows / 插件缺失）。
  bool _localImeAvailable = true;

  final GlobalKey<ImeTextForwarderState> _imeKey =
      GlobalKey<ImeTextForwarderState>();

  /// 键盘转发器的焦点持有者：IME 关着时画面按下把焦点钉回这里（NYCD-433：
  /// Tab 移出后点画面，键盘必须回到远端）。
  final GlobalKey<KeyboardForwarderState> _kbdKey =
      GlobalKey<KeyboardForwarderState>();

  /// 输入法组合状态：由 [ImeTextForwarder] 写，[KeyboardForwarder] 读。
  ///
  /// 组合期间键盘归输入法，物理按键一个都不能往远端发——否则远端先收到一串
  /// 拼音（`nihao`），再收到选中的汉字，用户看到的是垃圾。
  final ValueNotifier<bool> _imeComposing = ValueNotifier<bool>(false);

  /// 本帧内「已走扫描码通道、还会在落点里产生字符」的物理按键数。
  ///
  /// 队列里是「刚走过扫描码通道、还会在落点里产生字符」的物理键扫描码。
  ///
  /// 只在两帧之间有效（[_afterFrame] 清零）：Windows 的 `WM_KEYDOWN` 与它对应的
  /// `WM_CHAR` 在同一轮消息里相邻到达，跨帧的标记只会在下一拍误伤真正的上屏。
  final List<int> _pendingKeyEcho = <int>[];

  /// 去重凭据交给谁：true = 被控端按 coveredKey 去重（DLL ABI ≥ v1.15）；
  /// false = 老 DLL，沿用「客户端自己丢副本」。
  late final bool _keyDedupByHost = widget.supportsTextKeyDedup;

  /// 待发文本的重试定时器（一次一拍，重试节奏见 [_armImeRetry]）。
  Timer? _imeRetryTimer;

  /// 已用掉的 BUSY 重试次数（本段待发内容）。
  int _imeRetryAttempts = 0;

  /// 下一次重试是否已排到帧回调（定时器只负责造一帧，真正重试在帧回调里）。
  bool _imeRetryArmed = false;

  /// 浮动控制面板：位置/收起（归一化，落盘见 [ControlPanelLayoutStore]）。
  ControlPanelLayout _panelLayout = const ControlPanelLayout();

  /// 面板是否展开（NYCD-450 批 2）：默认收起，点工具条「更多」才出现，不盖画面。
  bool _panelVisible = false;

  /// 页面级焦点：面板展开且当前没有任何焦点时占住焦点，让 Esc 能关面板
  /// （NYCD-451 low 6）；不参与 Tab 遍历，不抢转发器/输入法的焦点。
  final FocusNode _pageFocus = FocusNode(debugLabel: 'nycdesk-session-page');

  @override
  void initState() {
    super.initState();
    // 文件管理器发起的跨机复制也挂进控制面板这条队列：用户在一个地方看到进度与结局。
    final Object? remote = widget.remoteFiles;
    if (remote is TransferQueueAware) {
      remote.attachTransferQueue(_transfer);
    }
    _watchIncoming();
    if (_privacyScreen != null && _hostAudio != null) {
      _privacyMuteLink = PrivacyMuteLink(privacy: _privacyScreen, hostAudio: _hostAudio);
    }
    final LockScreenController? lockScreen = _lockScreen;
    final UnlockChannel? unlockChannel = widget.unlockChannel;
    if (lockScreen != null && unlockChannel != null) {
      final UnlockServiceController? unlockService = _unlockService;
      _remoteUnlock = RemoteUnlockController(
        channel: unlockChannel,
        lockChannel: lockScreen.channel,
        service: unlockService == null
            ? null
            : UnlockServiceControllerAvailability(unlockService),
      );
    }
    // 小窗标题必须写清"是谁的摄像头"。这一步以前没人做：CameraController 有
    // bindPeer，但生产路径上没有任何地方调用，于是窗口永远显示"远端摄像头"，
    // 用户在同一屏上同时看到会话画面和它时只能猜。
    _camera.bindPeer(widget.session.deviceName);
    _recordingNotices = _recording?.notices.listen(_showRecordingNotice);
    widget.media?.addListener(_onLanesChanged);
    unawaited(_applyLocalIme(_localImeEnabled));
    _modifiers = widget.modifierState ?? SharedModifierState();
    _createMouseLock();
    unawaited(_refreshFullscreen());
    WidgetsBinding.instance.addObserver(this);
    // 截图入口（见 [kInitialLanesDefine]）：**只在 debug 构建里**才可能生效。
    //
    // 它比 INITIAL_TAB / INITIAL_LINK_MODE 强一档：那两个只决定"停在哪儿"，这一串会
    // 真的去开摄像头与画面 lane（走用户点图标同一条路）。所以除了"发布包里 define 为空"
    // 之外再加一道 `kDebugMode` 闸门——release 里恒关，改不动已发布二进制（人审 NYCD-306 ⑥）。
    final List<MediaLane> presetLanes =
        kDebugMode ? initialLanesFromDefine(kInitialLanesDefine) : const <MediaLane>[];
    if (presetLanes.isNotEmpty) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        for (final MediaLane lane in presetLanes) {
          unawaited(_toggleLane(lane));
        }
      });
    }
    // 会话建立/重连后的画面开关同步（见 [_syncVideoEnableWithLanes]）：进场快照说
    // 会话已在跑时，第一拍就要把默认 lane off 的意图送出去，不等用户点开关。
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) {
        _syncVideoEnableWithLanes();
      }
    });
    final ControlPanelLayoutStore? store = widget.panelLayoutStore;
    if (store != null) {
      // 异步读盘：先按默认位置画出来，读到之后只更新位置。不阻塞首帧。
      unawaited(store.load().then((ControlPanelLayout layout) {
        if (!mounted) {
          return;
        }
        setState(() => _panelLayout = layout.clamped());
      }));
    }
  }

  @override
  void didUpdateWidget(SessionShellPage oldWidget) {
    super.didUpdateWidget(oldWidget);
    // 只有调用方真的换了一份状态（重连/切会话）才跟随；重建本身不换对象，
    // 这正是本修复的目的。
    if (widget.modifierState != null && widget.modifierState != _modifiers) {
      _modifiers = widget.modifierState!;
    }
    if (widget.media != oldWidget.media) {
      oldWidget.media?.removeListener(_onLanesChanged);
      widget.media?.addListener(_onLanesChanged);
      _syncCameraWithLanes();
    }
    // 重连（换 media 对象 / live 更新成 running）：按当前代次补发一次画面开关同步。
    _syncVideoEnableWithLanes();
    // 会话意外断掉（sessionRunning 翻 false）：把隐私屏联动静音恢复掉；连接已死时只能尽力
    // 入队（真实恢复依赖主动断开/关闭隐私屏这两条活路径）。
    final bool wasRunning =
        oldWidget.live?.sessionRunning ?? oldWidget.session.sessionRunning;
    final bool nowRunning = widget.live?.sessionRunning ?? widget.session.sessionRunning;
    if (wasRunning && !nowRunning) {
      _privacyMuteLink?.restoreForSessionEnd();
      _remoteUnlock?.onSessionEnded();
      _recording?.onSessionEnded();
    }
    // 会话结束/降级成预览：锁定态必须解除 —— 光标被夹在窗口里而会话没了，
    // 用户连点别处都没法点；捕获态同理（已经没有人能收输入了，留着提示只会骗人）。
    if (!_inputReady) {
      _dropCapture();
      _unlockMouse();
    }
    // 切到别的页签：页面还在 IndexedStack 里，ExcludeFocus 只挡焦点，挡不住
    // ClipCursor 与远端仍按着的键。必须主动退出捕获（补 ReleaseAll）并解锁（D-04）。
    if (oldWidget.visible && !widget.visible) {
      _exitCapture(reason: 'hidden');
      _unlockMouse();
      _exitFullscreen();
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    // 失焦/最小化/切桌面一律解除锁定与捕获（约束：无条件清除）。
    //
    // 切窗口时必须发 ReleaseAll：用户可能正按着 Ctrl 切走，而远端收不到那一下 KeyUp，
    // 回来之后远端会一直「按着 Ctrl」——那是用户按任何键都不对劲的那种卡键。
    if (state != AppLifecycleState.resumed) {
      _exitCapture(reason: 'lifecycle');
      _unlockMouse();
    }
  }

  @override
  void dispose() {
    // 离开会话页必须把本机输入法还回去：TSF 被停用影响的是整个桌面。
    unawaited(const LocalImeControl().setEnabled(true));
    WidgetsBinding.instance.removeObserver(this);
    _focusWatchdog?.cancel();
    _focusWatchdog = null;
    _imeRetryTimer?.cancel();
    _imeRetryTimer = null;
    _imeComposing.dispose();
    unawaited(_incoming?.cancel());
    final Object? remote = widget.remoteFiles;
    if (remote is TransferQueueAware) {
      remote.detachTransferQueue();
    }
    _transfer.dispose();
    _clipboard?.dispose();
    widget.media?.removeListener(_onLanesChanged);
    _camera.dispose();
    _privacyMuteLink?.dispose();
    _privacyMuteLink = null;
    _audio?.dispose();
    _hostAudio?.dispose();
    _privacyScreen?.dispose();
    _lockScreen?.dispose();
    _remoteUnlock?.dispose();
    _remoteUnlock = null;
    _unlockService?.dispose();
    unawaited(_recordingNotices?.cancel());
    _recordingNotices = null;
    _recording?.dispose();
    // 销毁路径也要清：捕获态下页面被销毁（断开/切页）时，远端会留着按下的键；
    // 锁定态同理，夹取会留在进程里。
    if (_capturing) {
      _emitReleaseAll();
      _capturing = false;
    }
    _mouseLock?.dispose();
    _mouseLock = null;
    _pageFocus.dispose();
    _exitFullscreen();
    super.dispose();
  }

  /// 工具栏两路开关变了：重建界面，并让摄像头窗口跟上 lane。
  void _onLanesChanged() {
    if (!mounted) {
      return;
    }
    setState(() {});
    _syncCameraWithLanes();
    // resetAll（断开/新会话）会换代：这里兜住「会话还活着时被换代」的重连路径，
    // 与 didUpdateWidget 两条腿互补（见 [_syncVideoEnableWithLanes]）。
    _syncVideoEnableWithLanes();
  }

  /// 摄像头小窗与 lane 只能有一处说了算：窗口关了 → lane 回 off；
  /// lane 被（断线/用户关）强制回 off → 窗口必须关。两条都收敛到这里，
  /// 避免出现「灯亮着但窗口没了」或反过来。
  void _syncCameraWithLanes() {
    final MediaLanes? lanes = _lanes;
    if (lanes == null) {
      return;
    }
    final MediaLaneStatus lane = lanes.statusOf(MediaLane.camera);
    if (lane.isOff && _camera.state != CameraState.off) {
      _recording?.stop(RecordingKind.camera);
      unawaited(_camera.stop());
    } else if (lane.isOn && _camera.state == CameraState.off) {
      lanes.turnOff(MediaLane.camera);
    }
  }

  /// 工具栏两路开关的唯一入口。每一路只做一件事，失败一定有可见的结局。
  Future<void> _toggleLane(MediaLane lane) async {
    final MediaLanes? lanes = _lanes;
    if (lanes == null || !_sessionRunning) {
      return;
    }
    switch (lane) {
      case MediaLane.desktop:
        if (lanes.statusOf(lane).isOn) {
          // 先停录制再关画面：画面断了录制器会等不到帧，先把已录部分封装收尾。
          _recording?.stop(RecordingKind.desktop);
          lanes.turnOff(lane);
          // 任务 B（NYCD-433）：关画面 = 请被控端停采停编停发（video_enable off）。
          // **键鼠不再跟着停**——捕获态与鼠标锁定都保留：「不开画面也能控制」正是
          // 本任务的验收项（负对照用例钉着）。退出路径不丢：Esc 退捕获、锁定开关、
          // 工具条的锁定按钮各管各的。
          _sendVideoEnable(false, 'session lane off');
        } else if (lanes.begin(lane)) {
          // 开 = 恢复被控端采集（幂等：被控端本来就开着时这是一条空操作）。
          _sendVideoEnable(true, 'session lane on');
          lanes.succeed(lane);
        }
      case MediaLane.camera:
        await _toggleCameraLane(lanes);
    }
  }

  /// 画面开关上通道（NYCD-433 任务 B）。尽力而为：老 DLL 没有这条导出时静默退回
  /// 本地行为（lane 只切本端视图），不打断开关本身。
  void _sendVideoEnable(bool enabled, String detail) {
    final VideoControlChannel? channel = widget.videoChannel;
    if (channel == null) {
      return;
    }
    final int rc = channel.videoEnable(enabled: enabled, detail: detail);
    if (rc != nycdeskOk) {
      debugPrint('[nycdesk] video_enable($enabled) rc=$rc（本版本没有画面开关通道）');
    }
  }

  /// 会话建立/重连后按当前 lane 状态同步一次画面开关（443 medium 1）。
  ///
  /// lane 的默认态是 off，而 [_toggleLane] 只在用户点开关时发 wire 消息 —— 没有这一步
  /// 的话，「连上后不点远程桌面」的被控端会从第一拍起照采照发。按代次去重：resetAll
  /// （断开/新会话）换代后允许再同步一次，重连不漏发；同一代里只发一条。
  int? _videoSyncedForGeneration;

  void _syncVideoEnableWithLanes() {
    final MediaLanes? lanes = _lanes;
    if (lanes == null || !_sessionRunning) {
      return;
    }
    if (_videoSyncedForGeneration == lanes.generation) {
      return;
    }
    _videoSyncedForGeneration = lanes.generation;
    if (lanes.statusOf(MediaLane.desktop).isOff) {
      _sendVideoEnable(false, 'session start lane off');
    }
  }

  Future<void> _toggleCameraLane(MediaLanes lanes) async {
    // 起流可能要等十几秒，期间会话可能已经断开又重连（旧页面 unmounted、lane 被
    // resetAll 换了一代）。这个代次就是那一刻的凭据：旧代的结论只能丢弃。
    final int generation = lanes.generation;
    if (lanes.statusOf(MediaLane.camera).isOn) {
      // 先停录制再停流：摄像头断了录制器会等不到帧，先把已录部分封装收尾。
      _recording?.stop(RecordingKind.camera);
      // 先停流再关 lane：反过来的话 [_syncCameraWithLanes] 会看见"lane 关了但
      // 摄像头还开着"，再补一次 stop —— camera_stop 发两遍。
      await _camera.stop();
      if (!lanes.isCurrent(generation)) {
        // 停流期间会话换了代：这条 off 是旧会话的，不能把新会话刚开的摄像头关掉。
        return;
      }
      lanes.turnOff(MediaLane.camera);
      return;
    }
    if (!lanes.begin(MediaLane.camera)) {
      return;
    }
    if (!_camera.available) {
      // 没有摄像头后端时给明确结局，而不是一个按下去什么都不发生的按钮。
      lanes.fail(MediaLane.camera, '本版本未接入摄像头后端');
      return;
    }
    await _camera.start(params: widget.cameraParams);
    if (!lanes.isCurrent(generation)) {
      // 旧会话的迟到结论（超时/拒绝/成功）不归它管：新会话的 lane 与窗口保持原样。
      return;
    }
    if (!mounted) {
      lanes.turnOff(MediaLane.camera);
      return;
    }
    switch (_camera.state) {
      case CameraState.on:
        lanes.succeed(MediaLane.camera);
      case CameraState.denied:
        lanes.fail(MediaLane.camera, mediaErrorText(ProtocolErrorCode.cameraDenied));
      case CameraState.failed:
        lanes.fail(MediaLane.camera, _camera.message ?? '摄像头打不开');
      case CameraState.off:
      case CameraState.starting:
        lanes.fail(MediaLane.camera, _camera.message ?? '摄像头打不开');
    }
  }

  /// 关窗 = 关 lane + 停流（否则工具栏还亮着，用户以为自己还在看对端）。
  ///
  /// `camera_stop` 是异步的，期间用户可能断开又重连：代次在这一刻的取值是这条关窗
  /// 动作用来证明「我还是同一个会话」的唯一凭据，不匹配就整条丢弃。
  Future<void> _closeCameraWindow() async {
    final MediaLanes? lanes = _lanes;
    final int generation = lanes?.generation ?? 0;
    _recording?.stop(RecordingKind.camera);
    await _camera.stop();
    if (lanes == null || !lanes.isCurrent(generation)) {
      return;
    }
    lanes.turnOff(MediaLane.camera);
  }

  /// 面板布局变化：先更新界面，再落盘（写失败只影响"记不记得住"，见 store 实现）。
  void _onPanelLayoutChanged(ControlPanelLayout layout) {
    setState(() => _panelLayout = layout.clamped());
    unawaited(widget.panelLayoutStore?.save(_panelLayout));
  }

  /// 待发文本出现/清空（来自 [ImeTextForwarder]）。
  /// 切本机输入法。默认关（物理按键原样下发）；用户想用本机输入法打中文时再开。
  Future<void> _applyLocalIme(bool enabled) async {
    final bool ok = await const LocalImeControl().setEnabled(enabled);
    if (!mounted) {
      return;
    }
    if (!ok) {
      // 做不到就说做不到：静默失败会让用户以为「已经是原始按键」，实际还在被
      // 本机输入法改写，症状和修之前一模一样。
      setState(() => _localImeAvailable = false);
      return;
    }
    if (_localImeEnabled != enabled) {
      setState(() => _localImeEnabled = enabled);
    }
  }

  /// D2 工具条上的会话动作（NYCD-433 批 1）：听麦克风 / 静音外放 / 输入法。
  ///
  /// 能力与状态都长在页面的控制器上（与面板读数同源）；这里只造入口——每个入口
  /// 自己包 ListenableBuilder，状态变化只刷新自己那一格。没有新能力：D-03 的
  /// 「一个能力一个入口」不变，只是家从面板搬到了常驻工具条。
  List<Widget> _buildToolbarActions() {
    final AudioController? audio = _audio;
    final HostAudioController? hostAudio = _hostAudio;
    final PrivacyScreenController? privacy = _privacyScreen;
    final LockScreenController? lock = _lockScreen;
    final RemoteUnlockController? unlock = _remoteUnlock;
    final RecordingController? recording = _recording;
    // 远程桌面画面关着时没有压缩帧可录：按钮灰掉（正在录/封装时仍可点停止）。
    final bool desktopLaneOn = _lanes?.statusOf(MediaLane.desktop).isOn ?? true;
    return <Widget>[
      if (audio != null)
        ListenableBuilder(
          listenable: audio,
          builder: (BuildContext context, Widget? _) => _toolbarIcon(
            key: const Key('sessionToolbarMic'),
            tooltip: audio.actionLabel,
            icon: Icons.mic,
            // 在听 = 正在生效（绿）；没能力 = 灰；其余（关/打开中/失败）= 可点。
            color:
                audio.state == AudioState.on
                    ? kSuccess
                    : audio.available
                        ? Colors.white70
                        : Colors.white38,
            onPressed: () => audio.toggle(),
          ),
        ),
      if (hostAudio != null)
        ListenableBuilder(
          listenable: hostAudio,
          builder: (BuildContext context, Widget? _) => _toolbarIcon(
            key: const Key('sessionToolbarMute'),
            tooltip: hostAudio.actionLabel,
            // 静音中显示 volume_off（正在生效），没静音显示可点的 volume_mute。
            icon: hostAudio.muted ? Icons.volume_off : Icons.volume_mute,
            color:
                hostAudio.muted
                    ? kSuccess
                    : hostAudio.unsupported
                        ? Colors.white38
                        : Colors.white70,
            onPressed: () => hostAudio.toggle(),
          ),
        ),
      // 隐私屏（v1.32）：被控端本机屏幕全黑、远端画面不受影响。开 = 绿；降级 = 黄
      // （遮罩在但没从捕获排除，远端也会黑）；没能力 = 灰。
      if (privacy != null)
        ListenableBuilder(
          listenable: privacy,
          builder: (BuildContext context, Widget? _) => _toolbarIcon(
            key: const Key('sessionToolbarPrivacy'),
            tooltip: privacy.actionLabel,
            icon: privacy.on ? Icons.privacy_tip : Icons.privacy_tip_outlined,
            color:
                privacy.degraded
                    ? const Color(0xFFF59E0B)
                    : privacy.on
                        ? kSuccess
                        : privacy.available
                            ? Colors.white70
                            : Colors.white38,
            onPressed: () => unawaited(privacy.toggle()),
          ),
        ),
      // 锁屏远端（v1.34）：单程动作，点一下先弹二次确认，确认后才发请求；已锁屏 = 绿
      // 且旁边常驻一行「已锁屏（不是断线）」—— 面板收起时用户也能看懂画面为什么变了。
      if (lock != null)
        ListenableBuilder(
          listenable: lock,
          builder: (BuildContext context, Widget? _) => _toolbarIcon(
            key: const Key('sessionToolbarLock'),
            tooltip: lock.actionLabel,
            icon: lock.lockRequested ? Icons.lock : Icons.lock_outline,
            color: lock.lockRequested
                ? kSuccess
                : lock.available
                    ? Colors.white70
                    : Colors.white38,
            onPressed: lock.canRequest ? () => unawaited(_confirmLockScreen(lock)) : null,
          ),
        ),
      if (lock != null)
        ListenableBuilder(
          listenable: lock,
          builder: (BuildContext context, Widget? _) => lock.lockRequested
              ? const Padding(
                  padding: EdgeInsets.symmetric(horizontal: 4),
                  child: Text(
                    '已锁屏（不是断线）',
                    key: Key('sessionToolbarLockLabel'),
                    style: TextStyle(color: Colors.white70, fontSize: 12),
                  ),
                )
              : const SizedBox.shrink(),
        ),
      // 远程解锁（v1.36）：只在确认锁着（或刚发出锁屏请求）时出现；成功 ack 后
      // peerLocked 立即变 false，入口随之隐藏。
      if (unlock != null)
        ListenableBuilder(
          listenable: Listenable.merge(<Listenable?>[unlock, lock]),
          builder: (BuildContext context, Widget? _) {
            final bool locked = unlock.peerLocked == true ||
                (unlock.peerLocked == null && (lock?.lockRequested ?? false));
            if (!unlock.available || !locked) {
              return const SizedBox.shrink();
            }
            final UnlockGate gate = unlock.gate;
            return _toolbarIcon(
              key: const Key('sessionToolbarUnlock'),
              tooltip: unlock.actionLabel,
              icon: Icons.lock_open,
              color: gate == UnlockGate.pending
                  ? const Color(0xFFF59E0B)
                  : gate == UnlockGate.ready
                      ? Colors.white70
                      : Colors.white38,
              onPressed:
                  unlock.canAttempt ? () => unawaited(_openUnlockDialog(unlock)) : null,
            );
          },
        ),
      // 录像（v1.37，NYCD-498）：录的是主控端收到的远程桌面压缩帧（不含声音）。
      // 空闲 = 录制图标；录制中 = 红色停止方块（再点停止）；封装中 = 图标恢复原样并禁用。
      // 单一状态源是 native 快照/事件（RecordingController），不乐观置位。
      if (recording != null && recording.supported)
        ListenableBuilder(
          listenable: recording,
          builder: (BuildContext context, Widget? _) {
            final RecordingView view = recording.viewOf(RecordingKind.desktop);
            final bool active = view.isActive;
            final bool canPress = recording.canToggle(RecordingKind.desktop) &&
                _sessionRunning &&
                (active || desktopLaneOn);
            return _toolbarIcon(
              key: const Key('sessionToolbarRecord'),
              tooltip: recording.actionLabel(RecordingKind.desktop),
              icon: active ? Icons.stop : Icons.fiber_manual_record,
              color: active
                  ? kDanger
                  : canPress
                      ? Colors.white70
                      : Colors.white38,
              onPressed: canPress
                  ? () => unawaited(recording.toggle(RecordingKind.desktop))
                  : null,
            );
          },
        ),
      // 输入法开关（D5）：默认关（原始按键是默认态）。开 = 绿（正在生效）。
      _toolbarIcon(
        key: const Key('sessionToolbarIme'),
        tooltip: '使用本机输入法：开启后打字先在本机上屏再发出；关闭时按键原样发给远端',
        icon: Icons.keyboard,
        color: _localImeEnabled ? kSuccess : Colors.white70,
        onPressed:
            _localImeAvailable
                ? () => unawaited(_applyLocalIme(!_localImeEnabled))
                : null,
      ),
      // D3（NYCD-450）：全屏/窗口切换（与 F11 同一个动作）。
      if (widget.fullscreen != null)
        _toolbarIcon(
          key: const Key('sessionFullscreen'),
          tooltip: _fullscreen ? '退出全屏（F11）' : '全屏（F11）',
          icon: _fullscreen ? Icons.fullscreen_exit : Icons.fullscreen,
          color: _fullscreen ? kSuccess : Colors.white70,
          onPressed: () => unawaited(_toggleFullscreen()),
        ),
      // 批 2（NYCD-450）：面板收进「更多」弹层——默认不盖画面，点开才出现
      // 连接详情 / 发送文本逃生门 / 通道读数。
      _toolbarIcon(
        key: const Key('sessionToolbarMore'),
        tooltip: _panelVisible ? '收起更多（连接详情/发送文本/通道）' : '更多：连接详情 / 发送文本 / 通道',
        icon: Icons.more_horiz,
        color: _panelVisible ? kSuccess : Colors.white70,
        onPressed: _togglePanel,
      ),
    ];
  }

  /// 录制结局（保存成功 / 失败 / 提示）统一在这里弹 SnackBar：两路共用一条通道。
  void _showRecordingNotice(RecordingNotice notice) {
    if (!mounted) {
      return;
    }
    final ScaffoldMessengerState? messenger = ScaffoldMessenger.maybeOf(context);
    if (messenger == null) {
      return;
    }
    messenger.showSnackBar(SnackBar(
      key: Key('recordingNotice_${notice.kind.name}'),
      content: Text(notice.text),
    ));
  }

  /// 锁屏远端二次确认：锁屏是单程动作（锁上之后本端输入全部失效，直到有人在被控端
  /// 本机解锁），必须让人先看清后果再发请求 —— 误触一下就把对面正在用的机器锁了。
  Future<void> _confirmLockScreen(LockScreenController lock) async {
    if (!lock.canRequest) {
      return;
    }
    final bool? confirmed = await showDialog<bool>(
      context: context,
      builder: (BuildContext dialogContext) => AlertDialog(
        key: const Key('lockScreenConfirmDialog'),
        title: const Text('锁屏远端？'),
        content: const Text(
          '远端会立刻锁屏：画面切到 Windows 锁屏桌面，输入失效直到有人在本机解锁。\n\n'
          '锁屏后仍可在被控端本机键盘解锁（或在画面里直接输入密码）；这不是断线。\n'
          '确认对方机器就在手边，再继续。',
        ),
        actions: <Widget>[
          TextButton(
            key: const Key('lockScreenConfirmCancel'),
            onPressed: () => Navigator.of(dialogContext).pop(false),
            child: const Text('取消'),
          ),
          FilledButton(
            key: const Key('lockScreenConfirmOk'),
            onPressed: () => Navigator.of(dialogContext).pop(true),
            child: const Text('锁屏'),
          ),
        ],
      ),
    );
    if (confirmed != true || !mounted) {
      return;
    }
    await lock.confirmLock();
  }

  /// 远程解锁一次性口令对话框（v1.36）：打开时刷新一次服务真值；关闭即销毁输入
  /// 控制器。失败不自动重开（避免连点把 3 次机会用完），用户必须重新点入口。
  Future<void> _openUnlockDialog(RemoteUnlockController unlock) async {
    if (!unlock.available || !unlock.canAttempt) {
      return;
    }
    unlock.refreshService();
    await showDialog<void>(
      context: context,
      builder: (BuildContext dialogContext) => _UnlockDialog(
        unlock: unlock,
        lockScreen: _lockScreen,
      ),
    );
  }

  /// 被控端解锁服务二次确认：启停的是**被控端**的 SYSTEM 服务（高影响操作），
  /// 文案必须与设置页本机的「接受远程解锁请求」开关区分开，避免用户改错机器。
  Future<void> _confirmUnlockService(UnlockServiceController service, bool enabled) async {
    if (!service.canToggle) {
      return;
    }
    final bool? confirmed = await showDialog<bool>(
      context: context,
      builder: (BuildContext dialogContext) => AlertDialog(
        key: const Key('unlockServiceConfirmDialog'),
        title: Text(enabled ? '启动被控端解锁服务？' : '停止被控端解锁服务？'),
        content: Text(
          '这会${enabled ? '启动' : '停止'}被控端（对方机器）上的 Windows SYSTEM 服务'
          '「NYCDeskInput」（远程解锁服务），不是本机设置。\n\n'
          '${enabled ? '启动后，对方机器锁屏时可由持配对码的主控端请求远程解锁。' : '停止后，对方机器无法通过本应用在锁屏界面代输口令，只能在被控端本机键盘解锁。'}\n\n'
          '需要被控端账户在安装服务时已获授权（否则会提示需要管理员权限）。\n'
          '确认操作对方机器再继续。',
        ),
        actions: <Widget>[
          TextButton(
            key: const Key('unlockServiceConfirmCancel'),
            onPressed: () => Navigator.of(dialogContext).pop(false),
            child: const Text('取消'),
          ),
          FilledButton(
            key: const Key('unlockServiceConfirmOk'),
            onPressed: () => Navigator.of(dialogContext).pop(true),
            child: Text(enabled ? '启动' : '停止'),
          ),
        ],
      ),
    );
    if (confirmed != true || !mounted) {
      return;
    }
    await service.setEnabled(enabled);
  }

  /// D4 状态胶囊（NYCD-433 批 1）：会话状态一行说清——连接中 / 已连接
  /// （通道 + RTT）/ 已断开 / 失败（原因）。三个旧表达（会话卡、失败卡、
  /// 常驻 chip）都随舞台化退役，胶囊是唯一的常驻状态位。
  ///
  /// D6（NYCD-450）：会话建立即死（live 明确说不在跑）时不能落回「连接中…」；
  /// 重连中/重连失败各有一个准确口态。
  Widget _buildStatusCapsule(ThemeData theme) {
    final String? error = _sessionError;
    final bool running = _sessionRunning;
    final bool explicitlyStopped = live?.sessionRunning == false;
    // 「已断开」= 会话确实停了且没有失败原因（有的话按失败说，原因比结论更有用）。
    // 进场快照说在跑、live 说停了，或进场即死（快照与 live 都说没在跑）都算。
    final bool dropped = !running &&
        error == null &&
        (explicitlyStopped || widget.session.sessionRunning);
    final String? detail = error ?? (!widget.reconnecting ? widget.reconnectError : null);
    final Color dotColor;
    final String label;
    if (error != null) {
      dotColor = theme.colorScheme.error;
      label = '会话失败';
    } else if (running) {
      dotColor = kSuccess;
      label = '已连接';
    } else if (widget.reconnecting) {
      dotColor = const Color(0xFFF59E0B);
      label = '重连中…';
    } else if (widget.reconnectError != null) {
      dotColor = theme.colorScheme.error;
      label = '重连失败';
    } else if (dropped) {
      dotColor = kDanger;
      label = '已断开';
    } else {
      // 连接中：黄 = 进行时（不是绿也不是红，三态语言之外唯一的中间态）。
      dotColor = const Color(0xFFF59E0B);
      label = '连接中…';
    }
    final Widget capsule = Container(
      key: const Key('sessionStatusCapsule'),
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 5),
      decoration: BoxDecoration(
        color: Colors.black.withValues(alpha: 0.6),
        borderRadius: BorderRadius.circular(999),
        border: Border.all(color: Colors.white24),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: <Widget>[
          Container(
            width: 8,
            height: 8,
            decoration: BoxDecoration(color: dotColor, shape: BoxShape.circle),
          ),
          const SizedBox(width: 6),
          Text(label, style: const TextStyle(color: Colors.white, fontSize: 12)),
          // 已连接才补通道与 RTT：这两条是「连得怎么样」，断开/失败时说别的。
          if (running && error == null) ..._buildCapsuleQuality(),
          if (detail != null) ...<Widget>[
            const SizedBox(width: 6),
            Flexible(
              child: Text(
                detail,
                style: const TextStyle(color: Colors.white70, fontSize: 12),
                overflow: TextOverflow.ellipsis,
              ),
            ),
          ],
          // 常驻会话：并入胶囊的一小格（旧 chip 的「可取消」说明进 tooltip）。
          if (widget.session.persistent) ...<Widget>[
            const SizedBox(width: 8),
            Tooltip(
              message: '常驻会话 · 可取消',
              child: Container(
                key: const Key('sessionCapsulePersistent'),
                padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 1),
                decoration: BoxDecoration(
                  borderRadius: BorderRadius.circular(999),
                  border: Border.all(color: Colors.white24),
                ),
                child: const Text(
                  '常驻',
                  style: TextStyle(color: Colors.white70, fontSize: 11),
                ),
              ),
            ),
          ],
        ],
      ),
    );
    // 439 残留：胶囊单行省略收尾，长原因（TLS_PIN_MISMATCH 两段 pin）悬停看全文。
    final String? tooltip = error ?? widget.reconnectError;
    if (tooltip == null) {
      return capsule;
    }
    return Tooltip(
      key: const Key('sessionStatusCapsuleTooltip'),
      message: tooltip,
      child: capsule,
    );
  }

  /// D6：断线/重连/失败的居中卡片（画面定格压暗，原因 + 重新连接 + 返回）。
  ///
  /// 为什么放在画面层之上、胶囊之下：画面要「定格压暗」告诉用户它停了，但状态胶囊
  /// 仍是唯一的常驻状态位，不能被卡片盖掉。
  Widget _buildDropOverlay(ThemeData theme) {
    final String? error = _sessionError;
    final bool reconnecting = widget.reconnecting;
    final String? reconnectError = widget.reconnectError;
    final String title;
    final String reason;
    if (reconnecting) {
      title = '重连中…';
      reason = reconnectError != null ? '上次重连失败：$reconnectError' : '正在重新连接…';
    } else if (error != null) {
      title = '会话失败';
      reason = error;
    } else if (reconnectError != null) {
      title = '重连失败';
      reason = reconnectError;
    } else {
      title = '会话已断开';
      reason = '对端关闭了连接或会话已结束。画面停在最后一帧。';
    }
    final String? countdown = reconnecting ? _reconnectCountdownText() : null;
    return Positioned.fill(
      child: ColoredBox(
        color: Colors.black.withValues(alpha: 0.55),
        child: Center(
          child: SingleChildScrollView(
            padding: const EdgeInsets.all(24),
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 480),
              child: Material(
                key: const Key('sessionDropCard'),
                elevation: 8,
                borderRadius: BorderRadius.circular(12),
                color: theme.colorScheme.surface,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(24, 20, 24, 18),
                  child: Column(
                    mainAxisSize: MainAxisSize.min,
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: <Widget>[
                      Text(
                        title,
                        key: const Key('sessionDropTitle'),
                        textAlign: TextAlign.center,
                        style: theme.textTheme.titleMedium,
                      ),
                      const SizedBox(height: 8),
                      Text(
                        reason,
                        key: const Key('sessionDropReason'),
                        textAlign: TextAlign.center,
                        style: theme.textTheme.bodyMedium,
                      ),
                      if (countdown != null) ...<Widget>[
                        const SizedBox(height: 8),
                        Text(
                          countdown,
                          key: const Key('sessionReconnectCountdown'),
                          textAlign: TextAlign.center,
                          style: theme.textTheme.bodySmall,
                        ),
                      ],
                      const SizedBox(height: 16),
                      Row(
                        mainAxisAlignment: MainAxisAlignment.center,
                        children: <Widget>[
                          FilledButton(
                            key: const Key('sessionReconnectButton'),
                            onPressed: widget.onReconnect,
                            child: const Text('重新连接'),
                          ),
                          const SizedBox(width: 8),
                          TextButton(
                            key: const Key('sessionDropBackButton'),
                            onPressed: _handleDisconnect,
                            child: const Text('返回'),
                          ),
                        ],
                      ),
                    ],
                  ),
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }

  String _reconnectCountdownText() {
    final Duration? left = widget.reconnectIn;
    if (left == null) {
      final int attempt = widget.reconnectAttempt;
      return attempt > 0 ? '正在重新连接…（第 $attempt 次）' : '正在重新连接…';
    }
    final int seconds = left.inSeconds < 1 ? 1 : left.inSeconds;
    return '约 $seconds 秒后自动重连（第 ${widget.reconnectAttempt + 1} 次）';
  }

  /// 已连接态的胶囊尾巴：通道（直连/打洞/中继）与输入 RTT。数据没到就少说。
  List<Widget> _buildCapsuleQuality() {
    final List<Widget> parts = <Widget>[];
    final SignalingInfo? signaling = widget.session.signaling;
    if (signaling != null && signaling.channel != SignalChannelCode.unknown) {
      parts.add(const Text(' · ', style: TextStyle(color: Colors.white54, fontSize: 12)));
      parts.add(Text(
        signaling.channelLabel,
        style: const TextStyle(color: Colors.white70, fontSize: 12),
      ));
    }
    final int rtt = live?.inputRttMs ?? 0;
    if (rtt > 0) {
      parts.add(const Text(' · ', style: TextStyle(color: Colors.white54, fontSize: 12)));
      parts.add(Text(
        'RTT ${rtt}ms',
        style: const TextStyle(color: Colors.white70, fontSize: 12),
      ));
    }
    return parts;
  }

  /// 「断开连接」主入口：唯一停止动作，常驻工具条最右（收起时也保留）。
  /// 红填充 = 停止，与被控端的「断开被控」同一语义（用户 2026-12-19 对齐三态语言）。
  Widget _buildDisconnectPill() {
    return FilledButton.icon(
      key: const Key('sessionDisconnectButton'),
      style: FilledButton.styleFrom(
        backgroundColor: kDanger,
        foregroundColor: Colors.white,
        visualDensity: VisualDensity.compact,
        minimumSize: const Size(0, 28),
        padding: const EdgeInsets.symmetric(horizontal: 10),
        tapTargetSize: MaterialTapTargetSize.shrinkWrap,
      ),
      onPressed: _handleDisconnect,
      icon: const Icon(Icons.link_off, size: 14),
      label: const Text('断开连接', style: TextStyle(fontSize: 12)),
    );
  }

  /// 文本下发的唯一出口（IME 上屏与面板发送都走这里），失败就显示出来。
  int _sendText(String text, int replaceLen, [int coveredKey = 0]) {
    final int Function(String, int, int)? send = widget.onText;
    if (send == null) {
      return 0;
    }
    final int rc = send(text, replaceLen, coveredKey);
    if (rc != 0) {
      debugPrint('[nycdesk] send_text 失败 rc=$rc（${text.length} 个字符未送达）');
      if (mounted && _textErrorCode != rc) {
        setState(() => _textErrorCode = rc);
      }
    } else if (_textErrorCode != null && mounted) {
      setState(() => _textErrorCode = null);
    }
    return rc;
  }

  void _onImePendingChanged(bool pending) {
    if (!mounted) {
      return;
    }
    _imeRetryTimer?.cancel();
    _imeRetryTimer = null;
    _imeRetryAttempts = 0;
    if (pending) {
      _armImeRetry();
    }
  }

  /// 排下一次 BUSY 重试：退避到点后造一帧，真正重试在帧回调（[_afterFrame]）里做。
  void _armImeRetry() {
    _imeRetryTimer?.cancel();
    if (!mounted) {
      return;
    }
    if (_imeRetryAttempts >= kImeRetryMaxAttempts) {
      _giveUpImeRetry();
      return;
    }
    final int ms = math.min(
      kImeRetryFirstBackoff.inMilliseconds << _imeRetryAttempts,
      kImeRetryMaxBackoff.inMilliseconds,
    );
    _imeRetryTimer = Timer(Duration(milliseconds: ms), () {
      if (!mounted) {
        return;
      }
      _imeRetryArmed = true;
      setState(() {});
    });
  }

  /// 帧回调：清本帧的物理按键标记，并（若已排程）重试一次待发文本。
  void _afterFrame(Duration _) {
    _pendingKeyEcho.clear();
    if (!mounted || !_imeRetryArmed) {
      return;
    }
    _imeRetryArmed = false;
    final ImeTextForwarderState? ime = _imeKey.currentState;
    if (ime == null) {
      return;
    }
    _imeRetryAttempts++;
    if (!ime.retryPending()) {
      _imeRetryAttempts = 0;
      return;
    }
    if (_imeRetryAttempts >= kImeRetryMaxAttempts) {
      _giveUpImeRetry();
      return;
    }
    _armImeRetry();
  }

  /// 停手并留一条日志：静默停手等于「用户以为发出去了」。
  void _giveUpImeRetry() {
    _imeRetryTimer?.cancel();
    _imeRetryTimer = null;
    final int lost = _imeKey.currentState?.pendingText?.length ?? 0;
    debugPrint(
      '[nycdesk] session.text 连续 $_imeRetryAttempts 次未送达（BUSY），'
      '已停止重试；未送达字符数=$lost',
    );
  }

  /// 这一拍有没有物理按键已经走过扫描码通道，是哪一条（见 [ImeTextForwarder.takePhysicalKeyMark]）。
  ///
  /// 返回扫描码而不是 bool：去重凭据要能指认「是哪个键的副本」，被控端才敢按它去重。
  /// 网关不支持凭据时返回 null —— 调用方据此退回「自己丢副本」。
  int? _takePhysicalKeyMark() {
    if (_pendingKeyEcho.isEmpty) {
      return null;
    }
    return _pendingKeyEcho.removeAt(0);
  }

  /// 建锁定状态机，并把三条「无条件清除」路径接上：应用失焦、前台看门狗、dispose。
  void _createMouseLock() {
    final CursorClip? clip = widget.cursorClip;
    final RelativePointerTransport? transport = widget.relativePointer;
    if (clip == null || transport == null) {
      return;
    }
    _mouseLock = MouseLock(
      clip: clip,
      transport: transport,
      onChanged: (bool locked) {
        if (!mounted) {
          _mouseLocked = locked;
          return;
        }
        setState(() => _mouseLocked = locked);
      },
    );
    _focusWatchdog = Timer.periodic(
      const Duration(milliseconds: 500),
      (Timer _) => _checkForeground(),
    );
  }

  /// 进入捕获：从此物理键盘与输入法都送往远端。
  ///
  /// 由画面上的**一次按下**触发（见 [SessionVideoDock.onCaptureRequest]）。那一下按下
  /// 同时照样转发成远端的一次点击——它落在用户看着的位置上，吞掉反而让人以为「点了没反应」。
  ///
  /// 每一次按下（不只是捕获态的进出）都要把键盘归属重新钉回会话页：捕获态里焦点
  /// 会停在"最后被点到的东西"上——面板的「键盘输入」框（IME 开时）或 Tab 移出去的
  /// 别的控件——它们都不在转发器的焦点子树里，物理键从此全被吞掉，点画面也不会
  /// 自己回去（NYCD-433 现场：「被键盘抢控制」）。点击画面的语义是「我要操作远端」，
  /// 所以这一次按下必须同时把键盘归属收回来。
  void _enterCapture() {
    if (!_inputReady) {
      return;
    }
    if (!_capturing) {
      setState(() => _capturing = true);
      // 首次进入：落点/转发器这一帧才挂树，节点还没进焦点树，帧末再收
      //（ImeTextForwarder.initState 自己也会收一次，这里兜的是 IME 关的路径）。
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted && _capturing && _inputReady) {
          _reclaimKeyboardOwner();
        }
      });
      return;
    }
    // 已在捕获态（点过面板又点回画面、或 Tab 移出后点回来）：收回也不等下一帧
    // ——远端画面静止时下一帧最多 1 秒，那一段按键会丢。但同样不能在**本轮
    // 事件里同步**收：分发先深层后根，同一轮里根上的 TapRegionSurface 还会给
    // 持有焦点的 TextField 补一发 onTapOutside unfocus（面板文本框保留默认
    // 行为），同步收回的焦点会被它原样撤掉（NYCD-434 high：撤完焦点落
    // FocusScope，键全丢）。微任务在本轮全部 onTapOutside 之后、下一帧之前
    // 执行——撤销之后才收回，时序上赢定，又不用等帧。
    scheduleMicrotask(() {
      if (!mounted || !_capturing || !_inputReady) {
        return;
      }
      _reclaimKeyboardOwner();
    });
  }

  /// 把键盘归属按当前通道配置钉回唯一正确的焦点持有者。
  ///
  /// * 文本通道开着（IME 开）：落点是唯一焦点持有者，扫描码从它冒泡到转发器；
  /// * 文本通道关着：转发器的焦点节点自己持有。两个 `claimFocus()` 都是同步
  ///   requestFocus，见各自实现里「为什么不再排帧末回调」；要错开同轮
  ///   onTapOutside 撤销的延后收，在调用侧（[_enterCapture]）做，不在
  ///   claimFocus 里做。
  void _reclaimKeyboardOwner() {
    if (widget.onText != null && _localImeEnabled) {
      _imeKey.currentState?.claimFocus();
    } else {
      _kbdKey.currentState?.claimFocus();
    }
  }

  /// 退出捕获并**无条件**发一条 `ReleaseAll`：远端可能正按着用户切窗口前按下的键。
  ///
  /// 三步的顺序是有意的：先 ReleaseAll（远端立刻清空按住集合）→ 再清本地修饰键状态
  /// （[KeyboardForwarder] 在 enabled 翻 false 时补发的 KeyUp 因此带 `modifiers=0`，
  /// 与刚 ReleaseAll 过的远端状态一致）→ 最后 setState。反过来的话，补发的 up 会先
  /// 声明「还按着 Ctrl」，远端替它按一次再抬一次，产生一次没有意义的抖动。
  void _exitCapture({required String reason}) {
    if (!_capturing) {
      return;
    }
    debugPrint('[nycdesk] 退出输入捕获（reason=$reason）');
    _emitReleaseAll();
    _modifiers.clear();
    if (!mounted) {
      _capturing = false;
      return;
    }
    setState(() => _capturing = false);
  }

  /// 会话已经收不了输入（断开/降级成预览）：只丢状态，不再往一条死链路里发消息。
  void _dropCapture() {
    if (!_capturing) {
      return;
    }
    _modifiers.clear();
    if (mounted) {
      setState(() => _capturing = false);
      _reclaimPanelFocus();
    } else {
      _capturing = false;
    }
  }

  /// 退捕获后若「更多」面板仍开着，把焦点收回页面级节点：IME 开时退捕获会移除
  /// ImeTextForwarder，焦点落到 ModalScope，第二次 Esc 到不了 _onPageKey
  /// （NYCD-451 R2 low / R3 low）。
  void _reclaimPanelFocus() {
    if (!_panelVisible) {
      return;
    }
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted && _panelVisible) {
        _pageFocus.requestFocus();
      }
    });
  }

  /// 发一条协议 `ReleaseAll`（kind 4，`desktopInputReleaseAll`）。
  ///
  /// 为什么不只用逐键 KeyUp：用户可能正按着一个**主控端根本没转发它按下**的键
  /// （例如捕获开始前就按着、或远端自己的状态因丢包漂了）。ReleaseAll 是「把所有
  /// 按住的东西抬掉」的兜底语义，被控端的 `release_all` 计数就是它的验收口径。
  void _emitReleaseAll() {
    widget.onInput?.call(const DesktopInputEvent(kind: desktopInputReleaseAll));
  }

  void _unlockMouse() {
    final MouseLock? lock = _mouseLock;
    // 没有处于锁定态（也没有在途的 lock）就不发通道调用：失焦/断开路径每次重建都会
    // 走到这里，无条件 unlock 会让每一帧都去 ClipCursor(NULL) 一次（残留夹取由
    // [MouseLock.dispose] 与 runner 的 WM_ACTIVATE/销毁路径兜底）。
    if (lock == null || !lock.active) {
      return;
    }
    unawaited(lock.unlock());
  }

  void _checkForeground() {
    final MouseLock? lock = _mouseLock;
    if (lock == null || !lock.active) {
      return;
    }
    // lifecycleState 在桌面端启动早期可能是 null：当成在前台，否则一进页面就解锁。
    // 页签不可见也算「不在前台」：切走之后光标不能继续被夹在离屏页面上。
    final AppLifecycleState? state = WidgetsBinding.instance.lifecycleState;
    unawaited(lock.checkForeground(
      isForeground: widget.visible &&
          (state == null || state == AppLifecycleState.resumed),
    ));
  }

  /// D3：读一次窗口当前的全屏状态（页面重建/切回时对齐真实窗口）。
  Future<void> _refreshFullscreen() async {
    final SessionFullscreen? fs = widget.fullscreen;
    if (fs == null) {
      return;
    }
    try {
      final bool value = await fs.isFullscreen();
      if (!mounted || value == _fullscreen) {
        return;
      }
      setState(() => _fullscreen = value);
    } on Object catch (error) {
      debugPrint('[nycdesk] 读取全屏状态失败：$error');
    }
  }

  /// D3：全屏/窗口切换（工具条按钮与 F11 共用）。
  Future<void> _toggleFullscreen() async {
    final SessionFullscreen? fs = widget.fullscreen;
    if (fs == null) {
      return;
    }
    // 快速连按时后一次必须看到前一次的结果：把切换排成串行链，每次轮到自己时
    // 再读最新 _fullscreen（否则两次都读到旧值，第二次退不出全屏，NYCD-451 low）。
    final Future<void> previous = _fullscreenToggle;
    final Completer<void> gate = Completer<void>();
    _fullscreenToggle = gate.future;
    _fullscreenPending++;
    try {
      await previous;
      if (!mounted) {
        return;
      }
      final bool next = !_fullscreen;
      await fs.setFullscreen(next);
      if (!mounted) {
        return;
      }
      setState(() => _fullscreen = next);
    } on Object catch (error) {
      debugPrint('[nycdesk] 切换全屏失败：$error');
      if (!mounted) {
        return;
      }
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(
          key: const Key('sessionFullscreenFailed'),
          content: Text('无法切换全屏：$error'),
        ),
      );
    } finally {
      _fullscreenPending--;
      if (!gate.isCompleted) {
        gate.complete();
      }
    }
  }

  /// 离开会话页/切走页签时退出全屏：全屏是会话页的视图态，不该把应用壳留在里面。
  void _exitFullscreen() {
    final SessionFullscreen? fs = widget.fullscreen;
    if (fs == null || (!_fullscreen && _fullscreenPending == 0)) {
      return;
    }
    _fullscreen = false;
    unawaited(fs.setFullscreen(false).catchError((Object error) {
      debugPrint('[nycdesk] 退出全屏失败：$error');
    }));
  }

  /// 工具条上的锁定开关。夹不上（切桌面/UAC/无前台窗口）时不进入锁定态，
  /// 并用一句话说明「为什么点了没反应」——静默失败会让用户以为按钮坏了。
  Future<void> _toggleMouseLock() async {
    final MouseLock? lock = _mouseLock;
    if (lock == null) {
      return;
    }
    if (lock.locked) {
      await lock.unlock();
      return;
    }
    final Rect? rect = _surfaceRect;
    if (rect == null) {
      return; // 还没拿到画面几何（首帧未布局）：这一帧不值得猜一个矩形
    }
    if (await lock.lock(rect)) {
      return;
    }
    if (!mounted) {
      return;
    }
    ScaffoldMessenger.of(context).showSnackBar(
      const SnackBar(
        key: Key('sessionMouseLockFailed'),
        content: Text('无法锁定鼠标：当前环境不允许夹取光标（切桌面/UAC/窗口不在前台）'),
      ),
    );
  }

  /// 打开/收起「更多」面板；展开时若当前没有焦点（鼠标点工具条按钮不会自动聚焦），
  /// 让页面级焦点占住，Esc 才有地方可落（NYCD-451 low 6）。
  void _togglePanel() {
    setState(() => _panelVisible = !_panelVisible);
    if (!_panelVisible) {
      return;
    }
    // 打开面板时查一次被控端解锁服务真值（与 Android「点解锁服务先 get」同口径）。
    final UnlockServiceController? unlockService = _unlockService;
    if (unlockService != null) {
      unawaited(unlockService.refresh());
    }
    final FocusNode? primary = FocusManager.instance.primaryFocus;
    if (primary == null || primary is FocusScopeNode) {
      _pageFocus.requestFocus();
    }
  }

  /// 页面级 Esc：焦点在面板/页面空白处时也能按「锁定 → 捕获 → 关面板」的顺序消费。
  KeyEventResult _onPageKey(FocusNode node, KeyEvent event) {
    if (event is KeyDownEvent &&
        event.logicalKey == LogicalKeyboardKey.escape &&
        _onEscape()) {
      return KeyEventResult.handled;
    }
    return KeyEventResult.ignored;
  }

  /// Esc 的第一处消费者（两段式，各用一次 Esc）：
  ///   1. 锁定态下先退锁定（远端收到 Esc 会退出全屏/取消对话框，那不是用户此刻想要的）；
  ///   2. 捕获态下退捕获，并给远端补一条 ReleaseAll；
  ///   3. 「更多」面板展开时关面板（对齐 proto.html:315；捕获态要先退捕获再关）。
  /// 返回 true = 这一条 Esc 已被本地消费，不再转发给远端。
  bool _onEscape() {
    final MouseLock? lock = _mouseLock;
    if (lock != null && lock.locked) {
      unawaited(lock.unlock());
      return true;
    }
    if (_capturing) {
      _exitCapture(reason: 'escape');
      _reclaimPanelFocus();
      return true;
    }
    if (_panelVisible) {
      setState(() => _panelVisible = false);
      return true;
    }
    return false;
  }

  /// 视频区上报的画面矩形变化：锁定期间跟着重新夹取（窗口移动/缩放/换档位都会变）。
  void _onSurfaceRect(Rect physicalRect) {
    if (_surfaceRect == physicalRect) {
      return;
    }
    _surfaceRect = physicalRect;
    final MouseLock? lock = _mouseLock;
    if (lock != null && lock.locked) {
      unawaited(lock.updateRect(physicalRect));
    }
  }

  /// 画面底部的捕获提示：不看文档也要能回答「键盘现在归谁、怎么退出来」。
  ///
  /// 捕获中给的是**怎么退出**（Esc）而不是一句「已连接」：用户真正需要知道的是出口。
  /// 底色与被控端三态按钮的「连接中」同一个绿（[kSuccess]）：两张页面上"正在工作"
  /// 都是一种颜色，"还没开始/可以点"是另一种（2026-12-19 用户：主控端参照被控端统一）。
  Widget _buildCaptureBadge(bool capturing) {
    return Container(
      key: Key(capturing ? 'sessionCaptureBadge' : 'sessionCaptureHint'),
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 6),
      decoration: BoxDecoration(
        color: capturing ? kSuccess : Colors.black.withValues(alpha: 0.55),
        borderRadius: BorderRadius.circular(14),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: <Widget>[
          Icon(
            capturing ? Icons.keyboard_alt : Icons.keyboard_outlined,
            size: 14,
            color: Colors.white,
          ),
          const SizedBox(width: 6),
          Text(
            capturing ? '键盘已接管远端 · Esc 退出' : '点一下画面即可用键盘控制远端',
            style: const TextStyle(color: Colors.white, fontSize: 12),
          ),
        ],
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final SessionSummary session = widget.session;
    final bool inputEnabled = _inputReady;
    // 键盘（扫描码与文本两条通道）只在捕获态里开：用户点了画面才算「键盘交给远端」。
    // 鼠标不设门槛（见 [_capturing] 的理由）。页签不可见时一律不算捕获。
    final bool capturing = _capturing && inputEnabled && widget.visible;
    // 本机输入法关着的时候，文本通道整个不启用：IME 落点不拿焦点，
    // 焦点交给 KeyboardForwarder，按键就走扫描码（远端用它自己的输入法）。
    // 打开本机输入法才让落点接管键盘，上屏结果走 session.text。
    final bool textEnabled =
        capturing && widget.onText != null && _localImeEnabled;
    final String? sessionError = _sessionError;
    final bool sessionRunning = _sessionRunning;
    final bool explicitlyStopped = live?.sessionRunning == false;
    final bool dropped = !sessionRunning &&
        sessionError == null &&
        (explicitlyStopped || session.sessionRunning);
    final bool showDropCard = !sessionRunning &&
        (sessionError != null ||
            dropped ||
            widget.reconnecting ||
            widget.reconnectError != null);
    // 页面内容本体：视频区 + 统计卡。1×1 的 IME 探测框不在这一支里
    // （放进 Column 会挤出一行空白），它在 [ImeTextForwarder] 自己的 Stack 里。
    final Widget content = Stack(
      children: <Widget>[
        Positioned.fill(
          child: SessionVideoDock(
            media: _lanes,
            sessionConnected: _sessionRunning,
            onLanePressed: (MediaLane lane) => unawaited(_toggleLane(lane)),
            textureId: _textureId,
            textureRegistered: _textureRegistered,
            remoteWidth: _remoteWidth,
            remoteHeight: _remoteHeight,
            frameError: live?.frameError,
            onInput: inputEnabled ? onInput : null,
            onCaptureRequest: inputEnabled ? _enterCapture : null,
            captureOverlay: inputEnabled ? _buildCaptureBadge(capturing) : null,
            onOpenFileManager: _openFileManager,
            mouseLockEnabled: inputEnabled && _mouseLock != null,
            mouseLocked: _mouseLocked,
            remoteCursorBaked: live?.remoteCursorBaked ?? false,
            onToggleMouseLock: _toggleMouseLock,
            onSurfaceRect: _onSurfaceRect,
            cpuFrames: widget.cpuFrames,
            cursorSource: widget.cursorSource,
            toolbarActions: _buildToolbarActions(),
            toolbarTrailing: _buildDisconnectPill(),
            dropOverlay: showDropCard ? _buildDropOverlay(theme) : null,
          ),
        ),
        Positioned(
          top: 0,
          left: 0,
          right: 0,
          child: Padding(
            padding: const EdgeInsets.all(12),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: <Widget>[
                if (session.simulated)
                  Container(
                    key: const Key('sessionSimulatedBanner'),
                    margin: const EdgeInsets.only(bottom: 12),
                    padding: const EdgeInsets.all(12),
                    decoration: BoxDecoration(
                      color: theme.colorScheme.tertiaryContainer,
                      borderRadius: BorderRadius.circular(8),
                    ),
                    child: Text(
                      '模拟数据，未建立真实连接（界面预览）',
                      style: TextStyle(
                        color: theme.colorScheme.onTertiaryContainer,
                      ),
                    ),
                  ),
                if (session.transport == SessionTransport.plaintext &&
                    !session.simulated)
                  Card(
                    key: const Key('sessionPlaintextWarning'),
                    color: theme.colorScheme.errorContainer,
                    child: ListTile(
                      leading: Icon(
                        Icons.lock_open,
                        color: theme.colorScheme.onErrorContainer,
                      ),
                      title: Text(
                        '会话通道为明文：媒体与键鼠未被加密',
                        style: TextStyle(
                          color: theme.colorScheme.onErrorContainer,
                        ),
                      ),
                      subtitle: Text(
                        session.plaintextReason ?? '原因未上报',
                        style: TextStyle(
                          color: theme.colorScheme.onErrorContainer,
                        ),
                      ),
                    ),
                  ),

              ],
            ),
          ),
        ),
        // left+right 都给：失败原因很长时胶囊顶满可用宽、文字省略号收尾，
        // 不许把胶囊顶出屏幕左边（439 评审 2：TLS_PIN_MISMATCH 实测左探到 -966）。
        Positioned(
          top: 12,
          left: 12,
          right: 12,
          child: Align(
            alignment: Alignment.topRight,
            child: _buildStatusCapsule(theme),
          ),
        ),
      ],
    );
    // 焦点归属：IME 落点必须挂在转发器的焦点节点**子树内**。
    //
    // 之前两者是兄弟节点（IME 的 Stack 包着转发器），各自持有一个 FocusNode：
    // 转发器的 `autofocus` 一挂载就抢走焦点，1×1 TextField 永远拿不到，输入法
    // 组合随之断掉。现在只有一个焦点持有者（落点），物理按键从它冒泡到转发器的
    // `onKeyEvent`，两条通道共用一个节点，不存在「谁抢谁」。
    final Widget body = KeyboardForwarder(
      key: _kbdKey,
      enabled: capturing,
      takeFocus: !textEnabled,
      onInput: widget.onInput,
      modifiers: _modifiers,
      onEscape: _onEscape,
      onToggleFullscreen:
          widget.fullscreen == null ? null : () => unawaited(_toggleFullscreen()),
      imeComposing: textEnabled ? _imeComposing : null,
      onTextEditingKey: textEnabled
          ? (int scanCode) {
              // 两种情况都要记账：能交给被控端去重时带上扫描码照发；不能时（老 DLL）
              // 由客户端自己丢副本。两种都不能让同一个字符出现两次。
              _pendingKeyEcho.add(scanCode);
            }
          : null,
      child: textEnabled
          ? ImeTextForwarder(
              key: _imeKey,
              enabled: textEnabled,
              onText: _sendText,
              onPendingChanged: _onImePendingChanged,
              composing: _imeComposing,
              takePhysicalKeyMark: _takePhysicalKeyMark,
              dedupKeyEchoOnHost: _keyDedupByHost,
              child: content,
            )
          : content,
    );
    if (textEnabled) {
      // 帧回调是「重试」与「物理按键标记」两条线的共同节拍：重试必须落在帧回调里
      // （由页面排程、可随时取消），标记则只活到下一帧边界。
      WidgetsBinding.instance.addPostFrameCallback(_afterFrame);
    }
    // 叠层顺序：画面与输入在最下，控制面板与摄像头小窗在上（面板要能一直被点到）。
    final Widget stacked = Stack(
      children: <Widget>[
        Positioned.fill(child: body),
        if (_panelVisible)
          Positioned.fill(
            child: ControlPanel(
              layout: _panelLayout,
              onLayoutChanged: _onPanelLayoutChanged,
              session: session,
              live: widget.live,
              textureTip: _textureTip(),
              sessionError: _sessionError ?? widget.reconnectError,
              displays: _displays,
              selectedDisplayId: _selectedDisplayId,
              onSelectDisplay: widget.onSelectDisplay,
              onText: _sendText,
              textEnabled: textEnabled,
              // 不可用的三种成因分开说：没有通道 / 还没接管键盘 / 没开本机输入法。
              // 一律写「文本通道不可用」会让用户以为功能坏了（2026-12-25 实测）。
              textDisabledHint: widget.onText == null
                  ? '文本通道不可用'
                  : (!capturing ? '点击画面接管键盘后可用' : '开启「使用本机输入法」后可用'),
              transfer: _transfer,
              clipboard: _clipboard,
              audio: _audio,
              hostAudio: _hostAudio,
              privacyScreen: _privacyScreen,
              privacyMuteLink: _privacyMuteLink,
              lockScreen: _lockScreen,
              unlockService: _unlockService,
              remoteUnlock: _remoteUnlock,
              onRequestUnlockServiceToggle: _unlockService == null
                  ? null
                  : (bool enabled) => unawaited(_confirmUnlockService(_unlockService, enabled)),
              // 「通道」卡与工具栏那两枚图标读同一份 lane 状态、走同一个 _toggleLane：
              // 两处入口、一条实现（用户 2026-12-18：桌面与 Android 不许有两套行为）。
              media: _lanes,
              onToggleLane: _toggleLane,
              mediaEnabled: _sessionRunning,
              onOpenFileManager: _openFileManager,
            ),
          ),
        CameraWindow(
          controller: _camera,
          recording: _recording,
          onClose: _closeCameraWindow,
        ),
        if (_textErrorCode != null)
          Positioned(
            left: 0,
            right: 0,
            top: 0,
            child: Material(
              key: const Key('sessionTextErrorBanner'),
              color: theme.colorScheme.errorContainer,
              child: Padding(
                padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 10),
                child: Row(
                  children: <Widget>[
                    Icon(Icons.keyboard_alt_outlined, color: theme.colorScheme.onErrorContainer),
                    const SizedBox(width: 12),
                    Expanded(
                      child: Text(
                        '文本没有送达远端（错误码 ${_textErrorCode!}）。键鼠仍可用，可重试输入。',
                        style: TextStyle(color: theme.colorScheme.onErrorContainer),
                      ),
                    ),
                    TextButton(
                      key: const Key('sessionTextErrorDismiss'),
                      onPressed: () => setState(() => _textErrorCode = null),
                      child: const Text('知道了'),
                    ),
                  ],
                ),
              ),
            ),
          ),
      ],
    );
    // D3：F11 在页面任意焦点位置都切换全屏（捕获态由 KeyboardForwarder 先消费，
    // 面板/工具条持焦点时由这层兜住）；没有全屏能力时不绑，F11 照旧走远端。
    // 「更多」面板展开时 Esc 也要能关（焦点在面板文本框里时 KeyboardForwarder
    // 收不到 Esc，由这层兜住；面板收起时不绑，Esc 照旧走远端）。
    final Map<ShortcutActivator, VoidCallback> shortcuts =
        <ShortcutActivator, VoidCallback>{
      if (widget.fullscreen != null)
        const SingleActivator(LogicalKeyboardKey.f11): () {
          if (widget.visible) {
            unawaited(_toggleFullscreen());
          }
        },
      if (_panelVisible)
        const SingleActivator(LogicalKeyboardKey.escape): () {
          if (_panelVisible) {
            setState(() => _panelVisible = false);
          }
        },
    };
    final Widget focusable = Focus(
      focusNode: _pageFocus,
      skipTraversal: true,
      onKeyEvent: _onPageKey,
      child: stacked,
    );
    final Widget withShortcuts = shortcuts.isEmpty
        ? focusable
        : CallbackShortcuts(bindings: shortcuts, child: focusable);
    if (widget.embedded) {
      return KeyedSubtree(key: const Key('sessionShellPage'), child: withShortcuts);
    }
    return Scaffold(
      key: const Key('sessionShellPage'),
      appBar: AppBar(title: const Text('NYCDesk · 会话')),
      body: withShortcuts,
    );
  }

  // 实时状态优先：纹理在收到真实帧尺寸后会重建，重建后引擎纹理 id 会变，
  // 继续用 session.textureId 会让 Texture 挂在一个已注销的 id 上（黑屏）。
  int? get _textureId => live?.textureId ?? session.textureId;

  bool get _textureRegistered =>
      (live?.textureId != null && live!.textureId! > 0) || session.textureRegistered;

  int? get _remoteWidth => live?.remoteWidth ?? session.remoteWidth;

  int? get _remoteHeight => live?.remoteHeight ?? session.remoteHeight;

  /// 远端画面纹理的排障读数；null = 这个网关本来就不走 FFI 纹理（不显示问号）。
  String? _textureTip() {
    if (!widget.session.nativeBacked) {
      return null;
    }
    final int? id = _textureId;
    return id == null
        ? 'FFI 纹理未创建：远端画面还没有可用的纹理。'
        : 'FFI 纹理 #$id：远端画面经由 FFI 共享纹理呈现。';
  }
}

/// 全键盘转发：把物理键的按下/抬起转成协议 `session.input` 的 Key 事件。
///
/// 只在**捕获态**（用户点了画面）里启用：没有捕获就不转发任何按键，用户在本机别处
/// 打的东西一个字都不会送到远端。捕获的进出由会话页管（[SessionShellPage] 的
/// `_enterCapture/_exitCapture`），本 widget 只负责「开着就转发、关掉就补 up」。
///
/// 为什么不用 `KeyEvent.character`：
///   字符与物理键不是一一对应（'a'/'A' 同键、'!' 是 Shift+1、中文不对应任何键），
///   给字符等于「用主控端布局决定远端输入」。文本输入是另一条通道（`session.text`），
///   由输入法负责，不在本 widget 职责内。
///
/// 为什么不拦截系统快捷键：
///   Alt+F4、Ctrl+Alt+Del 这类组合属于**本机操作系统**的安全/生命周期操作，
///   转发到远端没有意义（远端收不到 Ctrl+Alt+Del，也不需要），拦截则会让用户
///   连本地窗口都关不掉。这里只转发、不消费（返回 `ignored`），让 Flutter 与
///   系统照常处理。副作用是远端也会收到这些键——这是可接受的：
///   本地行为不受影响，而远端若恰好也响应（如 Alt+F4 关窗口）反而符合直觉。
class KeyboardForwarder extends StatefulWidget {
  const KeyboardForwarder({
    super.key,
    required this.enabled,
    required this.child,
    this.onInput,
    this.modifiers,
    this.onEscape,
    this.onToggleFullscreen,
    this.takeFocus = true,
    this.imeComposing,
    this.onTextEditingKey,
  });

  final bool enabled;
  final Widget child;
  final int Function(DesktopInputEvent)? onInput;

  /// 两条通道共用的修饰键状态；null 时本 widget 自建（单独测试用）。
  final SharedModifierState? modifiers;

  /// Esc 的第一处消费者（鼠标锁定用它退出锁定）。返回 true = 已消费，
  /// 这一条 Esc 不再转发给远端；false/null = 照常转发。
  final bool Function()? onEscape;

  /// D3：F11 本地全屏切换；非 null 时 F11 被本地消费，不再转发给远端。
  final VoidCallback? onToggleFullscreen;

  /// 是否由本 widget 的焦点节点**占住**焦点（autofocus + 重连重取）。
  ///
  /// 文本通道打开时必须是 false：输入法落点（`ImeTextForwarder` 的 1×1 TextField）
  /// 才是焦点持有者，它在本 widget 的子树里，按键从它冒泡上来照样能转发。
  /// 两个节点同时抢焦点时，IME 组合会被抢断——这正是本参数存在的唯一理由。
  final bool takeFocus;

  /// 本地输入法是否正在组合；true 时除抬起以外的按键一律不转发。
  ///
  /// 组合期间键盘归输入法（拼音串、候选选择全靠它），转发出去远端就会先收到
  /// 一串 `nihao`。抬起放行是为了不让远端卡键：组合前按下的键，组合后松开时
  /// 那一条 KeyUp 仍要送到。
  final ValueListenable<bool>? imeComposing;

  /// 一条「本地文本框也会跟着变」的按键被转发了（物理按键在 Windows 上会同时
  /// 产生扫描码与 `WM_CHAR`）。带上扫描码：文本通道据此把「这份副本是哪个键的」告诉
  /// 被控端，由它按实际注入过的键去重（见 [ImeTextForwarder.takePhysicalKeyMark]）。
  final void Function(int scanCode)? onTextEditingKey;

  @override
  State<KeyboardForwarder> createState() => KeyboardForwarderState();
}

class KeyboardForwarderState extends State<KeyboardForwarder>
    with WidgetsBindingObserver {
  final FocusNode _focusNode = FocusNode(debugLabel: 'nycdesk-keyboard');

  /// 按住中的扫描码 → 丢弃标记。
  ///
  /// 为什么要跟踪：按住一个键会持续产生按下事件，重复的补发由 [KeyRepeat] 负责（R-05），
  /// 但无论如何，重复期间的抬起都必须能正常配对——否则用户按住久一点，松手时会被
  /// 误判成「没按下过」而吞掉 KeyUp，远端就卡键了。
  final Set<int> _held = <int>{};

  /// 长按重复的本地补发（R-05）；抬起/断开/失焦时停掉。
  late final KeyRepeat _repeat = KeyRepeat(onRepeat: _onRepeat);

  late SharedModifierState _modifiers;

  @override
  void initState() {
    super.initState();
    _modifiers = widget.modifiers ?? SharedModifierState();
    // R-04：Alt+Tab 切走时收不到 KeyUp，必须靠焦点/生命周期变化自己补。
    _focusNode.addListener(_onFocusChanged);
    WidgetsBinding.instance.addObserver(this);
  }

  @override
  void didUpdateWidget(KeyboardForwarder oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (widget.modifiers != null && widget.modifiers != _modifiers) {
      _modifiers = widget.modifiers!;
    }
    // 会话断开/退出捕获时把本地按住的键抬起——与 ReleaseAll 同一套「断开即全释放」纪律。
    if (oldWidget.enabled && !widget.enabled) {
      _releaseHeld();
    }
    // R-06：autofocus 只在首次挂载生效，连接由 false→true 时必须显式重取焦点，
    // 否则用户不点一下页面就永远打不了字（键盘事件全被丢掉）。
    if (!oldWidget.enabled && widget.enabled && widget.takeFocus) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted && widget.enabled) {
          _focusNode.requestFocus();
        }
      });
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    // 切到后台/失活时窗口不再收键盘事件；不补 up 的话远端会一直按着那个键。
    if (state != AppLifecycleState.resumed) {
      _releaseHeld();
    }
  }

  void _onFocusChanged() {
    if (!_focusNode.hasFocus) {
      _releaseHeld();
    }
  }

  /// 会话页把键盘归属钉回来用的入口（画面上每一次按下都调，见会话页 `_enterCapture`）。
  ///
  /// 同步 requestFocus：调用点已在事件回调或帧末、节点已挂树。再排一层帧末回调
  /// 会让收回多等一帧——远端画面静止时帧 ticker 最长 1 秒，那一段就是丢键窗口。
  void claimFocus() {
    _focusNode.requestFocus();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _focusNode.removeListener(_onFocusChanged);
    // 页面销毁时若有按住的键，本地必须抬起，否则远端保持按下状态（卡键）。
    // 这里直接发 up，不依赖 dispose 期间 setState（那会抛异常）。
    _releaseHeld();
    _focusNode.dispose();
    super.dispose();
  }

  /// 把本地按住的键全部抬起并清空状态（断开/失焦/生命周期/销毁共用一条路径）。
  ///
  /// 为什么不逐处复制：R-04 之后有四个触发点，复制四份迟早漏掉一处，
  /// 而漏掉的那一处就是「远端卡键」。
  void _releaseHeld() {
    _repeat.clear();
    if (_held.isEmpty) {
      return;
    }
    final int Function(DesktopInputEvent)? emit = widget.onInput;
    if (emit != null) {
      for (final int scanCode in _held) {
        final int bit = modifierBitFor(scanCode);
        if (bit != 0) {
          _modifiers.release(scanCode);
        }
        // R-03：另一条通道仍持有同一个修饰键时，原始 up 不能发——宿主会真的松开
        // 系统层按键，而它自己的 held 标志仍是「按着」，下一次 Ctrl+A 就失效。
        if (bit != 0 && _modifiers.isHeld(scanCode)) {
          continue;
        }
        emit(
          DesktopInputEvent(
            kind: desktopInputKey,
            scanCode: scanCode,
            down: false,
            modifiers: _modifiers.mask,
          ),
        );
      }
    }
    _held.clear();
  }

  KeyEventResult _onKey(FocusNode node, KeyEvent event) {
    // Esc 优先给页面消费（锁定态退出）：放在 enabled 判断之前，是因为「能退出锁定」
    // 比「能不能转发按键」重要 —— 锁定态下这是唯一的本地出口。
    if (event is KeyDownEvent &&
        event.logicalKey == LogicalKeyboardKey.escape &&
        (widget.onEscape?.call() ?? false)) {
      return KeyEventResult.handled;
    }
    // D3：F11 是本地全屏键，按下/抬起都消费掉，不能顺手发给远端。
    if ((event is KeyDownEvent || event is KeyUpEvent) &&
        event.logicalKey == LogicalKeyboardKey.f11 &&
        widget.onToggleFullscreen != null) {
      if (event is KeyDownEvent) {
        widget.onToggleFullscreen!();
      }
      return KeyEventResult.handled;
    }
    if (!widget.enabled || widget.onInput == null) {
      return KeyEventResult.ignored;
    }
    // 只处理按下、抬起与自动重复；其余事件（字符事件等）直接透传。
    if (event is! KeyDownEvent &&
        event is! KeyUpEvent &&
        event is! KeyRepeatEvent) {
      return KeyEventResult.ignored;
    }

    // 本地输入法组合中：键盘归输入法，按键一条都不往远端发（R-07）。
    // 抬起例外——组合前按下的键总得能松开，否则远端卡键。
    if (event is! KeyUpEvent && (widget.imeComposing?.value ?? false)) {
      return KeyEventResult.ignored;
    }

    final int? scanCode = scanCodeFor(event.physicalKey);
    if (scanCode == null) {
      // 未收录的键不猜（猜错会往远端注入一个无关的键，比不响应更糟）。
      return KeyEventResult.ignored;
    }

    final bool isDown = event is KeyDownEvent;
    final int modifierBit = modifierBitFor(scanCode);
    // R-05：系统报的重复（KeyRepeatEvent）一律不转——重复由 [KeyRepeat] 在本地按固定
    // 节奏补发，转发系统重复会让远端同时看到两套节奏（而系统到底给不给重复，取决于驱动）。
    if (event is KeyRepeatEvent) {
      return KeyEventResult.ignored;
    }
    if (isDown) {
      if (!_held.add(scanCode)) {
        // 同一键已在按住集合里：重复的按下变体，本地补发已经在跑，不重复转发。
        return KeyEventResult.ignored;
      }
      if (modifierBit != 0) {
        _modifiers.hold(scanCode);
      } else {
        // 修饰键的重复没有意义（按住 Ctrl 不需要连发），只给普通键排重复。
        _repeat.start(scanCode);
      }
    } else {
      // 抬起时即使不在集合里也要转发：可能是「按下发生在 enabled 之前」
      // 或集合被清理过。多一个 up 是无害的（远端对无 down 的 up 会忽略），
      // 少一个 up 才是卡键。宁可多发。
      if (_held.remove(scanCode) && modifierBit != 0) {
        _modifiers.release(scanCode);
      }
      _repeat.stop(scanCode);
      // R-03：另一条通道仍持有这个修饰键时，把原始 up 留给最后一个持有者。
      // 宿主收到修饰键 up 会按原始事件同步自己的 held 标志，但系统层的释放已经发生；
      // 提前释放会让远端后续 Ctrl+A 失效（held 仍为 true，不再重新按下）。
      if (modifierBit != 0 && _modifiers.isHeld(scanCode)) {
        return KeyEventResult.ignored;
      }
    }

    widget.onInput!(
      DesktopInputEvent(
        kind: desktopInputKey,
        scanCode: scanCode,
        down: isDown,
        // 掩码取两条通道合并后的状态：远端按它同步真实修饰键，声明必须等于事实。
        modifiers: _modifiers.mask,
      ),
    );
    if (isDown && _changesLocalText(event)) {
      // 这一条键在本地落点文本框里也会留下痕迹（WM_CHAR/退格），文本通道必须
      // 知道，否则同一个字符/同一次删除会在远端发生两次。
      widget.onTextEditingKey?.call(scanCode);
    }
    // 始终返回 ignored：键已经转发，但不阻止 Flutter/系统继续处理。
    // 理由见类注释「为什么不拦截系统快捷键」。
    return KeyEventResult.ignored;
  }

  /// 这条按下会不会让本地的 IME 落点文本框也变（Windows 的 `WM_CHAR` / 编辑动作）。
  ///
  /// 只列**确定**会改文本的键：可打印字符、退格、删除、回车、Tab。方向键与功能键
  /// 不改文本，把它们算进来只会让标记空转，进而误伤紧接着的一次真正的上屏。
  static bool _changesLocalText(KeyEvent event) {
    final LogicalKeyboardKey key = event.logicalKey;
    if (key == LogicalKeyboardKey.backspace ||
        key == LogicalKeyboardKey.delete ||
        key == LogicalKeyboardKey.enter ||
        key == LogicalKeyboardKey.numpadEnter ||
        key == LogicalKeyboardKey.tab) {
      return true;
    }
    final String? character = event.character;
    if (character == null || character.isEmpty) {
      return false;
    }
    final int unit = character.codeUnitAt(0);
    return unit >= 0x20 && unit != 0x7f;
  }

  /// [KeyRepeat] 到点时补发一条按下（R-05）。
  ///
  /// 只在键仍按着、转发仍开着时补发：定时器可能在抬起/断开的同一帧里排队，
  /// 多补一条按下的后果是远端多按一次，宁可少补。
  void _onRepeat(int scanCode) {
    if (!mounted || !widget.enabled || !_held.contains(scanCode)) {
      _repeat.stop(scanCode);
      return;
    }
    final int Function(DesktopInputEvent)? emit = widget.onInput;
    if (emit == null) {
      return;
    }
    emit(
      DesktopInputEvent(
        kind: desktopInputKey,
        scanCode: scanCode,
        down: true,
        modifiers: _modifiers.mask,
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    return Focus(
      focusNode: _focusNode,
      autofocus: widget.takeFocus && widget.enabled,
      onKeyEvent: _onKey,
      child: widget.child,
    );
  }
}

/// 视频区：远端画面 + **画面上直接点击定位** + 缩放档位。
///
/// 三件事强耦合，必须同一个 widget 里做（清单 C1：坐标换算与缩放禁止分批）：
///   1. Z1 宽高比保持：按远端真实分辨率 letterbox，画面永不拉伸变形；
///   2. Z2 坐标修正：点击落点按**内容矩形**归一化，黑边与滚动偏移自动排除；
///   3. Z3/Z4 缩放档位与锚点缩放：档位给基准比例，Ctrl+滚轮在它之上乘系数。
///
/// 为什么把鼠标操作搬到画面上（原来是一个独立的 160px 贴图坑）：
///   独立坑里点的位置和画面里光标出现的位置毫无几何关系，用户要「猜」——
///   目视画面、低头找坑、点下去、再抬头看光标跳哪去了。画面上直接点则所见即所得，
///   也让 letterbox 的坐标修正有了真实意义（原来那套归一化对不上任何东西）。
///   画面之外没有第二块输入区：用户在画面上点什么，远端就在哪儿响应。
/// 工具条上的一个图标按钮：图标尺寸、密度、最小点击区**所有**工具条按钮共用一份
/// （dock 自带的文件/两路/画面控制，与页面搬进来的声音/输入法/断开，同一份规格）。
Widget _toolbarIcon({
  required Key key,
  required String tooltip,
  required IconData icon,
  required Color color,
  required VoidCallback? onPressed,
}) {
  return IconButton(
    key: key,
    onPressed: onPressed,
    tooltip: tooltip,
    iconSize: 16,
    visualDensity: VisualDensity.compact,
    padding: EdgeInsets.zero,
    constraints: const BoxConstraints(minWidth: 28, minHeight: 28),
    icon: Icon(icon, color: color),
  );
}

class SessionVideoDock extends StatefulWidget {
  const SessionVideoDock({
    super.key,
    this.media,
    this.sessionConnected = false,
    this.onLanePressed,
    required this.textureId,
    required this.textureRegistered,
    this.remoteWidth,
    this.remoteHeight,
    this.frameError,
    this.onInput,
    this.onCaptureRequest,
    this.captureOverlay,
    this.mouseLockEnabled = false,
    this.mouseLocked = false,
    this.remoteCursorBaked = false,
    this.onToggleMouseLock,
    this.onSurfaceRect,
    this.cpuFrames,
    this.cursorSource,
    this.onOpenFileManager,
    // D2（NYCD-433 批 1）：页面级会话动作（听麦克风/静音外放/输入法）与「断开」
    // 主入口。能力长在页面上（控制器与回调都是页面的），入口长在工具条上——
    // 工具条只负责把它们排进一行，不拥有其中任何一个状态。
    this.toolbarActions = const <Widget>[],
    this.toolbarTrailing,
    this.dropOverlay,
  });

  /// 四路开关的唯一状态源（COL-254）。null = 没有 lane（旧测试/预览）：
  /// 不画那四个按钮，画面与输入按"已打开"处理。
  final MediaLanes? media;

  /// 会话连接是否仍在（按钮灰/亮只看它 + lane 状态，不看别的布尔）。
  final bool sessionConnected;

  /// 点四路开关之一；页面负责真正打开/关闭对应的东西。
  final ValueChanged<MediaLane>? onLanePressed;

  final int? textureId;
  final bool textureRegistered;

  /// 帧级失败原因（DLL 的 FRAME_FAILED）；非 null 时画面上直接给原因，而不是留一块黑。
  final String? frameError;

  /// 远端画面实际分辨率（来自 FRAME_READY）；未知时为 null，比例与 1:1 退回 720p 估。
  final int? remoteWidth;
  final int? remoteHeight;

  /// 画面上的输入回调；null 时画面只读（预览/未连接），缩放只在档位之间切。
  final int Function(DesktopInputEvent)? onInput;

  /// 用户在画面上按下时的回调：这是键盘捕获的入口（见会话页的 `_enterCapture`）。
  final VoidCallback? onCaptureRequest;

  /// 盖在画面底部的提示（捕获态/非捕获态各一条，见会话页的 `_buildCaptureBadge`）。
  ///
  /// 由页面给，是为了让「键盘归谁」这句话只有一处措辞；本 widget 只管把它放到
  /// 画面底部并且**不吃点击**（IgnorePointer）。
  final Widget? captureOverlay;

  /// 是否显示「锁定鼠标」入口（有原生夹取通道 + 会话可交互时才显示）。
  final bool mouseLockEnabled;

  /// 当前是否处于锁定态：锁定态停止发绝对位移。
  final bool mouseLocked;

  /// 被控端采集是否把光标画进了帧（schema_rev 7）。只有 true 才允许隐藏本地光标：
  /// 藏了而画面里没有光标，用户一个光标都看不见（M4 的安全前提）。
  final bool remoteCursorBaked;

  final VoidCallback? onToggleMouseLock;

  /// 打开文件管理窗口（页面提供；null = 测试里没接线，按钮不可点）。
  final VoidCallback? onOpenFileManager;

  /// 页面提供的工具条动作（听麦克风 / 静音外放 / 输入法）。页面自己包好
  /// ListenableBuilder：动作状态变化时刷新的是入口自己的那一格。
  final List<Widget> toolbarActions;

  /// 工具条最右端的常驻项：「断开连接」主入口。收起工具条时它保留（唯一停止
  /// 入口不跟着让位）。
  final Widget? toolbarTrailing;

  /// D6：断线/重连/失败的居中卡片。放在工具条**下面**（先画），工具条仍可点
  /// （「更多」打开连接详情、断开连接都还要够得着）。
  final Widget? dropOverlay;

  /// 画面内容矩形的**客户端物理像素**矩形（原点 = 窗口内容区左上角）。
  ///
  /// 为什么由本 widget 上报而不是页面自己算：矩形依赖 letterbox 档位、缩放系数与
  /// 滚动偏移三层几何，只有这里同时知道三者；页面只用它去夹取光标。
  final ValueChanged<Rect>? onSurfaceRect;

  /// CPU 上屏帧（Linux）。null = 没有这条通道，画面按纹理/占位显示（Windows 默认）。
  final ValueListenable<ui.Image?>? cpuFrames;

  /// 光标通道的只读来源（schema_rev 26）。null = 没有这条通道（测试 / 老 DLL）：
  /// 叠加层整段不出现，指针仍只来自画面像素，行为与改前逐字节相同。
  ///
  /// 为什么由**画面**持有轮询而不是页面：落点要用这份 build 算出的 letterbox 几何，
  /// 只有这里同时有档位、系数与锚点；放在页面上就得再算一遍几何（两个真相）。
  final CursorSource? cursorSource;

  @override
  State<SessionVideoDock> createState() => _SessionVideoDockState();
}

/// 画面的视图状态：档位 + 用户缩放系数 + 视口锚点。三者只有一条比例链：
///
///   * 档位 = 基准比例（适应 = contain / 1:1 = 一物理像素 / 铺满 = cover）；
///   * 系数 = 用户放大倍数（Ctrl+滚轮，0.5–4），乘在基准上；
///   * 锚点 = 视口中心对应的画面比例（0..1，默认正中），内容溢出时才有意义。
///
/// 切档与收到新分辨率都**保留**系数与锚点：系数是「我要看多细」，档位是「以什么
/// 为基准」，换基准就丢掉放大倍数等于让 Ctrl+滚轮白按；分辨率变化时保住锚点，
/// 用户看到的是同一块区域而不是被拽回左上角。回原始视角有一条显式重置。
///
/// 为什么放 State 而不是参数：与修饰键状态同理（R-01）——任何一次重建
/// （会话摘要刷新、父级 setState、窗口变化）都不能把用户刚调好的视角抹掉。
class _SessionVideoDockState extends State<SessionVideoDock> {
  /// 画面是否挂载：只看「远程桌面」lane。关掉时输入层、光标轮询、缩放控件一起停。
  bool get _desktopOn => widget.media?.statusOf(MediaLane.desktop).isOn ?? true;

  SessionZoomMode _mode = SessionZoomMode.fit;
  double _zoom = kSessionZoomDefault;
  Offset _viewAnchor = kSessionDefaultViewAnchor;

  /// 工具条收起态（D2）：收起后只剩「断开 + 展开」两个常驻项。
  /// 不落盘——会话是临时现场，收起是一次性的让位，不是偏好设置。
  bool _toolbarCollapsed = false;

  /// 背板的 RenderObject 锚点（`Key('sessionVideoBox')` 被既有测试用着，不能占）。
  final GlobalKey _videoBoxKey = GlobalKey();

  /// 上一次上报的物理像素矩形：只在真的变了才回调，避免每帧一次 setState 链。
  Rect? _reportedSurfaceRect;

  @override
  void initState() {
    super.initState();
    _startCursorPolling();
  }

  @override
  void dispose() {
    _stopCursorPolling();
    _cursorSprite?.dispose();
    _cursorSprite = null;
    super.dispose();
  }

  /// 布局完成后把画面内容矩形的物理像素坐标算出来上报（锁定时光标夹在这里）。
  ///
  /// 为什么必须等 post-frame：build 期间 `findRenderObject()` 的尺寸/位置还是上一帧的，
  /// 拿它算夹取矩形会把光标锁在窗口挪动之前的位置上。
  void _reportSurfaceRect(SessionViewGeometry geometry) {
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted) {
        return;
      }
      final RenderObject? render = _videoBoxKey.currentContext?.findRenderObject();
      if (render is! RenderBox || !render.hasSize) {
        return;
      }
      // Flutter 的全局坐标是逻辑像素；夹取要物理像素（runner 只做 ClientToScreen）。
      final double dpr = View.of(context).devicePixelRatio;
      final Offset origin =
          render.localToGlobal(Offset.zero) + geometry.contentRect.topLeft;
      final Rect physical = Rect.fromLTWH(
        origin.dx * dpr,
        origin.dy * dpr,
        geometry.contentRect.width * dpr,
        geometry.contentRect.height * dpr,
      );
      if (physical == _reportedSurfaceRect) {
        return;
      }
      _reportedSurfaceRect = physical;
      widget.onSurfaceRect?.call(physical);
    });
  }

  void _setMode(SessionZoomMode mode) {
    if (_mode == mode) {
      return;
    }
    setState(() => _mode = mode);
  }

  /// Ctrl+滚轮缩放：锚点由纯几何算出，这里只提交新状态。
  void _zoomAt(SessionViewGeometry geometry, Offset at, double nextZoom) {
    final double zoom = nextZoom.clamp(kSessionZoomMin, kSessionZoomMax).toDouble();
    final Offset anchor = geometry
        .withView(zoomFactor: _zoom, viewAnchor: _viewAnchor)
        .anchorForZoom(at: at, nextZoomFactor: zoom);
    if (zoom == _zoom && anchor == _viewAnchor) {
      return;
    }
    setState(() {
      _zoom = zoom;
      _viewAnchor = anchor;
    });
  }

  void _panBy(SessionViewGeometry geometry, Offset delta) {
    final Offset anchor = geometry
        .withView(zoomFactor: _zoom, viewAnchor: _viewAnchor)
        .anchorAfterPan(delta);
    if (anchor == _viewAnchor) {
      return;
    }
    setState(() => _viewAnchor = anchor);
  }

  void _resetView() {
    if (_zoom == kSessionZoomDefault && _viewAnchor == kSessionDefaultViewAnchor) {
      return;
    }
    setState(() {
      _zoom = kSessionZoomDefault;
      _viewAnchor = kSessionDefaultViewAnchor;
    });
  }

  /// 光标轮询定时器（60 Hz）。null = 本页没有光标来源（测试 / 老 DLL）。
  Timer? _cursorTimer;

  /// 当前要画的光标位图（按 shape_id 缓存；形状真的变了才重建）。
  CursorSprite? _cursorSprite;
  int _cursorSpriteShapeId = 0;

  /// 当前这一拍的光标落点（null = 不画）。
  Rect? _cursorRect;

  /// 上一次读到的 revision：没变就不 setState（60 Hz 下每拍都重建是白烧 CPU）。
  int _cursorRevision = -1;

  /// 位图是异步解出来的；这一代用来丢弃「形状已经又变了」的旧结果。
  int _cursorDecodeGeneration = 0;

  /// 最近一次 build 算出的几何：落点必须在 build 之外重算，而用的必须是**同一份**
  /// 几何（另算一份就等于把落点判据复制成两份，迟早不一致）。
  SessionViewGeometry? _lastGeometry;

  void _startCursorPolling() {
    if (widget.cursorSource == null || _cursorTimer != null) {
      return;
    }
    _cursorTimer = Timer.periodic(const Duration(milliseconds: 16), (_) => _pollCursor());
  }

  void _stopCursorPolling() {
    _cursorTimer?.cancel();
    _cursorTimer = null;
  }

  /// 一拍：读快照 → 形状变了就异步取位图 → 算落点 → 变了才重绘。
  void _pollCursor() {
    final CursorSource? source = widget.cursorSource;
    if (source == null || !mounted || !_desktopOn) {
      return;
    }
    final CursorSnapshot? snapshot = source.cursorSnapshot;
    if (snapshot == null || !snapshot.drawable) {
      // 这一拍不画（指针隐藏 / 形状没到 / 被控端还烘焙着）：清掉落点。
      if (_cursorRect != null) {
        setState(() => _cursorRect = null);
      }
      return;
    }
    if (snapshot.shapeId != _cursorSpriteShapeId) {
      _fetchCursorSprite(source, snapshot);
    }
    final Rect? next = _computeCursorRect(snapshot);
    final bool changed = next != _cursorRect || snapshot.revision != _cursorRevision;
    if (changed) {
      setState(() {
        _cursorRect = next;
        _cursorRevision = snapshot.revision;
      });
    }
  }

  void _fetchCursorSprite(CursorSource source, CursorSnapshot snapshot) {
    final int generation = ++_cursorDecodeGeneration;
    final Uint8List? pixels = source.cursorPixels(snapshot.width * snapshot.height * 4);
    if (pixels == null) {
      return;
    }
    _cursorSpriteShapeId = snapshot.shapeId;
    unawaited(CursorSprite.decode(
      shapeId: snapshot.shapeId,
      width: snapshot.width,
      height: snapshot.height,
      hotspotX: snapshot.hotspotX,
      hotspotY: snapshot.hotspotY,
      bgra: pixels,
    ).then((CursorSprite? sprite) {
      if (!mounted || generation != _cursorDecodeGeneration) {
        sprite?.dispose();
        return;
      }
      setState(() {
        _cursorSprite?.dispose();
        _cursorSprite = sprite;
      });
    }));
  }

  /// 光标落点：与 Android 的 `CursorChannel.placement()` 同一套判据（见 [cursorPlacement]）。
  ///
  /// 用的是 build 里那份几何，算出来就是**背板坐标**（叠加层铺满同一个 Stack），
  /// 所以不需要再减偏移。
  Rect? _computeCursorRect(CursorSnapshot snapshot) {
    final SessionViewGeometry? geometry = _lastGeometry;
    if (geometry == null) {
      return null;
    }
    return cursorPlacement(
      snapshot: snapshot,
      fit: geometry.fit,
      remoteSize: geometry.remoteSize,
    );
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final Size remote = effectiveRemoteSize(
      width: widget.remoteWidth,
      height: widget.remoteHeight,
    );
    final double dpr = MediaQuery.devicePixelRatioOf(context);
    return LayoutBuilder(
      builder: (BuildContext context, BoxConstraints constraints) {
        final double available =
            constraints.maxWidth.isFinite ? constraints.maxWidth : 960;
        final double maxHeight =
            constraints.maxHeight.isFinite ? constraints.maxHeight : 480;
        // 舞台背板（NYCD-433 批 1）：背板就是**整个视口**——不再按画面比例或
        // 480 上限收缩（那个上限是滚动卡片列时代的："页面还要放统计卡"；卡退役
        // 后它只会把画面越缩越小）。比例不符的部分由 fit 档位的黑边表达，黑边
        // 本来就画在这块背板上。
        // 尺寸**不随档位变**：切档只改内容多大，背板尺寸不动，整页不会跟着跳。
        final SessionViewGeometry geometry = SessionViewGeometry.compute(
          viewport: Size(available, maxHeight),
          remoteSize: remote,
          mode: _mode,
          zoomFactor: _zoom,
          viewAnchor: _viewAnchor,
          devicePixelRatio: dpr,
        );
        _lastGeometry = geometry;
        final int Function(DesktopInputEvent)? emit = widget.onInput;
        final bool desktopOn = _desktopOn;
        // 矩形上报只看锁定能力（443 medium 5）：锁定是输入侧能力，关画面后 ClipCursor
        // 仍要跟着窗口走 —— 不上报的话窗口挪动后光标被夹在旧矩形里。几何的缺省
        // 回退（kDefaultRemoteSize）保证没有画面时这里也有一个合理矩形。
        if (widget.mouseLockEnabled) {
          _reportSurfaceRect(geometry);
        }
        return SizedBox(
          key: const Key('sessionVideoBox'),
          width: available,
          height: maxHeight,
          child: DecoratedBox(
            key: _videoBoxKey,
            // 黑背板：letterbox 的黑边是**看得见的黑**，不是页面底色。
            // 也让「点在黑边上」有个明确的落点（会被夹到画面边缘）。
            decoration: const BoxDecoration(color: Colors.black),
            child: ClipRect(
              child: Stack(
                fit: StackFit.expand,
                children: <Widget>[
                  // COL-254：画面只在「远程桌面」lane 开着时挂载。连接本身只建立
                  // 会话，不碰任何一路媒体——用户点哪一路才开哪一路。
                  if (!desktopOn)
                    Positioned.fill(child: _buildDesktopOff())
                  else ...[
                    // 内容矩形可以溢出背板（1:1、铺满、放大后），由 ClipRRect 裁掉。
                    Positioned.fromRect(
                      rect: geometry.contentRect,
                      child: _buildVideo(theme),
                    ),
                    // 本地合成光标（schema_rev 26）：压在画面上、输入层之下，不吃触摸。
                    // 落点用的是与点击同一套几何，所以指针不会偏。
                    if (_cursorRect != null && _cursorSprite != null)
                      Positioned.fill(
                        child: RemoteCursorLayer(
                          sprite: _cursorSprite,
                          rect: _cursorRect!,
                        ),
                      ),
                    if (widget.textureId != null) _buildTextureBadge(),
                  ],
                  // 输入层**常驻**（NYCD-433 任务 B）：画面关着也照挂——「不开画面
                  // 也能控制」就是在这块黑背板上盲控；原来它只在画面开着时挂载，
                  // lane 一关焦点子树跟着没，键盘转发当场断（负对照用例抓到的
                  // 真缺陷）。层盖住**整个背板**（含黑边）：黑边上的点击夹到画面
                  // 边缘；缩放/平移手势也从这里进。
                  if (emit != null)
                    Positioned.fill(
                      child: _RemoteSurfaceInput(
                        key: const Key('sessionVideoSurface'),
                        onCaptureRequest: widget.onCaptureRequest,
                        fit: geometry.fit,
                        zoom: geometry.zoomFactor,
                        canPan: geometry.overflows,
                        locked: widget.mouseLocked,
                        // 关画面时本地光标必须可见（443 R3 medium 2）：画面没了，
                        // 「远端把光标烘进了画面」的前提也不成立 —— 再藏本地光标，
                        // 盲控时屏幕上一个光标都没有。
                        hideCursor:
                            widget.mouseLocked &&
                            widget.remoteCursorBaked &&
                            desktopOn,
                        onInput: emit,
                        onZoom:
                            (Offset at, double nextZoom) =>
                                _zoomAt(geometry, at, nextZoom),
                        onPan: (Offset delta) => _panBy(geometry, delta),
                      ),
                    ),
                  if (widget.captureOverlay != null)
                    Positioned(
                      left: 8,
                      right: 8,
                      bottom: 8,
                      child: IgnorePointer(
                        child: Align(
                          alignment: Alignment.bottomLeft,
                          child: widget.captureOverlay,
                        ),
                      ),
                    ),
                  if (widget.frameError != null && desktopOn)
                    _buildFrameError(theme),
                  if (widget.dropOverlay != null) widget.dropOverlay!,
                  _buildToolbar(
                    theme,
                    geometry,
                    available,
                    showViewControls: desktopOn,
                  ),
                ],
              ),
            ),
          ),
        );
      },
    );
  }

  /// 工具条：文件 / 两路开关 / 会话动作（听麦克风、静音外放、输入法）/ 三档 +
  /// 当前缩放 + 平移提示 + 重置 + 断开。常驻画面底部中央（D2）。
  ///
  /// 外面套一个 opaque 的 GestureDetector：工具条是本地控件，落在它上面的按下
  /// 不能同时点到远端（否则点「1:1」会顺手在远端那个位置点一下）。
  ///
  /// [showViewControls] = 远程桌面 lane 开着：没有画面时缩放/平移没意义；锁定按钮
  /// 与锁定提示**不在此列**（443 medium 5）—— 关画面后它们必须还在，否则锁定中
  /// 关画面就没有可见解锁入口。
  Widget _buildToolbar(
    ThemeData theme,
    SessionViewGeometry geometry,
    double boxWidth, {
    required bool showViewControls,
  }) {
    return Positioned(
      left: 0,
      right: 0,
      bottom: 12,
      child: Center(
        child: GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: () {},
          child: ConstrainedBox(
            key: const Key('sessionToolbar'),
            constraints: BoxConstraints(maxWidth: math.max(0, boxWidth - 16)),
            child: DecoratedBox(
              decoration: BoxDecoration(
                color: Colors.black.withValues(alpha: 0.6),
                borderRadius: BorderRadius.circular(8),
              ),
              child: Padding(
                padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 2),
                // 工具条保持键盘可达（断开要能 Tab 到；439 评审 3）。护栏用例
                //（NYCD-434 medium 1）在工具条落位底部中央后，不摘焦点可达
                // 也照常绿——Tab 的第一站不在工具条上，无需 FocusTraversalGroup。
                child: Wrap(
                    alignment: WrapAlignment.center,
                    crossAxisAlignment: WrapCrossAlignment.center,
                    spacing: 4,
                    runSpacing: 2,
                    children: <Widget>[
                      if (_toolbarCollapsed)
                        ...<Widget>[
                          // 收起 = 不常用的画面控制让位；唯一停止入口与展开把手留下。
                          if (widget.toolbarTrailing != null)
                            widget.toolbarTrailing!,
                          _toolbarIcon(
                            key: const Key('sessionToolbarHandle'),
                            tooltip: '展开工具条',
                            icon: Icons.expand_less,
                            color: Colors.white70,
                            onPressed:
                                () => setState(() => _toolbarCollapsed = false),
                          ),
                        ]
                      else ...<Widget>[
                        // 文件管理在两路开关之前：它是「搬文件」这一个独立动作，
                        // 不属于画面 lane，也不该因为某一路没开就藏起来。
                        _toolbarIcon(
                          key: const Key('sessionFileManager'),
                          tooltip: '文件管理：本机与被控端互传文件（独立窗口）',
                          icon: Icons.folder_open,
                          color:
                              widget.sessionConnected
                                  ? theme.colorScheme.primary
                                  : Colors.white38,
                          onPressed:
                              widget.sessionConnected
                                  ? widget.onOpenFileManager
                                  : null,
                        ),
                        // 两路开关按用户给的顺序排：摄像头 / 远程桌面。每一路只表达
                        // 一件事；灰/亮只看 lane 状态（见 [_buildLaneButton]）。
                        // 声音与静音不是 lane：它们的真入口随 D2 搬进了本工具条
                        // （见 toolbarActions），面板只留读数。
                        if (widget.media != null)
                          for (final MediaLane lane in const <MediaLane>[
                            MediaLane.camera,
                            MediaLane.desktop,
                          ])
                            _buildLaneButton(theme, lane),
                        // 页面搬进来的会话动作：听麦克风 / 静音外放 / 输入法（D2）。
                        ...widget.toolbarActions,
                      if (showViewControls) ...<Widget>[
                        // 目标屏选择在浮动控制面板里（与连接详情、键盘输入放在一起）：
                        // 它属于"这次会话连的是哪块屏"，不属于"画面怎么缩放/平移"。
                        for (final SessionZoomMode mode in SessionZoomMode.values)
                          _buildModeButton(theme, mode),
                        Text(
                          '${(_zoom * 100).round()}%',
                          key: const Key('sessionZoomPercent'),
                          style: const TextStyle(
                            color: Colors.white,
                            fontSize: 12,
                          ),
                        ),
                        if (geometry.overflows)
                          const Text(
                            '中键拖动平移',
                            key: Key('sessionViewPanHint'),
                            style: TextStyle(color: Colors.white70, fontSize: 12),
                          ),
                        _toolbarIcon(
                          key: const Key('sessionZoomReset'),
                          tooltip: '重置缩放与位置',
                          icon: Icons.filter_center_focus,
                          color: Colors.white70,
                          onPressed: _resetView,
                        ),
                        ],
                        // 锁定入口与其提示在 showViewControls 之外（443 medium 5）：
                        // 锁定是输入侧能力，关画面后按钮必须可见可点 —— 藏进画面分支的话，
                        // 锁定中关画面 = 唯一解锁入口消失，Esc 又够不着（焦点在工具条）。
                        if (widget.mouseLockEnabled &&
                            widget.mouseLocked &&
                            !widget.remoteCursorBaked)
                          const Text(
                            '被控端未把光标画入画面：本地光标保持可见',
                            key: Key('sessionMouseLockNoCursor'),
                            style: TextStyle(color: Colors.white70, fontSize: 12),
                          ),
                        if (widget.mouseLockEnabled)
                          _toolbarIcon(
                            key: const Key('sessionMouseLock'),
                            tooltip:
                                widget.mouseLocked
                                    ? '退出鼠标锁定（Esc）'
                                    : '锁定鼠标：光标夹在画面内，按 Esc 退出',
                            icon: widget.mouseLocked ? Icons.lock : Icons.mouse,
                            // 锁定中 = 这一项正在生效：与被控端的「连接中」同一个绿。
                            color: widget.mouseLocked ? kSuccess : Colors.white70,
                            onPressed: widget.onToggleMouseLock,
                          ),
                        // 常驻最右：「断开连接」主入口 + 收起把手。
                        if (widget.toolbarTrailing != null)
                          widget.toolbarTrailing!,
                        _toolbarIcon(
                          key: const Key('sessionToolbarCollapse'),
                          tooltip: '收起工具条',
                          icon: Icons.expand_more,
                          color: Colors.white70,
                          onPressed:
                              () => setState(() => _toolbarCollapsed = true),
                        ),
                      ],
                    ],
                  ),
              ),
            ),
          ),
        ),
      ),
    );
  }
  /// 工具栏两路开关之一（摄像头 / 远程桌面）。
  ///
  /// 为什么按钮只有"可点/不可点"两种来源：`onPressed == null` 当且仅当
  /// 会话没连上或这一路正在启动。没有第二份布尔——那正是"按钮亮着但功能没开"
  /// 这类问题的入口。失败时原因挂在按钮的气泡上（红点提示它现在不是普通状态）。
  Widget _buildLaneButton(ThemeData theme, MediaLane lane) {
    final MediaLanes lanes = widget.media!;
    final MediaLaneStatus status = lanes.statusOf(lane);
    final bool enabled = widget.sessionConnected && !status.isStarting;
    final bool on = status.isOn;
    final String tip;
    final IconData icon;
    final String key;
    switch (lane) {
      case MediaLane.camera:
        tip = on ? '关闭摄像头' : '打开摄像头（看对端）';
        icon = Icons.videocam;
        key = 'sessionLaneCamera';
      case MediaLane.desktop:
        // 任务 B 新语义：关画面只停被控端采屏，键鼠照常（443 ⑦——旧文案
        // 「停止画面与键鼠转发」说的是已废弃的行为，会误导用户以为键也断了）。
        tip = on ? '关闭远程桌面画面（键鼠照常）' : '打开远程桌面画面';
        icon = Icons.desktop_windows;
        key = 'sessionLaneDesktop';
    }
    final Color color = !enabled
        ? Colors.white38
        : status.isFailed
            ? theme.colorScheme.error
            : on
                // 开着 = 这一路正在工作：与被控端三态按钮的「连接中」同一个绿。
                // 蓝留给"可以按的动作"（如旁边的文件管理入口），两者不再混用。
                ? kSuccess
                : Colors.white70;
    return Stack(
      clipBehavior: Clip.none,
      children: <Widget>[
        IconButton(
          key: Key(key),
          onPressed: enabled ? () => widget.onLanePressed?.call(lane) : null,
          // 失败态的气泡就是原因：鼠标悬停能看到"为什么没开成"，不用去翻日志。
          tooltip: status.isFailed ? status.reason : tip,
          iconSize: 16,
          visualDensity: VisualDensity.compact,
          padding: EdgeInsets.zero,
          constraints: const BoxConstraints(minWidth: 28, minHeight: 28),
          icon: status.isStarting
              ? const SizedBox(
                  width: 12,
                  height: 12,
                  child: CircularProgressIndicator(strokeWidth: 2, color: Colors.white70),
                )
              : Icon(icon, color: color),
        ),
        if (status.isFailed)
          Positioned(
            right: 2,
            top: 2,
            child: IgnorePointer(
              child: Container(
                key: const Key('sessionLaneErrorDot'),
                width: 6,
                height: 6,
                decoration: BoxDecoration(color: theme.colorScheme.error, shape: BoxShape.circle),
              ),
            ),
          ),
      ],
    );
  }

  /// 远程桌面关着时的空态卡：连接已经建立，但用户还没要看画面。
  ///
  /// 只写下一步动作，不写「已连接 / 未连接」也不画绿点：状态词与语气归壳的底部状态栏，
  /// 这一块再画一次，同一屏就有两个「已连接」。
  Widget _buildDesktopOff() {
    final bool connected = widget.sessionConnected;
    return Container(
      key: const Key('sessionDesktopOff'),
      color: Colors.black,
      alignment: Alignment.center,
      padding: const EdgeInsets.all(24),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: <Widget>[
          Icon(
            connected ? Icons.desktop_windows : Icons.link_off,
            size: 36,
            color: Colors.white54,
          ),
          const SizedBox(height: 12),
          Text(
            connected ? '点远程桌面查看画面' : '连上之后才能看远程桌面',
            key: const Key('sessionDesktopOffTitle'),
            style: const TextStyle(color: Colors.white, fontSize: 14),
          ),
        ],
      ),
    );
  }

  Widget _buildModeButton(ThemeData theme, SessionZoomMode mode) {
    final bool selected = _mode == mode;
    final (String label, String hint) = switch (mode) {
      SessionZoomMode.fit => ('适应窗口', '适应窗口：整幅画面放进视口，比例不符时留黑边'),
      SessionZoomMode.actual => ('1:1', '1:1 原始像素：远端一个像素对应屏幕一个像素，超出视口可中键拖动'),
      SessionZoomMode.fill => ('铺满', '铺满：等比放大盖住视口，超出的部分裁掉（不变形）'),
    };
    return Tooltip(
      message: hint,
      child: TextButton(
        key: Key('sessionZoomMode-${mode.name}'),
        onPressed: () => _setMode(mode),
        style: TextButton.styleFrom(
          foregroundColor: selected ? theme.colorScheme.onPrimary : Colors.white70,
          backgroundColor: selected ? theme.colorScheme.primary : null,
          minimumSize: const Size(0, 28),
          padding: const EdgeInsets.symmetric(horizontal: 8),
          tapTargetSize: MaterialTapTargetSize.shrinkWrap,
          textStyle: const TextStyle(fontSize: 12),
        ),
        child: Text(label),
      ),
    );
  }

  /// 帧级失败横幅：盖在画面上而不是替换画面 —— 下一帧成功时它会自己消失，
  /// 不需要重建整页（DLL 只在「原因变化」时上报，成功落帧即清零）。
  Widget _buildFrameError(ThemeData theme) {
    // 抬到工具条上方：常驻工具条落位底部中央后，贴底的满宽横幅会被它盖住
    // （439 评审 4，800x600 实测）。56 = 工具条高（约 44）+ 底距 12。
    return Align(
      alignment: Alignment.bottomCenter,
      child: Padding(
        padding: const EdgeInsets.only(bottom: 56),
        child: Container(
          key: const Key('sessionFrameError'),
          width: double.infinity,
          padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
          color: theme.colorScheme.errorContainer.withValues(alpha: 0.92),
          child: Row(
            children: <Widget>[
              Icon(Icons.videocam_off,
                  size: 18, color: theme.colorScheme.onErrorContainer),
              const SizedBox(width: 8),
              Expanded(
                child: Text(
                  widget.frameError!,
                  style: TextStyle(
                    color: theme.colorScheme.onErrorContainer,
                    fontSize: 13,
                  ),
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }

  Widget _buildVideo(ThemeData theme) {
    // Linux 的 CPU 帧源必须**先**判：那边的 `texture_create` 会成功（CPU 渲染器不挑
    // 句柄），于是 gateway 会带回一个 token 当 textureId，而引擎里根本没有这份纹理。
    // 旧顺序先取 textureId，Linux 上就画成一块纯色空白 —— 帧一直在到（video_rx 正常），
    // 只是永远进不了 RawImage。Windows 的 cpuFrames 恒为 null，顺序变了行为不变。
    final ValueListenable<ui.Image?>? frames = widget.cpuFrames;
    if (frames != null) {
      // 还没有帧时仍显示原占位：这块地方在首帧到达前就存在，用户看到的是
      // 「等帧」而不是一块突然出现的黑。
      return ValueListenableBuilder<ui.Image?>(
        valueListenable: frames,
        builder: (BuildContext context, ui.Image? image, Widget? _) {
          if (image == null) {
            return _buildVideoPlaceholder(theme);
          }
          return RawImage(
            key: const Key('sessionCpuFrame'),
            image: image,
            // 与 Texture 路径同口径：画面不拉伸（contentRect 已按远端比例算好），
            // 低过滤质量换来逐像素清晰度，远端文字才看得清。
            fit: BoxFit.contain,
            filterQuality: FilterQuality.low,
          );
        },
      );
    }
    final int? id = widget.textureId;
    if (id != null) {
      return Texture(
        key: const Key('sessionTexture'),
        textureId: id,
        filterQuality: FilterQuality.low,
      );
    }
    // 没有纹理也没有 CPU 帧源：保持原占位（Windows 的既有行为）。
    return _buildVideoPlaceholder(theme);
  }

  Widget _buildVideoPlaceholder(ThemeData theme) {
    return Container(
      key: const Key('videoPlaceholder'),
      alignment: Alignment.center,
      color: theme.colorScheme.surfaceContainerHighest,
      child: const Padding(
        padding: EdgeInsets.all(16),
        child: Text(
          '原生纹理尚未创建（FFI 已就绪；远端画面待会话落帧）',
          textAlign: TextAlign.center,
        ),
      ),
    );
  }

  /// 纹理状态徽标钉在**背板**左上角而不是内容左上角：1:1 与放大时内容会
  /// 溢出背板，挂在内容上的徽标会跟着滚出视野，恰恰在「画面可能不对」的时候
  /// 看不到 PARTIAL 提示。
  ///
  /// 圆点用被控端连接灯的同一套语气：绿 = 已注册（正在工作），黄 = 还在等引擎注册
  /// （过程态）。徽标只有文字时得读完一句才知道是好是坏，圆点让人扫一眼就有结论。
  Widget _buildTextureBadge() {
    final bool registered = widget.textureRegistered;
    return Positioned(
      top: 8,
      left: 8,
      child: Container(
        key: Key(registered ? 'sessionTextureActive' : 'sessionTexturePending'),
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
        decoration: BoxDecoration(
          color: Colors.black54,
          borderRadius: BorderRadius.circular(6),
        ),
        child: Row(
          mainAxisSize: MainAxisSize.min,
          children: <Widget>[
            Container(
              key: Key(registered ? 'sessionTextureDotOk' : 'sessionTextureDotPending'),
              width: 6,
              height: 6,
              decoration: BoxDecoration(
                color: registered ? kSuccess : kWarning,
                shape: BoxShape.circle,
              ),
            ),
            const SizedBox(width: 6),
            Text(
              registered ? '原生纹理已注册' : '原生纹理待引擎注册（PARTIAL）',
              style: const TextStyle(color: Colors.white70, fontSize: 12),
            ),
          ],
        ),
      ),
    );
  }
}

/// 画面上的指针输入层：把本地坐标按 [LetterboxFit] 换算成 0..10000 后发事件。
///
/// 事件语义（先移动再按下、拖动产生 Move、抬起配对、cancel 兜底释放）由本类一处实现：
/// 坐标系来源是画面内容矩形（已含滚动偏移，见 [SessionViewGeometry.scrollOffset]）。
///
/// 第一次按下同时是**捕获入口**：页面据此把键盘与输入法交给远端（见 [_onDown]）。
///
/// 两条本地视图手势都挑远端本来用不到的动作，代价最小的那个：
///   * Ctrl+滚轮 = 缩放。普通滚轮必须原样发给远端，否则远端一屏都滚不动；
///   * 中键拖动 = 平移（内容溢出时）。按下、移动、抬起一个都不发给远端。
class _RemoteSurfaceInput extends StatefulWidget {
  const _RemoteSurfaceInput({
    super.key,
    required this.fit,
    required this.zoom,
    required this.canPan,
    required this.onInput,
    this.onCaptureRequest,
    required this.onZoom,
    required this.onPan,
    this.locked = false,
    this.hideCursor = false,
  });

  final LetterboxFit fit;

  /// 当前缩放系数，只用于算「下一个系数」，不参与落点。
  final double zoom;

  /// 内容是否溢出背板（溢出才有可平移的空间）。
  final bool canPan;

  final int Function(DesktopInputEvent) onInput;

  /// 按下即请求进入键盘捕获（会话页据此把键盘交给远端）。
  final VoidCallback? onCaptureRequest;

  final void Function(Offset at, double nextZoom) onZoom;
  final void Function(Offset delta) onPan;

  /// 锁定态：本地光标隐藏、**不再发绝对位移**（位移由 native 的 Raw Input 直送）。
  ///
  /// 为什么不发绝对位移：锁定时光标被夹在画面内，绝对坐标在到达夹取边界后就停了，
  /// 而 Raw Input 仍报真实增量 —— 两条通道同时存在时，远端会看到「一边按绝对坐标
  /// 被拽回、一边按增量往前跑」的抖动。按键与滚轮仍走这里：它们没有坐标语义。
  final bool locked;

  /// 是否隐藏本地光标。只有「锁定 + 被控端确实把光标画进画面」才为 true：
  /// 画面里没有光标时藏掉本地的，等于让用户在盲操作。
  final bool hideCursor;

  @override
  State<_RemoteSurfaceInput> createState() => _RemoteSurfaceInputState();
}

/// Flutter 的 `PointerEvent.buttons` 掩码 ↔ 协议 `MouseButton` 的对应表。
///
/// 写成一张表而不是两段各写一遍的 if 链：按下要按掩码查协议值，抬起要按协议值查回掩码，
/// 两处各写一遍就一定会有一天只改了一处，症状是「右键按下发了、抬起发成了左键」。
const List<({int mask, int button})> _mouseButtons = <({int mask, int button})>[
  (mask: kPrimaryMouseButton, button: desktopButtonLeft),
  (mask: kSecondaryMouseButton, button: desktopButtonRight),
  (mask: kMiddleMouseButton, button: desktopButtonMiddle),
];

class _RemoteSurfaceInputState extends State<_RemoteSurfaceInput> {
  /// 已经发给远端的按下键（协议 MouseButton 值）。抬起要按键配对，不能只看「左键」：
  /// 一次右键点击的形状与左键完全相同（down/up 各一条），区别只在 button 字段。
  final Set<int> _heldButtons = <int>{};

  /// 掩码里第一个被按下的键；0 = 这一下没有本层转发的键（X1/X2 之类）。
  static int _buttonFromMask(int mask) {
    for (final ({int mask, int button}) entry in _mouseButtons) {
      if ((mask & entry.mask) != 0) {
        return entry.button;
      }
    }
    return desktopButtonNone;
  }

  /// 中键平移的上一个位置；null 表示当前没有本地平移在手。
  Offset? _panFrom;

  void _emitMove(Offset local) {
    if (widget.locked) {
      return; // 位移交给 native 的相对通道（见 [locked]）
    }
    final ({int xNorm, int yNorm}) norm = widget.fit.normalize(local);
    widget.onInput(
      DesktopInputEvent(
        kind: desktopInputMouseMove,
        xNorm: norm.xNorm,
        yNorm: norm.yNorm,
      ),
    );
  }

  void _onDown(PointerDownEvent event) {
    // 按 event.buttons 分派，不能写死左键：右键菜单、中键粘贴在远端全靠这个字段，
    // 而「按下的形状」左中右三者一模一样，写死左键就等于把右键永远映射成左键点击。
    final int button = _buttonFromMask(event.buttons);
    // 中键拖动是本地平移：一个事件都不往远端发，否则会变成远端的中键点击。
    if (widget.canPan && button == desktopButtonMiddle) {
      _panFrom = event.localPosition;
      return;
    }
    if (button == desktopButtonNone) {
      return; // 本层不转发这个键：发一个 button=0 的按下只会得到一条被控端拒收
    }
    // 这一下按下同时是键盘捕获的入口：用户点了画面，意味着他开始操作远端了。
    // 排在 emitMove 之前：捕获态影响的是键盘通道，与这次点击的顺序无关，
    // 但先切状态能保证「点下去之后立刻敲键」也已经在捕获里。
    widget.onCaptureRequest?.call();
    // 先移动再按下：反了就会在旧坐标产生一次误点击（点到用户不想点的东西）。
    _emitMove(event.localPosition);
    if (!_heldButtons.add(button)) {
      return; // 多指/重复 down：同一个键只记一次，否则抬起时会多发一条 up
    }
    widget.onInput(
      DesktopInputEvent(
        kind: desktopInputMouseButton,
        button: button,
        down: true,
      ),
    );
  }

  void _onMove(PointerMoveEvent event) {
    final Offset? from = _panFrom;
    if (from != null) {
      widget.onPan(event.localPosition - from);
      _panFrom = event.localPosition;
      return;
    }
    _emitMove(event.localPosition);
  }

  void _onUp(PointerEvent event) {
    if (_panFrom != null) {
      _panFrom = null;
      return; // 平移收尾：远端没被按下过，不需要补 up
    }
    // `PointerEvent.buttons` 是**这次事件之后**仍按着的键，所以「按下过但现在不在掩码里」
    // 才是刚抬起的那个键。取消（Alt+Tab / UAC 抢走指针）的 buttons 恒为 0，
    // 于是这里会一次把按住的键全补 up —— 正是取消想要的语义。
    for (final ({int mask, int button}) entry in _mouseButtons) {
      if ((event.buttons & entry.mask) != 0) {
        continue;
      }
      // 无对应 down 的 up 不发：否则会把远端别处按下的键状态搞乱。
      if (_heldButtons.remove(entry.button)) {
        widget.onInput(
          DesktopInputEvent(
            kind: desktopInputMouseButton,
            button: entry.button,
            down: false,
          ),
        );
      }
    }
  }

  void _onSignal(PointerSignalEvent event) {
    if (event is! PointerScrollEvent) {
      return;
    }
    final double dy = event.scrollDelta.dy;
    if (dy == 0) {
      return;
    }
    // Ctrl 按住时是本地缩放：滚轮不发远端（远端看到 Ctrl+滚轮也不是滚动）。
    // 副作用：Ctrl 自身的按下/抬起仍会被键盘转发到远端（KeyboardForwarder 不区分
    // 本机手势），但没有点击就不会有动作；而吃掉普通滚轮会让远端一屏都滚不动。
    if (HardwareKeyboard.instance.isControlPressed) {
      widget.onZoom(event.localPosition, nextZoomFactor(widget.zoom, dy));
      return;
    }
    widget.onInput(
      DesktopInputEvent(kind: desktopInputMouseWheel, wheel: -dy.round()),
    );
  }

  @override
  Widget build(BuildContext context) {
    return MouseRegion(
      // 锁定态且画面里确实有光标时才隐藏本地光标：屏幕上再留一个指针，用户会以为
      // 那就是远端光标位置；而画面里没有光标时又藏掉本地的，用户会一个光标都看不见。
      cursor: widget.hideCursor ? SystemMouseCursors.none : SystemMouseCursors.precise,
      child: Listener(
        behavior: HitTestBehavior.opaque,
        onPointerDown: _onDown,
        onPointerMove: _onMove,
        onPointerUp: _onUp,
        // 指针在窗口外抬起、被系统抢走（Alt+Tab / UAC 弹窗）走 cancel：
        // 没有这条兜底，远端会一直按着键拖拽（buttons=0 让 _onUp 把按住的键全补上）。
        onPointerCancel: _onUp,
        onPointerSignal: _onSignal,
        child: const SizedBox.expand(),
      ),
    );
  }
}

/// 远程解锁一次性口令对话框（v1.36）。
///
/// 输入框禁用纠错/建议/自动填充，提交或取消立刻清空；口令只交给控制器当次发送，
/// 不进状态、日志、SnackBar 或语义标签。失败在框内显示内联错误，不自动重试。
class _UnlockDialog extends StatefulWidget {
  const _UnlockDialog({required this.unlock, this.lockScreen});

  final RemoteUnlockController unlock;
  final LockScreenController? lockScreen;

  @override
  State<_UnlockDialog> createState() => _UnlockDialogState();
}

class _UnlockDialogState extends State<_UnlockDialog> {
  final TextEditingController _controller = TextEditingController();
  String? _error;

  @override
  void dispose() {
    _controller.dispose();
    super.dispose();
  }

  void _cancel() {
    _controller.clear();
    Navigator.of(context).pop();
  }

  void _submit() {
    final String text = _controller.text;
    _controller.clear();
    final UnlockSendOutcome outcome = widget.unlock.sendPassword(text);
    if (outcome.status == UnlockSendStatus.sent) {
      Navigator.of(context).pop();
      return;
    }
    setState(() => _error = outcome.message);
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final LockScreenController? lockScreen = widget.lockScreen;
    final String? lockMessage = lockScreen?.message;
    final bool showLockWarning =
        lockScreen != null &&
        lockScreen.warning &&
        lockMessage != null &&
        lockMessage.isNotEmpty;
    final String? error = _error;
    return AlertDialog(
      key: const Key('unlockDialog'),
      title: const Text('解锁被控端'),
      content: SingleChildScrollView(
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Text(
              '将把本次输入的口令经加密会话发送到被控端，由它在本机 Windows 登录界面输入。'
              '仅本次使用，不保存、不记录。剩余 ${widget.unlock.attemptsLeft} 次尝试；'
              '若始终不成功，请在被控端本机键盘解锁。',
            ),
            if (showLockWarning) ...<Widget>[
              const SizedBox(height: 8),
              Container(
                padding: const EdgeInsets.all(8),
                decoration: BoxDecoration(
                  color: theme.colorScheme.errorContainer,
                  borderRadius: BorderRadius.circular(6),
                ),
                child: Text(
                  lockMessage,
                  key: const Key('unlockDialogLockWarning'),
                  style: TextStyle(color: theme.colorScheme.onErrorContainer, fontSize: 12),
                ),
              ),
            ],
            const SizedBox(height: 12),
            TextField(
              key: const Key('unlockPasswordField'),
              controller: _controller,
              obscureText: true,
              autocorrect: false,
              enableSuggestions: false,
              smartDashesType: SmartDashesType.disabled,
              smartQuotesType: SmartQuotesType.disabled,
              keyboardType: TextInputType.visiblePassword,
              autofillHints: const <String>[],
              textInputAction: TextInputAction.done,
              onSubmitted: (String _) => _submit(),
              decoration: const InputDecoration(
                labelText: '被控端 Windows 口令',
                border: OutlineInputBorder(),
              ),
            ),
            if (error != null && error.isNotEmpty) ...<Widget>[
              const SizedBox(height: 8),
              Text(
                error,
                key: const Key('unlockDialogError'),
                style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.error),
              ),
            ],
          ],
        ),
      ),
      actions: <Widget>[
        TextButton(
          key: const Key('unlockDialogCancel'),
          onPressed: _cancel,
          child: const Text('取消'),
        ),
        FilledButton(
          key: const Key('unlockDialogConfirm'),
          onPressed: _submit,
          child: const Text('解锁'),
        ),
      ],
    );
  }
}
