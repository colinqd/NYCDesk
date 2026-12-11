// 被控端页面：本机用户的唯一授权入口，以及「现在是否在被控」的常驻面板。
//
// 这里只做三件事：显式发起、把对方需要的三样东西（端口 / 配对码 / 会话 pin）摆出来、
// 一键断开。不做设置、不做白名单、不做常驻开关 —— 默认关闭才是安全默认。

import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../connect/connect_string.dart';
import '../connect/link_mode.dart';
import '../connect/link_mode_selector.dart';
import '../connect/signaling_servers_controller.dart';
import '../connect/signaling_servers_ui.dart';
import '../settings/desktop_settings.dart';
import '../settings/signaling_file.dart';
import '../settings/signaling_probe.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import '../settings/log_buffer.dart';
import '../shell/info_tip.dart';
import 'controlled_host.dart';
import 'controlled_session_controller.dart';
import 'lan_addresses.dart';
import 'listen_port.dart';
import 'signaling_line.dart';
import 'duplicate_host_probe.dart';

class ControlledPage extends StatefulWidget {
  const ControlledPage({
    super.key,
    required this.controller,
    this.embedded = false,
    this.lanAddressProbe,
    this.settingsStore,
    this.onSettingsChanged,
    this.signalingServers,
    this.onOpenLogs,
  });

  final ControlledSessionController controller;

  /// 嵌在应用壳里：不画自己的 Scaffold/AppBar（壳负责导航与状态条）。
  final bool embedded;

  /// 本机地址探测的替身：null = 读真实网卡。
  ///
  /// widget 测试必须可控：这台开发机上有几块网卡决定了页面长什么样，而"多网卡各列一行"
  /// 与"只有回环就明说"是两条必须各自钉住的分支。
  final Future<List<String>> Function()? lanAddressProbe;

  /// 本机设置：直连区块的端口输入写的就是这一份（与设置页同一个源）。
  /// null = 嵌入方没注入（widget 测试），端口能看不能存。
  final SettingsStore? settingsStore;

  /// 端口写盘后把新设置交回壳：设置页那个同名字段靠它跟上，不会下次保存时把新值冲回去。
  final ValueChanged<DesktopSettings>? onSettingsChanged;

  /// 信令服务器列表（与配对页、宿主启动参数共用同一份）。null = 不显示这一格（测试）。
  final SignalingServersController? signalingServers;

  /// 「查看全部」：跳到整页日志（以前顶栏那个入口的职责，2026-12-08 挪到这里）。
  final VoidCallback? onOpenLogs;

  @override
  State<ControlledPage> createState() => _ControlledPageState();
}

class _ControlledPageState extends State<ControlledPage> {
  ControlledSessionController get controller => widget.controller;

  /// 打开宿主日志文件（Windows 上是资源管理器选中该文件；其它平台打开所在目录）。
  Future<void> _openHostLog() async {
    final String? path = controller.hostLogPath;
    if (path == null) {
      return;
    }
    try {
      if (Platform.isWindows) {
        await Process.start('explorer.exe', <String>[
          '/select,',
          path,
        ], mode: ProcessStartMode.detached);
        return;
      }
      final String? opened = await openLogDirectory(File(path).parent.path);
      if (opened != null && mounted) {
        ScaffoldMessenger.of(
          context,
        ).showSnackBar(SnackBar(content: Text(opened)));
      }
    } on Object catch (error) {
      if (mounted) {
        ScaffoldMessenger.of(
          context,
        ).showSnackBar(SnackBar(content: Text('打开日志失败：$error')));
      }
    }
  }

  bool _probeBusy = false;
  SignalingProbeResult? _probeResult;

  /// 信令服务器列表默认展开：它决定"远端能不能找到我"，是首屏要看到的事实。
  /// 收起时只在标题行显示当前选中的那一台，页面不至于被十几行服务器撑长。
  /// 「本机网络地址」默认展开：点了「允许被控」之后，对方要填的那一行就在这里。
  bool _lanExpanded = true;

  bool _serversExpanded = true;

  /// 被控页当前显示哪一组设置。**只是视图状态**：桌面宿主同时监听本机端口并（可选）
  /// 注册信令，两条路同时成立；分段控件回答的是「先看哪一组」，不是「选哪一条」。
  LinkMode _mode = LinkMode.direct;

  /// 本机可供对方连接的 IPv4（探测不到就是空表，界面如实写「未探测到」）。
  List<String> _lanAddresses = const <String>[];

  /// 直连区块里的端口输入。默认显示设置里真正生效的那个值（首次安装是 7812）。
  late final TextEditingController _listenPort = TextEditingController(text: '${_storedListenPort()}');
  final FocusNode _listenPortFocus = FocusNode();
  String? _listenPortError;
  String? _listenPortMessage;

  /// 设置里现在生效的端口（0/越界这类旧值按默认端口算）。
  int _storedListenPort() => effectiveListenPort(
        widget.settingsStore?.current?.controlled.listenPort ??
            controller.configuredListenPort ??
            kListenPortDefault,
      );

  /// 配对码：直连卡与信令卡里各一格，绑的是**同一个** controller ——
  /// 两处改的是同一个值，所以改一处另一处立刻同步（用户 2026-12-10 定：一台被控机对同一台主控
  /// 不该有两套码）。保存判据只有 [normalizePairCode] 一份，界面不再自己写规则。
  late final TextEditingController _pairCode =
      TextEditingController(text: _storedPairCode());
  final FocusNode _pairCodeFocus = FocusNode();
  String? _pairCodeError;
  String? _pairCodeMessage;

  /// 「画面质量」高级四项默认收起：首屏只给预设（与旧设置页同一口径）。
  bool _qualityAdvancedOpen = false;
  String? _qualityError;
  String? _qualityNotice;

  /// 设置里那份配对码的原文（空 = 还没设）。
  String _storedPairCode() =>
      widget.settingsStore?.current?.controlled.pairCode ??
      controller.configuredPairCode ??
      '';

  /// 接管提示是否已经打开（showDialog 是异步的，开两次会叠两层）。
  bool _takeoverDialogOpen = false;

  @override
  void initState() {
    super.initState();
    unawaited(_loadLanAddresses());
    // 一进来就盘点一次：本机可能已经有一个宿主在跑（上一次留下的孤儿、或用户手工起的）。
    // 不盘的话界面显示"未启动"，而那个进程正占着生产锁 —— 用户既看不见也停不掉。
    unawaited(controller.refreshInventory());
    controller.addListener(_syncTakeoverDialog);
    // 失焦即保存（用户 2026-12-10 定：不要一个"保存"按钮卡在中间）。回车走 onSubmitted，
    // 两条路进的是同一个 [_commitPairCode]，不会长出两套判据。
    _pairCodeFocus.addListener(() {
      if (!_pairCodeFocus.hasFocus) {
        unawaited(_commitPairCode());
      }
    });
  }

  /// 别的页面（设置页）改了同一个端口后，壳把新设置传进来或重建本页：
  /// 焦点不在输入框里就跟上，免得这一格显示旧值、用户以为改动丢了。
  @override
  void didUpdateWidget(ControlledPage oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (_listenPortFocus.hasFocus) {
      return;
    }
    final String stored = '${_storedListenPort()}';
    if (_listenPort.text != stored) {
      _listenPort.text = stored;
    }
    if (_pairCodeFocus.hasFocus) {
      return;
    }
    final String storedCode = _storedPairCode();
    if (_pairCode.text != storedCode) {
      _pairCode.text = storedCode;
    }
  }

  @override
  void dispose() {
    controller.removeListener(_syncTakeoverDialog);
    _listenPort.dispose();
    _listenPortFocus.dispose();
    _pairCode.dispose();
    _pairCodeFocus.dispose();
    super.dispose();
  }

  Future<void> _loadLanAddresses() async {
    List<String> found;
    try {
      final Future<List<String>> Function()? probe = widget.lanAddressProbe;
      if (probe != null) {
        found = await probe();
        if (!mounted) {
          return;
        }
        setState(() => _lanAddresses = found);
        return;
      }
      final List<NetworkInterface> interfaces = await NetworkInterface.list(
        type: InternetAddressType.IPv4,
        includeLoopback: false,
      );
      found = lanIpv4(interfaces.expand((NetworkInterface i) => i.addresses));
    } on Object {
      // 取不到网卡不是错误：不列地址，但页面上的端口/码/pin 照常可用。
      found = const <String>[];
    }
    if (!mounted) {
      return;
    }
    setState(() => _lanAddresses = found);
  }

  /// 用户点了「允许被控」而本机已有外部宿主在服务：把提示弹出来。
  ///
  /// 打开/关闭都由 [ControlledSessionController.takeoverPending] 说了算：对话框自己
  /// 监听控制器，prompt 一清（接管 / 取消 / 断开）就关，所以这里不需要记路由。
  void _syncTakeoverDialog() {
    if (!mounted || !controller.takeoverPending || _takeoverDialogOpen) {
      return;
    }
    _takeoverDialogOpen = true;
    showDialog<void>(
      context: context,
      // 点遮罩不算"取消"：两个动作的代价不对称，不能让一次误点替用户做选择。
      barrierDismissible: false,
      builder: (BuildContext context) => _TakeoverDialog(controller: controller),
    ).whenComplete(() => _takeoverDialogOpen = false);
  }

