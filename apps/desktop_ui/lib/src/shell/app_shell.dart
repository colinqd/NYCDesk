// 应用壳：顶栏（品牌条）+ 深色侧栏 + 内容区 + 底部状态栏（规格 §2）。
//
// 为什么要有这一层：原来连接页是被控页的"入口"，被控页是 push 出来的一个页面，
// 设置根本没有落点。用户要的是"一个能直接用的应用"——导航固定、状态常驻、
// 设置与日志各有一格。push 的页面会把状态栏一起盖掉，所以被控页改成嵌在内容区里。
//
// 状态栏的数据源只有两个控制器（连接 / 被控），壳负责把它们拼起来；
// 页面自己不再画状态，避免"两处都显示状态、两处说法不同"。
//
// 窗口边框（规格 §2 的二选一）：**保留系统标题栏**，顶栏做成应用内品牌条。
// 理由写在 [build] 上面那段注释里（双击最大化 / 贴边吸附 / Alt+Space 是 OS 的
// 非客户区行为，自绘顶栏要么丢掉它们、要么得自己复刻窗口管理器）。

import 'dart:async';

import 'package:flutter/material.dart';

import '../../native/desktop_native.dart';
import '../camera/camera_window.dart';
import '../clipboard/clipboard.dart';
import '../connect/device_history.dart';
import '../connect/server_book.dart';
import '../connect/signaling_servers_controller.dart';
import '../controlled/autostart.dart';
import '../controlled/controlled_page.dart';
import '../controlled/controlled_session_controller.dart';
import '../endpoint/endpoint_config.dart';
import '../pairing/pairing_controller.dart';
import '../pairing/pairing_gateway.dart';
import '../pairing/pairing_page.dart';
import '../session/control_panel.dart';
import '../session/session_fullscreen.dart';
import '../settings/desktop_settings.dart';
import '../settings/identity_probe.dart';
import '../settings/log_buffer.dart';
import '../settings/logs_page.dart';
import '../settings/settings_page.dart';
import '../settings/unlock_service_control.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import '../transfer/file_transfer.dart';
import '../trust/desktop_trust.dart';
import 'app_info.dart';
import 'role_page.dart';
import 'status_bar.dart';

/// 导航项。顺序 = 视觉顺序（Tab 顺序也照它走）：
/// 首页 / 被控端 / 主控端，底部固定 设置 / 日志。
enum ShellTab { role, controlled, control, settings, logs }

/// 能从设置文件里读回来的页（`last_tab`）。名字写进 JSON，所以不能随便改。
ShellTab? shellTabFromName(String? name) {
  if (name == null) {
    return null;
  }
  for (final ShellTab tab in ShellTab.values) {
    if (tab.name == name) {
      return tab;
    }
  }
  return null;
}

/// 外部（托盘菜单）请求切到某一页：壳监听它，页面自己不去够托盘。
///
/// 用"请求 + 版本号"而不是直接暴露 State：同一个页连点两次也要生效，
/// 而 ValueNotifier 对相同值不通知。
class ShellTabRequest extends ChangeNotifier {
  ShellTab _tab = ShellTab.control;
  int _revision = 0;

  ShellTab get tab => _tab;
  int get revision => _revision;

  void request(ShellTab tab) {
    _tab = tab;
    _revision++;
    notifyListeners();
  }
}

class AppShell extends StatefulWidget {
  const AppShell({
    super.key,
    required this.gateway,
    required this.controlled,
    this.autostart,
    this.endpointStore,
    this.serverBookStore,
    this.deviceHistoryStore,
    this.settingsStore,
    this.trust,
    this.identityProbe,
    this.initialSettings = const DesktopSettings(),
    this.autoHost,
    this.autoPort,
    this.autoCode,
    this.autoSignaling = false,
    this.signalingServers,
    this.logBuffer,
    this.logDirectory,
    this.hostLogDirectory,
    this.unlockService,
    this.panelLayoutStore,
    this.initialTab,
    this.tabRequest,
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
    this.fullscreen,
  });

  /// 托盘菜单「设置」用它把壳切到设置页；null = 没人从外部切页（测试）。
  final ShellTabRequest? tabRequest;

