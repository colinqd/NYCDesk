// 会话浮动控制面板：目标屏 / 连接详情 / 键盘输入三合一。
//
// 为什么是浮动的，而不是会话页里再占一栏：会话页的主体是远端画面，任何固定栏都在抢
// 画面像素；而「现在连的是哪台、切到哪块屏、给对面打一段字」这三件事又随时要用。
// 浮层能同时满足两边，代价是它必须自己解决三件事——可拖动、可收起、位置能记住。
//
// 位置用**归一化坐标**（0..1 的视口比例）而不是像素：窗口大小、显示器不同时，
// 像素坐标会让面板跑到屏幕外；比例坐标在缩放窗口后仍然落在「左上角附近」。
//
// 默认放在左上角：会话页右上角是画面工具栏（缩放/锁定/重置），两个浮层叠在同一角
// 只会互相挡住——用户第一次打开面板就点不到锁定按钮，这不是"可拖动"能解释的。
// 记住的是左上角（不是中心）：面板高度随内容变化，用中心对齐会在收起/展开时跳一下。
//
// 拖动与收起的落盘是本机体验偏好，坏了只影响体验：解析失败一律回默认值并留一条日志
// （与 desktop-settings.json 同一条纪律），绝不因此挡住会话页。

import 'media_lanes.dart';
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';

import '../../native/ffi.dart';
import '../media/audio_player_win.dart';
import '../pairing/pairing_gateway.dart';
import 'lock_screen_controller.dart';
import 'privacy_mute_link.dart';
import 'privacy_screen_controller.dart';
import 'remote_unlock_controller.dart';
import 'unlock_service_controller.dart';
import '../shell/info_tip.dart';
import '../settings/desktop_settings.dart';
import '../theme/desktop_theme.dart';
import '../clipboard/clipboard.dart';
import '../clipboard/clipboard_ui.dart';
import '../transfer/file_transfer.dart';
import '../transfer/file_transfer_ui.dart';

/// 面板布局文件的 schema。不认识的版本整体回默认值。
const int kControlPanelSchema = 1;

/// 面板在视口里的位置（左上角，归一化 0..1）与是否收起。
class ControlPanelLayout {
  const ControlPanelLayout({this.x = 0.02, this.y = 0.04, this.collapsed = false});

  /// 左上角 x / 视口宽度；0 = 紧贴左缘。
  final double x;

  /// 左上角 y / 视口高度；0 = 紧贴上缘。
  final double y;

  /// 收起后只剩标题栏（保留拖动把手与状态一行）。
  final bool collapsed;

  ControlPanelLayout copyWith({double? x, double? y, bool? collapsed}) => ControlPanelLayout(
        x: x ?? this.x,
        y: y ?? this.y,
        collapsed: collapsed ?? this.collapsed,
      );

  /// 夹进 0..1。越界值来自手改文件或窗口剧烈缩放，不能让它把面板画到看不见的地方。
  ControlPanelLayout clamped() => ControlPanelLayout(
        x: x.isFinite ? x.clamp(0.0, 1.0) : 0.02,
        y: y.isFinite ? y.clamp(0.0, 1.0) : 0.04,
        collapsed: collapsed,
      );

  /// 落盘键名用 `left`/`top` 而不是 `x`/`y`：`x`/`y` 是本仓库协议里已废弃的
  /// 未归一化坐标键名（见 input_pipeline 那次事故），门禁与人都容易把两者混为一谈。
  Map<String, Object?> toJson() => <String, Object?>{
        'schema': kControlPanelSchema,
        'left': x,
        'top': y,
        'collapsed': collapsed,
      };

  /// 宽松解析：任何一处不合法都回到默认布局（并说明原因）。
  static ControlPanelLayout decode(String? text, {void Function(String reason)? onProblem}) {
    if (text == null || text.trim().isEmpty) {
      return const ControlPanelLayout();
    }
    try {
      final Object? raw = jsonDecode(text);
      if (raw is! Map<String, Object?>) {
        onProblem?.call('面板布局不是 JSON 对象，已用默认位置');
        return const ControlPanelLayout();
      }
      final Object? schema = raw['schema'];
      if (schema is int && schema > kControlPanelSchema) {
        onProblem?.call('面板布局 schema=$schema 比本版本新，已用默认位置');
        return const ControlPanelLayout();
      }
      final Object? x = raw['left'];
      final Object? y = raw['top'];
      final Object? collapsed = raw['collapsed'];
      return ControlPanelLayout(
        x: x is num ? x.toDouble() : 0.02,
        y: y is num ? y.toDouble() : 0.04,
        collapsed: collapsed is bool ? collapsed : false,
      ).clamped();
    } on FormatException {
      onProblem?.call('面板布局不是合法 JSON，已用默认位置');
      return const ControlPanelLayout();
    }
  }

  String encode() => jsonEncode(toJson());
}

/// 面板布局的读写面。测试注入内存实现，真实进程注入文件实现。
abstract class ControlPanelLayoutStore {
  Future<ControlPanelLayout> load();
  Future<void> save(ControlPanelLayout layout);
}

/// 纯内存实现：没有可写目录时用它，行为与"记住了但只在这次进程里"一致。
class MemoryControlPanelLayoutStore implements ControlPanelLayoutStore {
  MemoryControlPanelLayoutStore([this._layout = const ControlPanelLayout()]);

  ControlPanelLayout _layout;

  @override
  Future<ControlPanelLayout> load() async => _layout;

  @override
  Future<void> save(ControlPanelLayout layout) async {
    _layout = layout;
  }
}

/// 文件实现：与 desktop-settings.json 同目录的 `session-panel.json`。
///
/// 为什么不塞进 desktop-settings.json：那份是"设置页显示的偏好"，被设置页整体读写；
/// 面板位置每拖动一次就写一次，混在一起会让设置页的保存把位置冲掉（反过来也是）。
class FileControlPanelLayoutStore implements ControlPanelLayoutStore {
  FileControlPanelLayoutStore({required SettingsPaths settings})
      : _path = _siblingPath(settings.path);