  @override
  Widget build(BuildContext context) {
    final Widget body = ListenableBuilder(
      listenable: controller,
      builder: (BuildContext context, Widget? _) {
        final ControlledPhase phase = controller.phase;
        return AppPageBody(
          children: <Widget>[
            // 页头只说"现在是什么"，动作与原因在下面那张卡里（规格 §4.2 page-top）。
            PageHeader(
              title: '被控端',
              badges: <Widget>[_phaseBadge(context)],
            ),
            _StatusCard(controller: controller),
            if (phase == ControlledPhase.waiting ||
                phase == ControlledPhase.controlling)
              _StillControlledNotice(controller: controller),
            _RunningHostCard(controller: controller),
            // 设备信息（ID / 指纹 / 密钥容器）**只有设置页通用组那一张卡**（2026-12-08 定）：
            // 两页各显示一份，用户没法判断哪一份是权威。
            _buildConnectionCard(context),
            _buildQualityCard(context),
            _buildLanCard(context),
            _buildSessionCard(context),
            _buildLogCard(context),
            _buildSemantics(context),
          ],
        );
      },
    );
    if (widget.embedded) {
      return body;
    }
    return Scaffold(
      appBar: AppBar(title: const Text('NYCDesk · 被控端')),
      body: body,
    );
  }

  /// 页头的状态徽标：状态词放在这里，卡片里只留"为什么 + 下一步"。
  ///
  /// 两处都写状态词会让读屏与断言都拿到两个"未启动"；分工之后
  /// `controlledPhaseLabel` 这个键仍然指着用户读到的那一个词。
  Widget _phaseBadge(BuildContext context) {
    final _StatusStyle style = _styleFor(Theme.of(context), controller);
    return StatusBadge(
      key: const Key('controlledPhaseBadge'),
      labelKey: const Key('controlledPhaseLabel'),
      label: style.title,
      tone: _phaseTone(controller),
    );
  }

  StatusTone _phaseTone(ControlledSessionController controller) {
    switch (controller.phase) {
      case ControlledPhase.idle:
        return StatusTone.neutral;
      case ControlledPhase.starting:
        return controller.listenPortFailure == null ? StatusTone.progress : StatusTone.error;
      case ControlledPhase.waiting:
        return StatusTone.ok;
      case ControlledPhase.controlling:
        return StatusTone.error;
      case ControlledPhase.stopping:
        return StatusTone.progress;
      case ControlledPhase.conflict:
        return StatusTone.warning;
      case ControlledPhase.failed:
        return StatusTone.error;
    }
  }

