import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart' show kDebugMode;
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../native/cursor_clip.dart';
import '../../native/desktop_native.dart';
import '../../native/ffi_error_map.dart';
import '../../protocol/gen/errors_gen.dart';
import '../connect/connect_string.dart';
import '../connect/device_history.dart';
import '../connect/device_history_ui.dart';
import '../connect/link_mode.dart';
import '../connect/link_mode_selector.dart';
import '../connect/server_book.dart';
import '../connect/signaling_servers.dart';
import '../connect/signaling_servers_controller.dart';
import '../connect/signaling_servers_ui.dart';
import '../controlled/controlled_page.dart';
import '../controlled/controlled_session_controller.dart';
import '../endpoint/endpoint_config.dart';
import '../shell/info_tip.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import '../settings/desktop_settings.dart';
import '../trust/desktop_trust.dart';
import '../trust/manifest_trust.dart';
import '../trust/peer_identity.dart';
import '../trust/trust_hints.dart';
import '../session/control_panel.dart';
import '../session/session_fullscreen.dart';
import '../session/session_shell_page.dart';
import '../file_manager/remote_files_ffi.dart';
import '../transfer/file_manager_ffi.dart' show FileManagerChannel;
import '../shell/confirm_dialog.dart';
import '../camera/camera_window.dart';
import '../clipboard/clipboard.dart';
import '../transfer/file_transfer.dart';
import 'pairing_controller.dart';
import 'pairing_error_text.dart';
import 'pairing_gateway.dart';
import 'server_address_dialog.dart';

/// 连接与配对页：表单校验 + 网关调用 + 错误/超时/重试/取消。
/// 默认网关为「原生后端未接入」，预览入口使用模拟网关。

/// 启动时先看哪一组连接方式，由**编译期** define 决定
/// （`--dart-define=NYCDESK_INITIAL_MODE=signaling`）。
///
/// 为什么需要它：验收要在真实窗口里截「主控端 · 信令分段」这一张图，而点分段控件意味着
/// 往用户桌面投递输入（2026-11-30 事故之后一律禁止）。编译期常量在发布包里没有值，
/// 行为与没有这段代码时完全一致——它不是运行期开关。
const String kInitialModeDefine = String.fromEnvironment('NYCDESK_INITIAL_MODE');

/// 被控端地址「编辑」的验收入口，由**编译期** define 决定
/// （`--dart-define=NYCDESK_SERVER_EDIT=open:192.168.1.20:7812` 或
///   `--dart-define=NYCDESK_SERVER_EDIT=apply:192.168.1.20:7812,192.168.1.21:7812`）。
///
/// 两段用**逗号**分隔而不是箭头：Windows 上 flutter 的构建链要过 cmd.exe，而
/// `--dart-define=...>...` 里的 `>` 会被当成重定向——2026-12-19 实测构建静默退出 0、
/// 目录里多出一个名叫另一半地址的空文件。逗号在 cmd 里不特殊（与 `NYCDESK_INITIAL_LANES`
/// 同一个分隔符）。
///
/// 为什么需要它：验收要在真实窗口里截「编辑框打开态」与「保存后列表态」两张图，
/// 而点铅笔、点保存都是往用户桌面投递输入（2026-11-30 事故之后一律禁止）。
/// 它不是旁路：`open` 直接调 `_editServerAt`（铅笔那条路），`apply` 调同一个模型方法
/// （保存那条路），只跳过"按下按钮"那一下。发布包里没有值，行为与没有这段代码时一致
/// （与 `NYCDESK_INITIAL_TAB` / `NYCDESK_INITIAL_LANES` 同一约定）。
const String kServerEditDefine = String.fromEnvironment('NYCDESK_SERVER_EDIT');

/// 解析上面那条 define 的两种写法；认不出返回 null（发布包里恒为 null）。
sealed class ServerEditScript {
  const ServerEditScript();
}

/// 只把编辑框打开（预填 [address] 那条）。
class OpenServerEdit extends ServerEditScript {
  const OpenServerEdit(this.address);

  final String address;
}

/// 走一次保存：把 [from] 那条改成 [to]。
class ApplyServerEdit extends ServerEditScript {
  const ApplyServerEdit(this.from, this.to);

  final String from;
  final String to;
}

