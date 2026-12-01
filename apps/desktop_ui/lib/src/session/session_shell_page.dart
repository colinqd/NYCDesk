import 'dart:async';
import 'dart:io' show Platform;
import 'dart:math' as math;
import 'dart:ui' as ui;

import 'package:flutter/foundation.dart' show ValueListenable;
import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../native/cursor_clip.dart';
import '../../native/desktop_native.dart';
import '../../native/local_ime.dart';
import '../../native/relative_pointer.dart';
import '../../native/ffi.dart';
import '../camera/camera_window.dart';
import '../pairing/pairing_gateway.dart';
import '../shell/diagnostics_overlay.dart';
import '../transfer/file_picker.dart';
import '../transfer/file_transfer.dart';
import '../transfer/file_transfer_ui.dart';
import 'control_panel.dart';
import 'effective_settings.dart';
import 'ime_text_forwarder.dart';
import 'input_pad_state.dart';
import 'key_repeat.dart';
import 'letterbox_fit.dart';
import 'mouse_lock.dart';
import 'scan_code_map.dart';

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
    this.relativePointer,
    this.onSelectDisplay,
    this.embedded = false,
    this.showDiagnostics = false,
    this.cpuFrames,
    this.panelLayoutStore,
    this.transferGateway,
    this.cameraGateway,
    this.qualityDiagnostics,
  });

  /// 文件互传后端（NYCD-74 落地后接线）。null = 本版本未接入，面板如实说明而不是给一个必失败的按钮。
  final FileTransferGateway? transferGateway;

  /// 摄像头后端（NYCD-75 落地后接线）。null 同上。
  final CameraGateway? cameraGateway;

  /// 「设置 / 生效 / 编码器输出 / 实际发送」四联对比与自适应状态（由会话统计源给）。
  final QualityDiagnosticsData? qualityDiagnostics;

  /// 嵌在应用壳里：不画自己的 Scaffold/AppBar（壳负责导航与状态条）。
  final bool embedded;

  /// 画面上的诊断叠加层**初值**（设置页的「显示诊断叠加层」）。
  ///
  /// 会话页自己还有一个开关（浮动面板里），它是本次会话的独立开关：改了设置页的默认值
  /// 不会在会话中途把用户刚关掉的叠加层又打开。
  final bool showDiagnostics;

  /// 浮动控制面板的布局（位置/收起）落盘；null = 只活在这一次页面里（测试默认）。
  final ControlPanelLayoutStore? panelLayoutStore;

  final SessionSummary session;

  /// 会话进行中的实时状态；null 时全部退回 [session] 的快照值（预览/测试）。
  final SessionLiveState? live;

  final VoidCallback onDisconnect;

  /// 主控端输入注入回调；null（模拟会话/测试）时输入板显示但禁用。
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
  late final CameraController _camera = CameraController(
    gateway: widget.cameraGateway ?? const UnavailableCameraGateway(),
  );
  StreamSubscription<IncomingFileRequest>? _incoming;

  /// 对端发来的文件：先问人再收。收文件是往用户磁盘上写东西，不问就收等于让远端决定本机存什么。
  void _watchIncoming() {
    _incoming = _transfer.gateway.incomingRequests.listen((IncomingFileRequest request) {
      _transfer.handleIncoming(request);
      if (!mounted) {
        return;
      }
      unawaited(showIncomingFileDialog(context, request).then((bool? accepted) async {
        if (!mounted) {
          return;
        }
        if (accepted == true) {
          await _transfer.accept(request.id);
        } else {
          await _transfer.decline(request.id);
        }
      }));
    });
  }

  /// 当前是否处于锁定态（来自 [MouseLock.onChanged]，只驱动 UI）。
  bool _mouseLocked = false;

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

  /// 诊断叠加层在**本次会话**里的开关；初值来自设置页。
  late bool _diagnosticsVisible = widget.showDiagnostics;

  /// 按键板是否显示。面板收起时也保留这一位：用户关掉的是按键板，不是整个面板。
  bool _inputPadVisible = true;

  @override
  void initState() {
    super.initState();
    _watchIncoming();
    unawaited(_applyLocalIme(_localImeEnabled));
    _modifiers = widget.modifierState ?? SharedModifierState();
    _createMouseLock();
    WidgetsBinding.instance.addObserver(this);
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
    // 会话结束/降级成预览：锁定态必须解除 —— 光标被夹在窗口里而会话没了，
    // 用户连点别处都没法点。
    if (widget.onInput == null || !widget.session.sessionRunning) {
      _unlockMouse();
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    // 失焦/最小化/切桌面一律解除锁定（约束：无条件清除）。
    if (state != AppLifecycleState.resumed) {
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
    _transfer.dispose();
    _camera.dispose();
    // 销毁路径也要清：锁定态下页面被销毁（断开/切页）时，夹取会留在进程里。
    _mouseLock?.dispose();
    _mouseLock = null;
    super.dispose();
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

  void _unlockMouse() {
    final MouseLock? lock = _mouseLock;
    // 没有处于锁定态就不发通道调用：失焦/断开路径每次重建都会走到这里，
    // 无条件 unlock 会让每一帧都去 ClipCursor(NULL) 一次（残留夹取由
    // [MouseLock.dispose] 与 runner 的 WM_ACTIVATE/销毁路径兜底）。
    if (lock == null || !lock.locked) {
      return;
    }
    unawaited(lock.unlock());
  }

  void _checkForeground() {
    final MouseLock? lock = _mouseLock;
    if (lock == null || !lock.locked) {
      return;
    }
    // lifecycleState 在桌面端启动早期可能是 null：当成在前台，否则一进页面就解锁。
    final AppLifecycleState? state = WidgetsBinding.instance.lifecycleState;
    unawaited(lock.checkForeground(
      isForeground: state == null || state == AppLifecycleState.resumed,
    ));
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

  /// Esc 的第一处消费者：锁定态下 Esc 先退出锁定，不再转发给远端
  /// （远端收到 Esc 会退出全屏/取消对话框，那不是用户此刻想要的）。
  bool _onEscape() {
    final MouseLock? lock = _mouseLock;
    if (lock == null || !lock.locked) {
      return false;
    }
    unawaited(lock.unlock());
    return true;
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

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final SessionSummary session = widget.session;
    final bool inputEnabled =
        !session.simulated &&
        session.nativeBacked &&
        session.sessionRunning &&
        widget.onInput != null;
    // 本机输入法关着的时候，文本通道整个不启用：IME 落点不拿焦点，
    // 焦点交给 KeyboardForwarder，按键就走扫描码（远端用它自己的输入法）。
    // 打开本机输入法才让落点接管键盘，上屏结果走 session.text。
    final bool textEnabled = inputEnabled && widget.onText != null && _localImeEnabled;
    // 页面内容本体：视频区 + 输入板 + 统计卡。1×1 的 IME 探测框不在这一支里
    // （放进 Column 会挤出一行空白），它在 [ImeTextForwarder] 自己的 Stack 里。
    final Widget content = Center(
          child: SingleChildScrollView(
          padding: const EdgeInsets.all(24),
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 960),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: <Widget>[
                if (session.simulated)
                  Container(
                    key: const Key('sessionSimulatedBanner'),
                    margin: const EdgeInsets.only(bottom: 16),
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
                Card(
                  key: const Key('sessionMetaCard'),
                  child: ListTile(
                    leading: const Icon(Icons.computer),
                    title: Text('${session.host}:${session.port}'),
                    subtitle: Text(
                      '${session.deviceName} · ${session.transportLabel}'
                      '${_textureSummary()}',
                    ),
                  ),
                ),
                if (session.transport == SessionTransport.plaintext && !session.simulated)
                  Card(
                    key: const Key('sessionPlaintextWarning'),
                    color: theme.colorScheme.errorContainer,
                    child: ListTile(
                      leading: Icon(Icons.lock_open, color: theme.colorScheme.onErrorContainer),
                      title: Text(
                        '会话通道为明文：媒体与键鼠未被加密',
                        style: TextStyle(color: theme.colorScheme.onErrorContainer),
                      ),
                      subtitle: Text(
                        session.plaintextReason ?? '原因未上报',
                        style: TextStyle(color: theme.colorScheme.onErrorContainer),
                      ),
                    ),
                  ),
                const SizedBox(height: 12),
                Wrap(
                  spacing: 8,
                  runSpacing: 8,
                  children: <Widget>[
                    Chip(
                      key: const Key('sessionStatusChip'),
                      label: Text(
                        session.sessionRunning ? '会话进行中' : '会话已结束（一轮握手）',
                      ),
                    ),
                    if (session.persistent)
                      const Chip(
                        key: Key('sessionPersistentChip'),
                        label: Text('常驻会话 · 可取消'),
                      ),
                  ],
                ),
                const SizedBox(height: 12),
                SessionVideoDock(
                  textureId: _textureId,
                  textureRegistered: _textureRegistered,
                  remoteWidth: _remoteWidth,
                  remoteHeight: _remoteHeight,
                  frameError: live?.frameError,
                  onInput: inputEnabled ? onInput : null,
                  mouseLockEnabled: inputEnabled && _mouseLock != null,
                  mouseLocked: _mouseLocked,
                  remoteCursorBaked: live?.remoteCursorBaked ?? false,
                  onToggleMouseLock: _toggleMouseLock,
                  onSurfaceRect: _onSurfaceRect,
                  cpuFrames: widget.cpuFrames,
                ),
                if (_inputPadVisible) ...<Widget>[
                  const SizedBox(height: 16),
                  SessionInputPad(
                    enabled: inputEnabled,
                    modifiers: _modifiers,
                    onInput:
                        widget.onInput ?? (DesktopInputEvent _) => nycdeskErrUnsupported,
                  ),
                ],
                const SizedBox(height: 24),
                Align(
                  alignment: Alignment.centerRight,
                  child: FilledButton.icon(
                    key: const Key('sessionDisconnectButton'),
                    onPressed: widget.onDisconnect,
                    icon: const Icon(Icons.link_off),
                    label: const Text('断开连接'),
                  ),
                ),
              ],
            ),
          ),
        ),
      );
    // 焦点归属：IME 落点必须挂在转发器的焦点节点**子树内**。
    //
    // 之前两者是兄弟节点（IME 的 Stack 包着转发器），各自持有一个 FocusNode：
    // 转发器的 `autofocus` 一挂载就抢走焦点，1×1 TextField 永远拿不到，输入法
    // 组合随之断掉。现在只有一个焦点持有者（落点），物理按键从它冒泡到转发器的
    // `onKeyEvent`，两条通道共用一个节点，不存在「谁抢谁」。
    final Widget body = KeyboardForwarder(
      enabled: inputEnabled,
      takeFocus: !textEnabled,
      onInput: widget.onInput,
      modifiers: _modifiers,
      onEscape: _onEscape,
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
    // 叠层顺序：画面与输入在最下，诊断条其次，控制面板最上（它要能一直被点到）。
    // 诊断条挪到左上：右上角归面板，两者叠在一起会互相挡。
    final Widget stacked = Stack(
      children: <Widget>[
        Positioned.fill(child: body),
        Positioned.fill(
          child: ControlPanel(
            layout: _panelLayout,
            onLayoutChanged: _onPanelLayoutChanged,
            session: session,
            live: widget.live,
            displays: _displays,
            selectedDisplayId: _selectedDisplayId,
            onSelectDisplay: widget.onSelectDisplay,
            onText: _sendText,
            textEnabled: textEnabled,
            localImeEnabled: _localImeEnabled,
            onLocalImeChanged: _localImeAvailable
                ? (bool value) => unawaited(_applyLocalIme(value))
                : null,
            diagnosticsVisible: _diagnosticsVisible,
            onDiagnosticsChanged: (bool value) =>
                setState(() => _diagnosticsVisible = value),
            inputPadVisible: _inputPadVisible,
            onInputPadChanged: (bool value) => setState(() => _inputPadVisible = value),
            onDisconnect: widget.onDisconnect,
            transfer: _transfer,
            camera: _camera,
          ),
        ),
        CameraWindow(controller: _camera),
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
        if (_diagnosticsVisible)
          Positioned(
            left: 8,
            bottom: 8,
            child: SessionDiagnosticsOverlay(
              session: session,
              live: widget.live,
              quality: widget.qualityDiagnostics,
            ),
          ),
      ],
    );
    if (widget.embedded) {
      return KeyedSubtree(key: const Key('sessionShellPage'), child: stacked);
    }
    return Scaffold(
      key: const Key('sessionShellPage'),
      appBar: AppBar(title: const Text('NYCDesk · 会话')),
      body: stacked,
    );
  }

  // 实时状态优先：纹理在收到真实帧尺寸后会重建，重建后引擎纹理 id 会变，
  // 继续用 session.textureId 会让 Texture 挂在一个已注销的 id 上（黑屏）。
  int? get _textureId => live?.textureId ?? session.textureId;

  bool get _textureRegistered =>
      (live?.textureId != null && live!.textureId! > 0) || session.textureRegistered;

  int? get _remoteWidth => live?.remoteWidth ?? session.remoteWidth;

  int? get _remoteHeight => live?.remoteHeight ?? session.remoteHeight;

  String _textureSummary() {
    if (!widget.session.nativeBacked) {
      return '';
    }
    final int? id = _textureId;
    return id == null ? ' · FFI 纹理未创建' : ' · FFI 纹理 #$id';
  }
}

/// 全键盘转发：把物理键的按下/抬起转成协议 `session.input` 的 Key 事件。
///
/// 与 [SessionInputPad] 的分工：
///   * 输入板是**触屏/鼠标用户的快捷入口**（14 个常用键，位置固定、可点）；
///   * 本 widget 是**物理键盘的透传**（任意键，按真实位置映射扫描码）。
///   两者并存，不是替代关系。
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
  State<KeyboardForwarder> createState() => _KeyboardForwarderState();
}

class _KeyboardForwarderState extends State<KeyboardForwarder>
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
    // 会话断开时把本地按住的键抬起——与输入板同一套「断开即全释放」纪律。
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
///   输入板里的那个坑保留为「触摸板」兜底：画面最小化/缩到很小时仍能操作。
class SessionVideoDock extends StatefulWidget {
  const SessionVideoDock({
    super.key,
    required this.textureId,
    required this.textureRegistered,
    this.remoteWidth,
    this.remoteHeight,
    this.frameError,
    this.onInput,
    this.mouseLockEnabled = false,
    this.mouseLocked = false,
    this.remoteCursorBaked = false,
    this.onToggleMouseLock,
    this.onSurfaceRect,
    this.cpuFrames,
  });

  final int? textureId;
  final bool textureRegistered;

  /// 帧级失败原因（DLL 的 FRAME_FAILED）；非 null 时画面上直接给原因，而不是留一块黑。
  final String? frameError;

  /// 远端画面实际分辨率（来自 FRAME_READY）；未知时为 null，比例与 1:1 退回 720p 估。
  final int? remoteWidth;
  final int? remoteHeight;

  /// 画面上的输入回调；null 时画面只读（预览/未连接），缩放只在档位之间切。
  final int Function(DesktopInputEvent)? onInput;

  /// 是否显示「锁定鼠标」入口（有原生夹取通道 + 会话可交互时才显示）。
  final bool mouseLockEnabled;

  /// 当前是否处于锁定态：锁定态停止发绝对位移。
  final bool mouseLocked;

  /// 被控端采集是否把光标画进了帧（schema_rev 7）。只有 true 才允许隐藏本地光标：
  /// 藏了而画面里没有光标，用户一个光标都看不见（M4 的安全前提）。
  final bool remoteCursorBaked;

  final VoidCallback? onToggleMouseLock;

  /// 画面内容矩形的**客户端物理像素**矩形（原点 = 窗口内容区左上角）。
  ///
  /// 为什么由本 widget 上报而不是页面自己算：矩形依赖 letterbox 档位、缩放系数与
  /// 滚动偏移三层几何，只有这里同时知道三者；页面只用它去夹取光标。
  final ValueChanged<Rect>? onSurfaceRect;

  /// CPU 上屏帧（Linux）。null = 没有这条通道，画面按纹理/占位显示（Windows 默认）。
  final ValueListenable<ui.Image?>? cpuFrames;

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
  SessionZoomMode _mode = SessionZoomMode.fit;
  double _zoom = kSessionZoomDefault;
  Offset _viewAnchor = kSessionDefaultViewAnchor;

  /// 背板的 RenderObject 锚点（`Key('sessionVideoBox')` 被既有测试用着，不能占）。
  final GlobalKey _videoBoxKey = GlobalKey();

  /// 上一次上报的物理像素矩形：只在真的变了才回调，避免每帧一次 setState 链。
  Rect? _reportedSurfaceRect;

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

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final Size remote = effectiveRemoteSize(
      width: widget.remoteWidth,
      height: widget.remoteHeight,
    );
    final double aspect = remote.width / remote.height;
    final double dpr = MediaQuery.devicePixelRatioOf(context);
    return LayoutBuilder(
      builder: (BuildContext context, BoxConstraints constraints) {
        final double available =
            constraints.maxWidth.isFinite ? constraints.maxWidth : 960;
        // 背板高度上限 480：会话页还要放输入板与统计卡，画面不能把内容挤出屏幕。
        // 同时不能超过父容器给的高度：否则窄高窗口里会直接溢出（黄黑条纹），
        // 这比画面小一点糟糕得多。
        // 这里**不随档位变**：切档只改内容多大，背板尺寸不动，整页不会跟着跳。
        final double maxHeight =
            constraints.maxHeight.isFinite ? constraints.maxHeight : 480;
        final double boxHeight = math.min(
          math.min(available / aspect, 480),
          maxHeight,
        );
        // 每次重建都从 props + State 重算：换分辨率（1.8）时不需要任何显式的
        // 「重算」钩子，也不会留下旧比例。
        final SessionViewGeometry geometry = SessionViewGeometry.compute(
          viewport: Size(available, boxHeight),
          remoteSize: remote,
          mode: _mode,
          zoomFactor: _zoom,
          viewAnchor: _viewAnchor,
          devicePixelRatio: dpr,
        );
        final int Function(DesktopInputEvent)? emit = widget.onInput;
        if (widget.mouseLockEnabled) {
          _reportSurfaceRect(geometry);
        }
        return Center(
          child: SizedBox(
            key: const Key('sessionVideoBox'),
            width: available,
            height: boxHeight,
            child: DecoratedBox(
              key: _videoBoxKey,
              // 黑背板：letterbox 的黑边是**看得见的黑**，不是页面底色。
              // 也让「点在黑边上」有个明确的落点（会被夹到画面边缘）。
              decoration: BoxDecoration(
                color: Colors.black,
                borderRadius: BorderRadius.circular(12),
              ),
              child: ClipRRect(
                borderRadius: BorderRadius.circular(12),
                child: Stack(
                  fit: StackFit.expand,
                  children: <Widget>[
                    // 内容矩形可以溢出背板（1:1、铺满、放大后），由 ClipRRect 裁掉。
                    Positioned.fromRect(
                      rect: geometry.contentRect,
                      child: _buildVideo(theme),
                    ),
                    if (widget.textureId != null) _buildTextureBadge(),
                    // 输入层盖住**整个背板**（含黑边）：黑边上的点击夹到画面边缘，
                    // 比「点了完全没反应」更符合预期；缩放/平移手势也从这里进。
                    if (emit != null)
                      Positioned.fill(
                        child: _RemoteSurfaceInput(
                          key: const Key('sessionVideoSurface'),
                          fit: geometry.fit,
                          zoom: geometry.zoomFactor,
                          canPan: geometry.overflows,
                          locked: widget.mouseLocked,
                          hideCursor: widget.mouseLocked && widget.remoteCursorBaked,
                          onInput: emit,
                          onZoom: (Offset at, double nextZoom) =>
                              _zoomAt(geometry, at, nextZoom),
                          onPan: (Offset delta) => _panBy(geometry, delta),
                        ),
                      ),
                    _buildToolbar(theme, geometry, available),
                    if (widget.frameError != null) _buildFrameError(theme),
                  ],
                ),
              ),
            ),
          ),
        );
      },
    );
  }

  /// 工具条：三档 + 当前缩放 + 平移提示 + 重置。盖在画面右上角。
  ///
  /// 外面套一个 opaque 的 GestureDetector：工具条是本地控件，落在它上面的按下
  /// 不能同时点到远端（否则点「1:1」会顺手在远端那个位置点一下）。
  Widget _buildToolbar(
    ThemeData theme,
    SessionViewGeometry geometry,
    double boxWidth,
  ) {
    return Positioned(
      top: 8,
      right: 8,
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: () {},
        child: ConstrainedBox(
          constraints: BoxConstraints(maxWidth: math.max(0, boxWidth - 16)),
          child: DecoratedBox(
            decoration: BoxDecoration(
              color: Colors.black.withValues(alpha: 0.6),
              borderRadius: BorderRadius.circular(8),
            ),
            child: Padding(
              padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 2),
              child: Wrap(
                alignment: WrapAlignment.end,
                crossAxisAlignment: WrapCrossAlignment.center,
                spacing: 4,
                runSpacing: 2,
                children: <Widget>[
                  // 目标屏选择在浮动控制面板里（与连接详情、键盘输入放在一起）：
                  // 它属于"这次会话连的是哪块屏"，不属于"画面怎么缩放/平移"。
                  for (final SessionZoomMode mode in SessionZoomMode.values)
                    _buildModeButton(theme, mode),
                  Text(
                    '${(_zoom * 100).round()}%',
                    key: const Key('sessionZoomPercent'),
                    style: const TextStyle(color: Colors.white, fontSize: 12),
                  ),
                  if (geometry.overflows)
                    const Text(
                      '中键拖动平移',
                      key: Key('sessionViewPanHint'),
                      style: TextStyle(color: Colors.white70, fontSize: 12),
                    ),
                  if (widget.mouseLockEnabled && widget.mouseLocked && !widget.remoteCursorBaked)
                    const Text(
                      '被控端未把光标画入画面：本地光标保持可见',
                      key: Key('sessionMouseLockNoCursor'),
                      style: TextStyle(color: Colors.white70, fontSize: 12),
                    ),
                  if (widget.mouseLockEnabled)
                    IconButton(
                      key: const Key('sessionMouseLock'),
                      onPressed: widget.onToggleMouseLock,
                      tooltip: widget.mouseLocked
                          ? '退出鼠标锁定（Esc）'
                          : '锁定鼠标：光标夹在画面内，按 Esc 退出',
                      iconSize: 16,
                      visualDensity: VisualDensity.compact,
                      padding: EdgeInsets.zero,
                      constraints: const BoxConstraints(minWidth: 28, minHeight: 28),
                      icon: Icon(
                        widget.mouseLocked ? Icons.lock : Icons.mouse,
                        color: widget.mouseLocked ? Colors.white : Colors.white70,
                      ),
                    ),
                  IconButton(
                    key: const Key('sessionZoomReset'),
                    onPressed: _resetView,
                    tooltip: '重置缩放与位置',
                    iconSize: 16,
                    visualDensity: VisualDensity.compact,
                    padding: EdgeInsets.zero,
                    constraints: const BoxConstraints(minWidth: 28, minHeight: 28),
                    icon: const Icon(
                      Icons.filter_center_focus,
                      color: Colors.white70,
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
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
    return Align(
      alignment: Alignment.bottomCenter,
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
    );
  }

  Widget _buildVideo(ThemeData theme) {
    final int? id = widget.textureId;
    if (id != null) {
      return Texture(
        key: const Key('sessionTexture'),
        textureId: id,
        filterQuality: FilterQuality.low,
      );
    }
    final ValueListenable<ui.Image?>? frames = widget.cpuFrames;
    if (frames == null) {
      // 没有纹理也没有 CPU 帧源：保持原占位（Windows 的既有行为）。
      return _buildVideoPlaceholder(theme);
    }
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
  Widget _buildTextureBadge() {
    return Positioned(
      top: 8,
      left: 8,
      child: Container(
        key: Key(
          widget.textureRegistered
              ? 'sessionTextureActive'
              : 'sessionTexturePending',
        ),
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
        decoration: BoxDecoration(
          color: Colors.black54,
          borderRadius: BorderRadius.circular(6),
        ),
        child: Text(
          widget.textureRegistered ? '原生纹理已注册' : '原生纹理待引擎注册（PARTIAL）',
          style: const TextStyle(color: Colors.white70, fontSize: 12),
        ),
      ),
    );
  }
}

/// 画面上的指针输入层：把本地坐标按 [LetterboxFit] 换算成 0..10000 后发事件。
///
/// 与输入板里的触摸板**共用同一套事件语义**（先移动再按下、拖动产生 Move、
/// 抬起配对、cancel 兜底释放），差别只在坐标系来源：这里来自画面内容矩形
/// （已含滚动偏移，见 [SessionViewGeometry.scrollOffset]）。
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

class _RemoteSurfaceInputState extends State<_RemoteSurfaceInput> {
  /// 左键当前是否由本 widget 按下（用于 cancel/上抬配对，避免重复发 up）。
  bool _leftDown = false;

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
    // 中键拖动是本地平移：一个事件都不往远端发，否则会变成远端的中键点击。
    if (widget.canPan && (event.buttons & kMiddleMouseButton) != 0) {
      _panFrom = event.localPosition;
      return;
    }
    // 先移动再按下：反了就会在旧坐标产生一次误点击（点到用户不想点的东西）。
    _emitMove(event.localPosition);
    if (_leftDown) {
      return; // 多指同时按下：只维护一个左键状态
    }
    _leftDown = true;
    widget.onInput(
      const DesktopInputEvent(
        kind: desktopInputMouseButton,
        button: desktopButtonLeft,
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

  void _onUp() {
    if (_panFrom != null) {
      _panFrom = null;
      return; // 平移收尾：远端没被按下过，不需要补 up
    }
    if (!_leftDown) {
      // 无对应 down 的 up 不发：否则会把远端别处按下的键状态搞乱。
      return;
    }
    _leftDown = false;
    widget.onInput(
      const DesktopInputEvent(
        kind: desktopInputMouseButton,
        button: desktopButtonLeft,
        down: false,
      ),
    );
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
        onPointerUp: (PointerUpEvent _) => _onUp(),
        // 指针在窗口外抬起、被系统抢走（Alt+Tab / UAC 弹窗）走 cancel：
        // 没有这条兜底，远端会一直按着左键拖拽。
        onPointerCancel: (PointerCancelEvent _) => _onUp(),
        onPointerSignal: _onSignal,
        child: const SizedBox.expand(),
      ),
    );
  }
}

/// 主控端输入板：鼠标区（坐标归一 0..10000）+ 常用按键。
///
/// 只把 UI 手势翻译成 [DesktopInputEvent] 并回调，不碰 FFI/网络；
/// 会话未连接时所有入口禁用（Listener 回调=null）。
///
/// 键盘语义（对齐真实键盘，否则远程编辑基本不可用）：
///   * 修饰键（Ctrl/Shift/Alt）是**粘滞**的：点一下锁定、再点一下解锁，
///     这样连续 Ctrl+C / Ctrl+V 不用每次重新点住 Ctrl；
///   * 普通键按下发 down、抬起发 up：按住方向键光标才会连续移动。
/// 状态机在 [InputPadState]（纯 Dart，可单测），本类只负责把手势喂给它。
class SessionInputPad extends StatefulWidget {
  const SessionInputPad({
    super.key,
    required this.enabled,
    required this.onInput,
    this.modifiers,
  });

  final bool enabled;
  final int Function(DesktopInputEvent) onInput;

  /// 与全键盘通道共用的修饰键状态；null 时自建（单独测试用）。
  final SharedModifierState? modifiers;

  @override
  State<SessionInputPad> createState() => _SessionInputPadState();
}

class _SessionInputPadState extends State<SessionInputPad> {
  late InputPadState _keys;

  @override
  void initState() {
    super.initState();
    _keys = InputPadState(sharedModifiers: widget.modifiers);
  }

  // scan_code 采用 PC/AT Set-1 make code，与 CLI 的 A=0x1E 口径一致。
  // 方向键是 E0 前缀键，必须带扩展位（0x4B|0x0100）：漏掉会被对端注入成小键盘 4/6/8/2。
  static const List<_KeySpec> _keySpecs = <_KeySpec>[
    _KeySpec('←', 'ArrowLeft', 0x4B | scancodeExtendedBit),
    _KeySpec('↓', 'ArrowDown', 0x50 | scancodeExtendedBit),
    _KeySpec('↑', 'ArrowUp', 0x48 | scancodeExtendedBit),
    _KeySpec('→', 'ArrowRight', 0x4D | scancodeExtendedBit),
    _KeySpec('Enter', 'Enter', 0x1C),
    _KeySpec('Esc', 'Escape', 0x01),
    _KeySpec('Space', 'Space', 0x39),
    _KeySpec('A', 'A', 0x1E),
    _KeySpec('W', 'W', 0x11),
    _KeySpec('S', 'S', 0x1F),
    _KeySpec('D', 'D', 0x20),
    _KeySpec('Ctrl', 'Ctrl', 0x1D, modifier: true),
    _KeySpec('Shift', 'Shift', 0x2A, modifier: true),
    _KeySpec('Alt', 'Alt', 0x38, modifier: true),
  ];

  /// 会话断开（enabled 由 true 变 false）时把本地仍锁着/按着的键抬起。
  ///
  /// 对端的 releaseAllInput 只清远端；本地 InputPadState 若不清，重连后第一次点 Ctrl
  /// 会走「解锁」分支，用户看到的是「键盘反了」。这里在状态切换的瞬间补齐。
  @override
  void didUpdateWidget(SessionInputPad oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.enabled && !widget.enabled) {
      // 这里不调 setState：本 widget 正在重建中，状态清空后本次 build 就会反映出来。
      for (final DesktopInputEvent event in _keys.releaseAll()) {
        widget.onInput(event);
      }
    }
  }

  @override
  void dispose() {
    // 只清本地状态：会话侧断开由网关的 releaseAllInput 兜底，此处再发事件已无意义。
    _keys.releaseAll();
    super.dispose();
  }

  /// 转发事件；只有可见状态（锁定态）变化时才重建，避免按住方向键时无谓重绘。
  void _emit(List<DesktopInputEvent> events, {bool refresh = false}) {
    for (final DesktopInputEvent event in events) {
      widget.onInput(event);
    }
    if (refresh && mounted) {
      setState(() {});
    }
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Card(
      key: const Key('sessionInputPad'),
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              children: <Widget>[
                Icon(
                  Icons.mouse_outlined,
                  size: 18,
                  color: theme.colorScheme.primary,
                ),
                const SizedBox(width: 8),
                Text('远程输入', style: theme.textTheme.titleMedium),
                // 粘滞修饰键不自动释放，必须让人一眼看到「Ctrl 还按着」，
                // 否则用户会以为键盘坏了（输入全被当成 Ctrl 组合键）。
                if (_keys.hasLockedModifiers) ...<Widget>[
                  const SizedBox(width: 12),
                  Flexible(
                    child: Text(
                      '${_lockedModifierLabels()} 已按下',
                      key: const Key('sessionKeyModifierHint'),
                      overflow: TextOverflow.ellipsis,
                      style: theme.textTheme.bodySmall?.copyWith(
                        color: theme.colorScheme.primary,
                        fontWeight: FontWeight.w600,
                      ),
                    ),
                  ),
                ],
                const Spacer(),
                Text(
                  widget.enabled ? '已连接 · 可操作' : '未连接 · 已禁用',
                  style: theme.textTheme.bodySmall,
                ),
              ],
            ),
            const SizedBox(height: 12),
            SizedBox(
              height: 160,
              child: LayoutBuilder(
                builder: (BuildContext context, BoxConstraints constraints) {
                  return Listener(
                    key: const Key('sessionMouseArea'),
                    behavior: HitTestBehavior.opaque,
                    onPointerDown:
                        widget.enabled
                            ? (PointerDownEvent event) =>
                                _onDown(event, constraints)
                            : null,
                    onPointerMove:
                        widget.enabled
                            ? (PointerMoveEvent event) =>
                                _onMove(event, constraints)
                            : null,
                    onPointerUp:
                        widget.enabled ? (PointerUpEvent _) => _onUp() : null,
                    // 指针在窗口外抬起、被系统抢走（Alt+Tab/UAC）时走 cancel：
                    // 没有这条兜底，被控端会一直按着左键拖拽。
                    onPointerCancel:
                        widget.enabled
                            ? (PointerCancelEvent _) => _onUp()
                            : null,
                    onPointerSignal: widget.enabled ? _onSignal : null,
                    child: Container(
                      decoration: BoxDecoration(
                        color:
                            widget.enabled
                                ? theme.colorScheme.surfaceContainerHighest
                                : theme.colorScheme.surfaceContainerLowest,
                        borderRadius: BorderRadius.circular(8),
                        border: Border.all(
                          color: theme.colorScheme.outlineVariant,
                        ),
                      ),
                      alignment: Alignment.center,
                      child: Text(
                        widget.enabled
                            ? '点击 / 拖动以移动远程鼠标 · 滚轮滚动'
                            : '会话未连接，输入已禁用',
                        style: theme.textTheme.bodySmall,
                      ),
                    ),
                  );
                },
              ),
            ),
            const SizedBox(height: 12),
            Wrap(
              spacing: 8,
              runSpacing: 8,
              children: <Widget>[
                for (final _KeySpec spec in _keySpecs)
                  _KeyCap(
                    key: Key('sessionKey${spec.name}'),
                    label: spec.label,
                    locked:
                        spec.modifier && _keys.isModifierLocked(spec.scanCode),
                    enabled: widget.enabled,
                    // 用 Listener 而不是 GestureDetector：需要精确的 pointer id 来配对
                    // down/up（多指、拖出按钮外松手都靠它），GestureDetector 的 tap 语义
                    // 会在指针移出区域后直接 cancel，拿不到「哪根手指抬起」。
                    onDown:
                        (int pointer) => _emit(
                          _onKeyDown(pointer, spec),
                          refresh: spec.modifier,
                        ),
                    // 普通键抬起不触发重建：按住方向键期间只有按下那一次需要重绘。
                    onUp: (int pointer) => _emit(_keys.releaseKey(pointer)),
                  ),
              ],
            ),
          ],
        ),
      ),
    );
  }

  List<DesktopInputEvent> _onKeyDown(int pointer, _KeySpec spec) {
    // 修饰键走粘滞切换，与指针 id 无关：它的生命周期由用户两次点击决定，不是「按住」。
    if (spec.modifier) {
      return _keys.toggleModifier(spec.scanCode);
    }
    return _keys.pressKey(pointer, spec.scanCode);
  }

  String _lockedModifierLabels() => _keySpecs
      .where(
        (_KeySpec spec) =>
            spec.modifier && _keys.isModifierLocked(spec.scanCode),
      )
      .map((_KeySpec spec) => spec.label)
      .join(' + ');

  void _onDown(PointerDownEvent event, BoxConstraints constraints) {
    // 顺序必须「先移动再按下」：反过来的话，光标还在上一次的位置时就先落了左键，
    // 会在旧坐标产生一次误点击（点在了用户没想点的东西上）。
    _onMove(event, constraints);
    widget.onInput(
      const DesktopInputEvent(
        kind: desktopInputMouseButton,
        button: desktopButtonLeft,
        down: true,
      ),
    );
  }

  void _onMove(PointerEvent event, BoxConstraints constraints) {
    widget.onInput(
      DesktopInputEvent(
        kind: desktopInputMouseMove,
        xNorm: _normalize(event.localPosition.dx, constraints.maxWidth),
        yNorm: _normalize(event.localPosition.dy, constraints.maxHeight),
      ),
    );
  }

  void _onUp() {
    widget.onInput(
      const DesktopInputEvent(
        kind: desktopInputMouseButton,
        button: desktopButtonLeft,
        down: false,
      ),
    );
  }

  void _onSignal(PointerSignalEvent event) {
    if (event is! PointerScrollEvent) {
      return;
    }
    final int delta = -(event.scrollDelta.dy).round();
    if (delta == 0) {
      return;
    }
    widget.onInput(
      DesktopInputEvent(kind: desktopInputMouseWheel, wheel: delta),
    );
  }

  static int _normalize(double value, double extent) {
    if (!extent.isFinite || extent <= 0) {
      return 0;
    }
    final double ratio = (value / extent).clamp(0.0, 1.0);
    return (ratio * 10000).round().clamp(0, 10000);
  }
}

class _KeySpec {
  const _KeySpec(this.label, this.name, this.scanCode, {this.modifier = false});

  final String label;
  final String name;
  final int scanCode;
  final bool modifier;
}

/// 键帽：自己画边框与背景，不用 [OutlinedButton]。
///
/// 原因：`OutlinedButton.onPressed` 是一次性语义（tap 完成才回调），拿不到「按住期间」
/// 和「指针取消」；而我们需要 down/up 严格配对（拖出键帽后松手也必须发 up，
/// 否则被控端卡键）。所以换成 [Listener] + 自绘外观，视觉上与禁用态保持一致。
class _KeyCap extends StatelessWidget {
  const _KeyCap({
    super.key,
    required this.label,
    required this.locked,
    required this.enabled,
    required this.onDown,
    required this.onUp,
  });

  final String label;
  final bool locked;
  final bool enabled;
  final void Function(int pointer) onDown;
  final void Function(int pointer) onUp;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ColorScheme colors = theme.colorScheme;
    final Color borderColor =
        !enabled
            ? colors.outlineVariant
            : locked
            ? colors.primary
            : colors.outline;
    final Color background =
        !enabled
            ? Colors.transparent
            : locked
            ? colors.primaryContainer
            : colors.surfaceContainerHighest;
    final Color textColor =
        !enabled
            ? colors.onSurface.withValues(alpha: 0.38)
            : locked
            ? colors.onPrimaryContainer
            : colors.onSurface;
    return SizedBox(
      width: 64,
      height: 36,
      child: Listener(
        behavior: HitTestBehavior.opaque,
        onPointerDown:
            enabled ? (PointerDownEvent event) => onDown(event.pointer) : null,
        // up 与 cancel 都发抬起：cancel 覆盖「按住键帽拖出后松手」「系统抢走指针」，
        // 这是防卡键的关键路径，不能省。
        onPointerUp:
            enabled ? (PointerUpEvent event) => onUp(event.pointer) : null,
        onPointerCancel:
            enabled ? (PointerCancelEvent event) => onUp(event.pointer) : null,
        child: DecoratedBox(
          decoration: BoxDecoration(
            color: background,
            borderRadius: BorderRadius.circular(8),
            border: Border.all(color: borderColor, width: locked ? 2 : 1),
          ),
          child: Center(
            child: Text(
              label,
              style: TextStyle(fontSize: 12, color: textColor),
            ),
          ),
        ),
      ),
    );
  }
}
