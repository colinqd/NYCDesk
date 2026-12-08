import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../native/cursor_clip.dart';
import '../../native/ffi_error_map.dart';
import '../../protocol/gen/errors_gen.dart';
import '../connect/connect_string.dart';
import '../connect/link_mode.dart';
import '../connect/link_mode_selector.dart';
import '../connect/server_book.dart';
import '../connect/signaling_servers.dart';
import '../connect/signaling_servers_controller.dart';
import '../connect/signaling_servers_ui.dart';
import '../controlled/controlled_page.dart';
import '../controlled/controlled_session_controller.dart';
import '../endpoint/endpoint_config.dart';
import '../settings/identity_probe.dart';
import '../settings/log_buffer.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import '../settings/desktop_settings.dart';
import '../trust/desktop_trust.dart';
import '../trust/manifest_trust.dart';
import '../trust/peer_identity.dart';
import '../session/control_panel.dart';
import '../shell/info_tip.dart';
import '../session/session_shell_page.dart';
import '../shell/confirm_dialog.dart';
import '../camera/camera_window.dart';
import '../transfer/file_transfer.dart';
import 'pairing_controller.dart';
import 'pairing_error_text.dart';
import 'pairing_gateway.dart';

/// 连接与配对页：表单校验 + 网关调用 + 错误/超时/重试/取消。
/// 默认网关为「原生后端未接入」，预览入口使用模拟网关。

/// 启动时先看哪一组连接方式，由**编译期** define 决定
/// （`--dart-define=NYCDESK_INITIAL_MODE=signaling`）。
///
/// 为什么需要它：验收要在真实窗口里截「主控端 · 信令分段」这一张图，而点分段控件意味着
/// 往用户桌面投递输入（2026-11-30 事故之后一律禁止）。编译期常量在发布包里没有值，
/// 行为与没有这段代码时完全一致——它不是运行期开关。
const String kInitialModeDefine = String.fromEnvironment('NYCDESK_INITIAL_MODE');

LinkMode initialLinkModeFromDefine(String value) =>
    value == LinkMode.signaling.name ? LinkMode.signaling : LinkMode.direct;
class PairingPage extends StatefulWidget {
  const PairingPage({
    super.key,
    required this.gateway,
    this.timeout = const Duration(seconds: 15),
    this.autoHost,
    this.autoPort,
    this.autoCode,
    this.autoSignaling = false,
    this.cursorClip = const MethodChannelCursorClip(),
    this.endpointStore,
    this.serverBookStore,
    this.signalingServers,
    this.settingsStore,
    this.trust,
    this.controlled,
    this.controller,
    this.embedded = false,
    this.showDiagnostics = false,
    this.panelLayoutStore,
    this.endpointRevision = 0,
    this.fileTransfer,
    this.camera,
    this.identityProbe,
    this.logBuffer,
    this.onOpenSettings,
  });

  final PairingGateway gateway;

  /// 文件互传通道；null = 原生库没有 transfer 导出（或测试没注入），会话页禁用入口。
  final FileTransferGateway? fileTransfer;

  /// 摄像头网关；null = 本机没有 v1.20 的摄像头导出（或测试没注入）。
  /// 会话页据此不显示入口，而不是显示一个必然失败的按钮。
  final CameraGateway? camera;

  /// 外部（应用壳）持有的控制器：壳要读它的状态来画顶部状态条。
  /// null = 本页自己建一个（旧调用点/测试保持原行为）。
  final PairingController? controller;

  /// 嵌在应用壳的导航布局里：不画自己的 Scaffold/AppBar（壳已经有导航与状态条）。
  final bool embedded;

  /// 会话里是否叠加诊断层（来自设置页的开关）。
  final bool showDiagnostics;

  /// 会话浮动面板的布局落盘；null = 只活在这一次页面里（测试默认）。
  final ControlPanelLayoutStore? panelLayoutStore;

  /// 本机设置：被控页的直连区块要写端口，入口在这一页上，所以把 store 带过去。
  final SettingsStore? settingsStore;

  /// 端点设置变更时由壳自增；本页据此重新读一次配置。
  final int endpointRevision;
  final Duration timeout;

  /// 进程启动时自动连接目标（NYCDESK_AUTOCONNECT）；测试/默认路径为 null。
  final String? autoHost;
  final String? autoPort;
  final String? autoCode;

  /// 自动连接走信令服务器：目标是被控端所在的服务器，不是被控端本身。
  final bool autoSignaling;

  /// 鼠标锁定的原生夹取通道；测试注入假实现（真实通道需要 Windows runner）。
  final CursorClip cursorClip;

  /// 端点配置的三层来源。null = 不读写配置（widget 测试与旧调用点保持原行为）。
  ///
  /// 它现在只承担两件事：**首次启动时给服务器簿一个种子地址**，以及给"高级"那一层
  /// 提供显式 pin。连接地址的权威是 [serverBookStore]。
  final EndpointStore? endpointStore;

  /// 服务器簿（多服务器 + 每台的 TOFU 身份）。null = 不读写（widget 测试默认）。
  final ServerBookStore? serverBookStore;

  /// 信令服务器列表（与被控页、宿主启动参数共用同一份）。
  /// null = 本页不显示选择器，只能手填地址（widget 测试默认）。
  final SignalingServersController? signalingServers;

  /// 身份（pin）来源：签名 manifest（W1.5）。null = 不取信任值（widget 测试）。
  ///
  /// 有它的时候**身份只从它来**：端点配置层不再自带 pin，也没有编译进来的兜底值。
  final DesktopTrust? trust;

  /// 本机身份探针：页头的「设备信息」卡用它显示这台机器的设备 ID 与指纹。
  /// null = 不显示那张卡（widget 测试与旧调用点保持原样）。
  final IdentityProbe? identityProbe;

  /// 进程级日志缓冲；null = 不显示「连接日志」（测试默认）。
  final LogBuffer? logBuffer;

  /// 「在设置里改」：默认端口 / 历史连接这类配置项只在设置页，这里只给入口。
  final VoidCallback? onOpenSettings;
  /// 被控状态机；null = 本页不显示被控入口（widget 测试与旧调用点的默认行为）。
  final ControlledSessionController? controlled;

  @override
  State<PairingPage> createState() => _PairingPageState();
}

class _PairingPageState extends State<PairingPage> {
  late final PairingController _controller;

  /// 控制器是不是本页自己建的：外部传进来的由外部 dispose。
  bool _ownsController = false;

  /// 直连的输入框：配对码，或「配对码@主机:端口」。
  late final TextEditingController _connectController;

  /// 信令方式的两个输入框：服务器（host:port）与配对码（也可粘贴「码@主机:端口」）。
  late final TextEditingController _signalingServerController;
  late final TextEditingController _signalingCodeController;

  /// 信令表单自己的错误（服务器地址形状 / 码形状 / 缺服务端身份）。
  String? _signalingError;

  /// **签名 manifest** 为「端点配置里那台服务器」签的 pin（与设备会话 pin 不是同一张证书）。
  ///
  /// 只取 `trusted.trust.pins`，不取 `merged.pins`：后者在没有签名 manifest 时会回落成
  /// `endpoint.json` 里未签名的 pins —— 那份是**建议值**，不是身份（2026-12-08 口径，
  /// 与 Android 一致：身份只来自用户确认过的列表条目或签名 manifest）。
  List<String> _signedServerPins = const <String>[];