  final PairingGateway gateway;
  final ControlledSessionController controlled;

  /// 文件互传通道；null = 原生库没有 transfer 导出（或测试没注入），会话页禁用入口。
  final FileTransferGateway? fileTransfer;

  /// 摄像头通道；null = 原生库没有 v1.20 的 camera 导出（或测试没注入），
  /// 会话页不显示入口 —— 这正是 NYCD-140 之前的状态。
  final CameraGateway? camera;

  /// 声音与被控端外放静音通道（v1.22）；null = 本版本没有这条能力。
  final AudioChannel? audioChannel;

  /// 画面开关通道（NYCD-433 任务 B），透传给会话页。
  final VideoControlChannel? videoChannel;

  /// 剪贴板通道（v1.27，schema_rev 34）；null = 老 DLL 没有这组导出，会话页不显示剪贴板区。
  final ClipboardChannel? clipboardChannel;
  final HostAudioChannel? hostAudioChannel;

  /// 隐私屏通道（v1.32，schema_rev 12），透传给会话页。
  final PrivacyScreenChannel? privacyScreenChannel;

  /// 锁屏远端通道（v1.34，schema_rev 12/13/32），透传给会话页。
  final LockScreenChannel? lockScreenChannel;

  /// 被控端解锁服务通道（v1.35，schema_rev 14），透传给会话页。
  final UnlockServiceChannel? unlockServiceChannel;

  /// 远程解锁通道（v1.36，schema_rev 14），透传给会话页。
  final UnlockChannel? unlockChannel;

  /// 录像通道（v1.37，NYCD-498），透传给会话页。
  final RecordingChannel? recordingChannel;

  /// D3（NYCD-450）：会话页全屏/窗口切换能力；null = 不提供入口（测试/旧环境）。
  final SessionFullscreen? fullscreen;

  final EndpointStore? endpointStore;

  /// 服务器簿（多服务器 + 每台的 TOFU 身份）；null = 不读写（测试默认）。
  final ServerBookStore? serverBookStore;

  /// 成功连接过的设备（连接记录）；null = 那一页不记录也不显示那张卡（测试默认）。
  final DeviceHistoryStore? deviceHistoryStore;

  final SettingsStore? settingsStore;

  /// 开机自启的查询/开关；null = 这台机器没有这条能力（设置页照实说明）。
  final AutostartController? autostart;

  final DesktopTrust? trust;
  final IdentityProbe? identityProbe;

  /// 启动时读到的本机设置（含上次停在哪一页 `last_tab`）。
  final DesktopSettings initialSettings;

  final String? autoHost;
  final String? autoPort;
  final String? autoCode;

  /// NYCDESK_AUTOCONNECT 的 `码@服务器:端口` 形式：自动填好后走信令，不直连那台地址。
  final bool autoSignaling;

  /// 信令服务器列表（被控页、配对页与宿主启动参数共用同一份）。
  /// null = 不显示相关入口（测试默认）。
  final SignalingServersController? signalingServers;

  final LogBuffer? logBuffer;
  final String? logDirectory;

  /// 宿主日志目录（`%LOCALAPPDATA%\NYCDesk`）：日志页打开时从这里补读宿主的历史。
  /// null = 不补读（测试默认）。
  final String? hostLogDirectory;

  /// 远程解锁服务的查询/开关（设置页「远程解锁服务」）。
  final UnlockServiceControl? unlockService;

  /// 会话浮动面板的布局落盘（位置/收起）。
  final ControlPanelLayoutStore? panelLayoutStore;

  /// 启动页。null = 跟着设置文件里的 `last_tab` 走；没有记录时落在首页。
  final ShellTab? initialTab;

  @override
  State<AppShell> createState() => _AppShellState();
}

class _AppShellState extends State<AppShell> {
  late final PairingController _pairing;
  late DesktopSettings _settings;
  late ShellTab _tab;

  DateTime? _connectedAt;

  /// 上一次会话是怎么结束的（connected → idle 时记下）。没有它，状态条只能说"已断开"。
  String? _endedNote;

