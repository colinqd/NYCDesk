// 应用壳：左侧导航 + 顶部状态条 + 右侧内容区。
//
// 为什么要有这一层：原来连接页是被控页的"入口"，被控页是 push 出来的一个页面，
// 设置根本没有落点。用户要的是"一个能直接用的应用"——导航固定、状态常驻、
// 设置与日志各有一格。push 的页面会把状态条一起盖掉，所以被控页改成嵌在内容区里。
//
// 状态条的数据源只有两个控制器（连接 / 被控），壳负责把它们拼起来；
// 页面自己不再画状态，避免"两处都显示状态、两处说法不同"。

import 'dart:async';

import 'package:flutter/material.dart';

import '../camera/camera_window.dart';
import '../connect/server_book.dart';
import '../connect/signaling_servers_controller.dart';
import '../controlled/autostart.dart';
import '../session/control_panel.dart';
import '../controlled/controlled_page.dart';
import '../controlled/controlled_session_controller.dart';
import '../endpoint/endpoint_config.dart';
import '../pairing/pairing_controller.dart';
import '../pairing/pairing_gateway.dart';
import '../pairing/pairing_page.dart';
import '../settings/desktop_settings.dart';
import '../settings/identity_probe.dart';
import '../settings/log_buffer.dart';
import '../settings/logs_page.dart';
import '../settings/settings_page.dart';
import '../settings/unlock_service_control.dart';
import '../transfer/file_transfer.dart';
import '../trust/desktop_trust.dart';
import 'diagnostics_overlay.dart';
import 'status_bar.dart';