  /// 本机角色与两条连接方式（docs/ui-ia.md §2/§4）。
  ///
  /// 这一格是**事实摘要**，与下面的分段控件分工不同：桌面宿主同时监听本机端口并（可选）
  /// 注册到信令，两条路是同时成立的 —— 摘要必须一直写清这两件事，不能让分段控件
  /// 暗示「二选一」。分段只决定下面显示哪一组的字段。
  /// 「连接方式」卡：两行事实摘要 + 分段 + 当前那一组（规格 §4.2）。
  ///
  /// 摘要必须一直在：分段只决定「看哪一组字段」，不决定「哪条路在工作」——
  /// 桌面宿主一边监听本机端口、一边（可选）注册到信令，两条路同时成立。
  Widget _buildConnectionCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return AppCard(
      key: const Key('controlledConnectionCardGroup'),
      title: '连接方式',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          _buildRoleSummary(context),
          const SizedBox(height: 12),
          LinkModeSelector(
            keyPrefix: 'controlled',
            value: _mode,
            onChanged: (LinkMode mode) {
              if (mode != _mode) {
                setState(() => _mode = mode);
              }
            },
          ),
          const SizedBox(height: 6),
          Text(
            _mode.tagline,
            key: const Key('controlledModeTagline'),
            style: theme.textTheme.bodySmall,
          ),
          const SizedBox(height: 14),
          // 只摆当前那一组：直连的端口输入与信令的状态不再并排堆着。
          if (_mode == LinkMode.direct)
            _buildDirectCard(context)
          else
            _buildSignalingCard(context),
          ..._buildTlsBlock(),
        ],
      ),
    );
  }

  /// 会话通道是否加密：两种连接方式共用一行（2026-12-10 从设置页搬来）。
  ///
  /// 为什么放在「连接方式」卡里、并且在分段之外：TLS 与走直连还是走信令无关，
  /// 它决定的是**这条路本来就加密不加密**。放到某一段里会让另一段看起来没有这回事。
  ///
  /// 明文是显式的开发选项，不是"兼容模式"：默认 TLS，选明文必须点一次并看着红字。
  List<Widget> _buildTlsBlock() {
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return const <Widget>[];
    }
    final DesktopSettings settings = store.current ?? const DesktopSettings();
    final bool plaintext = settings.controlled.tls == SessionTlsMode.plaintext;
    return <Widget>[
      const Divider(height: 28),
      SwitchListTile(
        key: const Key('controlledTlsSwitch'),
        contentPadding: EdgeInsets.zero,
        title: const Text('会话通道使用 TLS'),
        subtitle: const Text('默认开启。关闭意味着媒体与键鼠在网络上明文传输'),
        value: !plaintext,
        onChanged: (bool value) => unawaited(_applyTls(value)),
      ),
      if (plaintext)
        AppNotice(
          key: const Key('controlledPlaintextWarning'),
          tone: StatusTone.error,
          text: '警告：明文模式没有任何加密与身份校验，同一网络里的任何人都能看到画面并注入输入。'
              '仅限开发/联调，用完请改回 TLS。',
        ),
    ];
  }

  /// TLS 开关写盘：与画质同一个口子，改完在下次「允许被控」时交给宿主。
  Future<void> _applyTls(bool enabled) async {
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return;
    }
    final DesktopSettings base = store.current ?? const DesktopSettings();
    final DesktopSettings updated = base.copyWith(
      controlled: base.controlled.copyWith(
        tls: enabled ? SessionTlsMode.tls : SessionTlsMode.plaintext,
      ),
    );
    try {
      await store.save(updated);
    } on Object catch (error) {
      if (!mounted) {
        return;
      }
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(content: Text('会话加密设置没能保存：$error')),
      );
      return;
    }
    widget.onSettingsChanged?.call(updated);
    if (mounted) {
      setState(() {});
    }
  }

  /// 两条路的事实摘要（键 `controlledRoleCard`）：与分段分工不同，它回答"现在哪条路在跑"。
  Widget _buildRoleSummary(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final int? port = controller.port;
    final String direct = port == null
        ? '尚未监听：点下面的按钮开始，端口出来后主控端才能连'
        : '正在监听本机端口 $port（对方怎么连见下方「本机网络地址」）';
    final String signalingText = controlledSignalingLine(
      address: controller.signalingAddress,
      state: controller.signalingLinkState,
      attempt: controller.signalingAttempt,
      retryRemaining: controller.signalingRetryRemaining,
      reason: controller.signalingLinkReason,
    );
    return Column(
      key: const Key('controlledRoleCard'),
      crossAxisAlignment: CrossAxisAlignment.start,
      children: <Widget>[
        Row(
          children: <Widget>[
            Text(LinkRole.controlled.label, style: theme.textTheme.titleSmall),
            const SizedBox(width: 8),
            Flexible(
              child: Text(LinkRole.controlled.tagline, style: theme.textTheme.bodySmall),
            ),
          ],
        ),
        const SizedBox(height: 8),
        _valueRow(context, LinkMode.direct.label, direct, const Key('controlledRoleDirect'),
            copyable: false),
        const SizedBox(height: 2),
        _valueRow(context, LinkMode.signaling.label, signalingText,
            const Key('controlledRoleSignaling'),
            copyable: false),
        const SizedBox(height: 6),
        Row(
          children: <Widget>[
            Flexible(
              child: Text(
                '两条路同时成立，下面的分段只切换看哪一组设置（不是二选一）。',
                key: const Key('controlledBothRoutesNote'),
                style: theme.textTheme.bodySmall,
              ),
            ),
            // 「宿主一边听端口、一边注册信令」这句是设计理由：两行摘要已经把事实写出来了。
            const InfoTip(
              key: Key('controlledBothRoutesTip'),
              message: '宿主一边监听本机端口，一边（可选）注册到信令服务器，两者同时生效；'
                  '分段里没显示的那一组也仍然在工作。',
            ),
          ],
        ),
      ],
    );
  }

  /// 「直连」区块：端口在这儿改，改完当场知道有没有生效。
  ///
  /// 为什么端口必须有自己的一格：它原来只藏在「设置 → 高级」里，用户改完设置页回到
  /// 被控页，看到的是**旧进程**还在听老端口 —— 两个页面各自为真，合起来是假话。
  /// 所以这里把「设置里写的」「宿主实际在听的」「对方该填的」三件事放在同一格里。
  Widget _buildDirectCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    // 实际生效端口只认宿主 `--print-port` 打回的 `port=` 行（`controller.port`）：
    // 设置里写的是"下次会用的"，两个数同时摆出来，用户才不会拿设置值去连一个没人听的端口。
    final int? actual = portForAddressRows(controller.port);
    final int configured = _storedListenPort();
    final ListenPortFailure? failure = controller.listenPortFailure;
    final String? restart =
        actual == null ? null : listenPortRestartNotice(configured: configured, actual: actual);
    // 端口绑不上时宿主还活着（--serve 一直在重试），用户改完端口必须能一键让它用新端口重来；
    // 否则"改了设置却没人重试"和改之前一样。
    final bool portStuck = failure != null && actual == null;
    return Column(
      key: const Key('controlledDirectCard'),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        SectionTitle(
          text: '直连设置',
          tip: const InfoTip(
            key: Key('controlledTellHostTip'),
            message: '主控端在「连接与配对」里粘一行就能连：配对码@地址:端口。'
                '分项填也可以——地址、端口、配对码各填一格。',
          ),
        ),
        const SizedBox(height: 10),
        Row(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Expanded(
              child: TextField(
                key: const Key('controlledDirectPortField'),
                controller: _listenPort,
                focusNode: _listenPortFocus,
                keyboardType: TextInputType.number,
                inputFormatters: <TextInputFormatter>[
                  FilteringTextInputFormatter.digitsOnly,
                ],
                decoration: const InputDecoration(
                  labelText: '监听端口',
                  // 留空＝默认端口是"动作"；为什么不能随机、改完何时生效在问号里，
                  // 与设置页同一份（kListenPortExplanation）。
                  helperText: kListenPortHelperText,
                  suffixIcon: Padding(
                    padding: EdgeInsets.only(right: 8),
                    child: InfoTip(
                      key: Key('controlledDirectPortTip'),
                      message: kListenPortExplanation,
                    ),
                  ),
                  suffixIconConstraints:
                      BoxConstraints(minWidth: 40, minHeight: 40),
                ),
              ),
            ),
            const SizedBox(width: 12),
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: FilledButton(
                key: const Key('controlledDirectPortApply'),
                // 没有设置存储就没有"保存"这回事：给一个按下去什么都不发生的按钮更糟。
                onPressed: widget.settingsStore == null
                    ? null
                    : () => unawaited(_applyListenPort()),
                child: const Text('应用'),
              ),
            ),
          ],
        ),
        if (_listenPortError != null)
          Padding(
            padding: const EdgeInsets.only(top: 8),
            child: Text(
              _listenPortError!,
              key: const Key('controlledDirectPortError'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          ),
        if (_listenPortMessage != null)
          Padding(
            padding: const EdgeInsets.only(top: 8),
            child: Text(
              _listenPortMessage!,
              key: const Key('controlledDirectPortSaved'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.primary),
            ),
          ),
        const SizedBox(height: 10),
        _valueRow(
          context,
          '实际生效端口',
          actual == null ? '（宿主未报告端口）' : '$actual',
          const Key('controlledActualPort'),
          copyable: false,
        ),
        if (failure != null && actual == null) ...<Widget>[
          const SizedBox(height: 8),
          Text(
            listenPortFailureText(failure.port, failure.reason),
            key: const Key('controlledPortFailure'),
            style: theme.textTheme.bodyMedium?.copyWith(color: theme.colorScheme.error),
          ),
          const SizedBox(height: 4),
          Text(
            kListenPortFailureHint,
            style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
          ),
        ],
        if (restart != null) ...<Widget>[
          const SizedBox(height: 8),
          Text(
            restart,
            key: const Key('controlledPortRestartNotice'),
            style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
          ),
        ],
        if (restart != null || portStuck) ...<Widget>[
          const SizedBox(height: 6),
          Align(
            alignment: Alignment.centerLeft,
            child: FilledButton.tonalIcon(
              key: const Key('controlledRestartHostButton'),
              icon: const Icon(Icons.restart_alt, size: 18),
              label: const Text(kRestartNowLabel),
              onPressed: controller.inventoryBusy
                  ? null
                  : () => unawaited(controller.restartHost()),
            ),
          ),
        ],
        const SizedBox(height: 12),
        // 配对码在这里就能改（用户 2026-12-10 定：不要藏在设置里）。与信令卡那一格同值。
        _buildPairCodeEditor(context, 'controlledDirect'),
      ],
    );
  }

  /// 配对码输入 → 设置，并让它**当场生效**。
  ///
  /// 生效这件事为什么不能只写一句"下次生效"：配对码是唯一凭证，用户在卡片里改完就想拿去连，
  /// 而我们这边宿主进程仍按启动参数里的旧码受理。所以：
  ///   * 宿主没在听 → 保存即可，下次「允许被控」用新码；
  ///   * 宿主在听、**当前没有会话** → 立刻重启监听（`restartHost()` = 断开 + 按当前设置允许），
  ///     新码对新连接马上生效，且不会打断任何人；
  ///   * 宿主在听、**正在被人操作** → 只保存不重启：重启监听 = 杀掉宿主进程 = 掐断当前会话
  ///     （`ControlledHostProcess.kill()`，见 controlled_host.dart 头注释）。这时如实告诉用户
  ///     「当前会话保持旧码，断开后生效」，而不是替他断线。
  Future<void> _commitPairCode() async {
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return;
    }
    final String raw = _pairCode.text;
    final String code;
    try {
      code = normalizePairCode(raw);
    } on ConnectInputError catch (error) {
      setState(() {
        _pairCodeError = error.message;
        _pairCodeMessage = null;
      });
      return;
    }
    final DesktopSettings base = store.current ?? const DesktopSettings();
    final String previous = base.controlled.pairCode;
    if (code == previous) {
      setState(() {
        _pairCode.text = code;
        _pairCodeError = null;
        _pairCodeMessage = null;
      });
      return;
    }
    final DesktopSettings updated = base.copyWith(
      controlled: base.controlled.copyWith(pairCode: code),
    );
    try {
      await store.save(updated);
    } on Object catch (error) {
      if (!mounted) {
        return;
      }
      setState(() {
        _pairCodeError = '配对码没能保存：$error';
        _pairCodeMessage = null;
      });
      return;
    }
    widget.onSettingsChanged?.call(updated);
    if (!mounted) {
      return;
    }
    setState(() {
      _pairCode.text = code;
      _pairCodeError = null;
    });
    if (!controller.isListening) {
      setState(() => _pairCodeMessage = '已保存：下次「允许被控」时使用 $code。');
      return;
    }
    if (controller.isBeingControlled) {
      setState(
        () => _pairCodeMessage = '已保存：当前会话仍在用旧码 $previous，断开后 $code 生效'
            '（重启监听会掐断正在进行的会话，所以没有替你断开）。',
      );
      return;
    }
    await controller.restartHost();
    if (!mounted) {
      return;
    }
    setState(() => _pairCodeMessage = '已保存并重启监听：新配对码 $code 现在生效。');
  }

  /// 配对码输入格：直连卡与信令卡各放一份，绑同一个 controller。
  Widget _buildPairCodeEditor(BuildContext context, String keyPrefix) {
    final ThemeData theme = Theme.of(context);
    final String? inUse = controller.pairCode;
    final bool differs = inUse != null &&
        inUse.isNotEmpty &&
        inUse != _storedPairCode();
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        TextField(
          key: Key('${keyPrefix}PairCodeField'),
          controller: _pairCode,
          focusNode: _pairCodeFocus,
          keyboardType: TextInputType.text,
          textCapitalization: TextCapitalization.characters,
          onSubmitted: (String _) => unawaited(_commitPairCode()),
          decoration: InputDecoration(
            labelText: '配对码（6–64 位，改完立即保存）',
            helperText: '宿主与手机都用这一个码：空格与连字符会被忽略，字母折成大写。',
            suffixIcon: Padding(
              padding: const EdgeInsets.only(right: 8),
              child: InfoTip(
                key: Key('${keyPrefix}PairCodeTip'),
                message: '长期有效，直到你修改；改码后旧码立即失效。'
                    '主控端在「连接与配对」里填的是同一个码（配对码@地址:端口）。',
              ),
            ),
            suffixIconConstraints:
                const BoxConstraints(minWidth: 40, minHeight: 40),
          ),
        ),
        if (_pairCodeError != null)
          Padding(
            padding: const EdgeInsets.only(top: 8),
            child: Text(
              _pairCodeError!,
              key: Key('${keyPrefix}PairCodeError'),
              style: theme.textTheme.bodySmall
                  ?.copyWith(color: theme.colorScheme.error),
            ),
          ),
        if (_pairCodeMessage != null)
          Padding(
            padding: const EdgeInsets.only(top: 8),
            child: Text(
              _pairCodeMessage!,
              key: Key('${keyPrefix}PairCodeSaved'),
              style: theme.textTheme.bodySmall
                  ?.copyWith(color: theme.colorScheme.primary),
            ),
          ),
        if (differs)
          Padding(
            padding: const EdgeInsets.only(top: 6),
            child: Text(
              '宿主正在用的还是 $inUse：它在这次启动时拿到的就是那个码。',
              key: Key('${keyPrefix}PairCodeInUse'),
              style: theme.textTheme.bodySmall,
            ),
          ),
      ],
    );
  }

  /// 端口输入 → 设置：只有这一条写盘路径，设置页与这里共用 [parseListenPort]。
  Future<void> _applyListenPort() async {
    final int? port = parseListenPort(_listenPort.text);
    if (port == null) {
      setState(() {
        _listenPortError = kListenPortErrorText;
        _listenPortMessage = null;
      });
      return;
    }
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return;
    }
    final DesktopSettings base = store.current ?? const DesktopSettings();
    final DesktopSettings updated = base.copyWith(
      controlled: base.controlled.copyWith(listenPort: port),
    );
    try {
      await store.save(updated);
    } on Object catch (error) {
      if (!mounted) {
        return;
      }
      setState(() {
        _listenPortError = '监听端口没能保存：$error';
        _listenPortMessage = null;
      });
      return;
    }
    if (!mounted) {
      return;
    }
    setState(() {
      _listenPort.text = '$port';
      _listenPortError = null;
      // 说清"什么时候生效"：正在跑的宿主还占着老端口，改完不重启等于没改。
      _listenPortMessage = '已保存：监听端口 $port。端口在下次「允许被控」时生效。';
    });
    widget.onSettingsChanged?.call(updated);
  }

  /// 信令服务器列表：住在「经服务器注册」这张卡里（用户 2026-12-08 定）。
  ///
  /// 为什么不再单独一张卡：这张卡说的就是"经服务器注册"，而列表决定"注册到哪一台"——
  /// 两处分开时用户要在页面上半段和下半段之间来回找。挂进卡里之后，"这台机器注册到谁"
  /// 与"现在经服务器在做什么"在同一格内。选直连分段时它不显示，但"注册到哪台"这个事实
  /// 仍然写在「连接方式」卡的两行摘要里（`controlledRoleSignaling`），不会丢。
  ///
  /// 选中一台 = 立刻用它注册（下一次允许被控时生效）；没有 pin 的条目不能使用。
  Widget _buildSignalingServersSection(BuildContext context) {
    final SignalingServersController servers = widget.signalingServers!;
    // 收起时把"当前是哪台、一共几台"压成标题行，展开时标题只说这一格是什么。
    final String title = _serversExpanded
        ? '信令服务器'
        : '信令服务器 · ${servers.selectedEntry?.title ?? '未选择'}（列表里 ${servers.list.length} 台）';
    return CollapsibleSection(
      title: title,
      icon: Icons.cloud_outlined,
      expanded: _serversExpanded,
      onToggle: () => setState(() => _serversExpanded = !_serversExpanded),
      bodyKey: const Key('controlledSignalingServersBody'),
      trailing: Row(
        mainAxisSize: MainAxisSize.min,
        children: <Widget>[
          const InfoTip(
            key: Key('controlledSignalingServersTip'),
            message: '选中一台 = 立刻用它注册（下一次允许被控时生效）。'
                '没有 pin 的条目不能使用：不校验服务端身份，任何人都能冒充服务器。'
                '列表里没有的就是直连部署，不影响本机端口上的连接。',
          ),
          IconButton(
            key: const Key('controlledSignalingServersToggle'),
            tooltip: _serversExpanded ? '收起列表' : '展开列表',
            icon: Icon(_serversExpanded ? Icons.expand_less : Icons.expand_more),
            onPressed: () => setState(() => _serversExpanded = !_serversExpanded),
          ),
        ],
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Text(
            '没选中任何一台时只有直连可用。',
            key: const Key('controlledSignalingServersHint'),
            style: Theme.of(context).textTheme.bodySmall,
          ),
          const SizedBox(height: 8),
          SignalingServerListCard(
            controller: servers,
            keyPrefix: 'controlled',
          ),
        ],
      ),
    );
  }

  /// 当前信令端点：正文一行，不进设置折叠区。
  ///
  /// 为什么必须在正文里：用户点「允许被控」后最想知道的是"我这台机器现在被谁找得到"，
  /// 而这一步完全取决于信令有没有配上。藏在高级设置里，症状就是"点了允许被控、远端找不到我"。
  Widget _buildSignalingCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final SignalingFileResult? file = controller.signalingFile;
    final bool configured = controller.signalingAddress != null;
    final String? error = file?.error;
    return Column(
      key: const Key('controlledSignalingCard'),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        SectionTitle(text: '经服务器注册'),
        const SizedBox(height: 6),
        Row(
          children: <Widget>[
            Icon(
              _signalingIcon,
              size: 18,
              color: _signalingColor(theme),
            ),
            const SizedBox(width: 10),
            Expanded(
              child: Text(
                _signalingLine(error),
                key: const Key('controlledSignaling'),
                style: theme.textTheme.bodySmall?.copyWith(
                  color: configured ? null : theme.colorScheme.error,
                ),
              ),
            ),
            if (!configured && file != null)
              TextButton(
                key: const Key('controlledSignalingOpenDir'),
                onPressed: () => _openAppDirectory(file.appDirectory),
                child: const Text('打开目录'),
              ),
            if (file?.config != null)
              TextButton(
                key: const Key('controlledSignalingProbe'),
                onPressed:
                    _probeBusy ? null : () => _runSignalingProbe(file!),
                child: Text(_probeBusy ? '自检中…' : '测试信令连通性'),
              ),
          ],
        ),
        if (controller.qualitySummary != null)
          Padding(
            padding: const EdgeInsets.only(left: 28, top: 4),
            child: Text(
              '画质：${controller.qualitySummary}（改「画面质量」后需重启被控端生效）',
              key: const Key('controlledQuality'),
              style: theme.textTheme.bodySmall,
            ),
          ),
        if (_probeResult != null)
          Padding(
            padding: const EdgeInsets.only(left: 28, top: 6),
            child: Text(
              _probeResult!.summary,
              key: const Key('controlledSignalingProbeResult'),
              style: theme.textTheme.bodySmall?.copyWith(
                color:
                    _probeResult!.ok
                        ? theme.colorScheme.primary
                        : theme.colorScheme.error,
              ),
            ),
          ),
        const SizedBox(height: 8),
        // 这一组要回答的两件事：注册到哪台服务器、对方用哪个码查到我。
        _buildServerRoute(context),
        const SizedBox(height: 2),
        // 与直连卡那一格是同一个值（同一台被控机、同一台主控，不该有两个码）。
        _buildPairCodeEditor(context, 'controlledSignaling'),
        // 注册到哪一台：就是这张卡的一部分（用户 2026-12-08 定的位置）。
        if (widget.signalingServers != null) ...<Widget>[
          const SizedBox(height: 10),
          const Divider(height: 1),
          const SizedBox(height: 4),
          _buildSignalingServersSection(context),
        ],
      ],
    );
  }

  /// 界面该显示的配对码：宿主通过信令注册后回报的那个优先（服务端可能改写过），
  /// 否则用设置里那一份。两处不一致时显示宿主那个，界面的自造码连不上。
  String? get _currentPairCode {
    final String? code = controller.pairCode ?? widget.settingsStore?.current?.controlled.pairCode;
    return (code == null || code.trim().isEmpty) ? null : code;
  }

  /// 信令那一行的文案。四个互斥状态各说一句能照做的话（措辞与判定统一在
  /// [controlledSignalingLine]：这里只负责加「信令：」这个上下文前缀）。
  String _signalingLine(String? error) {
    final String line = controlledSignalingLine(
      address: controller.signalingAddress,
      state: controller.signalingLinkState,
      attempt: controller.signalingAttempt,
      retryRemaining: controller.signalingRetryRemaining,
      reason: controller.signalingLinkReason,
      fileError: error,
    );
    return '信令：$line';
  }

  IconData get _signalingIcon {
    switch (controller.signalingLinkState) {
      case ControlledSignalingLinkState.online:
        return Icons.cloud_done_outlined;
      case ControlledSignalingLinkState.reconnecting:
        return Icons.cloud_sync_outlined;
      case ControlledSignalingLinkState.disabled:
      case ControlledSignalingLinkState.stopped:
        return Icons.cloud_off_outlined;
      case null:
        return controller.signalingAddress != null
            ? Icons.cloud_queue_outlined
            : Icons.cloud_off_outlined;
    }
  }

  Color _signalingColor(ThemeData theme) {
    switch (controller.signalingLinkState) {
      case ControlledSignalingLinkState.online:
        return theme.colorScheme.primary;
      case ControlledSignalingLinkState.reconnecting:
        return theme.colorScheme.tertiary;
      case ControlledSignalingLinkState.disabled:
      case ControlledSignalingLinkState.stopped:
        return theme.colorScheme.error;
      case null:
        return controller.signalingAddress != null
            ? theme.colorScheme.primary
            : theme.colorScheme.error;
    }
  }

  /// 只连不注册的自检：用一个必然无效的码做一次 lookup。
  ///
  /// 为什么不是"起一次注册来试一试"：同一台机器的设备身份若已经在线注册，
  /// 再注册一次会把那条在线注册顶掉，正在远控的用户当场掉线。收到业务错误码
  /// （PAIR_CODE_INVALID）已经证明 TLS 1.3 + pin 校验 + 协议往返全通。
  Future<void> _runSignalingProbe(SignalingFileResult file) async {
    final SignalingConfig? config = file.config;
    if (config == null) {
      return;
    }
    setState(() {
      _probeBusy = true;
      _probeResult = null;
    });
    final SignalingProbeResult result = await probeSignaling(
      appDirectory: file.appDirectory,
      address: config.address,
      caPin: config.caPin,
    );
    if (!mounted) {
      return;
    }
    setState(() {
      _probeBusy = false;
      _probeResult = result;
    });
  }

  /// 打开产物目录：用户往里放 `signaling.json`（打包时已生成的文件就在这儿）。
  Future<void> _openAppDirectory(String directory) async {
    try {
      if (Platform.isWindows) {
        await Process.start('explorer.exe', <String>[
          directory,
        ], mode: ProcessStartMode.detached);
        return;
      }
      final String? opened = await openLogDirectory(directory);
      if (opened != null && mounted) {
        ScaffoldMessenger.of(
          context,
        ).showSnackBar(SnackBar(content: Text(opened)));
      }
    } on Object catch (error) {
      if (mounted) {
        ScaffoldMessenger.of(
          context,
        ).showSnackBar(SnackBar(content: Text('打开目录失败：$error')));
      }
    }
  }

  /// 「本机网络地址」折叠区（规格 §4.2）：对方要填的「地址:端口」与公网提醒。
  ///
  /// 默认展开：点完「允许被控」之后用户下一步就是把它念/发给对方，收起来等于多一次点击。
  Widget _buildLanCard(BuildContext context) {
    return AppCard(
      key: const Key('controlledLanCard'),
      child: CollapsibleSection(
        title: '本机网络地址',
        icon: Icons.lan_outlined,
        expanded: _lanExpanded,
        onToggle: () => setState(() => _lanExpanded = !_lanExpanded),
        bodyKey: const Key('controlledLanBody'),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            _buildAddressBlock(context),
            const SizedBox(height: 6),
            _buildPublicNote(context),
          ],
        ),
      ),
    );
  }

  Widget _buildSessionCard(BuildContext context) {
    final ControlledPhase phase = controller.phase;
    if (phase != ControlledPhase.waiting &&
        phase != ControlledPhase.controlling) {
      return const SizedBox.shrink();
    }
    final ThemeData theme = Theme.of(context);
    return AppCard(
      key: const Key('controlledSessionCard'),
      title: '本次会话',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text(
            controller.sessionPin == null
                ? '配对码与地址在「连接方式 → 直连」那一组，改端口也在那里。'
                : '本机身份指纹（前 8 组）：${fingerprintGroups(controller.sessionPin!)}'
                  '${controller.sessionIdentityFirstCreated ? '；本次首次生成，主控端需重新确认一次' : ''}'
                  '；重启后不变，主控端据此识别本机。',
            style: theme.textTheme.bodySmall,
          ),
          const SizedBox(height: 8),
          _valueRow(
            context,
            '会话 pin',
            controller.sessionPin ?? '（等待证书就绪）',
            const Key('controlledPin'),
          ),
          const SizedBox(height: 12),
          SectionTitle(text: '连接详情'),
          const SizedBox(height: 6),
          Wrap(
            spacing: 20,
            runSpacing: 6,
            children: <Widget>[
              Text(
                '对端：${controller.peerName ?? (controller.isBeingControlled ? '已连接（未自报名称）' : '尚未接入')}',
                key: const Key('controlledPeer'),
                style: theme.textTheme.bodySmall,
              ),
              Text(
                '持续：${_elapsedText(controller)}',
                key: const Key('controlledElapsed'),
                style: theme.textTheme.bodySmall,
              ),
              Text(
                '已注入：${controller.appliedInputs} 条',
                key: const Key('controlledApplied'),
                style: theme.textTheme.bodySmall,
              ),
              Text(
                controller.framesPerSecond == null
                    ? '帧率：—'
                    : '帧率：${controller.framesPerSecond!.toStringAsFixed(1)} fps',
                key: const Key('controlledFps'),
                style: theme.textTheme.bodySmall,
              ),
              Text(
                controller.kilobitsPerSecond == null
                    ? '码率：—'
                    : '码率：${controller.kilobitsPerSecond!.toStringAsFixed(0)} kbps',
                key: const Key('controlledBitrate'),
                style: theme.textTheme.bodySmall,
              ),
            ],
          ),
          if (controller.restartCount > 0) ...<Widget>[
            const SizedBox(height: 8),
            Text(
              '宿主异常退出后已自动重启 ${controller.restartCount} 次（配对码不变）',
              key: const Key('controlledRestarts'),
              style: theme.textTheme.bodySmall,
            ),
          ],
        ],
      ),
    );
  }

  /// 地址区：每块能到的网卡一行，外加「复制全部」。
  ///
  /// 为什么不是只给一个地址：多网卡（有线 + Wi-Fi、Hyper-V/VMware 虚拟网卡）时排第一的
  /// 不一定是对方能到的那条。列出候选，并让每行的复制按钮直接产出主控端能粘的整行
  /// 「配对码@地址:端口」——用户抱怨的就是"端口要手抄"。
  Widget _buildAddressBlock(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    // 宿主报 0 / 还没报端口：拼出来的 `地址:0` 是一条对方拨不通的串，看起来却像"能连"。
    final int? port = portForAddressRows(controller.port);
    if (port == null) {
      return Text(
        kNoReportedPortNotice,
        key: const Key('controlledPortUnknown'),
        style: theme.textTheme.bodySmall,
      );
    }
    final String? code = _currentPairCode;
    final List<String> hosts = _lanAddresses;
    final String? all = connectStrings(pairCode: code, hosts: hosts, port: port);
    final int lineCount = all?.split('\n').length ?? 0;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Row(
          children: <Widget>[
            SizedBox(
              width: 88,
              child: Text('对方要连的地址', style: theme.textTheme.bodyMedium),
            ),
            if (hosts.isNotEmpty)
              Expanded(
                child: Text(
                  hosts.length == 1 ? '本机在局域网里的地址' : '${hosts.length} 个候选，每行都能整条复制',
                  style: theme.textTheme.bodySmall,
                ),
              ),
            IconButton(
              key: const Key('controlledAddressRefresh'),
              tooltip: '重新探测本机地址',
              onPressed: () => unawaited(_loadLanAddresses()),
              icon: const Icon(Icons.refresh, size: 18),
            ),
            if (lineCount > 1)
              TextButton.icon(
                key: const Key('controlledCopyAll'),
                onPressed: () => _copyText(all!, '$lineCount 行连接串'),
                icon: const Icon(Icons.copy_all, size: 16),
                label: const Text('复制全部'),
              ),
          ],
        ),
        if (hosts.isEmpty)
          Padding(
            padding: const EdgeInsets.only(left: 88, bottom: 4),
            // 不拿 127.0.0.1 顶上：那是一个对方永远拨不通的地址，看起来像"能连"。
            child: Text(
              kNoLanAddressNotice,
              key: const Key('controlledNoLanAddress'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          )
        else
          ...<Widget>[for (final String host in hosts) _addressRow(context, host, port, code)],
      ],
    );
  }

  Widget _addressRow(BuildContext context, String host, int port, String? code) {
    final ThemeData theme = Theme.of(context);
    final bool pasteable = controllerAcceptsHost(host);
    final String? line =
        pasteable ? connectString(pairCode: code, host: host, port: port) : null;
    return Padding(
      padding: const EdgeInsets.only(bottom: 4),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: <Widget>[
          const SizedBox(width: 88),
          Expanded(
            child: Row(
              children: <Widget>[
                SelectableText(
                  formatHostPort(host, port),
                  key: Key('controlledAddress-$host'),
                  style: const TextStyle(fontFamily: 'monospace', fontSize: 15),
                ),
                const SizedBox(width: 8),
                Text(
                  pasteable ? '局域网' : 'IPv6 字面量：主控端暂不支持',
                  style: theme.textTheme.bodySmall,
                ),
              ],
            ),
          ),
          IconButton(
            key: Key('controlledCopyAddress-$host'),
            tooltip: line == null ? '这个地址主控端填不进去' : '复制「$line」',
            onPressed: line == null ? null : () => _copyText(line, '连接串'),
            icon: const Icon(Icons.copy, size: 18),
          ),
        ],
      ),
    );
  }

  Future<void> _copyText(String text, String what) async {
    await Clipboard.setData(ClipboardData(text: text));
    if (!mounted) {
      return;
    }
    ScaffoldMessenger.of(context).showSnackBar(SnackBar(content: Text('已复制$what：$text')));
  }

  /// 信令组里的「经服务器」一行：主控端连的是哪台服务器、现在能不能查到本机。
  ///
  /// 它属于信令这一组，所以跟着分组显示；顶部的状态摘要另有一行说整体事实。
  Widget _buildServerRoute(BuildContext context) {
    final String? address = controller.signalingAddress;
    if (address == null) {
      return const SizedBox.shrink();
    }
    final bool online = controller.signalingLinkState == ControlledSignalingLinkState.online;
    return _valueRow(
      context,
      '经服务器',
      online
          ? '$address（已注册：主控端连这台服务器，凭配对码找到本机，不需要本机地址）'
          : '$address（${signalingStateWord(controller.signalingLinkState)}：暂时不可用，主控端此时只能走直连）',
      const Key('controlledServerRoute'),
      copyable: false,
    );
  }

  /// 直连组里唯一一句跨网络的提醒：不承诺做不到的事。
  Widget _buildPublicNote(BuildContext context) => Text(
        '公网直连需要你在路由器上做端口映射，本页不探测公网地址；跨网络请让主控端走信令。',
        key: const Key('controlledPublicNote'),
        style: Theme.of(context).textTheme.bodySmall,
      );

  // -------------------------------------------------------------------------
  // 画面质量（2026-12-10 从设置页搬来：它是被控端的采集参数，归这一页）
  // -------------------------------------------------------------------------

  /// 画面质量卡：预设 + 「高级」折叠（帧率 / 码率 / 最大宽度 / 捕获源）。
  ///
  /// 为什么在这里而不在设置页：这些值只影响**本机怎么发画面**，属于被控端；
  /// 用户在设置页改完还要回到这一页才能看到效果，两个页面各自为真等于没说。
  /// 没有设置存储（嵌入/测试）时不画这张卡：给一个改不动的控件更糟。
  Widget _buildQualityCard(BuildContext context) {
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return const SizedBox.shrink();
    }
    final ThemeData theme = Theme.of(context);
    final DesktopSettings settings = store.current ?? const DesktopSettings();
    final ControlledSettings controlled = settings.controlled;
    final String? migration = settings.qualityMigrationNotice;
    return AppCard(
      key: const Key('controlledQualityCard'),
      title: '画面质量',
      titleTip: const InfoTip(
        key: Key('controlledQualityTip'),
        message: '分辨率与码率合起来才是"清晰度"：只降码率会得到「码率稳定、字一直是糊的」，'
            '弱网想省流量请降分辨率。改完在下次「允许被控」时生效；'
            '正在跑的被控仍按启动时的那组值发画面。',
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Wrap(
            spacing: 8,
            runSpacing: 8,
            children: <Widget>[
              for (final QualityPreset preset in QualityPreset.values)
                ChoiceChip(
                  key: Key('controlledQualityPreset_${preset.name}'),
                  label: Text(preset.label),
                  selected: controlled.qualityPreset == preset,
                  onSelected: (bool selected) {
                    if (!selected) {
                      return;
                    }
                    unawaited(_applyQuality(controlled.withQualityPreset(preset)));
                  },
                ),
            ],
          ),
          const SizedBox(height: 6),
          Text(
            '当前生效：${describeControlledQuality(controlled)}',
            key: const Key('controlledQualityEffective'),
            style: theme.textTheme.bodySmall,
          ),
          if (migration != null) ...<Widget>[
            const SizedBox(height: 8),
            AppNotice(
              key: const Key('controlledQualityMigrationNotice'),
              tone: StatusTone.warning,
              text: migration,
            ),
          ],
          if (_qualityError != null) ...<Widget>[
            const SizedBox(height: 8),
            Text(
              _qualityError!,
              key: const Key('controlledQualityError'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          ],
          if (_qualityNotice != null) ...<Widget>[
            const SizedBox(height: 8),
            AppNotice(
              key: const Key('controlledQualityNotice'),
              tone: StatusTone.warning,
              text: _qualityNotice!,
            ),
          ],
          const SizedBox(height: 8),
          CollapsibleSection(
            key: const Key('controlledQualityAdvanced'),
            title: '高级：帧率 / 码率 / 最大宽度 / 捕获源',
            icon: Icons.tune,
            expanded: _qualityAdvancedOpen,
            onToggle: () => setState(() => _qualityAdvancedOpen = !_qualityAdvancedOpen),
            bodyKey: const Key('controlledQualityAdvancedBody'),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: <Widget>[
                const SectionTitle(text: '帧率'),
                const SizedBox(height: 6),
                AppSegmentedControl<int>(
                  key: const Key('controlledFpsSelector'),
                  value: controlled.fps,
                  height: 34,
                  segments: <AppSegment<int>>[
                    for (final int fps in kAllowedFps)
                      AppSegment<int>(
                        value: fps,
                        label: '$fps fps',
                        key: Key('controlledFps-$fps'),
                      ),
                  ],
                  onChanged: (int fps) => unawaited(_applyQuality(
                      controlled.copyWith(fps: fps))),
                ),
                const SizedBox(height: 12),
                DropdownButtonFormField<int>(
                  key: const Key('controlledBitrateDropdown'),
                  value: controlled.bitrateKbps,
                  decoration: const InputDecoration(
                    labelText: '目标码率',
                    helperText: '比地板低会被当场抬到地板；省流量请降分辨率。',
                  ),
                  items: <DropdownMenuItem<int>>[
                    for (final int kbps in kAllowedBitrates)
                      DropdownMenuItem<int>(
                        value: kbps,
                        child: Text(kbps == 0 ? '不限制' : '$kbps kbps'),
                      ),
                  ],
                  onChanged: (int? kbps) {
                    if (kbps == null) {
                      return;
                    }
                    unawaited(_applyQuality(controlled.copyWith(bitrateKbps: kbps)));
                  },
                ),
                const SizedBox(height: 12),
                DropdownButtonFormField<int>(
                  key: const Key('controlledMaxWidthDropdown'),
                  value: controlled.maxWidth,
                  decoration: const InputDecoration(labelText: '分辨率上限'),
                  items: <DropdownMenuItem<int>>[
                    for (final int width in kAllowedMaxWidths)
                      DropdownMenuItem<int>(
                        value: width,
                        child: Text(width == 0 ? '不缩放（原分辨率）' : '≤ $width 宽'),
                      ),
                  ],
                  onChanged: (int? width) {
                    if (width == null) {
                      return;
                    }
                    unawaited(_applyQuality(controlled.copyWith(maxWidth: width)));
                  },
                ),
                const SizedBox(height: 12),
                DropdownButtonFormField<CapturePreference>(
                  key: const Key('controlledCaptureDropdown'),
                  value: controlled.capture,
                  decoration: const InputDecoration(
                    labelText: '捕获源',
                    helperText: '默认「自动」；画不出画面时才逐级换。',
                  ),
                  items: <DropdownMenuItem<CapturePreference>>[
                    for (final CapturePreference value in CapturePreference.values)
                      DropdownMenuItem<CapturePreference>(
                        value: value,
                        child: Text(value.label),
                      ),
                  ],
                  onChanged: (CapturePreference? value) {
                    if (value == null) {
                      return;
                    }
                    unawaited(_applyQuality(controlled.copyWith(capture: value)));
                  },
                ),
              ],
            ),
          ),
          const SizedBox(height: 8),
          Row(
            children: <Widget>[
              Expanded(
                child: Text(
                  '改完在下次「允许被控」时生效；正在运行的宿主仍按启动时的那组值发画面。',
                  key: const Key('controlledQualityRestartHint'),
                  style: theme.textTheme.bodySmall,
                ),
              ),
              if (controller.isListening)
                TextButton(
                  key: const Key('controlledQualityRestartButton'),
                  onPressed: controller.inventoryBusy
                      ? null
                      : () => unawaited(controller.restartHost()),
                  child: const Text(kRestartNowLabel),
                ),
            ],
          ),
        ],
      ),
    );
  }

  /// 画质写盘：与端口/配对码同一条路（同一个 store、同一个回调），不用按保存。
  ///
  /// 违规组合（码率低于该分辨率的地板）在这里就纠正并当面说清，与宿主启动时的兜底
  /// 同一条规则（[fixQualityFloor]）：非法值一旦留在盘上，下一次启动又是一屏幕糊字。
  Future<void> _applyQuality(ControlledSettings next) async {
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return;
    }
    final QualityFloorFix? fix = fixQualityFloor(next.maxWidth, next.bitrateKbps);
    final ControlledSettings fixed =
        fix == null ? next : next.copyWith(bitrateKbps: fix.bitrateKbps);
    final DesktopSettings base = store.current ?? const DesktopSettings();
    final DesktopSettings updated = base.copyWith(controlled: fixed);
    try {
      await store.save(updated);
    } on Object catch (error) {
      if (!mounted) {
        return;
      }
      setState(() => _qualityError = '画面质量没能保存：$error');
      return;
    }
    widget.onSettingsChanged?.call(updated);
    if (!mounted) {
      return;
    }
    setState(() {
      _qualityError = null;
      _qualityNotice = fix?.message;
    });
  }

  /// 宿主日志区：这一台宿主进程说的话。
  ///
  /// 为什么按行原样显示而不是"整理成错误列表"：被控失败的原因几乎总是宿主的某一行
  /// （证书/端口/捕获档位），整理过程只会把关键行丢掉；用户把这段贴给运维时也要原文。
  Widget _buildLogCard(BuildContext context) {
    final List<String> lines = controller.hostLog;
    return LogBox(
      key: const Key('controlledLogCard'),
      keyPrefix: 'controlledLog',
      title: '宿主日志',
      lines: lines,
      emptyText: '还没有宿主日志（未被控时宿主进程不存在）',
      onClear: controller.clearHostLog,
      onOpenAll: widget.onOpenLogs,
      trailing: <Widget>[
        IconButton(
          key: const Key('controlledLogOpen'),
          tooltip: controller.hostLogPath == null
              ? '还没有日志文件（先点「允许被控」起一次宿主）'
              : '打开日志文件',
          style: IconButton.styleFrom(foregroundColor: kLogMuted),
          onPressed:
              controller.hostLogPath == null ? null : () => unawaited(_openHostLog()),
          icon: const Icon(Icons.folder_open, size: 16),
        ),
        IconButton(
          key: const Key('controlledLogCopy'),
          tooltip: '复制日志',
          style: IconButton.styleFrom(foregroundColor: kLogMuted),
          onPressed: lines.isEmpty
              ? null
              : () => Clipboard.setData(ClipboardData(text: lines.join('\n'))),
          icon: const Icon(Icons.copy, size: 16),
        ),
      ],
    );
  }

  /// 关闭 / 最小化 / 退出的语义，写在页面上而不是只写在文档里。
  ///
  /// 三种"离开"在被控端是完全不同的事，含糊一句就会留下一个还在注入的进程：
  ///   关窗 = 最小化到托盘（仍在等待/被控，托盘图标变红点）；
  ///   托盘退出 = 先断开（杀宿主）再退出进程；
  ///   「断开被控」= 只结束这一次授权，进程留着。
  Widget _buildSemantics(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return AppCard(
      key: const Key('controlledSemantics'),
      title: '关于被控',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text(
            '被控只能由你在这里发起：App 启动时不会被控、远端也无法唤起它。'
            '授权不做持久化——重启 App 即回到未被控。断开后宿主进程立即结束，'
            '本机不再监听任何端口。',
            style: theme.textTheme.bodySmall,
          ),
          const SizedBox(height: 8),
          Text(
            '关闭窗口 = 收进托盘（被控照旧，托盘图标为红点）；'
            '「$kControlledQuitLabel」= 先断开被控再退出进程；'
            '「$kControlledStopLabel」= 只结束这一次授权，App 继续运行。',
            key: const Key('controlledCloseSemantics'),
            style: theme.textTheme.bodySmall,
          ),
          const SizedBox(height: 8),
          Text(
            '登录自启（安装脚本注册的计划任务）只决定"重启后进程会不会回来"，'
            '**不会**替你授权：每次启动都停在未被控，仍然要你亲手点一次允许。',
            key: const Key('controlledAutostartSemantics'),
            style: theme.textTheme.bodySmall,
          ),
        ],
      ),
    );
  }

  /// 一行「标签 + 值」：四个页面共用 [ValueRow]，这里只保留本页的调用习惯。
  Widget _valueRow(
    BuildContext context,
    String label,
    String value,
    Key key, {
    bool mono = false,
    bool copyable = true,
  }) {
    return ValueRow(
      label: label,
      value: value,
      keyValue: key,
      mono: true,
      fontSize: mono ? 18 : 13,
      letterSpacing: mono ? 4 : null,
      copyable: copyable,
    );
  }
}