  int _endpointRevision = 0;
  Timer? _ticker;

  @override
  void initState() {
    super.initState();
    _settings = widget.initialSettings;
    _tab = widget.initialTab ??
        shellTabFromName(_settings.lastTab) ??
        ShellTab.role;
    widget.tabRequest?.addListener(_onTabRequested);
    _pairing = PairingController(gateway: widget.gateway);
    _pairing.addListener(_onPairingChanged);
    widget.controlled.addListener(_onControlledChanged);
  }

  void _onTabRequested() {
    final ShellTabRequest? request = widget.tabRequest;
    if (request == null || !mounted) {
      return;
    }
    _setTab(request.tab);
  }

  /// 切页并把"停在哪一页"写回设置文件（下次启动落在这里）。
  ///
  /// 写的是**整份**设置：`copyWith(lastTab:)` 以盘上那份为底，页面不显示的字段
  /// （关窗提示、画质迁移标记）原样带回去——与设置页 `_snapshot` 同一条理由。
  void _setTab(ShellTab tab) {
    setState(() => _tab = tab);
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return;
    }
    final DesktopSettings base = store.current ?? _settings;
    if (base.lastTab == tab.name) {
      return;
    }
    final DesktopSettings updated = base.copyWith(lastTab: tab.name);
    _settings = updated;
    unawaited(store.save(updated).catchError((Object error) {
      // 记不住"上次停在哪"只是体验损失，不该让切页失败。
      debugPrint('[nycdesk] 记住页签失败：$error');
    }));
  }

  @override
  void dispose() {
    widget.tabRequest?.removeListener(_onTabRequested);
    _ticker?.cancel();
    _pairing.removeListener(_onPairingChanged);
    widget.controlled.removeListener(_onControlledChanged);
    _pairing.dispose();
    super.dispose();
  }

  void _onPairingChanged() {
    final PairingPhase phase = _pairing.phase;
    if (phase == PairingPhase.connected) {
      _connectedAt ??= DateTime.now();
      _endedNote = null;
    } else if (phase == PairingPhase.connecting) {
      _endedNote = null;
    } else if (_connectedAt != null) {
      // 从"已连接"退出来：记下这次是怎么结束的（失败有错误码，那一边自己会说）。
      _endedNote = phase == PairingPhase.failed ? null : '会话已结束（本端断开或对端关闭）';
      _connectedAt = null;
    }
    _syncTicker();
    if (mounted) {
      setState(() {});
    }
  }

  void _onControlledChanged() {
    _syncTicker();
    if (mounted) {
      setState(() {});
    }
  }

  /// 只在"有东西在走秒"时开定时器：空闲时不空转（笔记本上这点电量也是电量）。
  void _syncTicker() {
    final bool running = _pairing.phase == PairingPhase.connected ||
        widget.controlled.phase == ControlledPhase.controlling;
    if (running && _ticker == null) {
      _ticker = Timer.periodic(const Duration(seconds: 1), (_) {
        if (mounted) {
          setState(() {});
        }
      });
    } else if (!running && _ticker != null) {
      _ticker!.cancel();
      _ticker = null;
    }
  }

  void _onSettingsChanged(DesktopSettings settings) {
    setState(() => _settings = settings);
  }

  /// 顶栏是应用内的品牌条，窗口按钮仍由系统标题栏提供。
  ///
  /// 规格 §2 给了两条路：自绘无边框顶栏，或保留系统标题栏 + 应用内品牌条。这里选后者：
  /// 双击最大化、拖到屏幕边缘吸附、Alt+Space 系统菜单都是 **非客户区** 行为，
  /// 窗口一旦去掉系统标题栏（`setAsFrameless` / `TitleBarStyle.hidden`），这三件事就
  /// 不再由系统提供——`window_manager` 0.5.2 只给了 `startDragging()`，没有系统菜单入口，
  /// 要复刻就得自己接 Win32 的 WM_NCHITTEST / WM_SYSCOMMAND。为了"顶栏像"而弄丢
  /// 三个窗口习惯，是拿用户每天要用的东西换一张图；规格也明确允许这条退路。
  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final StatusBarSnapshot snapshot = buildStatusBarSnapshot(
      phase: _pairing.phase,
      failureKind: _pairing.failureKind,
      errorWire: _pairing.errorWire,
      session: _pairing.session,
      connectedAt: _connectedAt,
      controlledPhase: widget.controlled.phase,
      controlledServing: widget.controlled.serving.source,
      pairCode: widget.controlled.pairCode,
      controlledPort: widget.controlled.port,
      controlledFailure: widget.controlled.failureMessage,
      controlledPortFailure: widget.controlled.listenPortFailure,
      endedNote: _endedNote,
      retryAttempt: _pairing.retryAttempt,
      now: DateTime.now(),
    );
    return Scaffold(
      body: SafeArea(
        child: Column(
          children: <Widget>[
            const _TopBar(),
            Expanded(
              child: Row(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: <Widget>[
                  _Sidebar(
                    key: const Key('shellNavRail'),
                    tab: _tab,
                    onSelect: _setTab,
                  ),
                  Expanded(
                    child: Container(
                      color: theme.colorScheme.surface,
                      child: Stack(
                        children: <Widget>[
                          Positioned.fill(child: _buildContent()),
                        ],
                      ),
                    ),
                  ),
                ],
              ),
            ),
            if (snapshot.linkDetail != null || snapshot.controlledDetail != null)
              _DetailLine(
                link: snapshot.linkPhase == LinkPhase.failed ||
                        snapshot.linkPhase == LinkPhase.ended
                    ? snapshot.linkDetail
                    : null,
                controlled: snapshot.controlledDetail,
              ),
            StatusBar(snapshot: snapshot),
          ],
        ),
      ),
    );
  }

  Widget _buildContent() {
    // 每页先算成一个局部变量再交给 IndexedStack：五个页面的构造参数都很长，
    // 直接嵌在 children 里会变成一坨看不出结构的嵌套调用。
    final Widget rolePage = RolePage(onSelect: _setTab);
    final Widget controlPage = PairingPage(
      gateway: widget.gateway,
      fileTransfer: widget.fileTransfer,
      camera: widget.camera,
      audioChannel: widget.audioChannel,
      videoChannel: widget.videoChannel,
      hostAudioChannel: widget.hostAudioChannel,
      privacyScreenChannel: widget.privacyScreenChannel,
      lockScreenChannel: widget.lockScreenChannel,
      unlockServiceChannel: widget.unlockServiceChannel,
      unlockChannel: widget.unlockChannel,
      recordingChannel: widget.recordingChannel,
      clipboardChannel: widget.clipboardChannel,
      controller: _pairing,
      embedded: true,
      endpointStore: widget.endpointStore,
      serverBookStore: widget.serverBookStore,
      deviceHistoryStore: widget.deviceHistoryStore,
      // 壳切到别的页签时这一页还在树里（IndexedStack 保状态），但没人看它：
      // 连接记录的在线探测据此停，页面重新可见时立刻补探一次。
      visible: _tab == ShellTab.control,
      settingsStore: widget.settingsStore,
      trust: widget.trust,
      controlled: widget.controlled,
      autoHost: widget.autoHost,
      autoPort: widget.autoPort,
      autoCode: widget.autoCode,
      autoSignaling: widget.autoSignaling,
      signalingServers: widget.signalingServers,
      endpointRevision: _endpointRevision,
      panelLayoutStore: widget.panelLayoutStore,
      fullscreen: widget.fullscreen,
    );
    final Widget controlledPage = ControlledPage(
      controller: widget.controlled,
      embedded: true,
      // 直连区块的端口写的就是设置页那一份：同一个 store，改完两边同步显示。
      settingsStore: widget.settingsStore,
      onSettingsChanged: _onSettingsChanged,
      signalingServers: widget.signalingServers,
    );
    final Widget settingsPage = SettingsPage(
      trust: widget.trust,
      identityProbe: widget.identityProbe,
      initialSettings: _settings,
      onEndpointChanged: () => setState(() => _endpointRevision++),
      unlockService: widget.unlockService,
      // 画面质量住在设置页「设备信息」下方（用户 2026-12-18）：写盘与重启入口与被控页同一份。
      settingsStore: widget.settingsStore,
      onSettingsChanged: _onSettingsChanged,
      controlled: widget.controlled,
      autostart: widget.autostart,
    );
    final Widget logsPage = LogsPage(
      buffer: widget.logBuffer,
      directory: widget.logDirectory,
      hostLogDirectory: widget.hostLogDirectory,
      settingsStore: widget.settingsStore,
    );
    // IndexedStack 而不是按需构建：切到设置再切回来，配对表单不该被清空。
    //
    // 但 IndexedStack 会把**所有**页面都排好版：不包一层 ExcludeFocus，Tab 会先走进
    // 看不见的那几页的控件（实测：主控端的分段控件在角色页就被 Tab 到了），
    // "Tab 顺序 = 视觉顺序"当场失效。ExcludeFocus 只挡焦点，不影响状态保留。
    final List<Widget> pages = <Widget>[
      rolePage,
      controlledPage,
      controlPage,
      settingsPage,
      logsPage,
    ];
    return IndexedStack(
      key: const Key('shellPages'),
      index: _tab.index,
      children: <Widget>[
        for (int i = 0; i < pages.length; ++i)
          ExcludeFocus(excluding: i != _tab.index, child: pages[i]),
      ],
    );
  }
}