ServerEditScript? parseServerEditScript(String value) {
  if (value.startsWith('open:')) {
    final String address = value.substring('open:'.length);
    return address.isEmpty ? null : OpenServerEdit(address);
  }
  if (value.startsWith('apply:')) {
    final String rest = value.substring('apply:'.length);
    final int comma = rest.indexOf(',');
    if (comma <= 0 || comma == rest.length - 1) {
      return null;
    }
    return ApplyServerEdit(rest.substring(0, comma), rest.substring(comma + 1));
  }
  return null;
}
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
    this.deviceHistoryStore,
    this.deviceProbe,
    this.signalingServers,
    this.settingsStore,
    this.trust,
    this.controlled,
    this.controller,
    this.embedded = false,
    this.visible = true,
    this.panelLayoutStore,
    this.endpointRevision = 0,
    this.fileTransfer,
    this.clipboardChannel,
    this.camera,
    this.audioChannel,
    this.videoChannel,
    this.hostAudioChannel,
    this.privacyScreenChannel,
    this.lockScreenChannel,
    this.unlockServiceChannel,
    this.unlockChannel,
    this.recordingChannel,
    this.fullscreen,
  });

  final PairingGateway gateway;

  /// 文件互传通道；null = 原生库没有 transfer 导出（或测试没注入），会话页禁用入口。
  final FileTransferGateway? fileTransfer;

  /// 剪贴板通道（v1.27）。null = 老 DLL 没有这组导出，会话页不显示剪贴板区。
  final ClipboardChannel? clipboardChannel;

  /// 摄像头网关；null = 本机没有 v1.20 的摄像头导出（或测试没注入）。
  /// 会话页据此不显示入口，而不是显示一个必然失败的按钮。
  final CameraGateway? camera;

  /// 声音与被控端外放静音通道（v1.22）；null = 本版本没有这条能力。
  final AudioChannel? audioChannel;

  /// 画面开关通道（NYCD-433 任务 B），透传给会话页。
  final VideoControlChannel? videoChannel;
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

  /// 外部（应用壳）持有的控制器：壳要读它的状态来画顶部状态条。
  /// null = 本页自己建一个（旧调用点/测试保持原行为）。
  final PairingController? controller;

  /// 嵌在应用壳的导航布局里：不画自己的 Scaffold/AppBar（壳已经有导航与状态条）。
  final bool embedded;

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
  /// 它现在只承担一件事：给"运维签发的身份"提供显式 pin（签名 manifest 的 session_pins）。
  /// 地址不再从这里出：直连目标由 [serverBookStore] 决定，信令目标由服务器列表决定。
  final EndpointStore? endpointStore;

  /// 服务器簿（多服务器 + 每台的 TOFU 身份）。null = 不读写（widget 测试默认）。
  final ServerBookStore? serverBookStore;

  /// 成功连接过的设备（连接记录）。null = 不读不记（widget 测试与旧调用点保持原行为）。
  ///
  /// 与服务器簿分开的原因见 [DeviceHistory]：那一份是"要连谁"，这一份是"连过谁"。
  final DeviceHistoryStore? deviceHistoryStore;

  /// 连接记录卡的在线探测；null = 真实 TCP 握手。
  ///
  /// 测试必须注入它：真实探测要开一条 socket，而 widget 测试跑在 FakeAsync 里，
  /// socket 的超时定时器永远推不动——那会让"卡在一半的探针"污染整条用例。
  final DeviceProbe? deviceProbe;

  /// 本页此刻是否看得见（壳切到别的页签时为 false）。
  ///
  /// 两个用途：连接记录卡的在线探测在页面不可见时停掉（没人看的时候每 15 秒去连
  /// 一次用户的设备是白烧网络与句柄）；会话页不可见时必须退出键盘捕获并解除鼠标锁定
  /// （IndexedStack 保活 + ExcludeFocus 只挡焦点，挡不住 ClipCursor，D-04）。
  final bool visible;

  /// 信令服务器列表（与被控页、宿主启动参数共用同一份）。
  /// null = 本页不显示选择器，只能手填地址（widget 测试默认）。
  final SignalingServersController? signalingServers;

  /// 身份（pin）来源：签名 manifest（W1.5）。null = 不取信任值（widget 测试）。
  ///
  /// 有它的时候**身份只从它来**：端点配置层不再自带 pin，也没有编译进来的兜底值。
  final DesktopTrust? trust;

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

  /// 信令方式只有一只输入框：配对码（也可粘贴「码@主机:端口」，串里的服务器必须是列表里那台）。
  /// 目标是**列表里的选中项**，不再有手填地址的第二条路（2026-12-08）。
  late final TextEditingController _signalingCodeController;

  /// 信令表单自己的错误（服务器地址形状 / 码形状 / 缺服务端身份）。
  String? _signalingError;

  /// **签名 manifest** 为「端点配置里那台服务器」签的 pin（与设备会话 pin 不是同一张证书）。
  ///
  /// 只取 `trusted.trust.pins`，不取 `merged.pins`：后者在没有签名 manifest 时会回落成
  /// `endpoint.json` 里未签名的 pins —— 那份是**建议值**，不是身份（2026-12-08 口径，
  /// 与 Android 一致：身份只来自用户确认过的列表条目或签名 manifest）。
  List<String> _signedServerPins = const <String>[];

  /// 当前解析出的端点；null 表示还没读到或读取失败（见 [_endpointError]）。
  ResolvedEndpoint? _resolved;
  String? _endpointError;

  /// 验签通过的身份一句话（来源 + key_id + 版本）；null = 这次没有可用的签名身份。
  /// 它与 [_endpointError] 互斥：一个说"身份从哪来"，一个说"为什么没有"。
  String? _manifestDetail;

  String? _persistWarning;

  /// 服务器簿（含每台的 TOFU 身份）。null/空 = 还没读或这次没接存储。
  ServerBook _book = const ServerBook();

  /// 成功连接过的设备（最近连接在前）。
  DeviceHistory _history = const DeviceHistory();

  /// 连接方式：默认直连；信令（v1.21 NYCD-178）与直连是两条独立的路。
  /// 角色在本页固定是「主控端」：被控端是壳里的另一个导航项。
  LinkMode _mode = linkModeFromName(kInitialModeDefine);

  /// 信令服务器列表默认展开：它决定"能不能找到对面"，是首屏要看到的事实。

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
    _signalingCodeController = TextEditingController(text: _controller.code);
    if (widget.endpointStore != null ||
        widget.serverBookStore != null ||
        widget.signalingServers != null) {
      unawaited(_bootstrap());
    } else if (widget.autoHost != null && widget.autoPort != null) {
      _applyAutoConnect();
    }
  }

  /// 先读端点层（显式 pin / 签名 manifest 的地址）、再读服务器列表与服务器簿，
  /// 最后才决定是否按 AUTOCONNECT 拨号。
  Future<void> _bootstrap() async {
    final bool autoConnect = widget.autoHost != null && widget.autoPort != null;
    await _loadEndpoint();
    await _loadSignalingServers();
    await _loadServerBook();
    await _loadDeviceHistory();
    await _applyServerEditHarness();
    if (!mounted || !autoConnect) {
      return;
    }
    _applyAutoConnect();
  }

  /// 截图入口（见 [kServerEditDefine]）。发布包里 define 为空，整段不执行；
  /// 再加一道 `kDebugMode` 闸门——这一串会真的写地址簿，属"能改数据"的取证开关，
  /// 与只决定"停在哪儿"的 INITIAL_TAB 不同类（与 `NYCDESK_INITIAL_LANES` 同一条纪律）。
  Future<void> _applyServerEditHarness() async {
    if (!kDebugMode) {
      return;
    }
    final ServerEditScript? script = parseServerEditScript(kServerEditDefine);
    if (script == null || !mounted) {
      return;
    }
    switch (script) {
      case OpenServerEdit(:final String address):
        WidgetsBinding.instance.addPostFrameCallback((_) {
          if (mounted) {
            unawaited(_editServerAt(address));
          }
        });
      case ApplyServerEdit(:final String from, to: final String to):
        String host;
        int port;
        try {
          final (String parsedHost, int parsedPort) = parseServerAddress(to);
          host = parsedHost;
          port = parsedPort;
        } on ConnectInputError {
          return;
        }
        await _rememberBook(_book.editAddress(from, host: host, port: port));
    }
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
    }
    if (port == null || port < 1 || port > 65535) {
      setState(() => _connectError = '自动连接的端口「${widget.autoPort}」不合法');
      return;
    }
    if (widget.autoSignaling) {
      // 信令：目标是**列表里的那一台**。自动连接不绕过列表：找不到/没 pin 就当场报错，
      // 否则等于用一条命令行参数替用户决定信任谁（2026-12-08 口径）。
      setState(() => _mode = LinkMode.signaling);
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted) {
          unawaited(_submitSignalingTo('$host:${widget.autoPort}'));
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

  /// 读端点层：拿运维下发的**显式 pin**，以及配置里的信令地址（后者只用来回答
  /// "签名 manifest 签的是不是列表里这一台"）。
  ///
  /// 地址的权威是服务器簿与信令服务器列表：端点层不再预填任何输入框（NYCD-189）。
  /// pin 仍按来源严格校验：只要有一份可用的下发身份，就**不做** TOFU。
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
        _manifestDetail = trusted.trust?.label;
        _explicitPins = List<String>.unmodifiable(trusted.merged.sessionPins);
        _explicitPinLabel = trusted.pinSourceLabel;
        // 信令服务器自己的 pin 与设备会话 pin 是两张证书：前者校验"你是不是那台服务器"，
        // 后者校验"你是不是那台被控端"。这里存前者，绝不拿它顶替后者；
        // 而且只认**签名 manifest**（`trust` 为空时 merged 会回落成未签名的端点层）。
        _signedServerPins =
            List.unmodifiable(trusted.trust?.pins ?? const <String>[]);
      });
    } on EndpointConfigException catch (error) {
      if (!mounted) {
        return;
      }
      setState(() {
        _resolved = null;
        _endpointError = '${error.message}。'
            '处置：检查运维下发的 endpoint.json（%PROGRAMDATA% 下的 nycdesk 目录，或用户层 endpoint-user.json）的字段；'
            '坏文件不会被静默忽略，修好或删除后重开本页。';
        _manifestDetail = null;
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
        // 用户 2026-12-18 的纪律：报问题的同时必须给处置动作，且按失败分类给不同的那一句。
        _endpointError =
            '没有可信的下发身份（manifest）：$error。${manifestRemedy(error.failure)}';
        _manifestDetail = null;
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

  /// 列表是信令目标的唯一来源：本页只负责把它读进来（选中项由控制器持有）。
  Future<void> _loadSignalingServers() async {
    final SignalingServersController? servers = widget.signalingServers;
    if (servers == null || servers.loaded) {
      return;
    }
    await servers.load();
    if (mounted) {
      setState(() {});
    }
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

  /// 信令那一路的提交：服务器**只从列表来**，配对码是唯一的手填项。
  ///
  /// 与直连分开的**唯一**理由是两个 host 是不同对象：直连填被控端，信令填服务器。
  /// 合成一条分支就会回到 NYCD-151 那次「把信令地址当被控端去拨」的老路。
  ///
  /// 「码@主机:端口」仍认，但串里的服务器必须能在列表里找到同一台（有 pin 才能用）：
  /// 手填地址那条路删掉之后，身份只来自列表条目或签名 manifest，没有第三条路。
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
    final SignalingServersController? servers = widget.signalingServers;
    final String addr;
    if (input.server != null) {
      try {
        final (String host, int port) = parseServerAddress(input.server!);
        addr = '$host:$port';
      } on ConnectInputError catch (error) {
        setState(() => _signalingError = error.message);
        return;
      }
      if (servers?.list.entryFor(addr) == null) {
        setState(() => _signalingError =
            '服务器 $addr 不在列表里：先在「信令服务器列表」里添加它，再选中连接');
        return;
      }
    } else {
      final SignalingServerEntry? selected = servers?.selectedEntry;
      if (selected == null) {
        // 没有选中：说清下一步该做什么，而不是发一个必然失败的请求。
        setState(() => _signalingError = '还没有选信令服务器：从上面的列表里选一台');
        return;
      }
      addr = selected.addr;
    }
    final (String host, int port) = parseServerAddress(addr);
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
    if (servers != null && servers.selectedAddress != addr) {
      await servers.select(addr);
      if (!mounted) {
        return;
      }
    }
    await _controller.submitViaSignaling(SignalingPairingRequest(
      serverHost: host,
      serverPort: port,
      code: input.code,
      serverPin: serverPin,
      sessionPinSourceLabel: '服务器下发（lookup）',
    ));
    if (!mounted) {
      return;
    }
    await _rememberConnectedDevice(
      code: input.code,
      viaSignaling: true,
      signalingServer: '$host:$port',
    );
  }

  /// 自动连接（`NYCDESK_AUTOCONNECT`）走信令：地址必须已经是列表里那台（有 pin）。
  ///
  /// 自动连接不新增信任来源：找不到条目或条目缺 pin 就停在这里并报错，
  /// 而不是拿命令行参数替用户决定信谁。
  Future<void> _submitSignalingTo(String addr) async {
    final SignalingServersController? servers = widget.signalingServers;
    final SignalingServerEntry? entry = servers?.list.entryFor(addr);
    if (entry == null) {
      setState(() => _signalingError =
          '自动连接的信令服务器 $addr 不在列表里：先在「信令服务器列表」里添加它');
      return;
    }
    if (!entry.hasPin) {
      setState(() => _signalingError = kSignalingMissingPinReason);
      return;
    }
    await servers!.select(addr);
    if (mounted) {
      await _onSubmitSignaling();
    }
  }

  /// 读服务器簿。空簿就保持空：端点层的地址是**信令地址**，不是可以直拨的对端。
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

  /// 读连接记录。坏文件 = 空表 + 一句警告，与服务器簿同一条纪律：
  /// 这份表记不下东西不该拦住用户连接。
  Future<void> _loadDeviceHistory() async {
    final DeviceHistoryStore? store = widget.deviceHistoryStore;
    if (store == null) {
      return;
    }
    final DeviceHistory history = await store.load();
    if (!mounted) {
      return;
    }
    setState(() {
      _history = history;
      final String? warning = store is FileDeviceHistoryStore ? store.lastWarning : null;
      if (warning != null) {
        _persistWarning = warning;
      }
    });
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
    // 只记**真的连上**的那一次：失败与重试都不写，否则这张表会变成"试过的地址"
    // （用户要看的是"能连的机器"，2026-12-19 02:28）。
    await _rememberConnectedDevice(code: code, viaSignaling: false);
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
  ///   * 显式 pin（运维下发的签名 manifest）：**不**自动更新、不提供「继续」——钉住的身份只能由人改；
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
          '显式配置的身份不会自动更新：确认是换了证书，请导入包含正确 pin 的 manifest'
          '（设置 → 安全与身份）。');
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

  /// 记一条「成功连接过的设备」。会话摘要里已经有设备名与真正拨到的地址，
  /// 所以不另取一次：地址必须是**这次真的拨到的那个**（信令条目就是这个被控端），
  /// 不能拿表单里手填的服务器地址冒充。
  Future<void> _rememberConnectedDevice({
    required String code,
    required bool viaSignaling,
    String? signalingServer,
  }) async {
    final SessionSummary? session = _controller.session;
    if (_controller.phase != PairingPhase.connected || session == null) {
      return;
    }
    final DeviceHistoryEntry entry = DeviceHistoryEntry(
      deviceName: session.deviceName,
      host: session.host,
      port: session.port,
      code: code,
      lastConnectedAt: DateTime.now(),
      viaSignaling: viaSignaling,
      signalingServer: signalingServer,
    );
    await _saveDeviceHistory(
      _history.record(entry),
      // 同一条命令里"记不下来"与"连不上"是两件事：连上了就必须说清这张表没更新。
      failureNote: '连接记录未能保存：下次打开不会记得这台设备',
    );
  }

  /// 删一条连接记录：二次确认，与「被控端地址」列表的删除同一处口径
  /// （误删只是丢掉一行历史，但用户按下去的那一刻必须知道自己删的是什么）。
  Future<void> _removeDeviceAt(String dedupeKey) async {
    final DeviceHistoryEntry? entry = _history.entryFor(dedupeKey);
    if (entry == null) {
      return;
    }
    final bool confirmed = await _confirmDelete(
      dialogKey: const Key('deviceHistoryRemoveDialog'),
      title: '删除「${entry.displayName}」这条记录？',
      body: '只删这条连接记录（设备名、地址、配对码）。'
          '「被控端地址」里的目标与正在进行的会话都不受影响。',
      cancelKey: const Key('deviceHistoryRemoveCancel'),
      confirmKey: const Key('deviceHistoryRemoveConfirm'),
    );
    if (!confirmed || !mounted) {
      return;
    }
    await _saveDeviceHistory(
      _history.remove(dedupeKey),
      failureNote: '连接记录未能保存：删掉的这一条下次打开可能还在',
    );
  }

  /// 清空全部连接记录：同样二次确认，并说清楚删的是什么、不会删什么。
  Future<void> _clearDeviceHistory() async {
    if (_history.isEmpty) {
      return;
    }
    final bool confirmed = await _confirmDelete(
      dialogKey: const Key('deviceHistoryClearDialog'),
      title: '清空全部连接记录？',
      body: '只清这张表（设备名、地址、配对码），不影响「被控端地址」里的目标，'
          '也不影响正在进行的会话。下次连上会重新记一条。',
      cancelKey: const Key('deviceHistoryClearCancel'),
      confirmKey: const Key('deviceHistoryClearConfirm'),
      confirmLabel: '清空',
    );
    if (!confirmed || !mounted) {
      return;
    }
    await _saveDeviceHistory(
      _history.cleared(),
      failureNote: '连接记录未能保存：清空的列表下次打开可能还在',
    );
  }

  Future<void> _saveDeviceHistory(DeviceHistory history, {required String failureNote}) async {
    if (!mounted) {
      return;
    }
    setState(() => _history = history);
    final DeviceHistoryStore? store = widget.deviceHistoryStore;
    if (store == null) {
      return;
    }
    try {
      await store.save(history);
    } on FileSystemException catch (error) {
      if (mounted) {
        setState(() => _persistWarning = '$failureNote（${error.osError?.message ?? error.message}）');
      }
    }
  }

  Future<void> _selectServer(String address) => _rememberBook(_book.select(address));

  Future<void> _addServer() async {
    final ({String host, int port})? parsed = await showServerAddressDialog(
      context,
      dialogKey: const Key('pairingAddServerDialog'),
      fieldKey: const Key('pairingAddServerField'),
      cancelKey: const Key('pairingAddServerCancel'),
      confirmKey: const Key('pairingAddServerConfirm'),
      validate: (String host, int port) => _duplicateNote('$host:$port'),
    );
    if (parsed == null || !mounted) {
      return;
    }
    final String address = '${parsed.host}:${parsed.port}';
    await _rememberBook(_book.ensureServer(parsed.host, parsed.port).select(address));
  }

  /// 改一条被控端地址：与「添加」同一个对话框、同一套解析校验，只是预填现有值。
  ///
  /// 为什么编辑也要走"解析 host:port"：这条记录的身份就是地址，一个手滑的端口
  /// 就能让"编辑"变成一条连不上的新记录。校验规则与添加必须同源，否则同一个输入框
  /// 在两条入口上判得不一样。
  Future<void> _editServerAt(String address) async {
    final ServerEntry? entry = _book.entryFor(address);
    if (entry == null) {
      return;
    }
    final ({String host, int port})? parsed = await showServerAddressDialog(
      context,
      existing: entry.address,
      dialogKey: const Key('pairingEditServerDialog'),
      fieldKey: const Key('pairingEditServerField'),
      cancelKey: const Key('pairingEditServerCancel'),
      confirmKey: const Key('pairingEditServerConfirm'),
      // 没改地址 = 还是它自己，不是撞车；改了才按「列表里已经有」判。
      validate: (String host, int port) {
        final String next = '$host:$port';
        return next == address ? null : _duplicateNote(next);
      },
    );
    if (parsed == null || !mounted) {
      return;
    }
    if ('${parsed.host}:${parsed.port}' == address) {
      // 改了个寂寞：地址没变就什么都不写（不落盘、不丢身份）。
      return;
    }
    await _rememberBook(_book.editAddress(address, host: parsed.host, port: parsed.port));
  }

  /// 「这条地址已经在列表里了」的说法：添加与编辑两处必须同一句，
  /// 否则用户看到两种说法，会以为是两条不同的规则。
  ///
  /// 合并两条身份不同的记录是信任决定，所以这里拒绝而不静默覆盖 —— 覆盖会让
  /// 「这台是谁」的判定跟着地址一起漂到另一台机器上。
  String? _duplicateNote(String address) => _book.entryFor(address) == null
      ? null
      : '列表里已经有 $address 了：要连它直接点这一行，要换地址请改另一条';

  /// 删除类动作的确认框：本页三处删除（被控端地址 / 连接记录 / 清空记录）只有
  /// 措辞与按键不同，结构一模一样。各写一份时，改一处（按键、顺序、默认焦点）
  /// 就得记着改三处，而漏掉的那一处不会有测试变红——它只是变得和另外两处不一样了。
  Future<bool> _confirmDelete({
    required Key dialogKey,
    required String title,
    required String body,
    required Key cancelKey,
    required Key confirmKey,
    String confirmLabel = '删除',
  }) =>
      showConfirmDialog(
        context,
        dialogKey: dialogKey,
        title: Text(title),
        content: Text(body),
        cancelLabel: '取消',
        cancelKey: cancelKey,
        confirmLabel: confirmLabel,
        confirmKey: confirmKey,
      );

  /// 删一条地址：删除要二次确认（误删等于让用户重填一遍地址与身份）。
  Future<void> _removeServerAt(String address) async {
    final bool confirmed = await _confirmDelete(
      dialogKey: const Key('pairingRemoveServerDialog'),
      title: '删除「$address」？',
      body: '只删这条记录，正在进行的会话不受影响。',
      cancelKey: const Key('pairingRemoveServerCancel'),
      confirmKey: const Key('pairingRemoveServerConfirm'),
    );
    if (!confirmed || !mounted) {
      return;
    }
    await _rememberBook(_book.remove(address));
  }

  /// 取一根文件管理通道；这一版的 DLL 没有那些导出时返回 null（= 界面显示「等待能力层」）。
  ///
  /// 为什么在这里取而不是在 session_shell_page 里：网关（DLL 句柄 + 会话实例）只有本页拿着，
  /// 页面层只该认识 `RemoteFilesBinding` 这个接口。
  FfiRemoteFiles? _openRemoteFiles() {
    final FileManagerChannel? channel = widget.gateway.fileManagerChannel;
    if (channel == null) {
      return null;
    }
    return FfiRemoteFiles(channel, transfer: widget.gateway.transferChannel);
  }

  /// 配置层的地址是否还等于"当前选中的服务器"：不等就是用户自己在簿里换过。
  EndpointSource _currentSource(ResolvedEndpoint resolved) =>
      _book.selected?.address == resolved.spec.addr ? resolved.source : EndpointSource.user;

  @override
  void didUpdateWidget(PairingPage oldWidget) {
    super.didUpdateWidget(oldWidget);
    // 设置页写入新的 manifest/端点 → 重新读一次，否则显式 pin 还停在上一次导入的那份。
    if (oldWidget.endpointRevision != widget.endpointRevision &&
        widget.endpointStore != null) {
      unawaited(_loadEndpoint());
    }
  }

  /// 被控端文件面（能力层 NYCD-264 挂上来之后才有）。构造一次、整页复用：
  /// 每次开窗口新建一份会让「上一次还列着的目录」与这一份的根标签对不上。
  FfiRemoteFiles? _remoteFiles;

  @override
  void dispose() {
    _remoteFiles?.dispose();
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
          _remoteFiles ??= _openRemoteFiles();
          return SessionShellPage(
            session: session,
            remoteFiles: _remoteFiles,
            transferGateway: widget.fileTransfer,
            clipboardChannel: widget.clipboardChannel,
            cameraGateway: widget.camera,
            media: _controller.media,
            audioChannel: widget.audioChannel,
            videoChannel: widget.videoChannel,
            hostAudioChannel: widget.hostAudioChannel,
            privacyScreenChannel: widget.privacyScreenChannel,
            lockScreenChannel: widget.lockScreenChannel,
            unlockServiceChannel: widget.unlockServiceChannel,
            unlockChannel: widget.unlockChannel,
            recordingChannel: widget.recordingChannel,
            live: _controller.live,
            onDisconnect: _controller.disconnect,
            reconnecting: _controller.reconnecting,
            reconnectAttempt: _controller.reconnectAttempt,
            reconnectIn: _controller.reconnectIn,
            reconnectError: _controller.reconnectError,
            onReconnect: _controller.reconnectNow,
            onInput: _controller.sendInput,
            // coveredKey 会一路传到 FFI 与被控端（schema_rev 18）；网关不支持时页面
            // 会退回「客户端自己丢副本」，不会让同一个字符在远端出现两次。
            onText: (String text, int replaceLen, int coveredKey) =>
                _controller.sendText(text, replaceLen, coveredKey: coveredKey),
            supportsTextKeyDedup: _controller.supportsTextKeyDedup,
            onSelectDisplay: _controller.selectDisplay,
            cpuFrames: widget.gateway.cpuFrames,
            cursorClip: widget.cursorClip,
            // 网关是 FFI 实现时它同时是光标来源（同一份会话状态）；测试替身没有这一项，
            // 于是页面整段不画本地光标，行为与改前一致。
            cursorSource: widget.gateway is CursorSource ? widget.gateway as CursorSource : null,
            relativePointer: widget.gateway.relativePointer,
            embedded: widget.embedded,
            panelLayoutStore: widget.panelLayoutStore,
            visible: widget.visible,
            fullscreen: widget.fullscreen,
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
        // 设备信息（ID / 指纹 / 密钥容器）只在设置页「通用 → 设备信息」那张卡里显示：
        // 同一份身份在两页各写一遍，用户无从判断哪一份权威（2026-12-08 定）。
        _buildConnectionCard(theme, plan),
        // 页面底部：连过谁、现在还在不在（用户 2026-12-19 02:28）。
        // 没有接存储时不画这张卡：一张永远空的"成功连接过的设备"只会让人问"我的记录呢"。
        if (widget.deviceHistoryStore != null)
          DeviceHistoryCard(
            history: _history,
            visible: widget.visible,
            probe: widget.deviceProbe,
            onDelete: _removeDeviceAt,
            onClear: _clearDeviceHistory,
          ),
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

  /// 「连接方式」卡：分段 + 直连（历史连接 + 配对码）/ 信令（服务器列表 + 两个字段）（规格 §4.3）。
  Widget _buildConnectionCard(ThemeData theme, LinkPlan plan) {
    final ServerEntry? selected = _book.selected;
    final String? endpointNote = _endpointNote();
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
            // 显式 pin（运维下发）会压过列表里那份 TOFU 记录，而列表行说的是「身份已记录（TOFU）」。
            // 这一行只在显式 pin 生效时出现：不说清的话，用户会以为走的是"首次连上再记住"。
            if (_explicitPins.isNotEmpty) ...<Widget>[
              const SizedBox(height: 6),
              Text(
                '身份：运维下发的 pin（${_explicitPins.length} 条 · ${_explicitPinLabel ?? '配置'}），'
                '严格校验，不做 TOFU',
                key: const Key('pairingIdentitySource'),
                style: theme.textTheme.bodySmall,
              ),
            ],
            const SizedBox(height: 12),
            _field(
              fieldKey: const Key('pairingConnectField'),
              controller: _connectController,
              label: kPairCodeFieldLabel,
              hint: kPairCodeConnectHint,
              helper: kPairCodeFieldHelper,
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
            // 目标只有一个来源：列表里的选中项（2026-12-08，与 Android 一致）。
            // 手填地址那一格删掉了——它和列表说的是同一件事，却能让用户绕过列表
            // 连一台没有 pin 的服务器，等于把"身份只来自列表条目"这条口径又开一个洞。
            if (widget.signalingServers != null) ...<Widget>[
              // 与被控端同一种铺法：一行一台直接铺开，不再套一层可收起容器
              // （用户 2026-12-19：同类内容在两页要长得一样）。
              SignalingServerListCard(
                controller: widget.signalingServers!,
                keyPrefix: 'pairing',
              ),
              const SizedBox(height: 8),
            ],
            _field(
              fieldKey: const Key('pairingSignalingCodeField'),
              controller: _signalingCodeController,
              label: kPairCodeFieldLabel,
              hint: kPairCodeConnectHint,
              helper: kPairCodeFieldHelper,
              errorText: _signalingError,
              enabled: !_controller.busy,
              onChanged: (_) {
                if (_signalingError != null) {
                  setState(() => _signalingError = null);
                }
              },
            ),
            // 这里**不写状态词**：未连接 / 连接中 / 已连接 / 失败 归壳的底部状态栏
            // （全五屏唯一一条）。这一行只在真正有动作时说明「正在做什么」。
            if (_controller.busy) ...<Widget>[
              const SizedBox(height: 8),
              Text(
                '正在经服务器查找被控端',
                key: const Key('pairingSignalingStatus'),
                style: theme.textTheme.bodySmall,
              ),
            ],
          ],
          if (plan.notice != null) ...<Widget>[
            const SizedBox(height: 12),
            AppNotice(
              key: const Key('pairingModeNotice'),
              tone: StatusTone.warning,
              child: Text(plan.notice!),
            ),
          ],          const SizedBox(height: 8),
          if (_controller.busy)
            const LinearProgressIndicator(key: Key('pairingProgress')),
          if (_controller.failureKind != PairingFailureKind.none ||
              _controller.errorWire != null ||
              _controller.failureReasons.isNotEmpty)
            _buildErrorBox(theme),
          const SizedBox(height: 16),
          Wrap(
            spacing: 12,
            runSpacing: 8,
            crossAxisAlignment: WrapCrossAlignment.center,
            children: <Widget>[
              FilledButton(
                key: const Key('pairingSubmitButton'),
                onPressed: (_controller.attempting || !plan.primaryEnabled) ? null : _onSubmit,
                child: Text(_controller.busy ? '连接中…' : plan.primaryLabel),
              ),
              if (plan.alt != null)
                TextButton(
                  key: const Key('pairingAltMode'),
                  onPressed:
                      _controller.attempting ? null : () => _switchMode(plan.alt!.mode),
                  child: Text(plan.alt!.label),
                ),
              if (_controller.busy || _controller.retrying)
                OutlinedButton(
                  key: const Key('pairingCancelButton'),
                  onPressed: _controller.cancel,
                  child: const Text('取消'),
                ),
              if (_controller.failed)
                TextButton(
                  key: const Key('pairingRetryButton'),
                  onPressed: _controller.attempting ? null : _controller.retry,
                  child: const Text('重试'),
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
          // 端点来源（配置层/身份层）没有别处可读（docs/ui-ia.md §3.4）。它以前挂在
          // 「连接日志」卡上方；日志统一到「日志」页之后，这一行回到它描述的这张卡上——
          // 说的是"这次连接用的是哪一层配置"，不是一条日志。
          if (endpointNote != null) ...<Widget>[
            const SizedBox(height: 8),
            // 明细（key_id / 版本 / pin 条数）挂在这行上，鼠标停一下就能看到，
            // 不必占两行技术术语（用户 2026-12-19）。
            Tooltip(
              message: _manifestDetail ?? endpointNote,
              child: Text(
                endpointNote,
                key: Key(_endpointError == null ? 'endpointOriginText' : 'endpointOriginError'),
                maxLines: 2,
                overflow: TextOverflow.ellipsis,
                style: theme.textTheme.bodySmall?.copyWith(
                  color: _endpointError == null ? null : theme.colorScheme.error,
                ),
              ),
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
          // 与被控端「注册到」那一组同一种语言：标题 + 问号 + 右侧添加按钮，
          // 不再用一行小字教用户怎么点（用户 2026-12-19：主控端参照被控端统一）。
          Row(
            children: <Widget>[
              Text('被控端地址', style: theme.textTheme.labelLarge),
              const SizedBox(width: 6),
              const InfoTip(
                key: Key('pairingServerListTip'),
                message: '点一行即选中；每行右侧的删除只删这一条记录，不影响正在进行的会话。',
              ),
              const Spacer(),
              TextButton.icon(
                key: const Key('pairingAddServerButton'),
                onPressed: _controller.busy ? null : _addServer,
                icon: const Icon(Icons.add, size: 16),
                label: const Text('添加被控端'),
              ),
            ],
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
        // 与「成功连接过的设备」「信令服务器」同一行样式（[RecordRow]）：
        // 同一屏上的同一类东西不该长两样。
        child: RecordRow(
          key: Key('pairingServerRow-${entry.address}'),
          selected: selected,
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
                    Text(entry.address, style: theme.textTheme.bodyMedium),
                    Text(
                      // 与被控端同一套口径：不出现 TOFU / pin 这类术语，只说结论与下一步。
                      entry.hasIdentity ? '已确认身份' : '待确认：首次连上后自动记住对端身份',
                      style: theme.textTheme.bodySmall,
                    ),
                  ],
                ),
              ),
              if (selected)
                Text(
                  // 与被控端那一行同一个词：两端的「这台就是当前目标」必须看起来一样。
                  '使用中',
                  style: theme.textTheme.labelSmall?.copyWith(
                    color: theme.colorScheme.primary,
                  ),
                ),
              IconButton(
                key: Key('pairingEditServer-${entry.address}'),
                tooltip: '编辑 ${entry.address}（改主机或端口）',
                icon: const Icon(Icons.edit_outlined, size: 16),
                onPressed: _controller.busy ? null : () => unawaited(_editServerAt(entry.address)),
              ),
              IconButton(
                key: Key('pairingRemoveServer-${entry.address}'),
                tooltip: '删除 ${entry.address}',
                icon: const Icon(Icons.delete_outline, size: 16),
                onPressed: _controller.busy ? null : () => unawaited(_removeServerAt(entry.address)),
              ),
            ],
          ),
        ),
      ),
    );
  }

  /// 端点来源那一行；没有可说的（还没读到、也没出错）时 null。
  String? _endpointNote() {
    final String? error = _endpointError;
    if (error != null) {
      return '配置下发的端点/身份不可用：$error（本次按 TOFU 连接）';
    }
    final ResolvedEndpoint? resolved = _resolved;
    if (resolved == null) {
      return null;
    }
    final ServerEntry? selected = _book.selected;
    final String addr = selected != null
        ? '服务器簿里选中的 ${selected.address}'
        : '信令地址 ${resolved.spec.addr}（不是可直连的对端）';
    // 技术明细（key_id / 版本 / pin 条数）不进页面：用户在「详情」里能看到，
    // 页面上只需要"这份配置是谁给的、身份从哪来、地址是哪台"。
    return '信令配置：${resolved.source.label} · 身份来源：${resolved.pinSource.label} · $addr';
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

  /// 失败框：**逐条**列出每条已终结路径的原因，并在后台重试时写明「重试中（第 n 次）」。
  ///
  /// 为什么不是一句"连接失败"（COL-248）：用户要的是"哪条路为什么不行"——"端口被拒"
  /// 要查防火墙、"对端未到"要等人到、"票过期"要重发授权，三件事的下一步动作完全不同。
  Widget _buildErrorBox(ThemeData theme) {
    final String? wire = _controller.errorWire;
    final List<String> reasons = _controller.failureReasons;
    final TextStyle style = TextStyle(color: theme.colorScheme.onErrorContainer);
    final List<String> lines = <String>['连不上${_targetLabel()}'];
    if (reasons.isEmpty) {
      lines.add(_controller.failureKind == PairingFailureKind.timeout
          ? kPairingTimeoutMessage
          // 原生层给的具体原因优先：ABI 的错误码只有十来个，而信令这一跳的失败态有五种
          // 以上（码不对/服务器没了/被控端下线/限流/超时），折叠成一句等于什么都没说。
          : _controller.errorDetail ??
              (wire == null ? kPairingTimeoutMessage : pairingErrorMessage(wire)));
    } else {
      for (final String reason in reasons) {
        lines.add('· $reason');
      }
    }
    // 身份被拒时的"两处来源不同源"提示必须**无论**成功与否都在：它是排查方向，
    // 而不是某一条腿的细节（旧实现把它挂在单句文案后面，逐条列出之后就丢了）。
    if (wire != null) {
      final String hint = _identityMismatchHint(wire).trim();
      if (hint.isNotEmpty) {
        lines.add(hint);
      }
    }
    if (_controller.retrying) {
      // 重试是**后台**的事：它不该把界面拉回"连接中"（那会盖掉上面这几条原因），
      // 也不该让用户以为要自己再点一次。
      lines.add('重试中（第 ${_controller.retryAttempt} 次）');
    }
    return Container(
      key: const Key('pairingErrorText'),
      margin: const EdgeInsets.only(top: 8),
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: theme.colorScheme.errorContainer,
        borderRadius: BorderRadius.circular(8),
      ),
      // 逐条一行一个 Text：失败原因是一张表，不是一句话（也不靠换行符排版）。
      child: Column(
        key: const Key('pairingErrorLines'),
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          for (final String line in lines) Text(line, style: style),
        ],
      ),
    );
  }

  /// 失败框第一行的"对象"：信令模式下是配对码@服务器，直连模式是地址:端口。
  String _targetLabel() {
    final SignalingPairingRequest? signaling = _controller.lastSignaling;
    if (signaling != null) {
      return ' ${signaling.code}@${signaling.serverHost}:${signaling.serverPort}';
    }
    return ' ${_controller.host}:${_controller.port}';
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

  Widget _field({
    required Key fieldKey,
    required TextEditingController controller,
    required String label,
    required String hint,
    required ValueChanged<String> onChanged,
    String? errorText,
    String? helper,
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
        helperText: helper,
        errorText: errorText,
        border: const OutlineInputBorder(),
      ),
    );
  }
}