/// 「本机已有一个被控端在运行」：**先给事实，再给动作**。
///
/// 为什么它必须存在：进程在跑、界面却显示"未启动"时，用户能做的只有去任务管理器里翻。
/// 而这个进程往往正是上一次桌面端留下的孤儿（没有窗口、没有托盘、占着生产锁），
/// 于是"再打开一次桌面端"只会得到一句"本机已有另一个被控端在运行"。
///
/// 两个动作的分工是确定的：
///   * 「接管它」只在**能证明同版本同配置**时出现（接管要显示配对码，猜错就是伪造的凭证）；
///   * 「停止它」总是出现，核对 PID + 创建时间之后才动手。
class _RunningHostCard extends StatelessWidget {
  const _RunningHostCard({required this.controller});

  final ControlledSessionController controller;

  static String _two(int value) => value.toString().padLeft(2, '0');

  /// 「PID 7856 · 端口 7812 · 启动于 2026-12-02 09:02:11」——只写盘点真的拿到的字段，
  /// 缺哪一项就不写哪一项（编一个"?"会让用户以为查到了但读不出来）。
  static String factsLine(HostInstanceConflict host) {
    final List<String> parts = <String>['PID ${host.pid}'];
    final int port = host.record?.port ?? 0;
    if (port > 0) {
      parts.add('端口 $port');
    }
    final DateTime? started = host.startedAt;
    if (started != null) {
      parts.add(
        '启动于 ${started.year}-${_two(started.month)}-${_two(started.day)} '
        '${_two(started.hour)}:${_two(started.minute)}:${_two(started.second)}',
      );
    }
    return parts.join(' · ');
  }