/// 顶栏：品牌（圆角方块 logo + 产品名）。窗口按钮由系统标题栏提供（见 [_AppShellState.build]）。
class _TopBar extends StatelessWidget {
  const _TopBar();

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Container(
      key: const Key('appTopBar'),
      height: kTopbarHeight,
      padding: const EdgeInsets.symmetric(horizontal: 16),
      decoration: BoxDecoration(
        color: theme.colorScheme.surfaceContainerHigh,
        border: Border(bottom: BorderSide(color: theme.colorScheme.outlineVariant)),
      ),
      child: Row(
        children: <Widget>[
          Container(
            width: 28,
            height: 28,
            alignment: Alignment.center,
            decoration: BoxDecoration(
              color: kSidebarActive,
              borderRadius: BorderRadius.circular(kRadiusSm),
            ),
            child: Text(
              kAppMark,
              style: uiText(size: 12, weight: FontWeight.w800, color: kSurface),
            ),
          ),
          const SizedBox(width: 10),
          Text(
            kAppName,
            style: uiText(size: 15, weight: FontWeight.w700, color: kTextPrimary, letterSpacing: 0.5),
          ),
        ],
      ),
    );
  }
}

/// 深色侧栏：首页 / 被控端 / 主控端，底部固定 设置 / 日志。
///
/// 每一项自己持有一个 [FocusNode] 并给 `debugLabel`：Tab 顺序 = 视觉顺序这条要求
/// 需要一个能被断言的东西（`app_shell_test` 按标签记录 Tab 走过的顺序）。
class _Sidebar extends StatefulWidget {
  const _Sidebar({super.key, required this.tab, required this.onSelect});