/// 导航项。顺序就是用户的心智顺序：先连（控制端），再被控，然后配置，最后取证。
enum ShellTab { control, controlled, settings, logs }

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
    this.endpointStore,
    this.serverBookStore,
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
    this.autostart,
    this.unlockService,
    this.panelLayoutStore,
    this.initialTab = ShellTab.control,
    this.tabRequest,
    this.fileTransfer,
    this.camera,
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

  final EndpointStore? endpointStore;

  /// 服务器簿（多服务器 + 每台的 TOFU 身份）；null = 不读写（测试默认）。
  final ServerBookStore? serverBookStore;

  final SettingsStore? settingsStore;
  final DesktopTrust? trust;
  final IdentityProbe? identityProbe;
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

  /// 登录自启与远程解锁服务的查询/开关（设置页「启动与远程服务」）。
  final AutostartController? autostart;
  final UnlockServiceControl? unlockService;

  /// 会话浮动面板的布局落盘（位置/收起）。
  final ControlPanelLayoutStore? panelLayoutStore;

  final ShellTab initialTab;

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
    _tab = widget.initialTab;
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
    setState(() => _tab = request.tab);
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
      pairCode: widget.controlled.pairCode,
      controlledPort: widget.controlled.port,
      controlledFailure: widget.controlled.failureMessage,
      endedNote: _endedNote,
      now: DateTime.now(),
    );
    return Scaffold(
      body: SafeArea(
        child: Column(
          children: <Widget>[
            StatusBar(snapshot: snapshot),
            if (snapshot.linkDetail != null || snapshot.controlledDetail != null)
              _DetailLine(
                link: snapshot.linkPhase == LinkPhase.failed ||
                        snapshot.linkPhase == LinkPhase.ended
                    ? snapshot.linkDetail
                    : null,
                controlled: snapshot.controlledDetail,
              ),
            Expanded(
              child: LayoutBuilder(
                builder: (BuildContext context, BoxConstraints constraints) {
                  final bool wide = constraints.maxWidth >= 1080;
                  return Row(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: <Widget>[
                      NavigationRail(
                        key: const Key('shellNavRail'),
                        extended: wide,
                        minExtendedWidth: 176,
                        selectedIndex: _tab.index,
                        labelType: wide ? NavigationRailLabelType.none : NavigationRailLabelType.all,
                        onDestinationSelected: (int index) =>
                            setState(() => _tab = ShellTab.values[index]),
                        destinations: const <NavigationRailDestination>[
                          NavigationRailDestination(
                            icon: Icon(Icons.desktop_windows_outlined, key: Key('navControlIcon')),
                            selectedIcon: Icon(Icons.desktop_windows, key: Key('navControlIcon')),
                            label: Text('主控端'),
                          ),
                          NavigationRailDestination(
                            icon: Icon(Icons.screen_share_outlined, key: Key('navControlledIcon')),
                            selectedIcon: Icon(Icons.screen_share, key: Key('navControlledIcon')),
                            label: Text('被控端'),
                          ),
                          NavigationRailDestination(
                            icon: Icon(Icons.settings_outlined, key: Key('navSettingsIcon')),
                            selectedIcon: Icon(Icons.settings, key: Key('navSettingsIcon')),
                            label: Text('设置'),
                          ),
                          NavigationRailDestination(
                            icon: Icon(Icons.receipt_long_outlined, key: Key('navLogsIcon')),
                            selectedIcon: Icon(Icons.receipt_long, key: Key('navLogsIcon')),
                            label: Text('日志'),
                          ),
                        ],
                      ),
                      VerticalDivider(width: 1, color: theme.colorScheme.outlineVariant),
                      Expanded(
                        child: Stack(
                          children: <Widget>[
                            Positioned.fill(child: _buildContent()),
                            if (_settings.diagnosticsOverlay &&
                                widget.controlled.phase != ControlledPhase.idle)
                              Positioned(
                                bottom: 12,
                                right: 12,
                                child: AppDiagnosticsOverlay(
                                  controlled: widget.controlled,
                                  session: _pairing.session,
                                ),
                              ),
                          ],
                        ),
                      ),
                    ],
                  );
                },
              ),
            ),
          ],
        ),
      ),
    );
  }

  Widget _buildContent() {
    // 每页先算成一个局部变量再交给 IndexedStack：四个页面的构造参数都很长，
    // 直接嵌在 children 里会变成一坨看不出结构的嵌套调用。
    final Widget controlPage = PairingPage(
      gateway: widget.gateway,
      fileTransfer: widget.fileTransfer,
      camera: widget.camera,
      controller: _pairing,
      embedded: true,
      endpointStore: widget.endpointStore,
      serverBookStore: widget.serverBookStore,
      settingsStore: widget.settingsStore,
      trust: widget.trust,
      controlled: widget.controlled,
      autoHost: widget.autoHost,
      autoPort: widget.autoPort,
      autoCode: widget.autoCode,
      autoSignaling: widget.autoSignaling,
      signalingServers: widget.signalingServers,
      showDiagnostics: _settings.diagnosticsOverlay,
      endpointRevision: _endpointRevision,
      panelLayoutStore: widget.panelLayoutStore,
    );
    final Widget controlledPage = ControlledPage(
      controller: widget.controlled,
      embedded: true,
      identityProbe: widget.identityProbe,
      // 直连区块的端口写的就是设置页那一份：同一个 store，改完两边同步显示。
      settingsStore: widget.settingsStore,
      onSettingsChanged: _onSettingsChanged,
      signalingServers: widget.signalingServers,
    );
    final Widget settingsPage = SettingsPage(
      endpointStore: widget.endpointStore,
      settingsStore: widget.settingsStore,
      trust: widget.trust,
      identityProbe: widget.identityProbe,
      initialSettings: _settings,
      onSettingsChanged: _onSettingsChanged,
      onEndpointChanged: () => setState(() => _endpointRevision++),
      autostart: widget.autostart,
      unlockService: widget.unlockService,
    );
    final Widget logsPage = LogsPage(buffer: widget.logBuffer, directory: widget.logDirectory);
    // IndexedStack 而不是按需构建：切到设置再切回来，配对表单不该被清空。
    return IndexedStack(
      index: _tab.index,
      children: <Widget>[controlPage, controlledPage, settingsPage, logsPage],
    );
  }
}

/// 状态条下面那行细节：失败/断开的具体原因与被控端的补充事实。
///
/// 单独一行而不是塞进 chip：原因可能很长（TLS_PIN_MISMATCH 那段要说清"换了服务器没换 pin"），
/// 挤在胶囊里会被省略号吃掉最关键的后半句。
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