  @override
  Widget build(BuildContext context) {
    final ControlledPhase phase = controller.phase;
    final HostInstanceConflict? host = controller.runningHost;
    // 只在"本界面没有自己的宿主"时画这张卡：自己有被控在跑时状态卡已经说明了它，
    // 两张卡同时描述一个进程会让用户以为本机有两个。
    if (host == null ||
        (phase != ControlledPhase.idle && phase != ControlledPhase.failed)) {
      return const SizedBox.shrink();
    }
    final ThemeData theme = Theme.of(context);
    final bool adoptable = host.kind == HostConflictKind.adoptable;
    final bool orphan = host.kind == HostConflictKind.orphan;
    return AppCard(
      key: const Key('controlledRunningHostCard'),
      color: theme.colorScheme.secondaryContainer,
      borderColor: Colors.transparent,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
              Row(
                children: <Widget>[
                  Icon(Icons.dns, color: theme.colorScheme.onSecondaryContainer),
                  const SizedBox(width: 12),
                  Expanded(
                    child: Text(
                      '本机已有一个被控端在运行',
                      style: theme.textTheme.titleMedium
                          ?.copyWith(color: theme.colorScheme.onSecondaryContainer),
                    ),
                  ),
                ],
              ),
              const SizedBox(height: 8),
              Text(
                factsLine(host),
                key: const Key('controlledRunningHostFacts'),
                style: const TextStyle(fontFamily: 'monospace', fontSize: 13),
              ),
              const SizedBox(height: 6),
              Text(
                host.description,
                key: const Key('controlledRunningHostStatus'),
              ),
              const SizedBox(height: 6),
              Text(
                orphan
                    ? '它没有主人：启动它的那个程序已经退出，而它没有父进程绑定，不会自己收工。'
                    : adoptable
                        ? '它与当前设置一致：可以接管（不新起进程，直接把它交给这个界面）。'
                        : '它与当前设置不一致（或本机没设配对码），接管会显示一个错的配对码，所以只能停止它。',
                style: TextStyle(color: theme.colorScheme.onSurfaceVariant),
              ),
              const SizedBox(height: 12),
              Wrap(
                spacing: 12,
                runSpacing: 8,
                crossAxisAlignment: WrapCrossAlignment.center,
                children: <Widget>[
                  if (adoptable)
                    FilledButton.icon(
                      key: const Key('controlledAdoptRunningButton'),
                      icon: const Icon(Icons.link),
                      label: const Text('接管它'),
                      onPressed: controller.hasPairCode && !controller.inventoryBusy
                          ? () => unawaited(controller.adoptRunningHost())
                          : null,
                    ),
                  FilledButton.icon(
                    key: const Key('controlledStopRunningButton'),
                    style: FilledButton.styleFrom(
                      backgroundColor: theme.colorScheme.error,
                      foregroundColor: theme.colorScheme.onError,
                    ),
                    icon: const Icon(Icons.stop_circle),
                    label: const Text('停止它'),
                    onPressed: controller.inventoryBusy
                        ? null
                        : () => unawaited(controller.stopRunningHost()),
                  ),
                  TextButton.icon(
                    key: const Key('controlledRefreshRunningButton'),
                    icon: const Icon(Icons.refresh, size: 18),
                    label: const Text('重新检测'),
                    onPressed: controller.inventoryBusy
                        ? null
                        : () => unawaited(controller.refreshInventory()),
                  ),
            ],
          ),
        ],
      ),
    );
  }
}