  /// 上一次同步进服务器框的选中项（避免每次列表通知都覆盖手填值）。
  String? _lastSelectedSignaling;

  /// 当前解析出的端点；null 表示还没读到或读取失败（见 [_endpointError]）。
  ResolvedEndpoint? _resolved;
  String? _endpointError;
  String? _persistWarning;

  /// 服务器簿（含每台的 TOFU 身份）。null/空 = 还没读或这次没接存储。
  ServerBook _book = const ServerBook();

  /// 连接方式：默认直连；信令（v1.21 NYCD-178）与直连是两条独立的路。
  /// 角色在本页固定是「主控端」：被控端是壳里的另一个导航项。
  LinkMode _mode = initialLinkModeFromDefine(kInitialModeDefine);

  /// 信令服务器列表默认展开：它决定"能不能找到对面"，是首屏要看到的事实。
  bool _serversExpanded = true;

  /// 本机身份（设备信息卡）。null = 还没读或没注入探针。
  IdentitySnapshot? _identity;
  bool _identityBusy = false;
  /// 详情卡默认展开：桌面端宽度够，收起只是给「只想连一次」的人少看点东西。
  bool _detailsOpen = true;

  LinkPlan get _plan => planFor(LinkRole.controller, _mode, kDesktopCapability);

  /// 输入框自己的错误（与控制器里三个字段的错误分开：它判的是"这串字能不能读懂"）。
  String? _connectError;

  /// 运维下发的显式 pin（签名 manifest / 端点层）。非空 = **不**走 TOFU，严格校验。
  List<String> _explicitPins = const <String>[];
  String? _explicitPinLabel;

  @override
  void initState() {
    super.initState();
    final PairingController? external = widget.controller;
    _ownsController = external == null;
    _controller =
        external ?? PairingController(gateway: widget.gateway, timeout: widget.timeout);
    _connectController = TextEditingController(text: _controller.code);
    _signalingServerController = TextEditingController();
    _signalingCodeController = TextEditingController(text: _controller.code);
    widget.signalingServers?.addListener(_onSignalingServersChanged);
    if (widget.identityProbe != null) {
      unawaited(_loadIdentity());
    }
    if (widget.endpointStore != null ||
        widget.serverBookStore != null ||
        widget.signalingServers != null) {
      unawaited(_bootstrap());
    } else if (widget.autoHost != null && widget.autoPort != null) {
      _applyAutoConnect();
    }
  }

  Future<void> _loadIdentity() async {
    final IdentityProbe? probe = widget.identityProbe;
    if (probe == null || _identityBusy) {
      return;
    }
    setState(() => _identityBusy = true);
    final IdentitySnapshot snapshot = await probe.readOrError();
    if (!mounted) {
      return;
    }
    setState(() {
      _identity = snapshot;
      _identityBusy = false;
    });
  }

  /// 先读端点层（种子地址 + 显式 pin）、再读服务器簿，最后才决定是否按 AUTOCONNECT 拨号。
  Future<void> _bootstrap() async {
    final bool autoConnect = widget.autoHost != null && widget.autoPort != null;
    await _loadEndpoint();
    await _loadSignalingServers();
    await _loadServerBook();
    if (!mounted || !autoConnect) {
      return;
    }
    _applyAutoConnect();
  }