  final String _path;

  String get path => _path;

  /// 目录走平台路径 API，不切字符串：手切分隔符遇上另一侧的斜杠就会退到 `.`
  /// （NYCD-179 的同一种形状，见 `ServerBookPaths.directory`）。
  static String _siblingPath(String settingsPath) =>
      '${File(settingsPath).parent.path}${Platform.pathSeparator}session-panel.json';

  @override
  Future<ControlPanelLayout> load() async {
    final File file = File(_path);
    if (!await file.exists()) {
      return const ControlPanelLayout();
    }
    try {
      return ControlPanelLayout.decode(await file.readAsString(), onProblem: debugPrint);
    } on FileSystemException catch (error) {
      debugPrint('[nycdesk] 面板布局读取失败：${error.message}');
      return const ControlPanelLayout();
    }
  }

  @override
  Future<void> save(ControlPanelLayout layout) async {
    try {
      final File file = File(_path);
      await file.parent.create(recursive: true);
      await file.writeAsString(layout.encode(), flush: true);
    } on FileSystemException catch (error) {
      // 写不进去不是会话的错：位置不记得而已，不打断用户正在做的事。
      debugPrint('[nycdesk] 面板布局保存失败：${error.message}');
    }
  }
}

/// 浮动面板本体。
///
/// 全部状态由外部给：布局（位置/收起）由会话页持有并落盘，连接与输入由网关/控制器给。
/// 面板自己不持有任何会话状态，重连、重建都只是换一次入参。
class ControlPanel extends StatefulWidget {
  const ControlPanel({
    super.key,
    required this.layout,
    required this.onLayoutChanged,
    required this.session,
    this.live,
    this.displays = const <RemoteDisplay>[],
    this.selectedDisplayId = 0,
    this.onSelectDisplay,
    this.onText,
    this.textEnabled = false,
    this.textDisabledHint = '文本通道不可用',
    this.transfer,
    this.clipboard,
    this.audio,
    this.hostAudio,
    this.privacyScreen,
    this.privacyMuteLink,
    this.lockScreen,
    this.unlockService,
    this.remoteUnlock,
    this.onRequestUnlockServiceToggle,
    this.media,
    this.onToggleLane,
    this.mediaEnabled = false,
    this.onOpenFileManager,
    this.textureTip,
    this.sessionError,
  });

  /// 当前布局（左上角归一化 + 收起）。
  final ControlPanelLayout layout;

  /// 拖动/收起之后回调；会话页负责落盘。
  final ValueChanged<ControlPanelLayout> onLayoutChanged;

  final SessionSummary session;
  final SessionLiveState? live;

  /// 纹理排障读数（NYCD-176 会话卡 trailing 的收编处）。null = 没有可说的
  /// （会话页不给就不显示）。
  final String? textureTip;

  /// 会话级失败/重连失败原因（NYCD-450，439 残留）：胶囊里单行省略，完整文案住在这里。
  final String? sessionError;

  final List<RemoteDisplay> displays;
  final int selectedDisplayId;

  /// 切屏入口；null = 当前网关没有多屏通道（不给一个按下去只会失败的菜单）。
  final ValueChanged<int>? onSelectDisplay;

  /// 文本注入（`session.text`）；null = 本会话没有文本通道。
  final void Function(String text, int replaceLen)? onText;

  /// 文本通道此刻是否可用（会话在跑、不是模拟会话）。
  final bool textEnabled;

  /// 文本通道不可用时的提示：不可用有三种成因（没有通道 / 还没接管键盘 / 没开本机输入法），
  /// 一律写「文本通道不可用」会让用户以为功能坏了。
  final String textDisabledHint;

  /// 文件互传。null = 本会话没有互传通道（不给一个按下去永远失败的入口）。
  final FileTransferController? transfer;

  /// 剪贴板（schema_rev 34）。null = 本版本没有这条通道，整块不显示。
  final ClipboardController? clipboard;

  // 摄像头开关不在这里：COL-254 起它和声音/远程桌面/静音一起放在画面右上角的
  // 会话工具栏里。同一件事（看对端摄像头）在界面上只能有一个入口。

  /// 声音（听被控端麦克风）。null = 本版本没有播放能力。
  final AudioController? audio;

  /// 被控端外放静音（远端静音，不是关本端播放）。null = 本版本没有静音通道。
  final HostAudioController? hostAudio;

  /// 隐私屏（v1.32，schema_rev 12）。null = 本版本没有这条通道，整块不显示。
  final PrivacyScreenController? privacyScreen;

  /// 隐私屏 ↔ 被控端外放静音联动（NYCD-468）。null = 没有静音通道（不显示联动开关）。
  final PrivacyMuteLink? privacyMuteLink;

  /// 锁屏远端（v1.34，schema_rev 12/13/32）。null = 本版本没有这条通道，整块不显示。
  final LockScreenController? lockScreen;

  /// 被控端解锁服务（v1.35，schema_rev 14）。null = 本版本没有这条通道，整块不显示。
  final UnlockServiceController? unlockService;

  /// 远程解锁（v1.36，schema_rev 14）。null 或不可用时整行不显示。
  final RemoteUnlockController? remoteUnlock;

  /// 点「启停被控端解锁服务」开关时的入口（由会话页弹二次确认，确认后才发 set）。
  /// null = 没有确认入口：开关置灰（不绕过二次确认直接启停被控端 SYSTEM 服务）。
  final ValueChanged<bool>? onRequestUnlockServiceToggle;

  /// 五条通道的本地状态（远程桌面 / 声音 / 摄像头 / 静音）：Android 会话控制页那一张
  /// 「通道」卡在桌面上的对应物。null = 这个网关没有媒体通道（测试/模拟会话）。
  final MediaLanes? media;
  /// 通道行此刻能不能点：会话没连上、或这一路正在启动时一律置灰。
  /// 判据与画面工具栏同一条（`sessionConnected && !isStarting`），不另立一份。
  final bool mediaEnabled;