/// 接管提示：只有「点了允许被控 + 本机已有外部宿主在服务」才会出现。
///
/// 两个动作的代价不对称（停掉别人的进程 vs 什么都不做），所以它不许点遮罩关闭，
/// 也把端口、PID、来源、已运行多久一次写全：用户要能认出自己停的是哪个进程。
class _TakeoverDialog extends StatefulWidget {
  const _TakeoverDialog({required this.controller});

  final ControlledSessionController controller;

  @override
  State<_TakeoverDialog> createState() => _TakeoverDialogState();
}

class _TakeoverDialogState extends State<_TakeoverDialog> {
  /// 打开那一刻的文案快照：prompt 一被清掉，控制器就说不出这句话了，
  /// 而对话框还要等一帧才关，不能在这一帧里变成空字符串。
  late final String _prompt = widget.controller.takeoverPromptText;
  late final String _plan = widget.controller.takeoverPlanText;

  @override
  void initState() {
    super.initState();
    widget.controller.addListener(_onChanged);
  }

  @override
  void dispose() {
    widget.controller.removeListener(_onChanged);
    super.dispose();
  }

  /// prompt 一清（接管 / 取消 / 断开）就关：关不关由控制器那一个事实决定，
  /// 对话框不去猜"刚才点的是哪颗按钮"。
  void _onChanged() {
    if (!mounted || widget.controller.takeoverPending) {
      return;
    }
    unawaited(Navigator.of(context).maybePop());
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return AlertDialog(
      key: const Key('controlledTakeoverDialog'),
      title: const Text('本机已有宿主在服务'),
      content: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text(_prompt, key: const Key('controlledTakeoverPrompt')),
          const SizedBox(height: 8),
          Text(
            _plan,
            key: const Key('controlledTakeoverPlan'),
            style: theme.textTheme.bodySmall,
          ),
        ],
      ),
      actions: <Widget>[
        TextButton(
          key: const Key('controlledTakeoverCancel'),
          onPressed: () => unawaited(widget.controller.cancelTakeover()),
          child: const Text('取消'),
        ),
        FilledButton(
          key: const Key('controlledTakeoverConfirm'),
          // 没设配对码就接管不了：接管＝按当前设置重起，没有码就没有能起的那一个。
          onPressed: widget.controller.hasPairCode
              ? () => unawaited(widget.controller.confirmTakeover())
              : null,
          child: const Text('接管'),
        ),
      ],
    );
  }
}