  void _applyAutoConnect() {
    final String host = widget.autoHost!;
    final int? port = int.tryParse(widget.autoPort!);
    final String code = widget.autoCode ?? '';
    // 自动连接没给 code = 期望「不启用 SRP」。必须显式豁免校验，否则空码会被
    // validateCode 拦下、自动连接根本不发起（此前的做法是填占位 '000000'，
    // 但那会让客户端对未开 --require-code 的 host 发起 SRP 并超时）。
    _controller.allowEmptyCode = code.isEmpty;
    if (code.isNotEmpty) {
      _connectController.text = '$code@$host:${widget.autoPort}';
      _signalingCodeController.text = code;
      _signalingServerController.text = '$host:${widget.autoPort}';
    }
    if (port == null || port < 1 || port > 65535) {
      setState(() => _connectError = '自动连接的端口「${widget.autoPort}」不合法');
      return;
    }
    if (widget.autoSignaling) {
      // 信令：服务器地址就是 autoHost:autoPort，码在连接框里（两种写法都认）。
      setState(() {
        _mode = LinkMode.signaling;
        _signalingServerController.text = '$host:${widget.autoPort}';
        _signalingCodeController.text = code;
      });
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted) {
          unawaited(_onSubmitSignaling());
        }
      });
      return;
    }
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) {
        unawaited(_connectTo(host: host, port: port, code: code));
      }
    });
  }

  /// 读端点层：只取两样东西——**首次启动的种子地址**，以及运维下发的**显式 pin**。
  ///
  /// 地址的权威是服务器簿；端点层还留着是因为"已经在用的部署"升级上来时簿是空的，
  /// 不给种子就要人手再粘一次连接串，等于把升级变成掉线。pin 仍按来源严格校验：
  /// 只要有一份可用的下发身份，就**不做** TOFU。
  Future<void> _loadEndpoint() async {
    final EndpointStore? store = widget.endpointStore;
    if (store == null) {
      return;
    }
    try {
      final ResolvedEndpoint resolved = await store.load();
      if (!mounted) {
        return;
      }
      final ResolvedTrustAndEndpoint trusted = await _requireTrust(resolved);
      if (!mounted) {
        return;
      }
      setState(() {
        _resolved = trusted.endpoint;
        _endpointError = null;
        _explicitPins = List<String>.unmodifiable(trusted.merged.sessionPins);
        _explicitPinLabel = trusted.pinSourceLabel;
        // 信令服务器自己的 pin 与设备会话 pin 是两张证书：前者校验"你是不是那台服务器"，
        // 后者校验"你是不是那台被控端"。这里存前者，绝不拿它顶替后者；
        // 而且只认**签名 manifest**（`trust` 为空时 merged 会回落成未签名的端点层）。
        _signedServerPins =
            List.unmodifiable(trusted.trust?.pins ?? const <String>[]);
        if (_signalingServerController.text.trim().isEmpty) {
          _signalingServerController.text = trusted.endpoint.spec.addr;
        }
      });
    } on EndpointConfigException catch (error) {
      if (!mounted) {
        return;
      }
      setState(() {
        _resolved = null;
        _endpointError = error.message;
        _explicitPins = const <String>[];
        _explicitPinLabel = null;
      });
    } on ManifestTrustException catch (error) {
      // 没有可信的下发身份**不再拦住连接**（P0：自建服务器本来就没有 manifest），
      // 但界面必须说清楚"这次的身份来自 TOFU，而不是运维签名"。
      if (!mounted) {
        return;
      }
      setState(() {
        _resolved = null;
        _endpointError = '没有可信的下发身份（manifest）：$error';
        _explicitPins = const <String>[];
        _explicitPinLabel = null;
      });
    }
  }

  /// 取身份；没有信任来源时（widget 测试/旧调用点）保持原行为，直接用端点配置里的值。
  Future<ResolvedTrustAndEndpoint> _requireTrust(ResolvedEndpoint resolved) async {
    final DesktopTrust? trust = widget.trust;
    if (trust == null) {
      return ResolvedTrustAndEndpoint(endpoint: resolved);
    }
    return trust.load();
  }

  /// 列表里的选中项（或建议值）作为服务器框的预填：用户上次选的那台就是这次要连的，
  /// 而"预填一个空框"等于每次都要重新粘一遍地址。
  ///
  /// 手填的值永远优先：框里已经有内容时不动它（自动连接那几条入口会先写框）。
  Future<void> _loadSignalingServers() async {
    final SignalingServersController? servers = widget.signalingServers;
    if (servers == null) {
      return;
    }
    if (!servers.loaded) {
      await servers.load();
    }
    if (!mounted) {
      return;
    }
    final SignalingServerEntry? selected = servers.selectedEntry;
    final SignalingSuggestion? suggestion = servers.suggestion;
    setState(() {
      if (_signalingServerController.text.trim().isEmpty) {
        _signalingServerController.text =
            selected?.addr ?? (servers.hasUnsavedSuggestion ? suggestion?.addr : null) ?? '';
      }
    });
  }

  /// 给这台目标服务器找 pin。**只有两个来源**（2026-12-08 口径，与 Android 一致）：
  ///
  /// 1. 列表条目自带的 pin —— 用户自己确认过的那台；
  /// 2. **签名 manifest** 为同一地址签的那条 —— 只对「目标就是端点配置里那台」成立。
  ///
  /// 未签名的 `signaling.json` / `endpoint.json` pins **只作建议值**：用户得先把它
  /// 「保存这台」进列表（或升级时由迁移带进条目）才会被用来连接。拿未签名的配置当身份，
  /// 等于让"改了本地文件的人"决定我们信任哪张证书。
  String? _signalingPinFor(String addr) {
    final SignalingServerEntry? entry = widget.signalingServers?.list.entryFor(addr);
    if (entry != null && entry.hasPin) {
      return entry.pin;
    }
    if (_signedServerPins.isNotEmpty && _resolved?.spec.addr == addr) {
      return _signedServerPins.first;
    }
    return null;
  }

  /// 信令那一路的提交：先读懂两串字，再把"服务器 + 码 + 服务端 pin"交给网关。
  ///
  /// 与直连分开的**唯一**理由是两个 host 是不同对象：直连填被控端，信令填服务器。
  /// 合成一条分支就会回到 NYCD-151 那次「把信令地址当被控端去拨」的老路。
  Future<void> _onSubmitSignaling() async {
    if (_controller.busy) {
      return;
    }
    setState(() {
      _signalingError = null;
      _persistWarning = null;
    });
    final ConnectInput input;
    try {
      input = parseConnectInput(_signalingCodeController.text);
    } on ConnectInputError catch (error) {
      setState(() => _signalingError = error.message);
      return;
    }
    // 「码@主机:端口」里的主机是**这次的信令服务器**（三端文案同一句）。
    String serverText = _signalingServerController.text.trim();
    if (input.server != null) {
      serverText = input.server!;
      setState(() => _signalingServerController.text = serverText);
    }
    if (serverText.isEmpty) {
      // 没有选中、也没有手填：说清下一步该做什么，而不是发一个必然失败的请求。
      setState(() => _signalingError =
          '还没有选信令服务器：从上面的列表里选一台，或直接填「主机:端口」');
      return;
    }
    String host;
    int port;
    try {
      final (String parsedHost, int parsedPort) = parseServerAddress(serverText);
      host = parsedHost;
      port = parsedPort;
    } on ConnectInputError catch (error) {
      setState(() => _signalingError = error.message);
      return;
    }
    final String addr = '$host:$port';
    final String? serverPin = _signalingPinFor(addr);
    if (serverPin == null) {
      // 没有服务端身份就不发请求：不校验服务端的"信令"等于让任何人告诉你被控端在哪。
      // 这句话必须写在这里而不是网关里，因为用户要先知道"缺的是配置"。
      // 拒绝文案与 Android 逐字一致（规格 §4）：不提供"跳过校验"的入口。
      setState(() => _signalingError = kSignalingMissingPinReason);
      return;
    }
    // 连的这一台若是列表里的，顺手把它记成"最近使用"：下次它就在最上面，
    // 用户不必在几台之间再猜一次哪个是刚才用的。
    final SignalingServerEntry? known = widget.signalingServers?.list.entryFor(addr);
    if (known != null && known.hasPin && widget.signalingServers != null) {
      await widget.signalingServers!.select(addr);
    }
    if (!mounted) {
      return;
    }
    await _controller.submitViaSignaling(SignalingPairingRequest(
      serverHost: host,
      serverPort: port,
      code: input.code,
      serverPin: serverPin,
      sessionPinSourceLabel: '服务器下发（lookup）',
    ));
  }

  /// 读服务器簿；空簿时用端点层的地址做**一次**种子。
  Future<void> _loadServerBook() async {
    final ServerBookStore? store = widget.serverBookStore;
    if (store == null) {
      return;
    }
    ServerBook book = await store.load();
    if (!mounted) {
      return;
    }
    // 端点层（endpoint.json / endpoint-user.json）是**信令地址**，不是可直连的桌面主机
    // （docs/endpoint-config.md 标题与 §1：host/port/pins 三件是同一个对象，绑在信令服务器上）。
    // 改前这里把它当对端播种进服务器簿，于是桌面端直接拨信令服务器：TCP 与 TLS 都能通
    // （那本来就是一台 TLS 服务），会话协议永远没有回应 —— 12s 后只剩一句「握手超时」，
    // 服务端看不到任何 lookup、宿主看不到任何 session.start，现场无从判断拨错了对象
    // （2026-12-05 现场，NYCD-151）。地址的权威是服务器簿；簿为空时不猜，让用户填。
    setState(() {
      _book = book;
      _persistWarning = store.lastWarning;
    });
  }

  /// 这台服务器现在的身份结论（给人看的一行）。
  String get _identitySummary {
    if (_explicitPins.isNotEmpty) {
      return '运维下发的 pin（${_explicitPins.length} 条 · 来源：${_explicitPinLabel ?? '配置'}）：严格校验，不做 TOFU';
    }
    final ServerEntry? selected = _book.selected;
    if (selected == null) {
      return '还没有服务器';
    }
    if (!selected.hasIdentity) {
      return '未记录：首次连上后自动记住对端证书指纹';
    }
    final String? seenAt = selected.identitySeenAt;
    final String when =
        seenAt == null ? '' : '，首次 ${seenAt.length >= 10 ? seenAt.substring(0, 10) : seenAt}';
    return '已记录 ${fingerprintPrefix(selected.identitySpki!)}$when';
  }

  /// 提交：把那一串字读懂，再交给 [_connectTo]。
  Future<void> _onSubmit() async {
    // 自动连接一类的入口会绕过按钮，所以按方式分流必须在这里也做一次。
    if (_mode == LinkMode.signaling) {
      await _onSubmitSignaling();
      return;
    }
    final ConnectInput input;
    try {
      input = parseConnectInput(_connectController.text);
    } on ConnectInputError catch (error) {
      setState(() => _connectError = error.message);
      return;
    }
    final String host = input.host ?? _book.selected?.host ?? '';
    final int? port = input.port ?? _book.selected?.port;
    if (port == null) {
      setState(() => _connectError = '还没有服务器：请按「配对码@主机:端口」填写，或先添加一台服务器');
      return;
    }
    await _connectTo(host: host, port: port, code: input.code);
  }

  /// 一次连接的完整判定：目标 → 身份（显式 pin / 已记录 / 首次交给配对码）→ 拨号 → 记身份 / 身份变化处置。
  ///
  /// 首次连接**不再先握一次手取指纹**（2026-12-03，方案 §P1）：没有 pin 时那条会话以
  /// 「TLS + 配对码（SRP-6a）」建立，对端指纹由 v1.19 的 `nycdesk_peer_pin` 钩子在握手后
  /// 交给 [SessionSummary.peerPin]。那次额外握手多开一条 TCP、把同一件事做两遍，又只在
  /// **成功**时才有指纹 —— 错 pin 时恰恰拿不到，而那才是用户最需要知道对面是谁的时刻。
  Future<void> _connectTo({required String host, required int port, required String code}) async {
    if (_controller.busy || !mounted) {
      return;
    }
    setState(() {
      _connectError = null;
      _persistWarning = null;
    });
    _controller.setTarget(host: host, port: '$port', code: code);
    await _rememberBook(_book.ensureServer(host, port).select('$host:$port'));
    final ServerEntry? server = _book.entryFor('$host:$port');
    if (server == null || !mounted) {
      return;
    }

    final bool firstUse;
    final List<String> pins;
    final String label;
    if (_explicitPins.isNotEmpty) {
      firstUse = false;
      pins = _explicitPins;
      label = _explicitPinLabel ?? '配置下发';
    } else if (server.hasIdentity) {
      firstUse = false;
      pins = <String>[server.identitySpki!];
      label = 'TOFU（已记录）';
    } else {
      // 首次：没有 pin 也没有记录 —— 身份交给配对码，连上之后再把指纹记下来。
      firstUse = true;
      pins = const <String>[];
      label = '配对码认证（首次）';
    }
    _controller.updateSessionPins(pins, label);
    await _controller.submit();
    if (!mounted) {
      return;
    }
    if (firstUse && _controller.phase == PairingPhase.connected) {
      final String? observed = _controller.session?.peerPin;
      if (observed != null && observed.isNotEmpty) {
        await _rememberBook(_book.withIdentity('$host:$port', observed, DateTime.now()));
      }
    }
    if (_controller.errorWire != kTlsPinMismatchWire) {
      return;
    }
    await _onPinMismatch(host: host, port: port, code: code, explicit: _explicitPins.isNotEmpty);
  }

  /// 会话通道拒绝了证书（`TLS_PIN_MISMATCH`）。两条路分开处置：
  ///   * 显式 pin（运维下发 / 高级里手填）：**不**自动更新、不提供「继续」——钉住的身份只能由人改；
  ///   * TOFU 记录：新指纹与记录并列给人看，由人决定是否接受（方案 §2「不阻断」）。
  ///
  /// "对面现在是谁"取自**这次失败握手里**观测到的值（`nycdesk_peer_pin` 成功失败都有），
  /// 不再为看一眼指纹再拨一次号：那条连接既多一次 `auth.failed`，又可能撞上另一份部署。
  Future<void> _onPinMismatch({
    required String host,
    required int port,
    required String code,
    required bool explicit,
  }) async {
    final String? observed = _controller.failurePeerPin;
    if (observed == null || observed.isEmpty) {
      setState(() => _connectError = '服务器证书校验失败，但本端拿不到对端现在的指纹'
          '（原生库没有 `nycdesk_peer_pin` 导出，或握手没走到出示证书那一步）。\n'
          '请升级 `nycdesk_ffi.dll`（≥ v1.19）后重试；确认真实身份之前不要继续。');
      return;
    }
    if (explicit) {
      setState(() => _connectError = '服务器证书与本端配置的 pin 不一致。\n'
          '服务器出示的（叶子 SPKI）：$observed\n'
          '本端配置的：${_explicitPins.join('、')}\n'
          '显式配置的身份不会自动更新：确认是换了证书，请改「高级」里的 pin。');
      return;
    }
    final String? stored = _book.entryFor('$host:$port')?.identitySpki;
    if (stored == observed) {
      setState(() => _connectError = '服务器身份校验失败，但对端现在的指纹与记录一致'
          '（${fingerprintPrefix(observed)}）：两次拨号之间证书变过。请重试。');
      return;
    }
    final bool proceed =
        await _confirmIdentityChange(host: host, port: port, stored: stored, observed: observed);
    if (!proceed || !mounted) {
      return;
    }
    await _rememberBook(_book.withIdentity('$host:$port', observed, DateTime.now()));
    await _connectTo(host: host, port: port, code: code);
  }

  Future<bool> _confirmIdentityChange({
    required String host,
    required int port,
    required String? stored,
    required String observed,
  }) {
    return showConfirmDialog(
      context,
      dialogKey: const Key('pairingIdentityChangedDialog'),
      title: const Text('服务器身份变了'),
      content: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text('$host:$port 出示的证书与上次记下的不是同一张。'),
          const SizedBox(height: 8),
          Text('之前：${stored == null ? '（无记录）' : fingerprintPrefix(stored)}'),
          Text('现在：${fingerprintPrefix(observed)}'),
          const SizedBox(height: 8),
          const Text('你自己换过证书（重装、换机器、续期）就继续；没做过这件事就先停下，确认对面是谁。'),
        ],
      ),
      cancelLabel: '停下',
      cancelKey: const Key('pairingIdentityChangedCancel'),
      confirmLabel: '继续',
      confirmKey: const Key('pairingIdentityChangedContinue'),
    );
  }

  /// 落盘服务器簿。失败**不拦连接**，但必须说清楚"这次不会被记住"——包括学到的身份。
  Future<void> _rememberBook(ServerBook book) async {
    if (!mounted) {
      return;
    }
    setState(() => _book = book);
    final ServerBookStore? store = widget.serverBookStore;
    if (store == null) {
      return;
    }
    try {
      await store.save(book);
    } on FileSystemException catch (error) {
      if (mounted) {
        setState(() => _persistWarning =
            '服务器簿未能保存（${error.osError?.message ?? error.message}）：本次的选择与身份不会被记住');
      }
    }
  }

  Future<void> _selectServer(String address) => _rememberBook(_book.select(address));

  Future<void> _addServer() async {
    String text = '';
    final String? typed = await showDialog<String>(
      context: context,
      builder: (BuildContext dialogContext) => AlertDialog(
        key: const Key('pairingAddServerDialog'),
        title: const Text('添加服务器'),
        content: TextField(
          key: const Key('pairingAddServerField'),
          autofocus: true,
          decoration: const InputDecoration(
            labelText: '主机:端口',
            hintText: 'example.com:9443',
            border: OutlineInputBorder(),
          ),
          onChanged: (String value) => text = value,
          onSubmitted: (String value) => Navigator.of(dialogContext).pop(value),
        ),
        actions: <Widget>[
          TextButton(
            key: const Key('pairingAddServerCancel'),
            onPressed: () => Navigator.of(dialogContext).pop(),
            child: const Text('取消'),
          ),
          FilledButton(
            key: const Key('pairingAddServerConfirm'),
            onPressed: () => Navigator.of(dialogContext).pop(text),
            child: const Text('添加'),
          ),
        ],
      ),
    );
    if (typed == null || !mounted) {
      return;
    }
    String host;
    int port;
    try {
      final (String parsedHost, int parsedPort) = parseServerAddress(typed);
      host = parsedHost;
      port = parsedPort;
    } on ConnectInputError catch (error) {
      setState(() => _connectError = error.message);
      return;
    }
    await _rememberBook(_book.ensureServer(host, port).select('$host:$port'));
  }

  Future<void> _removeServer() async {
    final ServerEntry? selected = _book.selected;
    if (selected == null) {
      return;
    }
    await _rememberBook(_book.remove(selected.address));
  }

  /// 删除用户层 = 恢复配置默认（高级那一层的地址与 pin）；服务器簿与身份记录不动。
  Future<void> _resetEndpoint() async {
    final EndpointStore? store = widget.endpointStore;
    if (store == null) {
      return;
    }
    await store.clearUser();
    if (!mounted) {
      return;
    }
    setState(() => _persistWarning = null);
    await _loadEndpoint();
  }

  /// 高级那一层的地址是否还等于"当前选中的服务器"：不等就是用户自己在簿里换过。
  EndpointSource _currentSource(ResolvedEndpoint resolved) =>
      _book.selected?.address == resolved.spec.addr ? resolved.source : EndpointSource.user;

  @override
  void didUpdateWidget(PairingPage oldWidget) {
    super.didUpdateWidget(oldWidget);
    // 设置页保存了新的端点 → 重新读一次，否则"高级"那一行还停在上一个地址。
    if (oldWidget.endpointRevision != widget.endpointRevision &&
        widget.endpointStore != null) {
      unawaited(_loadEndpoint());
    }
  }

  /// 选中项变了就把服务器框同步过去：列表与手填框说的是同一件事，两份值不一致时
  /// 用户会以为"我选了但它没生效"。
  ///
  /// 只在**选中项本身**变化时同步，别的通知（编辑、删除别的行）不动手填框——
  /// 否则用户刚粘进去的临时地址会被一次列表变更顺手冲掉。
  void _onSignalingServersChanged() {
    final String? addr = widget.signalingServers?.selectedAddress;
    if (addr == null || addr == _lastSelectedSignaling || !mounted) {
      return;
    }
    _lastSelectedSignaling = addr;
    setState(() => _signalingServerController.text = addr);
  }

  @override
  void dispose() {
    widget.signalingServers?.removeListener(_onSignalingServersChanged);
    _signalingServerController.dispose();
    _signalingCodeController.dispose();
    _connectController.dispose();
    if (_ownsController) {
      _controller.dispose();
    }
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: _controller,
      builder: (BuildContext context, Widget? child) {
        final SessionSummary? session = _controller.session;
        if (_controller.phase == PairingPhase.connected && session != null) {
          return SessionShellPage(
            session: session,
            transferGateway: widget.fileTransfer,
            cameraGateway: widget.camera,
            live: _controller.live,
            onDisconnect: _controller.disconnect,
            onInput: _controller.sendInput,
            // coveredKey 会一路传到 FFI 与被控端（schema_rev 18）；网关不支持时页面
            // 会退回「客户端自己丢副本」，不会让同一个字符在远端出现两次。
            onText: (String text, int replaceLen, int coveredKey) =>
                _controller.sendText(text, replaceLen, coveredKey: coveredKey),
            supportsTextKeyDedup: _controller.supportsTextKeyDedup,
            onSelectDisplay: _controller.selectDisplay,
            cpuFrames: widget.gateway.cpuFrames,
            cursorClip: widget.cursorClip,
            relativePointer: widget.gateway.relativePointer,
            embedded: widget.embedded,
            showDiagnostics: widget.showDiagnostics,
            panelLayoutStore: widget.panelLayoutStore,
          );
        }
        return _buildForm(context);
      },
    );
  }

  Widget _buildForm(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final LinkPlan plan = _plan;
    final Widget body = AppPageBody(
      children: <Widget>[
        const PageHeader(title: '主控端'),
        // 本机设备信息卡只在有身份探针时出现：没有探针就没有"这台机器是谁"可写。
        if (widget.identityProbe != null) _buildLocalIdentityCard(context),
        _buildConnectionCard(theme, plan),
        _buildInfoCard(theme),
        if (widget.logBuffer != null) _buildLogBox(),
      ],
    );
    if (widget.embedded) {
      // 壳已经提供了导航与状态栏：这里只交内容，避免出现两条 AppBar。
      return body;
    }
    return Scaffold(
      appBar: AppBar(
        title: const Text('NYCDesk · 连接与配对'),
        actions: <Widget>[
          if (widget.controlled != null)
            // 被控入口只有这一个：点开是被控页，授权动作发生在那一页上。
            ListenableBuilder(
              listenable: widget.controlled!,
              builder: (BuildContext context, Widget? _) {
                final bool active = widget.controlled!.isListening;
                return Padding(
                  padding: const EdgeInsets.only(right: 8),
                  child: TextButton.icon(
                    key: const Key('controlledEntryButton'),
                    icon: Icon(active ? Icons.warning_amber_rounded : Icons.shield_outlined,
                        color: active ? kDanger : null),
                    label: Text(active ? '正在被控' : '被控端'),
                    onPressed: () => Navigator.of(context).push(
                      MaterialPageRoute<void>(
                        builder: (_) => ControlledPage(
                          controller: widget.controlled!,
                          settingsStore: widget.settingsStore,
                        ),
                      ),
                    ),
                  ),
                );
              },
            ),
        ],
      ),
      body: body,
    );
  }

  /// 「本机设备信息」：这台主控端的设备 ID 与指纹（对方核对"是不是这台机器"用）。
  Widget _buildLocalIdentityCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final IdentitySnapshot? identity = _identity;
    final bool ready = identity != null && identity.ready;
    return AppCard(
      key: const Key('pairingDeviceCard'),
      header: Row(
        children: <Widget>[
          Text('本机设备', style: theme.textTheme.labelSmall?.copyWith(letterSpacing: 0.5)),
          const Spacer(),
          IconButton(
            key: const Key('pairingDeviceRefresh'),
            tooltip: '重新读取身份',
            onPressed: _identityBusy ? null : () => _loadIdentity(),
            icon: const Icon(Icons.refresh, size: 16),
          ),
        ],
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          if (identity == null)
            Text(
              _identityBusy ? '读取中…' : '还没有读到本机身份',
              key: const Key('pairingDevicePending'),
              style: theme.textTheme.bodySmall,
            )
          else if (!ready)
            Text(
              '本机身份不可用：${identity.error ?? '未知原因'}',
              key: const Key('pairingDeviceError'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            )
          else ...<Widget>[
            ValueRow(
              label: '设备 ID',
              value: identity.deviceId ?? '',
              keyValue: const Key('pairingDeviceId'),
              mono: true,
              copyable: true,
            ),
            ValueRow(
              label: '指纹',
              value: identity.shortFingerprint ?? '',
              keyValue: const Key('pairingDeviceFingerprint'),
              mono: true,
              copyable: true,
            ),
          ],
        ],
      ),
    );
  }

  /// 「连接方式」卡：分段 + 直连（历史连接 + 配对码）/ 信令（服务器列表 + 两个字段）（规格 §4.3）。
  Widget _buildConnectionCard(ThemeData theme, LinkPlan plan) {
    final ServerEntry? selected = _book.selected;
    return AppCard(
      key: const Key('pairingConnectionCard'),
      title: '连接方式',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          // 连接方式是**两个入口**，不是同一个输入框的两种写法（用户 2026-12-07）。
          LinkModeSelector(
            keyPrefix: 'pairing',
            value: _mode,
            onChanged: _switchMode,
          ),
          const SizedBox(height: 6),
          Text(
            plan.mode.tagline,
            key: const Key('pairingModeTagline'),
            style: theme.textTheme.bodySmall,
          ),
          const SizedBox(height: 12),
          if (plan.mode == LinkMode.direct) ...<Widget>[
            _buildServerHistory(context, selected),
            const SizedBox(height: 12),
            _field(
              fieldKey: const Key('pairingConnectField'),
              controller: _connectController,
              label: '配对码',
              hint: 'A1B2-C3D4（也可写 A1B2C3D4@主机:端口）',
              errorText: _connectError ?? _controller.codeError,
              enabled: !_controller.busy,
              onChanged: (_) {
                if (_connectError != null) {
                  setState(() => _connectError = null);
                }
              },
            ),
          ] else ...<Widget>[
            // 信令（v1.21，NYCD-178）：先选服务器，再填码。服务器由服务器告诉你在哪，
            // 所以这里**不**出现被控端地址——那是直连那一组字段。
            //
            // 列表在上、手填在下：选中一台 = 用它 lookup；下面那两格仍然可以手填，
            // 且**覆盖**选择（"临时指向别处"是现场很常见的一步，不许逼用户先入库）。
            if (widget.signalingServers != null) ...<Widget>[
              CollapsibleSection(
                title: '信令服务器列表',
                icon: Icons.cloud_outlined,
                expanded: _serversExpanded,
                onToggle: () => setState(() => _serversExpanded = !_serversExpanded),
                bodyKey: const Key('pairingSignalingServersBody'),
                child: SignalingServerListCard(
                  controller: widget.signalingServers!,
                  keyPrefix: 'pairing',
                ),
              ),
              const SizedBox(height: 8),
              Text(
                '下面两格可以手填；手填的服务器覆盖上面的选择。',
                key: const Key('pairingSignalingManualHint'),
                style: theme.textTheme.bodySmall,
              ),
              const SizedBox(height: 8),
            ],
            _field(
              fieldKey: const Key('pairingSignalingServerField'),
              controller: _signalingServerController,
              label: '服务器',
              hint: '例如 signal.example.com:8443',
              errorText: _signalingError,
              enabled: !_controller.busy,
              onChanged: (_) {
                if (_signalingError != null) {
                  setState(() => _signalingError = null);
                }
              },
            ),
            const SizedBox(height: 12),
            _field(
              fieldKey: const Key('pairingSignalingCodeField'),
              controller: _signalingCodeController,
              label: '配对码',
              hint: '例如 ABCD-1234（也可写 ABCD1234@主机:端口）',
              enabled: !_controller.busy,
              onChanged: (_) {
                if (_signalingError != null) {
                  setState(() => _signalingError = null);
                }
              },
            ),
            const SizedBox(height: 8),
            Text(
              key: const Key('pairingSignalingStatus'),
              statusLine(
                switch (_controller.phase) {
                  PairingPhase.idle => LinkPhase.idle,
                  PairingPhase.connecting => LinkPhase.connecting,
                  PairingPhase.connected => LinkPhase.connected,
                  PairingPhase.failed => LinkPhase.failed,
                },
                _controller.busy ? '正在经服务器查找被控端' : null,
              ),
              style: theme.textTheme.bodySmall,
            ),
          ],
          if (widget.onOpenSettings != null) ...<Widget>[
            const SizedBox(height: 4),
            Align(
              alignment: Alignment.centerLeft,
              child: TextButton.icon(
                key: const Key('pairingOpenSettings'),
                onPressed: widget.onOpenSettings,
                icon: const Icon(Icons.settings_outlined, size: 16),
                label: const Text('默认端口与历史连接在设置里改'),
              ),
            ),
          ],
          if (plan.notice != null) ...<Widget>[
            const SizedBox(height: 12),
            AppNotice(
              key: const Key('pairingModeNotice'),
              tone: StatusTone.warning,
              child: Text(plan.notice!),
            ),
          ],
          const SizedBox(height: 8),
          if (_controller.busy)
            const LinearProgressIndicator(key: Key('pairingProgress')),
          if (_controller.errorWire != null ||
              _controller.failureKind == PairingFailureKind.timeout)
            _buildErrorBox(theme),
          const SizedBox(height: 16),
          Wrap(
            spacing: 12,
            runSpacing: 8,
            crossAxisAlignment: WrapCrossAlignment.center,
            children: <Widget>[
              FilledButton(
                key: const Key('pairingSubmitButton'),
                onPressed: (_controller.busy || !plan.primaryEnabled) ? null : _onSubmit,
                child: Text(_controller.busy ? '连接中…' : plan.primaryLabel),
              ),
              if (plan.alt != null)
                TextButton(
                  key: const Key('pairingAltMode'),
                  onPressed:
                      _controller.busy ? null : () => _switchMode(plan.alt!.mode),
                  child: Text(plan.alt!.label),
                ),
              if (_controller.busy)
                OutlinedButton(
                  key: const Key('pairingCancelButton'),
                  onPressed: _controller.cancel,
                  child: const Text('取消'),
                ),
              if (_controller.failed)
                TextButton(
                  key: const Key('pairingRetryButton'),
                  onPressed: _controller.busy ? null : _controller.retry,
                  child: const Text('重试'),
                ),
              TextButton(
                key: const Key('pairingPreviewButton'),
                onPressed: _controller.busy ? null : _controller.preview,
                child: const Text('界面预览（模拟）'),
              ),
            ],
          ),
          if (_persistWarning != null) ...<Widget>[
            const SizedBox(height: 8),
            Text(
              _persistWarning!,
              key: const Key('endpointPersistWarning'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          ],
        ],
      ),
    );
  }

  /// 直连的「历史连接」：服务器簿里每一台一行，点一下选中，右侧删除（ycdesk history-list）。
  Widget _buildServerHistory(BuildContext context, ServerEntry? selected) {
    final ThemeData theme = Theme.of(context);
    return Container(
      key: const Key('pairingServerSelect'),
      decoration: BoxDecoration(
        color: theme.colorScheme.surfaceContainer,
        borderRadius: BorderRadius.circular(kRadius),
        border: Border.all(color: theme.colorScheme.outline),
      ),
      padding: const EdgeInsets.all(8),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          SectionHeader(
            label: '被控端地址',
            hint: Text('点一行即选中', style: theme.textTheme.labelSmall),
          ),
          const SizedBox(height: 6),
          if (_book.servers.isEmpty)
            Padding(
              padding: const EdgeInsets.symmetric(vertical: 10),
              child: Text(
                '还没有保存的被控端。点「添加被控端」填「主机:端口」，'
                '或者直接在下面的配对码里写「码@主机:端口」。',
                key: const Key('pairingServerEmpty'),
                style: theme.textTheme.bodySmall,
              ),
            )
          else
            for (final ServerEntry entry in _book.servers)
              _serverRow(theme, entry, entry.address == selected?.address),
          const SizedBox(height: 2),
          Row(
            children: <Widget>[
              TextButton.icon(
                key: const Key('pairingAddServerButton'),
                onPressed: _controller.busy ? null : _addServer,
                icon: const Icon(Icons.add, size: 16),
                label: const Text('添加被控端'),
              ),
              const Spacer(),
              IconButton(
                key: const Key('pairingRemoveServerButton'),
                tooltip: '移除选中的这台',
                onPressed: (_controller.busy || selected == null) ? null : _removeServer,
                icon: const Icon(Icons.delete_outline, size: 16),
              ),
            ],
          ),
        ],
      ),
    );
  }

  Widget _serverRow(ThemeData theme, ServerEntry entry, bool selected) {
    return Padding(
      padding: const EdgeInsets.only(bottom: 4),
      child: AppTappable(
        borderRadius: kRadiusSm,
        selected: selected,
        semanticLabel: '连接到 ${entry.address}',
        onTap: _controller.busy ? null : () => unawaited(_selectServer(entry.address)),
        child: Container(
          key: Key('pairingServerRow-${entry.address}'),
          padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
          decoration: BoxDecoration(
            color: selected
                ? theme.colorScheme.primaryContainer
                : theme.colorScheme.surfaceContainerLow,
            borderRadius: BorderRadius.circular(kRadiusSm),
            border: Border.all(
              color: selected ? theme.colorScheme.primary : theme.colorScheme.outline,
            ),
          ),
          child: Row(
            children: <Widget>[
              Icon(
                Icons.computer_outlined,
                size: 16,
                color: theme.colorScheme.onSurfaceVariant,
              ),
              const SizedBox(width: 8),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: <Widget>[
                    Text(entry.address, style: theme.textTheme.titleSmall),
                    Text(
                      entry.hasIdentity ? '身份已记录（TOFU）' : '首次连上后自动记住对端证书',
                      style: theme.textTheme.bodySmall,
                    ),
                  ],
                ),
              ),
              if (selected)
                Text(
                  '已选',
                  style: theme.textTheme.labelSmall?.copyWith(
                    color: theme.colorScheme.primary,
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }

  /// 连接日志（log-box，默认收起）：进程级日志里最近的那些行。
  Widget _buildLogBox() {
    final LogBuffer buffer = widget.logBuffer!;
    return ListenableBuilder(
      listenable: buffer,
      builder: (BuildContext context, Widget? _) {
        return LogBox(
          key: const Key('pairingLogCard'),
          keyPrefix: 'pairingLog',
          title: '连接日志',
          lines: buffer.lines,
          emptyText: '本次运行还没有日志',
          trailing: <Widget>[
            IconButton(
              key: const Key('pairingLogCopy'),
              tooltip: '复制日志',
              style: IconButton.styleFrom(foregroundColor: kLogMuted),
              onPressed: buffer.lines.isEmpty
                  ? null
                  : () => Clipboard.setData(ClipboardData(text: buffer.text)),
              icon: const Icon(Icons.copy, size: 16),
            ),
          ],
        );
      },
    );
  }

  /// 切连接方式：只改这一个值，摆什么由 [planFor] 决定。换了方式就不该带着上一方式的报错。
  void _switchMode(LinkMode mode) {
    if (_mode == mode) {
      return;
    }
    setState(() {
      _mode = mode;
      _connectError = null;
      _signalingError = null;
    });
  }

  /// 「高级」那一层的来源。地址的权威是服务器簿，这里只回答"配置下发的是什么"。
  ///
  /// 两者不同源正是「连不上」最难查的一类——用户换了服务器、pin 还是配置层那份，
  /// 握手必然被证书校验拒掉，而界面上只有一个地址看不出来。
  Widget _buildEndpointOrigin(ThemeData theme) {
    final String? error = _endpointError;
    if (error != null) {
      return Text(
        key: const Key('endpointOriginError'),
        '配置下发的端点/身份不可用：$error（本次按 TOFU 连接）',
        style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
      );
    }
    final ResolvedEndpoint? resolved = _resolved;
    if (resolved == null) {
      return Text(key: const Key('endpointOriginText'), '端点来源：读取中…', style: theme.textTheme.bodySmall);
    }
    // 端点层是**信令地址**，它不是可直连的对端：写成「信令地址 …」才不会让人以为
    // 那一串就是"对面这台机器"，也不会再被播种进服务器簿去直拨（2026-12-05 现场）。
    final ServerEntry? selected = _book.selected;
    final String addr = selected != null
        ? '服务器簿里选中的 ${selected.address}'
        : '信令地址 ${resolved.spec.addr}（不是被控端的直连地址：请在连接串里填对面主机的地址）';
    return Row(
      children: <Widget>[
        Expanded(
          child: Text(
            key: const Key('endpointOriginText'),
            // 「端点来源」这个说法在地址不再来自端点层之后会误导：这一行说的是**信令配置**
            // 与身份的来源，不是"要拨的那台机器从哪来"（那由连接串 / 服务器簿决定）。
            '信令配置：${resolved.source.label} · 身份（pin）来源：${resolved.pinSource.label} · $addr',
            style: theme.textTheme.bodySmall,
          ),
        ),
        TextButton(
          key: const Key('endpointResetButton'),
          onPressed: _controller.busy ? null : _resetEndpoint,
          child: const Text('恢复配置默认'),
        ),
      ],
    );
  }

  Widget _buildErrorBox(ThemeData theme) {
    final bool timeout = _controller.failureKind == PairingFailureKind.timeout;
    final String? wire = _controller.errorWire;
    return Container(
      key: const Key('pairingErrorText'),
      margin: const EdgeInsets.only(top: 8),
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: theme.colorScheme.errorContainer,
        borderRadius: BorderRadius.circular(8),
      ),
      child: Text(
        timeout
            ? kPairingTimeoutMessage
            // 原生层给的具体原因优先：ABI 的错误码只有十来个，而信令这一跳的失败态有五种
            // 以上（码不对/服务器没了/被控端下线/限流/超时），折叠成一句等于什么都没说。
            : '${_controller.errorDetail ?? pairingErrorMessage(wire!)}${_identityMismatchHint(wire!)}',
        style: TextStyle(color: theme.colorScheme.onErrorContainer),
      ),
    );
  }

  /// 证书/pin 被拒时，若地址与身份来自不同层级，必须明说病根。
  ///
  /// 只报 pin 不匹配会让运维去查 pin，而真实原因是「改了地址没换身份」——pin 是证书公钥的
  /// 指纹，换服务器必然换 pin。会话通道 TLS 的拒绝码是 [kTlsPinMismatchWire]
  /// （native v1.10 起由 NYCDESK_ERR_TLS_PIN_MISMATCH 映射而来），AUTH_FAILED 是配对码那条
  /// 路径的同类错误，两者都按「认证类错误 + 两个来源不同」处理。
  String _identityMismatchHint(String wire) {
    final ResolvedEndpoint? resolved = _resolved;
    if (resolved == null) {
      return '';
    }
    if (wire != kTlsPinMismatchWire && wire != ProtocolErrorCode.authFailed.wire) {
      return '';
    }
    final EndpointSource source = _currentSource(resolved);
    if (source == resolved.pinSource) {
      return '';
    }
    return '地址与身份来自不同来源：地址来自「${source.label}」，'
        'pin 来自「${resolved.pinSource.label}」'
        '——换服务器必须同时换 pin（pin 是叶子证书公钥的指纹）。';
  }

  /// 详情卡：连接方式 / 信令服务器 / pin 来源 / 端点来源 / 诊断。
  ///
  /// 调问题时先要回答的三件事（用户 2026-12-07）：这次走的是直连还是信令、哪台服务器、
  /// pin 从哪来。三条都摆在第一屏，不让人去别的页面拼。
  Widget _buildInfoCard(ThemeData theme) {
    final LinkPlan plan = _plan;
    final String route = plan.mode == LinkMode.direct
        ? '直连 · 对端 ${_book.selected?.address ?? '未选择'}'
        : '信令服务器 · ${_signalingServerController.text.trim().isEmpty ? '未填写' : _signalingServerController.text.trim()}';
    return AppCard(
      key: const Key('pairingStaticInfo'),
      title: '详情',
      titleTip: const InfoTip(
        key: Key('pairingFfiNoteTip'),
        message: 'FFI v1 已接线：连接走 nycdesk_ffi.dll 的既有会话 runner；'
            '远端画面纹理的引擎注册仍为 PARTIAL（详见 docs/desktop-ffi-v1.md）。',
      ),
      trailing: IconButton(
        key: const Key('pairingDetailsToggle'),
        tooltip: _detailsOpen ? '收起详情' : '展开详情',
        onPressed: () => setState(() => _detailsOpen = !_detailsOpen),
        icon: Icon(_detailsOpen ? Icons.expand_less : Icons.expand_more),
      ),
      child: _detailsOpen
          ? Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: <Widget>[
                _InfoRow(label: '连接方式', value: route),
                _InfoRow(
                  label: '信令服务器',
                  value: _resolved == null ? '未配置' : _resolved!.spec.addr,
                  tip: _resolved == null
                      ? null
                      : '这是配置里下发/上次填的服务器；本次连哪台以连接框里那一行 码@服务器:端口 为准。',
                  tipKey: const Key('pairingSignalingTip'),
                ),
                if (plan.mode == LinkMode.signaling) ...<Widget>[
                  _InfoRow(
                    label: '服务端 pin',
                    value: _serverPinSummary(),
                    tip: ((_signalingTargetEntry()?.hasPin ?? false) ||
                            _signedServerPins.isNotEmpty)
                        ? '信令服务器的证书按这条 pin 校验（中间 CA 的 SPKI）；'
                            '校验不通过就不会建立任何会话。'
                        : null,
                    tipKey: const Key('pairingServerPinTip'),
                  ),
                  _InfoRow(
                    label: '本次通道',
                    value: _signalingDetail(),
                    tip: '经服务器查到的被控端最终走哪条路：直连 / 打洞 / 中继。'
                        '拿不到时就写"未报告"，不猜。',
                    tipKey: const Key('pairingChannelTip'),
                  ),
                ],
                _InfoRow(label: '身份来源', value: _identitySummary),
                const _InfoRow(label: '设备发现', value: '未发现设备（待原生后端）'),
                const _InfoRow(
                    label: '会话通道', value: 'TLS 1.3（握手时以 pin 校验服务端证书）'),
                _InfoRow(
                  label: '配对码',
                  value: '$kPairCodeLength 位字母数字',
                  tip: '旧式 $kLegacyPairCodeLength 位数字仍可用（不分大小写、忽略空格与 -）。',
                  tipKey: const Key('pairingCodeFormatTip'),
                ),
                const SizedBox(height: 12),
                _buildEndpointOrigin(theme),
              ],
            )
          : const SizedBox.shrink(),
    );
  }

  /// 「服务端 pin」那条的诊断值：只说**来源**，不印 pin 本身（规格 §4）。
  ///
  /// 顺序与真正连接时一致：列表条目 → 签名 manifest；都没有就是"不能用"，
  /// 而不是"先连上看"。
  String _serverPinSummary() {
    if (_signalingTargetEntry()?.hasPin ?? false) {
      return '已固定（来自列表里这台服务器）';
    }
    if (_signedServerPins.isNotEmpty) {
      return '已固定（来自签名 manifest，${_signedServerPins.length} 条）';
    }
    return '缺失：$kSignalingMissingPinReason';
  }

  /// 服务器框里那台对应的列表条目；框里为空/读不懂时 null。
  SignalingServerEntry? _signalingTargetEntry() {
    try {
      final (String host, int port) = parseServerAddress(_signalingServerController.text.trim());
      return widget.signalingServers?.list.entryFor('$host:$port');
    } on ConnectInputError {
      return null;
    }
  }

  /// 「本次通道」：只有真连过才有值；没连过就说没连过，不填一个"直连"糊过去。
  String _signalingDetail() {
    final SignalingInfo? info = _controller.session?.signaling;
    if (info == null) {
      return _mode == LinkMode.signaling ? '尚未连接' : '直连（不经服务器）';
    }
    final String lookup = info.lookupMs > 0 ? 'lookup ${info.lookupMs}ms' : 'lookup 用时未报告';
    final String pin = info.serverPinVerified ? '服务端 pin 已校验' : '服务端 pin 未校验';
    return '${info.channelLabel} · $pin · $lookup';
  }

  Widget _field({
    required Key fieldKey,
    required TextEditingController controller,
    required String label,
    required String hint,
    required ValueChanged<String> onChanged,
    String? errorText,
    bool enabled = true,
    TextInputType? keyboardType,
    int? maxLength,
    List<TextInputFormatter>? inputFormatters,
  }) {
    return TextField(
      key: fieldKey,
      controller: controller,
      enabled: enabled,
      keyboardType: keyboardType,
      maxLength: maxLength,
      inputFormatters: inputFormatters,
      onChanged: onChanged,
      decoration: InputDecoration(
        labelText: label,
        hintText: hint,
        errorText: errorText,
        border: const OutlineInputBorder(),
      ),
    );
  }
}

class _InfoRow extends StatelessWidget {
  const _InfoRow({required this.label, required this.value, this.tip, this.tipKey});

  final String label;
  final String value;

  /// 只影响理解的解释（格式细节、作用域）：值本身留在脸上，这一句收进问号。
  final String? tip;
  final Key? tipKey;

  @override
  Widget build(BuildContext context) {
    final String? note = tip;
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 6),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          SizedBox(width: 88, child: Text(label)),
          Expanded(
            child: Row(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: <Widget>[
                Flexible(child: Text(value)),
                if (note != null) InfoTip(key: tipKey, message: note),
              ],
            ),
          ),
        ],
      ),
    );
  }
}
