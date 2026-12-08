// 被控端页面：本机用户的唯一授权入口，以及「现在是否在被控」的常驻面板。
//
// 这里只做三件事：显式发起、把对方需要的三样东西（端口 / 配对码 / 会话 pin）摆出来、
// 一键断开。不做设置、不做白名单、不做常驻开关 —— 默认关闭才是安全默认。

import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../connect/link_mode.dart';
import '../connect/signaling_servers_controller.dart';
import '../connect/signaling_servers_ui.dart';
import '../settings/desktop_settings.dart';
import '../settings/identity_probe.dart';
import '../settings/media_permission_title.dart';
import '../settings/signaling_file.dart';
import '../settings/signaling_probe.dart';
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
    this.identityProbe,
    this.lanAddressProbe,
    this.settingsStore,
    this.onSettingsChanged,
    this.signalingServers,
  });

  final ControlledSessionController controller;

  /// 嵌在应用壳里：不画自己的 Scaffold/AppBar（壳负责导航与状态条）。
  final bool embedded;

  /// 设备身份探针：被控端要把"对方凭什么相信这台机器"摆出来（指纹），
  /// null = 不显示这一格（widget 测试）。
  final IdentityProbe? identityProbe;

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

  IdentitySnapshot? _identity;
  bool _identityBusy = false;
  bool _probeBusy = false;
  SignalingProbeResult? _probeResult;

  /// 信令服务器列表默认展开：它决定"远端能不能找到我"，是首屏要看到的事实。
  /// 收起时只在标题行显示当前选中的那一台，页面不至于被十几行服务器撑长。
  bool _serversExpanded = true;

  /// 被控页当前显示哪一组设置。**只是视图状态**：桌面宿主同时监听本机端口并（可选）
  /// 注册信令，两条路同时成立；分段控件回答的是「先看哪一组」，不是「选哪一条」。
  LinkMode _mode = LinkMode.direct;

  /// 媒体授权刚改过、而正在跑的宿主还是按旧授权起的。
  ///
  /// 不直接说「已生效」：宿主的放行参数只在进程启动时读一次，改设置不会搬动一个跑着的
  /// 进程。这里记一笔，等真正的下一次启动（分段重启 / 重新允许）再清掉。
  bool _mediaRestartPending = false;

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

  @override
  void initState() {
    super.initState();
    _loadIdentity();
    unawaited(_loadLanAddresses());
    // 一进来就盘点一次：本机可能已经有一个宿主在跑（上一次留下的孤儿、或用户手工起的）。
    // 不盘的话界面显示"未启动"，而那个进程正占着生产锁 —— 用户既看不见也停不掉。
    unawaited(controller.refreshInventory());
    controller.addListener(_onControllerChanged);
  }

  /// 只要宿主开始新的一次启动，它就已经按最新设置取了参数：「重启才生效」那句提示该撤了。
  ///
  /// 监听来清，而不是在按钮回调里清：用户也可能先「断开被控」再「允许被控」，
  /// 那条路上没有经过这个页面的任何按钮。
  void _onControllerChanged() {
    if (!_mediaRestartPending || !mounted) {
      return;
    }
    final ControlledPhase phase = controller.phase;
    if (phase == ControlledPhase.starting ||
        phase == ControlledPhase.idle ||
        phase == ControlledPhase.failed ||
        phase == ControlledPhase.conflict) {
      setState(() => _mediaRestartPending = false);
    }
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
  }

  @override
  void dispose() {
    controller.removeListener(_onControllerChanged);
    _listenPort.dispose();
    _listenPortFocus.dispose();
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

  Future<void> _loadIdentity() async {
    final IdentityProbe? probe = widget.identityProbe;
    if (probe == null || _identityBusy) {
      return;
    }
    setState(() => _identityBusy = true);
    IdentitySnapshot snapshot;
    try {
      snapshot = await probe.read();
    } on IdentityProbeException catch (error) {
      snapshot = IdentitySnapshot(error: error.message);
    }
    if (!mounted) {
      return;
    }
    setState(() {
      _identity = snapshot;
      _identityBusy = false;
    });
  }

  @override
  Widget build(BuildContext context) {
    final Widget body = ListenableBuilder(
      listenable: controller,
      builder: (BuildContext context, Widget? _) {
        return SingleChildScrollView(
          padding: const EdgeInsets.all(24),
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 760),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: <Widget>[
                  _StatusCard(controller: controller),
                  const SizedBox(height: 12),
                  _buildRoleCard(context),
                  if (controller.phase == ControlledPhase.waiting ||
                      controller.phase == ControlledPhase.controlling) ...<Widget>[
                    const SizedBox(height: 12),
                    _StillControlledNotice(controller: controller),
                  ],
                  // 先报"本机已有一个被控端在跑"（要用户动手的事），再谈端口与信令。
                  _RunningHostCard(controller: controller),
                  const SizedBox(height: 12),
                  // 媒体授权是会话级同意，与走直连还是经信令服务器无关：放在分段之外，
                  // 两种模式下都停在同一位置（NYCD-174）。放在这两张会话卡之后，
                  // 是为了不把「断开被控」这个紧急动作挤出最小窗口的首屏。
                  _buildMediaCard(context),
                  const SizedBox(height: 12),
                  // 信令服务器列表在**分段之外**：宿主一边听本机端口、一边注册信令，
                  // 两条路同时成立（NYCD-174 的版面口径）。放进分段里会让用户以为
                  // "只有选了信令那一组，服务器才会生效"。
                  if (widget.signalingServers != null) ...<Widget>[
                    _buildSignalingServersCard(context),
                    const SizedBox(height: 12),
                  ],
                  _buildModeSelector(context),
                  const SizedBox(height: 12),
                  // 只摆当前那一组：直连的端口输入与信令的状态不再并排堆着。
                  if (_mode == LinkMode.direct)
                    _buildDirectCard(context)
                  else
                    _buildSignalingCard(context),
                  const SizedBox(height: 16),
                  _buildSessionCard(context),
                  if (widget.identityProbe != null) ...<Widget>[
                    const SizedBox(height: 16),
                    _buildIdentityCard(context),
                  ],
                  const SizedBox(height: 16),
                  _buildLogCard(context),
                  const SizedBox(height: 16),
                  _buildSemantics(context),
                ],
              ),
            ),
          ),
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

  /// 本机角色与两条连接方式（docs/ui-ia.md §2/§4）。
  ///
  /// 这一格是**事实摘要**，与下面的分段控件分工不同：桌面宿主同时监听本机端口并（可选）
  /// 注册到信令，两条路是同时成立的 —— 摘要必须一直写清这两件事，不能让分段控件
  /// 暗示「二选一」。分段只决定下面显示哪一组的字段。
  Widget _buildRoleCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final int? port = controller.port;
    final String direct = port == null
        ? '尚未监听：点下面的按钮开始，端口出来后主控端才能连'
        : '正在监听本机端口 $port（对方怎么连见下方「把这个告诉控制端」）';
    // 信令只写一个状态：不再把「地址兜底」与「状态词」各拼一段（那会拼出「(未配置)（已注册）」）。
    final String signalingText = controlledSignalingLine(
      address: controller.signalingAddress,
      state: controller.signalingLinkState,
      attempt: controller.signalingAttempt,
      retryRemaining: controller.signalingRetryRemaining,
      reason: controller.signalingLinkReason,
    );
    return Card(
      key: const Key('controlledRoleCard'),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 20, vertical: 14),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Row(
              children: <Widget>[
                Text(LinkRole.controlled.label, style: theme.textTheme.titleMedium),
                const SizedBox(width: 8),
                Text(LinkRole.controlled.tagline, style: theme.textTheme.bodySmall),
              ],
            ),
            const SizedBox(height: 8),
            _valueRow(context, LinkMode.direct.label, direct, const Key('controlledRoleDirect'),
                copyable: false),
            const SizedBox(height: 4),
            _valueRow(context, LinkMode.signaling.label, signalingText,
                const Key('controlledRoleSignaling'),
                copyable: false),
            const SizedBox(height: 8),
            Row(
              crossAxisAlignment: CrossAxisAlignment.center,
              children: <Widget>[
                Flexible(
                  child: Text(
                    '两条路同时成立，下面的分段只切换看哪一组设置（不是二选一）。',
                    key: const Key('controlledBothRoutesNote'),
                    style: theme.textTheme.bodySmall,
                  ),
                ),
                // 「宿主一边听端口、一边注册信令」这句是设计理由：两行摘要已经把事实写出来了。
                InfoTip(
                  key: const Key('controlledBothRoutesTip'),
                  message: '宿主一边监听本机端口，一边（可选）注册到信令服务器，两者同时生效；'
                      '分段里没显示的那一组也仍然在工作。',
                ),
              ],
            ),
          ],
        ),
      ),
    );
  }

  /// 「直连 / 信令服务器」分段：与主控页同一种交互（切换只换字段，不换事实）。
  ///
  /// 键放在每段文字上而不是控件上：测试与无障碍都要能指着具体那一段说话。
  Widget _buildModeSelector(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: <Widget>[
        SegmentedButton<LinkMode>(
          key: const Key('controlledModeSelector'),
          segments: <ButtonSegment<LinkMode>>[
            ButtonSegment<LinkMode>(
              value: LinkMode.direct,
              label: Text(LinkMode.direct.label, key: const Key('controlledModeDirect')),
              icon: const Icon(Icons.lan_outlined, size: 18),
            ),
            ButtonSegment<LinkMode>(
              value: LinkMode.signaling,
              label: Text(LinkMode.signaling.label, key: const Key('controlledModeSignaling')),
              icon: const Icon(Icons.cloud_outlined, size: 18),
            ),
          ],
          selected: <LinkMode>{_mode},
          showSelectedIcon: false,
          onSelectionChanged: (Set<LinkMode> selection) {
            setState(() => _mode = selection.first);
          },
        ),
        const SizedBox(height: 6),
        Text(
          _mode.tagline,
          key: const Key('controlledModeTagline'),
          style: theme.textTheme.bodySmall,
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
    final String? pairCode = _currentPairCode;
    return Card(
      key: const Key('controlledDirectCard'),
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              children: <Widget>[
                Icon(Icons.lan_outlined, size: 20, color: theme.colorScheme.primary),
                const SizedBox(width: 10),
                Text(LinkMode.direct.label, style: theme.textTheme.titleMedium),
                const SizedBox(width: 8),
                Expanded(
                  child: Text(
                    LinkMode.direct.tagline,
                    style: theme.textTheme.bodySmall,
                  ),
                ),
              ],
            ),
            const SizedBox(height: 12),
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
                      border: OutlineInputBorder(),
                      isDense: true,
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
              const SizedBox(height: 4),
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
            const SizedBox(height: 16),
            Row(
              children: <Widget>[
                Text('把这个告诉控制端', style: theme.textTheme.titleSmall),
                // 「粘一行就能连」原来是标题下一段两行的说明；按钮本身就写着「复制整行」，
                // 那句话只解释它为什么能省事，收进问号。
                const InfoTip(
                  key: Key('controlledTellHostTip'),
                  message: '主控端在「连接与配对」里粘一行就能连：配对码@地址:端口。'
                      '分项填也可以——地址、端口、配对码各填一格。',
                ),
              ],
            ),
            const SizedBox(height: 12),
            _buildAddressBlock(context),
            const SizedBox(height: 8),
            _valueRow(
              context,
              '配对码',
              (pairCode == null || pairCode.trim().isEmpty) ? '（未设置）' : pairCode,
              const Key('controlledPairCode'),
              mono: true,
            ),
            const SizedBox(height: 6),
            _buildPublicNote(context),
          ],
        ),
      ),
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

  /// 信令服务器列表（分段之外）：选中一台 = 注册到它，没有"是否挂信令"的开关。
  ///
  /// 为什么单独一张卡：它是**持续存在的事实**（我这台机器注册到哪台服务器），与
  /// "这次会话走直连还是经服务器"不是一回事。用户在两种分段下都该看得到它。
  Widget _buildSignalingServersCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final SignalingServersController servers = widget.signalingServers!;
    // 收起时把"当前是哪台、一共几台"压成标题行，展开时标题只说这一格是什么。
    final String title = _serversExpanded
        ? '信令服务器'
        : '信令服务器 · ${servers.selectedEntry?.title ?? '未选择'}（列表里 ${servers.list.length} 台）';
    return Card(
      key: const Key('controlledSignalingServersCard'),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 20, vertical: 14),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              children: <Widget>[
                Icon(Icons.cloud_outlined, size: 20, color: theme.colorScheme.primary),
                const SizedBox(width: 10),
                Expanded(
                  child: Text(
                    title,
                    key: const Key('controlledSignalingServersTitle'),
                    style: theme.textTheme.titleMedium,
                  ),
                ),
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
            if (_serversExpanded) ...<Widget>[
              const SizedBox(height: 6),
              Text(
                '没选中任何一台时只有直连可用。',
                key: const Key('controlledSignalingServersHint'),
                style: theme.textTheme.bodySmall,
              ),
              const SizedBox(height: 8),
              SignalingServerListCard(
                controller: servers,
                keyPrefix: 'controlled',
              ),
            ],
          ],
        ),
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
    return Card(
      key: const Key('controlledSignalingCard'),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 20, vertical: 14),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              children: <Widget>[
                Text(LinkMode.signaling.label, style: theme.textTheme.titleMedium),
                const SizedBox(width: 8),
                Expanded(
                  child: Text(
                    LinkMode.signaling.tagline,
                    style: theme.textTheme.bodySmall,
                  ),
                ),
              ],
            ),
            const SizedBox(height: 6),
            Row(
              children: <Widget>[
                Icon(
                  _signalingIcon,
                  size: 20,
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
                padding: const EdgeInsets.only(left: 30, top: 4),
                child: Text(
                  '画质：${controller.qualitySummary}（改设置后需重启被控端生效）',
                  key: const Key('controlledQuality'),
                  style: theme.textTheme.bodySmall,
                ),
              ),
            if (_probeResult != null)
              Padding(
                padding: const EdgeInsets.only(left: 30, top: 6),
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
            const SizedBox(height: 4),
            _valueRow(
              context,
              '配对码',
              _currentPairCode == null ? '（未设置）' : _currentPairCode!,
              const Key('controlledSignalingPairCode'),
              mono: true,
            ),
          ],
        ),
      ),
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

  Widget _buildSessionCard(BuildContext context) {
    final ControlledPhase phase = controller.phase;
    if (phase != ControlledPhase.waiting &&
        phase != ControlledPhase.controlling) {
      return const SizedBox.shrink();
    }
    return Card(
      key: const Key('controlledConnectionCard'),
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text('本次会话', style: Theme.of(context).textTheme.titleMedium),
            const SizedBox(height: 4),
            Text(
              controller.sessionPin == null
                  ? '配对码与地址在「直连」那一格，改端口也在那里。'
                  : '本机身份指纹（前 8 组）：${fingerprintGroups(controller.sessionPin!)}'
                    '${controller.sessionIdentityFirstCreated ? '；本次首次生成，主控端需重新确认一次' : ''}'
                    '；重启后不变，主控端据此识别本机。',
              style: Theme.of(context).textTheme.bodySmall,
            ),
            const SizedBox(height: 8),
            _valueRow(
              context,
              '会话 pin',
              controller.sessionPin ?? '（等待证书就绪）',
              const Key('controlledPin'),
            ),
            const SizedBox(height: 16),
            Text('连接详情', style: Theme.of(context).textTheme.titleSmall),
            const SizedBox(height: 4),
            Wrap(
              spacing: 20,
              runSpacing: 6,
              children: <Widget>[
                Text(
                  '对端：${controller.peerName ?? (controller.isBeingControlled ? '已连接（未自报名称）' : '尚未接入')}',
                  key: const Key('controlledPeer'),
                  style: Theme.of(context).textTheme.bodySmall,
                ),
                Text(
                  '持续：${_elapsedText(controller)}',
                  key: const Key('controlledElapsed'),
                  style: Theme.of(context).textTheme.bodySmall,
                ),
                Text(
                  '已注入：${controller.appliedInputs} 条',
                  key: const Key('controlledApplied'),
                  style: Theme.of(context).textTheme.bodySmall,
                ),
                Text(
                  controller.framesPerSecond == null
                      ? '帧率：—'
                      : '帧率：${controller.framesPerSecond!.toStringAsFixed(1)} fps',
                  key: const Key('controlledFps'),
                  style: Theme.of(context).textTheme.bodySmall,
                ),
                Text(
                  controller.kilobitsPerSecond == null
                      ? '码率：—'
                      : '码率：${controller.kilobitsPerSecond!.toStringAsFixed(0)} kbps',
                  key: const Key('controlledBitrate'),
                  style: Theme.of(context).textTheme.bodySmall,
                ),
              ],
            ),
            if (controller.restartCount > 0) ...<Widget>[
              const SizedBox(height: 8),
              Text(
                '宿主异常退出后已自动重启 ${controller.restartCount} 次（配对码不变）',
                key: const Key('controlledRestarts'),
                style: Theme.of(context).textTheme.bodySmall,
              ),
            ],
          ],
        ),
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

  /// 媒体授权：位于分段控件之外，直连与信令两种模式下都停在同一位置（NYCD-174）。
  ///
  /// 为什么不能放进某一组：「允许主控端用我的摄像头/麦克风」是**会话级**同意，
  /// 主控端走直连还是经信令服务器连进来都用同一份授权。放进「直连」组会让用户
  /// 以为走信令不受它约束，在信令组里也找不到开关。
  ///
  /// 这两行与设置页「高级」里那两行是**同一个字段、同一份文案**（`kAllowRemote*`），
  /// 默认关；改动立刻写盘，但要重启被控才交给宿主 —— 沿用 NYCD-169 的重启机制。
  Widget _buildMediaCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final SettingsStore? store = widget.settingsStore;
    final ControlledSettings controlled =
        store?.current?.controlled ?? const ControlledSettings();
    final String notice =
        '媒体授权已保存：它在下一次「允许被控」时交给宿主。正在运行的宿主仍按启动时的授权执行，'
        '点「$kRestartNowLabel」让它现在生效。';
    return Card(
      key: const Key('controlledMediaCard'),
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              children: <Widget>[
                Text('媒体授权', style: theme.textTheme.titleSmall),
                // 作用域（两段都受约束）留在脸上；「为什么这张卡不在分段里」是解释，进问号。
                const InfoTip(
                  key: Key('controlledMediaScopeTip'),
                  message: '这两个开关是会话级同意，不是某一次连接：所以它们放在「直连 / '
                      '信令服务器」分段之外，换一种连接方式也不会重置。',
                ),
              ],
            ),
            const SizedBox(height: 4),
            Text(
              '与连接方式无关：直连或经服务器连进来的主控端都受这两个开关约束。',
              key: const Key('controlledMediaScopeNote'),
              style: theme.textTheme.bodySmall,
            ),
            SwitchListTile(
              key: const Key('controlledAllowCameraSwitch'),
              contentPadding: EdgeInsets.zero,
              title: MediaPermissionTitle(
                title: kAllowRemoteCameraTitle,
                help: kAllowRemoteCameraHelp,
                tipKey: const Key('controlledAllowCameraTip'),
              ),
              subtitle: const Text(kAllowRemoteCameraSubtitle),
              value: controlled.allowRemoteCamera,
              // 没有设置存储（widget 测试 / 嵌入方没注入）时不给一个按下去没处存的开关。
              onChanged: store == null
                  ? null
                  : (bool value) => unawaited(_applyMediaPermission(allowCamera: value)),
            ),
            SwitchListTile(
              key: const Key('controlledAllowAudioSwitch'),
              contentPadding: EdgeInsets.zero,
              title: MediaPermissionTitle(
                title: kAllowRemoteAudioTitle,
                help: kAllowRemoteAudioHelp,
                tipKey: const Key('controlledAllowAudioTip'),
              ),
              subtitle: const Text(kAllowRemoteAudioSubtitle),
              value: controlled.allowRemoteAudio,
              onChanged: store == null
                  ? null
                  : (bool value) => unawaited(_applyMediaPermission(allowAudio: value)),
            ),
            if (_mediaRestartPending && controller.isListening) ...<Widget>[
              Text(
                notice,
                key: const Key('controlledMediaRestartNotice'),
                style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
              ),
              const SizedBox(height: 4),
              Align(
                alignment: Alignment.centerLeft,
                child: FilledButton.tonalIcon(
                  key: const Key('controlledMediaRestartButton'),
                  icon: const Icon(Icons.restart_alt, size: 18),
                  label: const Text(kRestartNowLabel),
                  onPressed: controller.inventoryBusy
                      ? null
                      : () => unawaited(controller.restartHost()),
                ),
              ),
            ],
          ],
        ),
      ),
    );
  }

  /// 媒体授权写盘：与端口输入同一条路（同一个 [SettingsStore]、同一个回调）。
  Future<void> _applyMediaPermission({bool? allowCamera, bool? allowAudio}) async {
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return;
    }
    final DesktopSettings base = store.current ?? const DesktopSettings();
    final DesktopSettings updated = base.copyWith(
      controlled: base.controlled.copyWith(
        allowRemoteCamera: allowCamera,
        allowRemoteAudio: allowAudio,
      ),
    );
    try {
      await store.save(updated);
    } on Object catch (error) {
      if (mounted) {
        ScaffoldMessenger.of(
          context,
        ).showSnackBar(SnackBar(content: Text('媒体授权没能保存：$error')));
      }
      return;
    }
    if (!mounted) {
      return;
    }
    // 只要有宿主在跑，它就是按旧参数起的；没在跑则下一次「允许被控」自然带新值。
    setState(() => _mediaRestartPending = controller.isListening);
    widget.onSettingsChanged?.call(updated);
  }

  /// 身份卡片：对方凭什么相信"这台机器就是上次那台"。
  ///
  /// 为什么必须显示：被控端最容易出的误解是"我允许了，所以对面一定是我以为的人"。
  /// 指纹是用户唯一能自己核对的东西（对方念出来、你对着看），会话 pin 只是本次会话的。
  Widget _buildIdentityCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final IdentitySnapshot? identity = _identity;
    return Card(
      key: const Key('controlledIdentityCard'),
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Row(
              children: <Widget>[
                Text('设备身份', style: theme.textTheme.titleMedium),
                const Spacer(),
                IconButton(
                  key: const Key('controlledIdentityRefresh'),
                  tooltip: '重新读取身份',
                  onPressed: _identityBusy ? null : () => _loadIdentity(),
                  icon: const Icon(Icons.refresh, size: 18),
                ),
              ],
            ),
            const SizedBox(height: 4),
            if (identity == null)
              Text(
                _identityBusy ? '读取中…' : '还没有读到身份',
                key: const Key('controlledIdentityPending'),
                style: theme.textTheme.bodySmall,
              )
            else if (!identity.ready)
              Text(
                '身份不可用：${identity.error ?? '未知原因'}',
                key: const Key('controlledIdentityError'),
                style: theme.textTheme.bodySmall?.copyWith(
                  color: theme.colorScheme.error,
                ),
              )
            else ...<Widget>[
              _valueRow(
                context,
                '指纹',
                identity.shortFingerprint ?? '',
                const Key('controlledIdentityFingerprint'),
                mono: true,
              ),
              const SizedBox(height: 8),
              _valueRow(
                context,
                '设备 ID',
                identity.deviceId ?? '',
                const Key('controlledIdentityDeviceId'),
              ),
              if (identity.containerName != null)
                Padding(
                  padding: const EdgeInsets.only(top: 8),
                  child: Text(
                    '密钥容器：${identity.containerName}',
                    key: const Key('controlledIdentityContainer'),
                    style: theme.textTheme.bodySmall,
                  ),
                ),
            ],
          ],
        ),
      ),
    );
  }

  /// 宿主日志区：这一台宿主进程说的话。
  ///
  /// 为什么按行原样显示而不是"整理成错误列表"：被控失败的原因几乎总是宿主的某一行
  /// （证书/端口/捕获档位），整理过程只会把关键行丢掉；用户把这段贴给运维时也要原文。
  Widget _buildLogCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final List<String> lines = controller.hostLog;
    return Card(
      key: const Key('controlledLogCard'),
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Row(
              children: <Widget>[
                Text('宿主日志', style: theme.textTheme.titleMedium),
                const SizedBox(width: 8),
                Text('最近 ${lines.length} 行', style: theme.textTheme.bodySmall),
                const Spacer(),
                IconButton(
                  key: const Key('controlledLogOpen'),
                  tooltip:
                      controller.hostLogPath == null
                          ? '还没有日志文件（先点「允许被控」起一次宿主）'
                          : '打开日志文件',
                  onPressed:
                      controller.hostLogPath == null
                          ? null
                          : () => unawaited(_openHostLog()),
                  icon: const Icon(Icons.folder_open, size: 18),
                ),
                IconButton(
                  key: const Key('controlledLogCopy'),
                  tooltip: '复制日志',
                  onPressed:
                      lines.isEmpty
                          ? null
                          : () => Clipboard.setData(
                            ClipboardData(text: lines.join('\n')),
                          ),
                  icon: const Icon(Icons.copy, size: 18),
                ),
              ],
            ),
            const SizedBox(height: 8),
            if (lines.isEmpty)
              Text(
                '还没有宿主日志（未被控时宿主进程不存在）',
                key: const Key('controlledLogEmpty'),
                style: theme.textTheme.bodySmall,
              )
            else
              Container(
                constraints: const BoxConstraints(maxHeight: 220),
                padding: const EdgeInsets.all(8),
                decoration: BoxDecoration(
                  color: theme.colorScheme.surfaceContainerHighest,
                  borderRadius: BorderRadius.circular(6),
                ),
                child: SingleChildScrollView(
                  key: const Key('controlledLogScroll'),
                  reverse: true,
                  child: SelectableText(
                    lines.join('\n'),
                    key: const Key('controlledLogText'),
                    style: const TextStyle(
                      fontFamily: 'monospace',
                      fontSize: 11,
                    ),
                  ),
                ),
              ),
          ],
        ),
      ),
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
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      key: const Key('controlledSemantics'),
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
          '登录自启（设置 → 启动与远程服务）只决定"重启后进程会不会回来"，'
          '**不会**替你授权：每次启动都停在未被控，仍然要你亲手点一次允许。',
          key: const Key('controlledAutostartSemantics'),
          style: theme.textTheme.bodySmall,
        ),
      ],
    );
  }

  Widget _valueRow(
    BuildContext context,
    String label,
    String value,
    Key key, {
    bool mono = false,
    bool copyable = true,
  }) {
    return Row(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: <Widget>[
        SizedBox(
          width: 88,
          child: Text(label, style: Theme.of(context).textTheme.bodyMedium),
        ),
        Expanded(
          child: SelectableText(
            value,
            key: key,
            style:
                mono
                    ? const TextStyle(
                      fontFamily: 'monospace',
                      fontSize: 22,
                      letterSpacing: 6,
                    )
                    : const TextStyle(fontFamily: 'monospace', fontSize: 13),
          ),
        ),
        if (copyable)
          IconButton(
            tooltip: '复制$label',
            icon: const Icon(Icons.copy, size: 18),
            onPressed: () => Clipboard.setData(ClipboardData(text: value)),
          ),
      ],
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
    return Padding(
      padding: const EdgeInsets.only(top: 12),
      child: Card(
        key: const Key('controlledRunningHostCard'),
        color: theme.colorScheme.secondaryContainer,
        child: Padding(
          padding: const EdgeInsets.all(20),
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
        ),
      ),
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
    return Card(
      key: const Key('controlledStillControlledCard'),
      // 中性容器而不是红/黄：这不是故障，是一句必须被读到的说明；警示留给状态卡。
      color: theme.colorScheme.surfaceContainerHighest,
      child: Padding(
        padding: const EdgeInsets.all(20),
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
      ),
    );
  }
}

class _StatusCard extends StatelessWidget {
  const _StatusCard({required this.controller});

  final ControlledSessionController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ControlledPhase phase = controller.phase;
    final _StatusStyle style = _styleFor(theme, controller);
    return Card(
      color: style.background,
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Row(
              children: <Widget>[
                Icon(style.icon, color: style.foreground, size: 30),
                const SizedBox(width: 12),
                Expanded(
                  child: Text(
                    style.title,
                    key: const Key('controlledPhaseLabel'),
                    style: theme.textTheme.titleLarge?.copyWith(
                      color: style.foreground,
                    ),
                  ),
                ),
              ],
            ),
            const SizedBox(height: 8),
            Text(style.detail, style: TextStyle(color: style.foreground)),
            if (controller.failureMessage != null) ...<Widget>[
              const SizedBox(height: 8),
              SelectableText(
                controller.failureMessage!,
                key: const Key('controlledFailure'),
                style: TextStyle(color: theme.colorScheme.error),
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
                      style: TextStyle(color: theme.colorScheme.onSurfaceVariant),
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
            const SizedBox(height: 16),
            _buildAction(context, phase),
            if (!controller.hasPairCode &&
                (phase == ControlledPhase.idle || phase == ControlledPhase.failed)) ...<Widget>[
              const SizedBox(height: 8),
              Text(
                '需要先在「设置」里设定 6 位配对码——它是唯一的进门凭证。',
                key: const Key('controlledPairCodeRequired'),
                style: TextStyle(color: theme.colorScheme.error),
              ),
            ],
          ],
        ),
      ),
    );
  }

  Widget _buildAction(BuildContext context, ControlledPhase phase) {
    switch (phase) {
      case ControlledPhase.idle:
      case ControlledPhase.failed:
        return FilledButton.icon(
          key: const Key('controlledAllowButton'),
          icon: const Icon(Icons.screen_share),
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
          icon: const Icon(Icons.stop_circle),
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
                  icon: const Icon(Icons.restart_alt),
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
        detail: controller.isAdopted
            ? '正在使用已运行的被控端（PID ${controller.adoptedHostPid}，'
                '端口 ${controller.port ?? '（未报告）'}）：不再另起一个进程。'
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
                color:
                    controlling
                        ? const Color(0xFFB3261E)
                        : const Color(0xFF5D4200),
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