/// 被控进行中（在线 / 有会话）时那一格：说清"窗口关掉之后会怎样"，并给一个能当场停掉的动作。
///
/// 为什么单独一格而不是并进状态卡：用户点右上角 × 时，窗口消失得比任何说明都快，
/// 事后翻托盘菜单才发现自己还在被控。这一格和状态卡挨着出现、用托盘菜单同一套字，
/// 目的是让"关窗 ≠ 停止"在他按下 × 之前就已经读到过。
class _StillControlledNotice extends StatelessWidget {
  const _StillControlledNotice({required this.controller});

  final ControlledSessionController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final Color foreground = theme.colorScheme.onSurface;
    return AppCard(
      key: const Key('controlledStillControlledCard'),
      // 中性容器而不是红/黄：这不是故障，是一句必须被读到的说明；警示留给状态卡。
      color: theme.colorScheme.surfaceContainerHighest,
      borderColor: Colors.transparent,
      child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Row(
              children: <Widget>[
                Icon(Icons.info_outline, size: 20, color: foreground),
                const SizedBox(width: 8),
                Expanded(
                  child: Text(
                    controlledStateLine(controller.phase),
                    key: const Key('controlledStillControlledState'),
                    style: theme.textTheme.titleMedium?.copyWith(
                      color: foreground,
                    ),
                  ),
                ),
              ],
            ),
            const SizedBox(height: 8),
            Text(
              kControlledCloseKeepsRunningNotice,
              key: const Key('controlledStillControlledNotice'),
              style: theme.textTheme.bodyMedium?.copyWith(color: foreground),
            ),
            const SizedBox(height: 12),
            OutlinedButton.icon(
              key: const Key('controlledStillControlledStop'),
              icon: const Icon(Icons.stop_circle_outlined),
              label: const Text(kControlledStopLabel),
            onPressed: () => unawaited(controller.deny()),
          ),
        ],
      ),
    );
  }
}

/// 状态卡：只回答"为什么 + 下一步"。状态词在页头徽标上（`controlledPhaseLabel`）。
class _StatusCard extends StatelessWidget {
  const _StatusCard({required this.controller});