  /// 切一条通道（与工具栏那几个图标走同一个方法）：点击与回执只有一条路。
  final Future<void> Function(MediaLane lane)? onToggleLane;

  /// 「文件」那一行：打开文件管理（本机 ↔ 被控端互传）。与 Android 的「打开」按钮同一件事。
  final VoidCallback? onOpenFileManager;

  /// 面板宽度。窄于 260 时三行详情会开始折行，宽于 380 又白占画面。
  static const double width = 312;

  @override
  State<ControlPanel> createState() => _ControlPanelState();
}

class _ControlPanelState extends State<ControlPanel> {
  final TextEditingController _text = TextEditingController();
  final FocusNode _textFocus = FocusNode();

  @override
  void dispose() {
    _text.dispose();
    _textFocus.dispose();
    super.dispose();
  }

  /// 发送文本框里的内容。发送成功后清空：失败时保留（用户可以直接再点一次）。
  void _sendText() {
    final void Function(String, int)? send = widget.onText;
    if (send == null) {
      return;
    }
    final String text = _text.text;
    if (text.isEmpty) {
      return;
    }
    send(text, 0);
    _text.clear();
  }

  /// 拖动起点与累计位移。
  ///
  /// 为什么不用"每次 onPanUpdate 在当前布局上加一点"：调用方可能不立即把新布局回灌
  /// （页面要 setState、还要落盘），于是同一帧里的多个 move 事件都基于同一个旧值，
  /// 位移被吃掉大半。以起点为基准累计，任何一方丢帧都不影响最终位置。
  ControlPanelLayout? _dragOrigin;
  Offset _dragTotal = Offset.zero;

  void _beginDrag() {
    _dragOrigin = widget.layout;
    _dragTotal = Offset.zero;
  }