  final ShellTab tab;
  final ValueChanged<ShellTab> onSelect;

  @override
  State<_Sidebar> createState() => _SidebarState();
}

class _SidebarState extends State<_Sidebar> {
  final Map<ShellTab, FocusNode> _nodes = <ShellTab, FocusNode>{
    for (final ShellTab tab in ShellTab.values)
      tab: FocusNode(debugLabel: 'nav-${tab.name}'),
  };

  @override
  void dispose() {
    for (final FocusNode node in _nodes.values) {
      node.dispose();
    }
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final ShellTab tab = widget.tab;
    final ValueChanged<ShellTab> onSelect = widget.onSelect;
    return Container(
      width: kSidebarWidth,
      color: kSidebar,
      padding: const EdgeInsets.symmetric(vertical: 8),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Expanded(
            child: SingleChildScrollView(
              padding: const EdgeInsets.symmetric(horizontal: 8),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: <Widget>[
                  _NavItem(
                    tab: ShellTab.role,
                    label: '首页',
                    icon: Icons.hub_outlined,
                    iconKey: const Key('navRoleIcon'),
                    selected: tab == ShellTab.role,
                    onTap: onSelect,
                    focusNode: _nodes[ShellTab.role],
                  ),
                  _NavItem(
                    tab: ShellTab.controlled,
                    label: '被控端',
                    icon: Icons.desktop_windows_outlined,
                    iconKey: const Key('navControlledIcon'),
                    selected: tab == ShellTab.controlled,
                    onTap: onSelect,
                    focusNode: _nodes[ShellTab.controlled],
                  ),
                  _NavItem(
                    tab: ShellTab.control,
                    label: '主控端',
                    icon: Icons.mouse_outlined,
                    iconKey: const Key('navControlIcon'),
                    selected: tab == ShellTab.control,
                    onTap: onSelect,
                    focusNode: _nodes[ShellTab.control],
                  ),
                ],
              ),
            ),
          ),
          const Divider(height: 1, thickness: 1, color: kSidebarHover),
          Padding(
            padding: const EdgeInsets.fromLTRB(8, 8, 8, 0),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: <Widget>[
                _NavItem(
                  tab: ShellTab.settings,
                  label: '设置',
                  icon: Icons.settings_outlined,
                  iconKey: const Key('navSettingsIcon'),
                  selected: tab == ShellTab.settings,
                  onTap: onSelect,
                  focusNode: _nodes[ShellTab.settings],
                ),
                _NavItem(
                  tab: ShellTab.logs,
                  label: '日志',
                  icon: Icons.receipt_long_outlined,
                  iconKey: const Key('navLogsIcon'),
                  selected: tab == ShellTab.logs,
                  onTap: onSelect,
                  focusNode: _nodes[ShellTab.logs],
                ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class _NavItem extends StatelessWidget {
  const _NavItem({
    required this.tab,
    required this.label,
    required this.icon,
    required this.iconKey,
    required this.selected,
    required this.onTap,
    this.focusNode,
  });

  final ShellTab tab;
  final String label;
  final IconData icon;
  final Key iconKey;
  final bool selected;
  final ValueChanged<ShellTab> onTap;
  final FocusNode? focusNode;

  @override
  Widget build(BuildContext context) {
    final Color foreground = selected ? kSurface : kSidebarText;
    return Padding(
      padding: const EdgeInsets.only(bottom: 4),
      child: AppTappable(
        key: Key('navItem-${tab.name}'),
        borderRadius: kRadius,
        selected: selected,
        semanticLabel: label,
        hoverColor: kSidebarHover,
        focusNode: focusNode,
        onTap: () => onTap(tab),
        child: AnimatedContainer(
          duration: const Duration(milliseconds: 120),
          padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
          decoration: BoxDecoration(
            color: selected ? kSidebarActive : Colors.transparent,
            borderRadius: BorderRadius.circular(kRadius),
          ),
          child: Row(
            children: <Widget>[
              Icon(icon, key: iconKey, size: 16, color: foreground),
              const SizedBox(width: 10),
              Expanded(
                child: Text(
                  label,
                  overflow: TextOverflow.ellipsis,
                  style: uiText(size: kFontSizeBody, weight: FontWeight.w500, color: foreground),
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

/// 状态栏上面那行细节：失败/断开的具体原因与被控端的补充事实。
///
/// 单独一行而不是塞进状态栏：原因可能很长（TLS_PIN_MISMATCH 那段要说清"换了服务器没换 pin"），
/// 挤在 32px 的条里会被省略号吃掉最关键的后半句。
class _DetailLine extends StatelessWidget {
  const _DetailLine({this.link, this.controlled});

  final String? link;
  final String? controlled;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final String? text = link ?? controlled;
    if (text == null) {
      return const SizedBox.shrink();
    }
    final bool error = link != null;
    return Container(
      width: double.infinity,
      color: error ? theme.colorScheme.errorContainer : theme.colorScheme.surfaceContainer,
      padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 6),
      child: Text(
        text,
        key: const Key('statusDetailLine'),
        style: theme.textTheme.bodySmall?.copyWith(
          color: error ? theme.colorScheme.onErrorContainer : theme.colorScheme.onSurfaceVariant,
        ),
      ),
    );
  }
}