  final ControlledSessionController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ControlledPhase phase = controller.phase;
    final _StatusStyle style = _styleFor(theme, controller);
    return AppCard(
      key: const Key('controlledStatusCard'),
      color: style.background,
      borderColor: Colors.transparent,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Row(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: <Widget>[
              Icon(style.icon, color: style.foreground, size: 22),
              const SizedBox(width: 12),
              Expanded(
                child: Text(
                  style.detail,
                  style: uiText(size: kFontSizeBody, color: style.foreground, height: 1.5),
                ),
              ),
            ],
          ),
          if (controller.failureMessage != null) ...<Widget>[
            const SizedBox(height: 8),
            SelectableText(
              controller.failureMessage!,
              key: const Key('controlledFailure'),
              style: uiText(size: 12, color: theme.colorScheme.error),
            ),
          ],
          if (controller.hostNotices.isNotEmpty) ...<Widget>[
            const SizedBox(height: 8),
            Row(
              children: <Widget>[
                Expanded(
                  child: Text(
                    controller.hostNotices
                        .map((HostInstanceConflict conflict) => conflict.description)
                        .join('；'),
                    key: const Key('controlledHostNotice'),
                    style: uiText(size: 12, color: theme.colorScheme.onSurfaceVariant),
                  ),
                ),
                TextButton(
                  key: const Key('controlledStopTestButton'),
                  onPressed: () => unawaited(controller.stopTestHosts()),
                  child: const Text('停止测试进程'),
                ),
              ],
            ),
          ],
          const SizedBox(height: 14),
          _buildAction(context, phase),
          if (!controller.hasPairCode &&
              (phase == ControlledPhase.idle || phase == ControlledPhase.failed)) ...<Widget>[
            const SizedBox(height: 8),
            Text(
              '需要先在「设置」里设定 6 位配对码——它是唯一的进门凭证。',
              key: const Key('controlledPairCodeRequired'),
              style: uiText(size: 12, color: theme.colorScheme.error),
            ),
          ],
        ],
      ),
    );
  }

  Widget _buildAction(BuildContext context, ControlledPhase phase) {
    switch (phase) {
      case ControlledPhase.idle:
      case ControlledPhase.failed:
        return FilledButton.icon(
          key: const Key('controlledAllowButton'),
          icon: const Icon(Icons.screen_share, size: 18),
          // 显式入口：点它之前本机不接受任何远程控制。
          label: const Text('允许被控（开始等待连接）'),
          // 没设配对码就点不下去：码是唯一凭证，点下去只会拿回一个服务端错误。
          onPressed: controller.hasPairCode ? () => unawaited(controller.allow()) : null,
        );
      case ControlledPhase.starting:
        return const Row(
          children: <Widget>[
            SizedBox(
              width: 18,
              height: 18,
              child: CircularProgressIndicator(strokeWidth: 2),
            ),
            SizedBox(width: 12),
            Text('正在启动被控能力…'),
          ],
        );
      case ControlledPhase.waiting:
      case ControlledPhase.controlling:
        return FilledButton.icon(
          key: const Key('controlledStopButton'),
          style: FilledButton.styleFrom(
            backgroundColor: Theme.of(context).colorScheme.error,
            foregroundColor: Theme.of(context).colorScheme.onError,
          ),
          icon: const Icon(Icons.stop_circle, size: 18),
          // 名字与托盘菜单的 deny 项同一份：那里一个「断开被控」覆盖两个阶段，
          // 这里再分「立即断开 / 一键断开」，用户只能猜哪个才真的停了服务。
          label: const Text(kControlledStopLabel),
          onPressed: () => unawaited(controller.deny()),
        );
      case ControlledPhase.stopping:
        return const Row(
          children: <Widget>[
            SizedBox(
              width: 18,
              height: 18,
              child: CircularProgressIndicator(strokeWidth: 2),
            ),
            SizedBox(width: 12),
            Text('正在断开…'),
          ],
        );
      case ControlledPhase.conflict:
        return Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text(
              controller.conflicts
                  .map((HostInstanceConflict conflict) => conflict.description)
                  .join('\n'),
              key: const Key('controlledConflictDetail'),
            ),
            const SizedBox(height: 12),
            Wrap(
              spacing: 12,
              runSpacing: 8,
              children: <Widget>[
                FilledButton.icon(
                  key: const Key('controlledResolveButton'),
                  icon: const Icon(Icons.restart_alt, size: 18),
                  label: const Text('停止并重新启动被控端'),
                  onPressed: () => unawaited(controller.resolveConflict()),
                ),
                TextButton(
                  key: const Key('controlledCancelConflict'),
                  onPressed: () => unawaited(controller.deny()),
                  child: const Text('取消'),
                ),
              ],
            ),
          ],
        );
    }
  }
}

class _StatusStyle {
  const _StatusStyle({
    required this.title,
    required this.detail,
    required this.icon,
    required this.background,
    required this.foreground,
  });

  final String title;
  final String detail;
  final IconData icon;
  final Color background;
  final Color foreground;
}

_StatusStyle _styleFor(ThemeData theme, ControlledSessionController controller) {
  final ControlledPhase phase = controller.phase;
  switch (phase) {
    case ControlledPhase.idle:
      // 本机有另一个宿主在服务而本 App 没被授权：这时写「未启动 / 本机不监听任何端口」
      // 就是在说假话（2026-12-11 现场：手机连得上，界面写着未启动）。
      final HostServingStatus serving = controller.serving;
      if (serving.source == HostServingSource.external) {
        return _StatusStyle(
          title: '在服务（外部）',
          detail: '本机有另一个宿主在服务（${serving.factsLine()}）。'
              '它不是本 App 起的，App 也没有授权被控；点下面的「允许被控」由你决定要不要接管它。',
          icon: Icons.dns,
          background: theme.colorScheme.tertiaryContainer,
          foreground: theme.colorScheme.onTertiaryContainer,
        );
      }
      return _StatusStyle(
        title: '未启动',
        detail: '本机不监听任何端口，也不接受远程控制。',
        icon: Icons.shield_outlined,
        background: theme.cardColor,
        foreground: theme.colorScheme.onSurface,
      );
    case ControlledPhase.starting:
      // 「注册中」原来会一直挂着：端口绑不上时宿主不退出、只退避重试，用户看到的是
      // "点了允许被控，一直转圈"。先把真正的原因说出来。
      final ListenPortFailure? failure = controller.listenPortFailure;
      if (failure != null) {
        return _StatusStyle(
          title: '被控端口被占用',
          detail: '${listenPortFailureText(failure.port, failure.reason)}。$kListenPortFailureHint',
          icon: Icons.error_outline,
          background: theme.colorScheme.errorContainer,
          foreground: theme.colorScheme.onErrorContainer,
        );
      }
      return _StatusStyle(
        title: '注册中',
        detail: '宿主进程正在启动；在这一步之前没有任何端口被打开。',
        icon: Icons.hourglass_top,
        background: theme.cardColor,
        foreground: theme.colorScheme.onSurface,
      );
    case ControlledPhase.waiting:
      // 走主题的 container 角色：写死的浅绿字在浅色主题下等于看不见。
      return _StatusStyle(
        title: '在线',
        // 端口 / 配对码 / 来源 / 启动时间放在同一行：对面要的三样东西与"这是谁的宿主"
        // 是同一个问题的两面（本 App 起的，还是接管来的）。
        detail: controller.serving.isServing
            ? '${controller.isAdopted ? '正在使用已运行的被控端' : '已授权'}：'
                '${controller.serving.factsLine()}。'
                '${controller.isAdopted ? '不再另起一个进程；' : ''}'
                '还没有主控端接入。不需要了就「$kControlledStopLabel」。'
            : '已授权：端口已打开，还没有主控端接入。不需要了就「$kControlledStopLabel」。',
        icon: Icons.wifi_tethering,
        background: theme.colorScheme.secondaryContainer,
        foreground: theme.colorScheme.onSecondaryContainer,
      );
    case ControlledPhase.controlling:
      return _StatusStyle(
        title: '有会话',
        detail: '主控端已经接入并可以操作本机的鼠标与键盘。',
        icon: Icons.warning_amber_rounded,
        background: theme.colorScheme.errorContainer,
        foreground: theme.colorScheme.onErrorContainer,
      );
    case ControlledPhase.stopping:
      return _StatusStyle(
        title: '正在断开',
        detail: '宿主进程正在退出；退出完成才算回到未被控。',
        icon: Icons.stop_circle_outlined,
        background: theme.cardColor,
        foreground: theme.colorScheme.onSurface,
      );
    case ControlledPhase.conflict:
      // 不是红字：这是一件**有出路**的事。红字留给"自动处理也失败了"。
      return _StatusStyle(
        title: '被控端被占用',
        detail: '本机已有一个被控端在运行，且不能直接接管。'
            '点下面的按钮停掉它并重新启动——不需要打开任务管理器。',
        icon: Icons.sync_problem,
        background: theme.colorScheme.tertiaryContainer,
        foreground: theme.colorScheme.onTertiaryContainer,
      );
    case ControlledPhase.failed:
      return _StatusStyle(
        title: '被控未启动',
        detail: '本机仍不接受远程控制。',
        icon: Icons.error_outline,
        background: theme.cardColor,
        foreground: theme.colorScheme.error,
      );
  }
}

/// 会话中随时可见的被控指示条：在任何页面顶部常驻，断开即消失。
///
/// 为什么放在 `MaterialApp.builder` 里而不是某个页面：被控与页面路由无关，
/// 「看不见自己正在被操作」是最危险的状态，不能因为用户在别的页面就消失。
class ControlledIndicator extends StatelessWidget {
  const ControlledIndicator({
    super.key,
    required this.controller,
    required this.child,
  });

  final ControlledSessionController controller;
  final Widget child;

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: controller,
      builder: (BuildContext context, Widget? _) {
        final ControlledPhase phase = controller.phase;
        final bool waiting = phase == ControlledPhase.waiting;
        final bool controlling = phase == ControlledPhase.controlling;
        return Column(
          children: <Widget>[
            if (waiting || controlling)
              Material(
                // 两条常驻条用主题里的**文字级**危险/警告色：白字要过 AA，
                // 而 ycdesk 的 #E17055/#FDCB6E 上白字只有 3 左右（见 desktop_theme.dart）。
                color: controlling ? kDangerText : kWarningText,
                child: SizedBox(
                  width: double.infinity,
                  child: Padding(
                    padding: const EdgeInsets.symmetric(
                      horizontal: 12,
                      vertical: 6,
                    ),
                    child: Row(
                      children: <Widget>[
                        Icon(
                          controlling
                              ? Icons.warning_amber_rounded
                              : Icons.wifi_tethering,
                          size: 16,
                          color: Colors.white,
                        ),
                        const SizedBox(width: 8),
                        Expanded(
                          child: Text(
                            controlling
                                ? '本机正在被远程控制 · 已注入 ${controller.appliedInputs} 条输入 · '
                                    '${_elapsedText(controller)}'
                                : '本机已允许被控，等待控制端接入',
                            key:
                                controller.isBeingControlled
                                    ? const Key(
                                      'controlledIndicatorControlling',
                                    )
                                    : const Key('controlledIndicatorWaiting'),
                            style: const TextStyle(
                              color: Colors.white,
                              fontSize: 12,
                            ),
                            overflow: TextOverflow.ellipsis,
                          ),
                        ),
                        TextButton(
                          key: const Key('controlledIndicatorStop'),
                          onPressed: () => unawaited(controller.deny()),
                          child: const Text(
                            kControlledStopLabel,
                            style: TextStyle(color: Colors.white),
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
              ),
            Expanded(child: child),
          ],
        );
      },
    );
  }
}

String _elapsedText(ControlledSessionController controller) {
  final DateTime? since = controller.controllingSince;
  if (since == null) {
    return '';
  }
  final Duration elapsed = DateTime.now().difference(since);
  final String minutes = elapsed.inMinutes.toString().padLeft(2, '0');
  final String seconds = (elapsed.inSeconds % 60).toString().padLeft(2, '0');
  return '已持续 $minutes:$seconds';
}