  void _drag(Offset delta, Size viewport) {
    if (viewport.width <= 0 || viewport.height <= 0) {
      return;
    }
    final ControlPanelLayout origin = _dragOrigin ?? widget.layout;
    _dragTotal += delta;
    final double x = (origin.x + _dragTotal.dx / viewport.width).clamp(0.0, 1.0);
    final double y = (origin.y + _dragTotal.dy / viewport.height).clamp(0.0, 1.0);
    widget.onLayoutChanged(origin.copyWith(x: x, y: y));
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return LayoutBuilder(
      builder: (BuildContext context, BoxConstraints constraints) {
        final Size viewport = Size(constraints.maxWidth, constraints.maxHeight);
        // 位置按归一化比例落到像素；再夹一次"至少留一块在视口里"，
        // 保证拖到边角、或窗口变小之后标题栏（唯一的拖动把手）仍然够得着。
        final double left = (widget.layout.x * viewport.width)
            .clamp(0.0, (viewport.width - 140).clamp(0.0, double.infinity));
        final double top = (widget.layout.y * viewport.height)
            .clamp(0.0, (viewport.height - 48).clamp(0.0, double.infinity));
        return Stack(
          children: <Widget>[
            Positioned(
              left: left,
              top: top,
              width: ControlPanel.width.clamp(200.0, viewport.width),
              // 内容比视口还高的窗口（缩小过的会话窗、小屏）里必须有上界：无界高度下
              // Flexible 取内容高度、ScrollView 等于没开，底部按钮会掉出视口点不到。
              child: ConstrainedBox(
                constraints: BoxConstraints(
                  maxHeight: (viewport.height - top).clamp(0.0, double.infinity),
                ),
                child: Material(
                  key: const Key('controlPanel'),
                elevation: 8,
                borderRadius: BorderRadius.circular(10),
                color: theme.colorScheme.surface,
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: <Widget>[
                    _buildHeader(theme, viewport),
                    if (!widget.layout.collapsed) ...<Widget>[
                      const Divider(height: 1),
                      Flexible(
                        child: SingleChildScrollView(
                          padding: const EdgeInsets.fromLTRB(12, 8, 12, 12),
                          child: Column(
                            crossAxisAlignment: CrossAxisAlignment.stretch,
                            children: <Widget>[
                              _buildDisplaySection(theme),
                              const SizedBox(height: 10),
                              _buildDetailsSection(theme),
                              const SizedBox(height: 10),
                              _buildTextSection(theme),
                              const SizedBox(height: 10),
                              _buildChannels(theme),
                              if (widget.privacyScreen != null ||
                                  widget.lockScreen != null ||
                                  widget.unlockService != null ||
                                  widget.remoteUnlock != null) ...<Widget>[
                                const SizedBox(height: 10),
                                _buildRemoteControl(theme),
                              ],
                              if (widget.transfer != null) ...<Widget>[
                                const SizedBox(height: 10),
                                _buildTransfer(),
                              ],
                              if (widget.clipboard != null) ...<Widget>[
                                const SizedBox(height: 10),
                                _buildClipboard(),
                              ],
                            ],
                          ),
                        ),
                      ),
                    ],
                  ],
                ),
                ),
              ),
            ),
          ],
        );
      },
    );
  }

  Widget _buildHeader(ThemeData theme, Size viewport) {
    final bool collapsed = widget.layout.collapsed;
    return GestureDetector(
      key: const Key('controlPanelDragHandle'),
      behavior: HitTestBehavior.opaque,
      onPanStart: (DragStartDetails _) => _beginDrag(),
      onPanUpdate: (DragUpdateDetails details) => _drag(details.delta, viewport),
      onPanEnd: (DragEndDetails _) => _dragOrigin = null,
      child: Padding(
        padding: const EdgeInsets.fromLTRB(12, 6, 4, 6),
        child: Row(
          children: <Widget>[
            Icon(Icons.drag_indicator, size: 16, color: theme.colorScheme.outline),
            const SizedBox(width: 4),
            Expanded(
              child: Text(
                collapsed ? _collapsedLabel() : '控制面板',
                key: const Key('controlPanelTitle'),
                style: theme.textTheme.titleSmall,
                overflow: TextOverflow.ellipsis,
              ),
            ),
            IconButton(
              key: const Key('controlPanelCollapse'),
              tooltip: collapsed ? '展开控制面板' : '收起控制面板',
              iconSize: 18,
              visualDensity: VisualDensity.compact,
              onPressed: () => widget
                  .onLayoutChanged(widget.layout.copyWith(collapsed: !collapsed)),
              icon: Icon(collapsed ? Icons.expand_more : Icons.expand_less),
            ),
          ],
        ),
      ),
    );
  }

  /// 收起时标题里保留最要紧的两个信息：连没连上、目标是哪块屏。
  /// 「收起了就什么都看不见」会让用户以为面板没在工作。
  String _collapsedLabel() {
    final String transport = widget.session.transportLabel;
    final String display = _currentDisplay()?.label ?? '单屏';
    return '控制面板 · $transport · $display';
  }

  RemoteDisplay? _currentDisplay() {
    for (final RemoteDisplay display in widget.displays) {
      if (display.value == widget.selectedDisplayId) {
        return display;
      }
    }
    return widget.displays.isEmpty ? null : widget.displays.first;
  }

  Widget _buildDisplaySection(ThemeData theme) {
    final RemoteDisplay? current = _currentDisplay();
    final bool switchable = widget.displays.length > 1 && widget.onSelectDisplay != null;
    // 值一侧一律放进 Expanded：屏表标签长度不受控（"屏2 2560×1440 · 125%"），
    // 固定宽度下会让整行溢出——面板宽度是固定的，溢出只会被画成黄黑条。
    final Widget value = switchable
        ? PopupMenuButton<int>(
            key: const Key('sessionDisplayMenu'),
            tooltip: '目标屏：${current?.label ?? ''}',
            onSelected: (int value) => widget.onSelectDisplay!.call(value),
            itemBuilder: (BuildContext context) => <PopupMenuEntry<int>>[
              for (final RemoteDisplay display in widget.displays)
                PopupMenuItem<int>(value: display.value, child: Text(display.label)),
            ],
            child: Text(
              current?.label ?? '—',
              key: const Key('sessionDisplayLabel'),
              overflow: TextOverflow.ellipsis,
              style: theme.textTheme.bodySmall?.copyWith(
                decoration: TextDecoration.underline,
                decorationStyle: TextDecorationStyle.dotted,
              ),
            ),
          )
        : Text(
            widget.displays.isEmpty ? '主屏（对端未上报屏表）' : (current?.label ?? '主屏'),
            key: const Key('sessionDisplayLabel'),
            style: theme.textTheme.bodySmall,
            overflow: TextOverflow.ellipsis,
          );
    return Row(
      children: <Widget>[
        Icon(Icons.monitor, size: 16, color: theme.colorScheme.outline),
        const SizedBox(width: 6),
        Text('目标屏', style: theme.textTheme.labelLarge),
        const SizedBox(width: 8),
        Expanded(child: Align(alignment: Alignment.centerRight, child: value)),
      ],
    );
  }

  /// 连接详情。
  ///
  /// 措辞与原来那张统计卡逐字一致（`输入延迟：7 ms` / `注入被拒：3`）：这些数字是用户
  /// 在一次「点了没反应」之后唯一能对着排查的东西，换个写法等于让老的排查笔记失效。
  /// 地址与纹理读数**住在这里**（NYCD-433 批 1：页面上的会话卡随舞台化退役，
  /// 「连的是谁」由本节持有）；帧级错误**不在这里**——它属于画面，由画面上的
  /// 横幅显示，同一句话出现两次会让"到底哪个是主"变成新的困惑。
  Widget _buildDetailsSection(ThemeData theme) {
    final SessionLiveState? live = widget.live;
    final int rtt = live?.inputRttMs ?? 0;
    final int rejected = live?.inputRejected ?? 0;
    final int deliveryErrors = live?.inputDeliveryErrors ?? 0;
    final int? width = live?.remoteWidth ?? widget.session.remoteWidth;
    final int? height = live?.remoteHeight ?? widget.session.remoteHeight;
    final int fps = live?.receivedFps ?? 0;
    final bool blocked = rejected + deliveryErrors > 0;
    final TextStyle? warn = blocked
        ? theme.textTheme.bodySmall?.copyWith(
            color: theme.colorScheme.error, fontWeight: FontWeight.w600)
        : theme.textTheme.bodySmall;
    final bool tls = widget.session.transport == SessionTransport.tls;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Text('连接详情', style: theme.textTheme.labelLarge),
        const SizedBox(height: 2),
        // 地址与设备名从会话页那张 meta 卡收编过来（舞台化后页面本体不再有卡）：
        // 连不上的时候，用户能对着排查的"它连的是谁"只剩这一处。
        Row(
          children: <Widget>[
            Expanded(
              child: Text(
                '${widget.session.host}:${widget.session.port} · ${widget.session.deviceName}',
                key: const Key('controlPanelAddress'),
                style: theme.textTheme.bodySmall,
                overflow: TextOverflow.ellipsis,
              ),
            ),
            // 纹理编号是排障读数的细节，不占正文（NYCD-176）。
            if (widget.textureTip != null)
              InfoTip(
                key: const Key('sessionTextureTip'),
                message: widget.textureTip!,
              ),
          ],
        ),
        Text(
          tls
              ? 'TLS 1.3 · 服务端 pin 已校验'
              : '明文（未加密）· pin 未校验',
          key: const Key('controlPanelTransport'),
          style: theme.textTheme.bodySmall?.copyWith(
            color: tls ? null : theme.colorScheme.error,
          ),
        ),
        // 经信令连上时补一条「最终走哪条路」（直连 / 打洞 / 中继）与服务端 pin 校验结果：
        // 这两件事在进程日志里都没有，而连接页在被会话页替换之后就不在了（NYCD-189）。
        if (widget.session.signaling != null)
          Text(
            _signalingSummary(widget.session.signaling!),
            key: const Key('controlPanelChannel'),
            style: theme.textTheme.bodySmall,
          ),
        if (widget.sessionError != null && widget.sessionError!.isNotEmpty) ...<Widget>[
          const SizedBox(height: 4),
          Text(
            '失败原因',
            style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.error),
          ),
          Text(
            widget.sessionError!,
            key: const Key('controlPanelSessionError'),
            style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
          ),
        ],
        Text(
          width == null ? '画面：等待首帧' : '画面：$width×$height',
          key: const Key('controlPanelFrame'),
          style: theme.textTheme.bodySmall,
        ),
        Text(fps > 0 ? '帧率：$fps fps' : '帧率：—',
            key: const Key('controlPanelFps'), style: theme.textTheme.bodySmall),
        Text(rtt > 0 ? '输入延迟：$rtt ms' : '输入延迟：—',
            key: const Key('sessionInputRtt'), style: theme.textTheme.bodySmall),
        Text('注入被拒：$rejected',
            key: const Key('sessionInputRejected'), style: warn),
        Text('投递失败：$deliveryErrors',
            key: const Key('sessionInputDeliveryErrors'), style: warn),
        if (blocked)
          Padding(
            padding: const EdgeInsets.only(top: 4),
            child: Text(
              '可能因权限被系统拦截（UIPI）：被控端目标窗口以管理员权限运行时，'
              '非提权的主控端注入会被 Windows 静默丢弃',
              key: const Key('sessionInputBlockedHint'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          ),
      ],
    );
  }

  /// 本次通道那一行：通道 + 信令服务器 pin 的校验结果 + lookup 用时（只有真连过才有值）。
  String _signalingSummary(SignalingInfo info) {
    final String pin = info.serverPinVerified ? '信令服务器 pin 已校验' : '信令服务器 pin 未校验';
    final String lookup = info.lookupMs > 0 ? ' · lookup ${info.lookupMs}ms' : '';
    return '通道：${info.channelLabel} · $pin$lookup';
  }

  Widget _buildTextSection(ThemeData theme) {
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Row(
          children: <Widget>[
            Flexible(child: Text('键盘输入', style: theme.textTheme.labelLarge)),
            InfoTip(
              key: const Key('controlPanelTextTip'),
              message: '文本框每次点击发送一段；物理键盘与输入法在会话页获得焦点时直接生效。',
            ),
          ],
        ),
        const SizedBox(height: 4),
        Row(
          children: <Widget>[
            Expanded(
              child: TextField(
                key: const Key('controlPanelText'),
                controller: _text,
                focusNode: _textFocus,
                enabled: widget.textEnabled,
                style: theme.textTheme.bodyMedium,
                decoration: InputDecoration(
                  isDense: true,
                  hintText: widget.textEnabled ? '输入文本（Unicode 注入）' : widget.textDisabledHint,
                  border: const OutlineInputBorder(),
                ),
                onSubmitted: (String _) => _sendText(),
              ),
            ),
            const SizedBox(width: 6),
            IconButton(
              key: const Key('controlPanelSend'),
              tooltip: '发送这段文本',
              onPressed: widget.textEnabled ? _sendText : null,
              icon: const Icon(Icons.send, size: 18),
            ),
          ],
        ),
      ],
    );
  }

  /// 「通道」卡：与 Android 会话控制页同一张表、同一个顺序
  /// （远程桌面 / 声音 / 摄像头 / 静音 / 文件）。
  ///
  /// 为什么桌面上要补这一块：桌面原来只有画面上那条浮动工具栏，四条通道是四枚图标，
  /// 「文件」是一个图标按钮 —— 用户得先认出图标才找得到。Android 那边是带文字的五行，
  /// 这次把桌面也拉平成同一张表（用户 2026-12-18：以 Android 主控页的布局与逻辑为基准）。
  /// 桌面特有的窗口管理（可拖可缩的会话页、独立的文件管理窗口、鼠标锁定）不受影响。
  Widget _buildChannels(ThemeData theme) {
    final MediaLanes? lanes = widget.media;
    final Future<void> Function(MediaLane lane)? toggle = widget.onToggleLane;
    final Widget audio = _buildAudioAndMute(theme);
    final bool hasRows = lanes != null && toggle != null;
    final bool hasFileEntry = widget.onOpenFileManager != null;
    final bool hasAudio = widget.audio != null || widget.hostAudio != null;
    if (!hasRows && !hasFileEntry && !hasAudio) {
      return const SizedBox.shrink();
    }
    return Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        // 只剩音频块时不给它扣「通道」这顶帽子：标题下面必须真的有通道行或文件入口，
        // 否则就是一个空标题（用户 2026-12-18：删完不许留空洞布局）。
        if (hasRows || hasFileEntry) ...<Widget>[
          Text(
            '通道',
            key: const Key('controlPanelChannels'),
            style: theme.textTheme.labelLarge,
          ),
          const SizedBox(height: 4),
        ],
        if (hasRows)
          // 只画桌面上真有实现的两路。声音/静音走 MediaLanes 时是空实现（begin 之后
          // 立刻 fail），而卡里 `_buildAudioAndMute` 那两个按钮才是真功能：同一个能力
          // 只允许一个入口、一套真相，所以这里不给它们再来一条开关。
          for (final (MediaLane lane, String label) in <(MediaLane, String)>[
            (MediaLane.desktop, '远程桌面'),
            (MediaLane.camera, '摄像头'),
          ])
            _buildChannelRow(lanes, lane, label, toggle),
        if (hasFileEntry)
          Align(
            alignment: Alignment.centerLeft,
            child: TextButton.icon(
              key: const Key('controlPanelFileManager'),
              onPressed: widget.onOpenFileManager,
              icon: const Icon(Icons.folder_open, size: 16),
              label: const Text('打开文件管理'),
            ),
          ),
        if (hasAudio) ...<Widget>[
          if (hasRows || hasFileEntry) const SizedBox(height: 8),
          audio,
        ],
      ],
    );
  }

  Widget _buildChannelRow(
    MediaLanes lanes,
    MediaLane lane,
    String label,
    Future<void> Function(MediaLane lane) toggle,
  ) {
    final MediaLaneStatus status = lanes.statusOf(lane);
    // 判据与画面工具栏同一条：没连上、或这一路正在启动时一律不可点。
    final bool enabled = widget.mediaEnabled && !status.isStarting;
    return SwitchListTile(
      key: Key('controlChannel_${lane.name}'),
      dense: true,
      contentPadding: EdgeInsets.zero,
      value: status.isOn,
      // 打开 = 这一路正在工作，与工具栏那枚图标同一个绿；默认的主题蓝在这套语言里
      // 表示"可以按的动作"，用在开关上会与"已开启"读成两种意思。
      activeTrackColor: kSuccess,
      onChanged: enabled ? (bool _) => unawaited(toggle(lane)) : null,
      title: Text(label),
      // starting 是「正在打开」，不是「不可用」：把进行中写成不可用会让用户以为这一路
      // 坏了（另外 reason 只对 failed 有意义，其余状态拿不到理由）。
      subtitle: switch (status.phase) {
        MediaLanePhase.off || MediaLanePhase.on => null,
        MediaLanePhase.starting => const Text('正在打开…'),
        MediaLanePhase.failed => Text(status.reason ?? '失败，可以再点一次'),
      },
    );
  }

  /// 声音与静音：两件**方向相反**的事，必须分两行写清。
  ///
  ///   * 声音 = 听被控端的麦克风（本端播放）；
  ///   * 静音 = 让被控端**本机的扬声器**安静（远端静音）。
  ///
  /// 合在一行或用一个"音量"图标，用户会以为关掉声音就等于让对方安静下来 ——
  /// 而对面房间里的人照样听得见。
  ///
  /// NYCD-433 批 1（D2）：这里的**动作按钮**搬去了常驻工具条（会话页入口深的
  /// 主诉）；面板留下的两行是**读数**——现在是什么状态、为什么不可用。一套真相
  /// 不变：按钮与读数听的是同一批控制器。
  Widget _buildAudioAndMute(ThemeData theme) {
    final AudioController? audio = widget.audio;
    final HostAudioController? hostAudio = widget.hostAudio;
    if (audio == null && hostAudio == null) {
      return const SizedBox.shrink();
    }
    return Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        if (audio != null)
          ListenableBuilder(
            listenable: audio,
            builder: (BuildContext context, Widget? _) {
              final bool unavailable = !audio.available;
              final bool on = audio.state == AudioState.on;
              final String status = unavailable
                  ? '本版本不支持在本机播放声音'
                  : switch (audio.state) {
                      AudioState.off => '听被控端的麦克风',
                      AudioState.starting => '正在打开：等被控端回报音频状态…',
                      AudioState.on => '正在听被控端麦克风（关闭即停止）',
                      AudioState.denied => '被控端没有允许使用音频',
                      AudioState.failed => '声音打不开，可以再试一次',
                    };
              final String? message = audio.message;
              return Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: <Widget>[
                  Row(
                    children: <Widget>[
                      Icon(Icons.volume_up,
                          size: 16,
                          // 在听 = 正在生效（绿）；还没开 = 可以按的动作（蓝）；没有能力 = 灰。
                          color: unavailable
                              ? theme.colorScheme.outline
                              : on
                                  ? kSuccess
                                  : theme.colorScheme.primary),
                      const SizedBox(width: 6),
                      const Text('声音'),
                    ],
                  ),
                  Text(
                    status,
                    key: const Key('controlPanelAudioStatus'),
                    style: theme.textTheme.bodySmall?.copyWith(
                      fontSize: 11,
                      // 文字用加深绿（kOkText）：kSuccess 在白底上只有 2.4:1，12px 文字读不清。
                      color: on ? kOkText : theme.colorScheme.outline,
                    ),
                  ),
                  if (message != null && message.isNotEmpty && audio.state != AudioState.off)
                    Text(
                      message,
                      key: const Key('controlPanelAudioMessage'),
                      style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.error),
                    ),
                ],
              );
            },
          ),
        if (audio != null && hostAudio != null) const SizedBox(height: 10),
        if (hostAudio != null)
          ListenableBuilder(
            listenable: hostAudio,
            builder: (BuildContext context, Widget? _) {
              final String? message = hostAudio.message;
              return Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: <Widget>[
                  Row(
                    children: <Widget>[
                      Icon(
                        hostAudio.muted ? Icons.volume_off : Icons.volume_mute,
                        size: 16,
                        color: hostAudio.unsupported
                            ? theme.colorScheme.outline
                            : hostAudio.muted
                                ? kSuccess
                                : theme.colorScheme.primary,
                      ),
                      const SizedBox(width: 6),
                      const Text('对方外放'),
                    ],
                  ),
                  Text(
                    hostAudio.statusText,
                    key: const Key('controlPanelHostAudioStatus'),
                    style: theme.textTheme.bodySmall?.copyWith(
                      fontSize: 11,
                      color: hostAudio.muted ? kOkText : theme.colorScheme.outline,
                    ),
                  ),
                  if (message != null && message.isNotEmpty)
                    Text(
                      message,
                      key: const Key('controlPanelHostAudioMessage'),
                      style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.error),
                    ),
                ],
              );
            },
          ),
      ],
    );
  }

  /// 远程控制：隐私屏（v1.32）+ 锁屏远端（v1.34）+ 被控端解锁服务（v1.35）+ 远程解锁（v1.36）。
  /// 动作入口在常驻工具条（与声音/静音同一条 D2 纪律），面板这里只放读数与失败原因 ——
  /// 同一件事在界面上只有一个按钮。解锁服务是带状态的开关，没有对应的单程工具条按钮，
  /// 入口就是这一行（文案写明「被控端」，与本机设置页的「远程解锁服务」区分）。
  Widget _buildRemoteControl(ThemeData theme) {
    final PrivacyScreenController? privacy = widget.privacyScreen;
    final PrivacyMuteLink? muteLink = widget.privacyMuteLink;
    final LockScreenController? lock = widget.lockScreen;
    final UnlockServiceController? unlock = widget.unlockService;
    final RemoteUnlockController? remoteUnlock = widget.remoteUnlock;
    if (privacy == null && lock == null && unlock == null && remoteUnlock == null) {
      return const SizedBox.shrink();
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Text(
          '远程控制',
          key: const Key('controlPanelRemoteControl'),
          style: theme.textTheme.labelLarge,
        ),
        if (privacy != null) ...<Widget>[
          const SizedBox(height: 4),
          ListenableBuilder(
            listenable: privacy,
            builder: (BuildContext context, Widget? _) => _buildPrivacyRow(theme, privacy),
          ),
        ],
        if (privacy != null && muteLink != null) ...<Widget>[
          const SizedBox(height: 4),
          ListenableBuilder(
            listenable: muteLink,
            builder: (BuildContext context, Widget? _) => _buildPrivacyMuteLinkRow(theme, muteLink),
          ),
        ],
        if (lock != null) ...<Widget>[
          const SizedBox(height: 6),
          ListenableBuilder(
            listenable: lock,
            builder: (BuildContext context, Widget? _) => _buildLockScreenRow(theme, lock),
          ),
        ],
        if (unlock != null) ...<Widget>[
          const SizedBox(height: 6),
          ListenableBuilder(
            listenable: unlock,
            builder: (BuildContext context, Widget? _) => _buildUnlockServiceRow(theme, unlock),
          ),
        ],
        if (remoteUnlock != null) ...<Widget>[
          const SizedBox(height: 6),
          ListenableBuilder(
            listenable: Listenable.merge(<Listenable?>[remoteUnlock, lock]),
            builder: (BuildContext context, Widget? _) =>
                remoteUnlock.available
                    ? _buildUnlockRow(theme, remoteUnlock, lock)
                    : const SizedBox.shrink(),
          ),
        ],
      ],
    );
  }

  Widget _buildPrivacyRow(ThemeData theme, PrivacyScreenController privacy) {
    final String? message = privacy.message;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Row(
          children: <Widget>[
            Icon(
              privacy.degraded ? Icons.visibility_off : Icons.privacy_tip_outlined,
              size: 16,
              color: privacy.on
                  ? (privacy.degraded ? const Color(0xFFF59E0B) : kSuccess)
                  : privacy.available
                      ? theme.colorScheme.primary
                      : theme.colorScheme.outline,
            ),
            const SizedBox(width: 6),
            const Text('隐私屏'),
          ],
        ),
        Text(
          privacy.statusText,
          key: const Key('controlPanelPrivacyStatus'),
          style: theme.textTheme.bodySmall?.copyWith(
            fontSize: 11,
            color: privacy.on ? kOkText : theme.colorScheme.outline,
          ),
        ),
        if (message != null && message.isNotEmpty)
          Text(
            message,
            key: const Key('controlPanelPrivacyMessage'),
            style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.error),
          ),
        Row(
          children: <Widget>[
            const Expanded(child: Text('禁用本地键鼠')),
            Switch(
              key: const Key('controlPanelPrivacyBlockInput'),
              value: privacy.blockInput,
              materialTapTargetSize: MaterialTapTargetSize.shrinkWrap,
              onChanged: privacy.available && !privacy.pending
                  ? (bool value) => unawaited(privacy.setBlockInput(value))
                  : null,
            ),
          ],
        ),
        Text(
          privacy.inputBlockStatusText,
          key: const Key('controlPanelPrivacyInputBlockStatus'),
          style: theme.textTheme.bodySmall?.copyWith(
            fontSize: 11,
            color: privacy.inputBlocked ? kOkText : theme.colorScheme.outline,
          ),
        ),
      ],
    );
  }

  /// 隐私屏时静音被控端：开关默认开，读数以 host_audio_state.muted 为准（与「对方外放」
  /// 那一行同源，不另存一份状态）。
  Widget _buildPrivacyMuteLinkRow(ThemeData theme, PrivacyMuteLink link) {
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Row(
          children: <Widget>[
            const Expanded(child: Text('隐私屏时静音被控端')),
            Switch(
              key: const Key('controlPanelPrivacyMuteLink'),
              value: link.enabled,
              materialTapTargetSize: MaterialTapTargetSize.shrinkWrap,
              onChanged: (bool value) => link.setEnabled(value),
            ),
          ],
        ),
        Text(
          link.statusText,
          key: const Key('controlPanelPrivacyMuteLinkStatus'),
          style: theme.textTheme.bodySmall?.copyWith(
            fontSize: 11,
            color: link.muted ? kOkText : theme.colorScheme.outline,
          ),
        ),
      ],
    );
  }

  /// 锁屏远端：已锁屏时读数必须写清「不是断线」，共享失败时把原因与下一步送到这里
  /// （画面这时可能是黑的，用户唯一能看到的解释就在面板里）。
  Widget _buildLockScreenRow(ThemeData theme, LockScreenController lock) {
    final String? message = lock.message;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Row(
          children: <Widget>[
            Icon(
              lock.lockRequested ? Icons.lock : Icons.lock_outline,
              size: 16,
              color: lock.lockRequested
                  ? kSuccess
                  : lock.available
                      ? theme.colorScheme.primary
                      : theme.colorScheme.outline,
            ),
            const SizedBox(width: 6),
            const Text('锁屏远端'),
          ],
        ),
        Text(
          lock.statusText,
          key: const Key('controlPanelLockScreenStatus'),
          style: theme.textTheme.bodySmall?.copyWith(
            fontSize: 11,
            color: lock.lockRequested ? kOkText : theme.colorScheme.outline,
          ),
        ),
        if (message != null && message.isNotEmpty)
          Text(
            message,
            key: const Key('controlPanelLockScreenMessage'),
            style: theme.textTheme.labelSmall?.copyWith(
              color: lock.warning ? theme.colorScheme.error : theme.colorScheme.outline,
            ),
          ),
      ],
    );
  }

  /// 被控端解锁服务：启停的是对方机器上的 SYSTEM 服务，不是本机设置页那一格。
  /// running（SCM 真值）与 available（此刻能不能解锁）分开显示，下一步动作不同；
  /// set 失败时读数照回包（SCM 真值），不照着请求的目标显示。
  Widget _buildUnlockServiceRow(ThemeData theme, UnlockServiceController unlock) {
    final String? message = unlock.message;
    final String detail = unlock.detail;
    final bool canToggle = unlock.canToggle && widget.onRequestUnlockServiceToggle != null;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Row(
          children: <Widget>[
            Icon(
              unlock.running ? Icons.lock_open : Icons.lock_outline,
              size: 16,
              color: unlock.unlockAvailable
                  ? kSuccess
                  : unlock.available
                      ? theme.colorScheme.primary
                      : theme.colorScheme.outline,
            ),
            const SizedBox(width: 6),
            const Expanded(child: Text('被控端解锁服务')),
            IconButton(
              key: const Key('controlPanelUnlockServiceRefresh'),
              tooltip: '重新查询被控端解锁服务状态',
              iconSize: 16,
              visualDensity: VisualDensity.compact,
              onPressed: unlock.available && !unlock.pending
                  ? () => unawaited(unlock.refresh())
                  : null,
              icon: const Icon(Icons.refresh),
            ),
            Switch(
              key: const Key('controlPanelUnlockServiceSwitch'),
              value: unlock.running,
              materialTapTargetSize: MaterialTapTargetSize.shrinkWrap,
              onChanged: canToggle
                  ? (bool value) => widget.onRequestUnlockServiceToggle!(value)
                  : null,
            ),
          ],
        ),
        Text(
          unlock.statusText,
          key: const Key('controlPanelUnlockServiceStatus'),
          style: theme.textTheme.bodySmall?.copyWith(
            fontSize: 11,
            color: unlock.unlockAvailable ? kOkText : theme.colorScheme.outline,
          ),
        ),
        const Text(
          '只控制对方机器上的 SYSTEM 服务，不是本机设置',
          key: Key('controlPanelUnlockServiceNote'),
          style: TextStyle(fontSize: 10, color: Colors.grey),
        ),
        if (detail.isNotEmpty)
          Text(
            '被控端：$detail',
            key: const Key('controlPanelUnlockServiceDetail'),
            style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.outline),
          ),
        if (message != null && message.isNotEmpty)
          Text(
            message,
            key: const Key('controlPanelUnlockServiceMessage'),
            style: theme.textTheme.labelSmall?.copyWith(
              color: unlock.warning ? theme.colorScheme.error : theme.colorScheme.outline,
            ),
          ),
      ],
    );
  }

  /// 远程解锁（v1.36）：状态行 + 不可用原因 + 最近结论/失败 + 黑屏提示。
  /// 动作入口在工具条（锁屏态才出现），这里只放读数，避免同一件事两个按钮。
  Widget _buildUnlockRow(
    ThemeData theme,
    RemoteUnlockController unlock,
    LockScreenController? lock,
  ) {
    final String? message = unlock.message;
    final UnlockGate gate = unlock.gate;
    final String reason = unlock.gateReason;
    final bool blackScreen =
        lock != null && lock.lockShareFailed && lock.message != null && lock.message!.isNotEmpty;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Row(
          children: <Widget>[
            Icon(
              unlock.unlockedByRemote ? Icons.lock_open : Icons.lock_open_outlined,
              size: 16,
              color: gate == UnlockGate.ready
                  ? kSuccess
                  : gate == UnlockGate.pending
                      ? const Color(0xFFF59E0B)
                      : theme.colorScheme.outline,
            ),
            const SizedBox(width: 6),
            const Text('远程解锁'),
          ],
        ),
        Text(
          unlock.statusText,
          key: const Key('controlPanelUnlockStatus'),
          style: theme.textTheme.bodySmall?.copyWith(
            fontSize: 11,
            color: gate == UnlockGate.ready ? kOkText : theme.colorScheme.outline,
          ),
        ),
        if (reason.isNotEmpty)
          Text(
            reason,
            key: const Key('controlPanelUnlockReason'),
            style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.outline),
          ),
        if (blackScreen)
          Text(
            '画面黑不是断线；若解锁服务可用仍可尝试解锁，或按提示在被控端本机解锁',
            key: const Key('controlPanelUnlockBlackScreen'),
            style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.error),
          ),
        if (message != null && message.isNotEmpty)
          Text(
            message,
            key: const Key('controlPanelUnlockMessage'),
            style: theme.textTheme.labelSmall?.copyWith(
              color: unlock.warning ? theme.colorScheme.error : theme.colorScheme.outline,
            ),
          ),
      ],
    );
  }

  /// 文件互传：会话中才用得上的外设，放在文字输入之后、开关之前。
  Widget _buildTransfer() {
    final FileTransferController? transfer = widget.transfer;
    if (transfer == null) {
      return const SizedBox.shrink();
    }
    return FileTransferSection(controller: transfer);
  }

  /// 剪贴板：与文件互传同一段位置（都是"会话中才用得上的外设"），
  /// 但**独立开关** —— 剪贴板里可能有密码，而"能传文件"不等于"同意同步剪贴板"。
  Widget _buildClipboard() {
    final ClipboardController? clipboard = widget.clipboard;
    if (clipboard == null) {
      return const SizedBox.shrink();
    }
    return ClipboardSection(controller: clipboard);
  }
}
