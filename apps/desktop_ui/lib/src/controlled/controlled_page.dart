// 被控端页面：本机用户的唯一授权入口，以及「现在是否在被控」的常驻面板。
//
// 这里只做三件事：显式发起、把对方需要的三样东西（端口 / 配对码 / 会话 pin）摆出来、
// 一键断开。不做设置、不做白名单、不做常驻开关 —— 默认关闭才是安全默认。

import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../connect/connect_string.dart';
import '../connect/link_mode.dart';
import '../connect/link_mode_selector.dart';
import '../connect/signaling_servers.dart';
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

/// 截图用的编译期步骤（`--dart-define=NYCDESK_CONTROLLED_STEP=signaling-edit:<addr>`）。
///
/// 与 `main.dart` 的 `NYCDESK_INITIAL_TAB` 同一约定：发布包里恒为空。需要它的原因只有一个：
/// 验收要在真实窗口里截「编辑信令服务器」对话框（两端对话框语言一致的那一张），
/// 而点那一行的铅笔意味着往用户桌面投递输入（2026-11-30 事故之后一律禁止）。
const String kControlledStepDefine = String.fromEnvironment('NYCDESK_CONTROLLED_STEP');

/// `signaling-edit:<addr>` → `<addr>`；其它写法返回 null（认不出就什么都不做）。
String? signalingEditAddressFromStep(String step) {
  const String prefix = 'signaling-edit:';
  if (!step.startsWith(prefix)) {
    return null;
  }
  final String addr = step.substring(prefix.length).trim();
  return addr.isEmpty ? null : addr;
}

class ControlledPage extends StatefulWidget {
  const ControlledPage({
    super.key,
    required this.controller,
    this.embedded = false,
    this.lanAdapterProbe,
    this.settingsStore,
    this.onSettingsChanged,
    this.signalingServers,
  });

  final ControlledSessionController controller;

  /// 嵌在应用壳里：不画自己的 Scaffold/AppBar（壳负责导航与状态条）。
  final bool embedded;

  /// 本机地址探测的替身：null = 读真实网卡。
  ///
  /// widget 测试必须可控：这台开发机上有几块网卡决定了页面长什么样，而"多网卡各列一行"
  /// 与"只有回环就明说"是两条必须各自钉住的分支。
  /// 网络适配器探测（测试注入口）。返回的是**适配器**而不是挑好的地址：
  /// 分类（哪块是 vEthernet / WSL）与挑地址（哪个网段对端能连）是两件事，
  /// 测试要能分别造"只有物理网卡""只有虚拟网卡"，就必须在适配器这一层注入，
  /// 否则虚拟网卡那半边的界面永远没被跑过。
  final Future<List<LanAdapter>> Function()? lanAdapterProbe;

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

  bool _probeBusy = false;
  SignalingProbeResult? _probeResult;

  /// 「本机网络地址」默认展开：点完「开启监听」之后，对方要填的那一行就在这里。
  bool _lanExpanded = true;

  /// 当前连接方式：**只从控制器读**，页面不存第二份。
  ///
  /// 人审 finding 1（NYCD-285）：页面原来硬编码初值 direct，只有点分段时才推给控制器。于是
  /// 监听自启（把控制器设成信令）或托盘入口（直接用控制器的 listenMode）与页面各说一套——
  /// 页面显示直连、信令组整块不渲染，再点一次按钮还会把方式改回直连。
  /// 现在控制器是唯一状态源，分段控件与信令组都只是它的视图。
  LinkMode get _mode => controller.listenMode;

  /// 「开启监听」被挡下时的原因（模式缺一台可用的信令服务器等）；null = 没有。
  String? _listenBlocked;

  /// 本机可供对方连接的 IPv4（探测不到就是空表，界面如实写「未探测到」）。
  List<String> _lanAddresses = const <String>[];

  /// 地址表是不是"兜底"列出来的虚拟网卡地址（见 [LanAddresses.virtualOnly]）：
  /// 界面据此把每行标成「虚拟网卡」并加一句说明，而不是把 WSL 的 172.x 当"局域网"。
  bool _lanVirtualOnly = false;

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

  /// 配对码只有一个输入格（「开启监听」卡里），两种连接方式共用同一个值
  /// （用户 2026-12-10 定：一台被控机对同一台主控不该有两套码）。保存判据只有
  /// [normalizePairCode] 一份，界面不再自己写规则。
  late final TextEditingController _pairCode =
      TextEditingController(text: _storedPairCode());
  final FocusNode _pairCodeFocus = FocusNode();
  String? _pairCodeError;
  String? _pairCodeMessage;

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
    // 「默认显示上次连接的那台服务器」：选中项没存过时，把最近用过且已确认身份的那台设上。
    unawaited(_selectLastSignalingServer());
    if (kDebugMode) {
      // 必须等到第一帧之后：initState 里 showDialog 会去查 Localizations，
      // 而那棵 InheritedWidget 树在 initState 结束前是拿不到的（实测抛
      // "dependOnInheritedWidgetOfExactType was called before initState completed"）。
      WidgetsBinding.instance.addPostFrameCallback(
        (_) => unawaited(_openSignalingEditFromStep()),
      );
    }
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
    bool virtualOnly = false;
    try {
      final Future<List<LanAdapter>> Function()? probe = widget.lanAdapterProbe;
      final List<LanAdapter> adapters = probe != null
          ? await probe()
          : <LanAdapter>[
              for (final NetworkInterface interface in await NetworkInterface.list(
                type: InternetAddressType.IPv4,
                includeLoopback: false,
              ))
                LanAdapter(interface.name, interface.addresses),
            ];
      // 按**适配器**分类再挑地址：WSL / Hyper-V / VMware 的 vEthernet 也是 172.x，
      // 只按网段判会把它们当成合法局域网（用户 2026-12-19 04:59 真机截图）。
      final LanAddresses picked = lanIpv4FromInterfaces(adapters);
      found = picked.addresses;
      virtualOnly = picked.virtualOnly;
    } on Object {
      // 取不到网卡不是错误：不列地址，但页面上的端口/码/pin 照常可用。
      found = const <String>[];
    }
    if (!mounted) {
      return;
    }
    setState(() {
      _lanAddresses = found;
      _lanVirtualOnly = virtualOnly && found.isNotEmpty;
    });
  }

  /// 用户点了「开启监听」而本机已有外部宿主在服务：把提示弹出来。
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
        return AppPageBody(
          children: <Widget>[
            // 页头只说这是哪一页：**状态词在壳的底部状态栏**（全五屏可见的那一条）。
            // 页头再挂一个徽标，用户就得在两处读同一个词，还可能在某一处读到旧值。
            const PageHeader(title: '被控端'),
            _StatusCard(controller: controller),
            _RunningHostCard(controller: controller),
            // 设备信息（ID / 指纹 / 密钥容器）**只有设置页通用组那一张卡**（2026-12-08 定）：
            // 两页各显示一份，用户没法判断哪一份是权威。
            _buildConnectionCard(context),
            // 配对码与「开启监听」在连接方式**下方**（用户 2026-12-18 定）：
            // 先选走哪条路，再设码，最后才是那颗真的开始监听的按钮。
            _buildListenCard(context),
            _buildLanCard(context),
            _buildSessionCard(context),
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

  /// 本机角色与两条连接方式（docs/ui-ia.md §2/§4）。
  ///
  /// 这一格是**事实摘要**，与下面的分段控件分工不同：桌面宿主同时监听本机端口并（可选）
  /// 注册到信令，两条路是同时成立的 —— 摘要必须一直写清这两件事，不能让分段控件
  /// 暗示「二选一」。分段只决定下面显示哪一组的字段。
  /// 「连接方式」卡：状态灯 + 分段 + 当前那一组（规格 §4.2）。
  ///
  /// 2026-12-18（用户）：原来那段「直连… / 信令服务器… / 两条路同时成立…」的三行说明
  /// 整段删除——它说的是页面结构，而页面结构用户已经看见了；卡片头上只留一颗**状态灯**，
  /// 回答"现在到底是没监听、在等连接、还是已经有人连着"。
  Widget _buildConnectionCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return AppCard(
      key: const Key('controlledConnectionCardGroup'),
      title: '连接方式',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          _buildConnectionLamp(context),
          const SizedBox(height: 12),
          LinkModeSelector(
            keyPrefix: 'controlled',
            value: _mode,
            onChanged: (LinkMode mode) {
              // 分段是视图：点它 = 改控制器的状态（setListenMode 自己会去重并发通知）。
              setState(() => controller.setListenMode(mode));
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
        ],
      ),
    );
  }

  /// 连接状态灯（用户 2026-12-18 追加的第二条）：灰=未监听、黄=在等连接、绿=已连接。
  ///
  /// 与三态按钮**同一个状态源**（[ControlledSessionController.phase]，由宿主真实输出驱动），
  /// 不另存一份"是不是连着"：两处各算一次，迟早一处说绿、一处说红。
  /// 灯比按钮更容易一眼扫到，所以它放在卡片最上面；说明文字压到一行，不再重复整页结构。
  Widget _buildConnectionLamp(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ControlledPhase phase = controller.phase;
    final (Color color, String label) = switch (phase) {
      ControlledPhase.idle => (theme.colorScheme.onSurfaceVariant, '未监听'),
      ControlledPhase.starting => (kWarning, '正在启动'),
      ControlledPhase.waiting => (kWarning, '等待连接'),
      ControlledPhase.controlling => (kSuccess, '已连接'),
      ControlledPhase.stopping => (theme.colorScheme.onSurfaceVariant, '正在停止'),
      ControlledPhase.conflict => (kDanger, '有冲突'),
      ControlledPhase.failed => (kDanger, '启动失败'),
    };
    return Row(
      key: const Key('controlledConnectionLamp'),
      children: <Widget>[
        Container(
          width: 10,
          height: 10,
          decoration: BoxDecoration(
            color: color,
            shape: BoxShape.circle,
            boxShadow: <BoxShadow>[
              BoxShadow(color: color.withValues(alpha: 0.45), blurRadius: 6, spreadRadius: 1),
            ],
          ),
        ),
        const SizedBox(width: 8),
        Text(
          label,
          key: const Key('controlledConnectionLampLabel'),
          style: theme.textTheme.titleSmall?.copyWith(color: color),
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
        if (failure != null && actual == null) ...<Widget>[
          const SizedBox(height: 10),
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
      ],
    );
  }

  /// 配对码输入 → 设置，并让它**当场生效**。
  ///
  /// 生效这件事为什么不能只写一句"下次生效"：配对码是唯一凭证，用户在卡片里改完就想拿去连，
  /// 而我们这边宿主进程仍按启动参数里的旧码受理。所以：
  ///   * 宿主没在听 → 保存即可，下次「开启监听」用新码；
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
      setState(() => _pairCodeMessage = '已保存：下次「开启监听」时使用 $code。');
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
            labelText: kPairCodeFieldLabel,
            hintText: kPairCodeFieldHint,
            // 与主控端同一句规则（link_mode.dart 的 kPairCodeFieldHelper）：
            // 两端说同一句话，用户才敢把这里的码直接粘到对面那一格。
            helperText: '$kPairCodeFieldHelper；改完立即保存',
            errorText: _pairCodeError,
            border: const OutlineInputBorder(),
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
      _listenPortMessage = '已保存：监听端口 $port。端口在下次「开启监听」时生效。';
    });
    widget.onSettingsChanged?.call(updated);
  }

  /// 信令服务器：**一台服务器的下拉列表 + 旁边的「添加服务器」**（用户 2026-12-18 定）。
  ///
  /// 为什么不再用可收起的整表：那张卡的标题行本来就带一个展开箭头，页面上又挂了第二个
  /// 同一个箭头，用户看到两个都指下（截图现场）；而候选通常只有一两台，下拉一行就够。
  ///
  /// 默认显示**上次连接的那台**：列表按「最近使用」降序，选中项随每次选择落盘
  /// （[SignalingServersController.select]）。一条都没选过时，这里替用户选最近用过且
  /// 已确认身份的那台——不选就等于界面说"未选中"、而用户刚才明明用过它。
  /// 选中一台 = 下一次「开启监听」注册到它（本机端口照旧开着）。
  Widget _buildSignalingServerPicker(BuildContext context) {
    final SignalingServersController? servers = widget.signalingServers;
    if (servers == null) {
      return const SizedBox.shrink();
    }
    final ThemeData theme = Theme.of(context);
    return ListenableBuilder(
      listenable: servers,
      builder: (BuildContext context, Widget? _) {
        final SignalingServerList list = servers.list;
        final SignalingServerEntry? selected = servers.selectedEntry;
        return Column(
          key: const Key('controlledSignalingServerPickerGroup'),
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            // 一台服务器只出现一次：这一行既是"注册到哪台"，也是"改/删/重探"的入口。
            // 原来同一个地址在下拉、当前行、列表条目里各写一遍（用户 2026-12-19）。
            Row(
              children: <Widget>[
                Text('注册到', style: theme.textTheme.bodyMedium),
                const SizedBox(width: 6),
                const InfoTip(
                  key: Key('controlledSignalingPickerTip'),
                  message: '点一台 = 下一次「开启监听」注册到它（本机端口照旧监听着）。'
                      '每条右侧是重新检测 / 编辑 / 删除。',
                ),
                const Spacer(),
                TextButton.icon(
                  key: const Key('controlledSignalingServerAdd'),
                  onPressed: () => unawaited(_addSignalingServer(servers)),
                  icon: const Icon(Icons.add, size: 18),
                  label: const Text('添加服务器'),
                ),
              ],
            ),
            if (list.isEmpty)
              Padding(
                padding: const EdgeInsets.only(top: 6),
                child: Text(
                  '还没有保存的信令服务器：添加一台（需要它的地址与服务端身份）之后才能经它注册。',
                  key: const Key('controlledSignalingServersEmpty'),
                  style: theme.textTheme.bodySmall,
                ),
              ),
            // 下拉只负责「选」：增删改必须有看得见的入口（用户 2026-12-19：
            // 加完一台「未确认」的服务器，下拉里选不中它，也就再也编辑/删不掉了）。
            if (list.servers.isNotEmpty) ...<Widget>[
              const SizedBox(height: 2),
              for (final SignalingServerEntry entry in list.servers)
                SignalingServerManageRow(
                  controller: servers,
                  entry: entry,
                  keyPrefix: 'controlled',
                  // 「哪台在用」标在行上；点行即选中，不另开一行「当前：…」。
                  selected: selected?.addr == entry.addr,
                  onSelect: () {
                    if (selected?.addr == entry.addr) {
                      return;
                    }
                    final String? refusal = servers.refusalFor(entry.addr);
                    if (refusal != null) {
                      _snack(refusal);
                      return;
                    }
                    unawaited(servers.select(entry.addr).then((bool _) {
                      if (mounted) {
                        setState(() {});
                      }
                    }));
                  },
                ),
            ],
            if (servers.hasUnsavedSuggestion)
              Padding(
                padding: const EdgeInsets.only(top: 6),
                child: Row(
                  children: <Widget>[
                    Expanded(
                      child: Text(
                        '建议值 · 还没保存：${servers.suggestion!.addr}（来自产物目录的 signaling.json）',
                        key: const Key('controlledSignalingSuggestion'),
                        style: theme.textTheme.bodySmall,
                      ),
                    ),
                    TextButton(
                      key: const Key('controlledSignalingSuggestionSave'),
                      onPressed: () => unawaited(servers.saveSuggestion().then((_) {
                        if (mounted) {
                          setState(() {});
                        }
                      })),
                      child: const Text('保存这台'),
                    ),
                  ],
                ),
              ),
            if (servers.warning != null)
              Padding(
                padding: const EdgeInsets.only(top: 6),
                child: Text(
                  servers.warning!,
                  key: const Key('controlledSignalingServersWarning'),
                  style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
                ),
              ),
          ],
        );
      },
    );
  }

  /// 「添加服务器」：与配对页同一个对话框、同一套就地校验与 TOFU 探测。
  Future<void> _addSignalingServer(SignalingServersController servers) async {
    final SignalingServerEntry? created = await showSignalingServerDialog(
      context,
      bundled: servers.suggestion,
    );
    if (created == null) {
      return;
    }
    await servers.upsert(created);
    // 新加的那台如果有身份，直接选它：用户点「添加」就是为了用它注册。
    if (created.hasPin) {
      await servers.select(created.addr);
    }
    if (mounted) {
      setState(() {});
    }
  }

  /// 一条短提示（选了一台没有身份的服务器、或那台刚被删掉时说明原因）。
  void _snack(String text) {
    ScaffoldMessenger.of(context).showSnackBar(
      SnackBar(key: const Key('controlledSignalingRefusal'), content: Text(text)),
    );
  }

  /// 截图夹具：按编译期步骤打开某一台的「编辑信令服务器」对话框。
  ///
  /// 与那颗铅笔走**同一个** [editSignalingServer]，不另写一条"摆个样子"的路径。
  Future<void> _openSignalingEditFromStep() async {
    final String? addr = signalingEditAddressFromStep(kControlledStepDefine);
    final SignalingServersController? servers = widget.signalingServers;
    if (addr == null || servers == null) {
      return;
    }
    // 列表是异步读盘的：等它 loaded 再找那一台，否则对话框会以"添加"的形态打开。
    for (int i = 0; i < 50 && !servers.loaded; i++) {
      await Future<void>.delayed(const Duration(milliseconds: 100));
    }
    if (!mounted) {
      return;
    }
    for (final SignalingServerEntry entry in servers.list.servers) {
      if (entry.addr == addr) {
        await editSignalingServer(context, controller: servers, entry: entry);
        return;
      }
    }
    debugPrint('[nycdesk] 截图步骤指向的服务器不在列表里：$addr');
  }

  /// 一条都没选过时，把"上次连接的那台"设为当前项。
  ///
  /// 列表按最近使用降序（[SignalingServerList]），所以第一台就是上次用的那台。
  /// 只替**已确认身份**的条目做这个默认：没有 pin 的那台选不上，替用户选等于
  /// 下一屏立刻报错。
  Future<void> _selectLastSignalingServer() async {
    final SignalingServersController? servers = widget.signalingServers;
    if (servers == null) {
      return;
    }
    if (servers.selectedAddress != null) {
      return;
    }
    for (final SignalingServerEntry entry in servers.list.servers) {
      if (!entry.hasPin) {
        continue;
      }
      final bool ok = await servers.select(entry.addr);
      if (ok && mounted) {
        setState(() {});
      }
      return;
    }
  }

  /// 当前信令端点：正文一行，不进设置折叠区。
  ///
  /// 为什么必须在正文里：用户点「开启监听」后最想知道的是"我这台机器现在被谁找得到"，
  /// 而这一步完全取决于信令有没有配上。藏在高级设置里，症状就是"点了开启监听、远端找不到我"。
  Widget _buildSignalingCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final SignalingFileResult? file = controller.signalingFile;
    final bool configured = controller.signalingAddress != null;
    final String? error = file?.error;
    return Column(
      key: const Key('controlledSignalingCard'),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Row(
          children: <Widget>[
            const Expanded(child: SectionTitle(text: '经服务器注册')),
            if (controller.qualitySummary != null)
              // 画质是参数而不是状态：收进问号，别在信令这一块铺一行（用户 2026-12-19）。
              InfoTip(
                key: const Key('controlledQualityTip'),
                message: '画质：${controller.qualitySummary}。改「画面质量」后需重启被控端生效。',
              ),
          ],
        ),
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
        if (_probeResult != null)
          Padding(
            padding: const EdgeInsets.only(left: 28, top: 6),
            // 自检结论一行封顶，长句进悬浮提示（用户 2026-12-19：诊断长句不要整行铺开）。
            child: Tooltip(
              message: _probeResult!.summary,
              child: Text(
                _probeResult!.summary,
                key: const Key('controlledSignalingProbeResult'),
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: theme.textTheme.bodySmall?.copyWith(
                  color: _probeResult!.ok ? theme.colorScheme.primary : theme.colorScheme.error,
                ),
              ),
            ),
          ),
        const SizedBox(height: 8),
        const Divider(height: 1),
        const SizedBox(height: 8),
        // 注册到哪一台：列表改成下拉（用户 2026-12-18：原卡片右上角两个向下箭头重复）
        _buildSignalingServerPicker(context),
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
    final String line = _signalingSentence(fileError: error);
    return '信令：$line';
  }

  /// 信令那一句的**唯一**拼法（摘要行与信令组共用）：先判"这一轮到底挂没挂"。
  ///
  /// 还没开启监听时不许说「正在注册到 X」——那是把"下一步会发生什么"写成"正在发生"。
  /// 用户点过「开启监听」之后，状态一律以宿主自报的 signaling_state 为准。
  String _signalingSentence({String? fileError}) {
    final ControlledSignalingLinkState? state = controller.signalingLinkState;
    if (state == null && !controller.isListening) {
      final String? addr = controller.signalingAddress;
      return addr == null
          ? '未启用：没有选中信令服务器，主控端只能直连'
          : '待开启：开启监听时注册到 $addr';
    }
    return controlledSignalingLine(
      address: controller.signalingAddress,
      state: controller.signalingLinkState,
      attempt: controller.signalingAttempt,
      retryRemaining: controller.signalingRetryRemaining,
      reason: controller.signalingLinkReason,
      fileError: fileError,
    );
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

  // -------------------------------------------------------------------------
  // 开启监听（用户 2026-12-18 定：配对码 + 三态按钮，放在「连接方式」下方）
  // -------------------------------------------------------------------------

  /// 「开启监听」卡：配对码 → 按钮 → 这一轮的状态说明。
  ///
  /// 为什么这三件事在同一张卡里：按钮决定"按哪条路开始听"，而那条路要用的码就在它上面
  /// 一格——分开放的话，用户改完码还得回到上面找按钮（原来按钮在页面最顶上的状态卡里，
  /// 与它依赖的码隔着一整张「连接方式」卡）。
  ///
  /// 没有设置存储（嵌入/测试）时那一格看得到但存不下（与端口输入同一口径），
  /// 按钮照常能点：「能不能开始」由控制器说了算，不由这一页的输入框说了算。
  Widget _buildListenCard(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ControlledPhase phase = controller.phase;
    return AppCard(
      key: const Key('controlledListenCard'),
      title: '开启监听',
      titleTip: const InfoTip(
        key: Key('controlledListenTip'),
        message: '「开启监听」= 本机开始接受远程控制：直连只打开本机端口；'
            '信令服务器还会把本机注册到上面选中的那台服务器（跨网络的主控端靠它找到你）。'
            '两种方式都要配对码——它是唯一的进门凭证。',
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          _buildPairCodeEditor(context, 'controlled'),
          const SizedBox(height: 14),
          _buildListenAction(context, phase),
          if (_listenBlocked != null) ...<Widget>[
            const SizedBox(height: 8),
            Text(
              _listenBlocked!,
              key: const Key('controlledListenBlocked'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          ],
          if (!controller.hasPairCode &&
              (phase == ControlledPhase.idle || phase == ControlledPhase.failed)) ...<Widget>[
            const SizedBox(height: 8),
            Text(
              '需要先在上面设定配对码（6–64 位）——它是唯一的进门凭证。',
              key: const Key('controlledPairCodeRequired'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          ],
          if (_listenHint(phase).isNotEmpty) ...<Widget>[
            const SizedBox(height: 8),
            Text(
              _listenHint(phase),
              key: const Key('controlledListenHint'),
              style: theme.textTheme.bodySmall,
            ),
          ],
        ],
      ),
    );
  }

  /// 三态主按钮：未监听=蓝【开启监听】；监听中无连接=红【断开被控】；有连接=绿【连接中】。
  ///
  /// 三态来自宿主**真实**状态（[ControlledPhase]：宿主报 port= 之后才是 waiting，
  /// srp_ok 之后才是 controlling），不是按点击次数画出来的。再点一次 = 停止监听
  /// （宿主进程真的被杀掉，见 [ControlledSessionController.deny]）。
  Widget _buildListenAction(BuildContext context, ControlledPhase phase) {
    switch (phase) {
      case ControlledPhase.idle:
      case ControlledPhase.failed:
        return FilledButton.icon(
          key: const Key('controlledAllowButton'),
          style: FilledButton.styleFrom(
            backgroundColor: kPrimary,
            foregroundColor: Colors.white,
          ),
          icon: const Icon(Icons.play_circle_outline, size: 18),
          // 没设配对码就点不下去：码是唯一凭证，点下去只会拿回一个服务端错误。
          onPressed: controller.hasPairCode ? () => _startListening() : null,
          label: const Text('开启监听'),
        );
      case ControlledPhase.starting:
        return const _ListenBusy(
          key: Key('controlledListenBusy'),
          label: '正在启动监听…',
        );
      case ControlledPhase.waiting:
        return FilledButton.icon(
          key: const Key('controlledStopButton'),
          style: FilledButton.styleFrom(
            backgroundColor: kDanger,
            foregroundColor: Colors.white,
          ),
          icon: const Icon(Icons.stop_circle_outlined, size: 18),
          // 按下去的动作是"停止监听"，按钮就该写这件事（用户 2026-12-19）；
          // "正在等待主控端"由黄灯与状态词说，不占按钮的位置。
          label: const Text(kControlledStopLabel),
          onPressed: () => unawaited(controller.deny()),
        );
      case ControlledPhase.controlling:
        return FilledButton.icon(
          key: const Key('controlledStopButton'),
          style: FilledButton.styleFrom(
            backgroundColor: kSuccess,
            foregroundColor: Colors.white,
          ),
          icon: const Icon(Icons.screen_share, size: 18),
          label: const Text('连接中'),
          onPressed: () => unawaited(controller.deny()),
        );
      case ControlledPhase.stopping:
        return const _ListenBusy(
          key: Key('controlledListenStopping'),
          label: '正在停止监听…',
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

  /// 三态按钮下面那一句：这一轮现在是什么、再点一下会发生什么。
  String _listenHint(ControlledPhase phase) {
    switch (phase) {
      case ControlledPhase.waiting:
        // 按钮已经写「断开被控」，这句"再点一次=停止监听"就成了重复。
        return '';
      case ControlledPhase.controlling:
        return '主控端已经接入，正在操作本机。再点一次按钮 = 结束这次被控（会断开当前会话）。';
      case ControlledPhase.starting:
      case ControlledPhase.stopping:
        return '';
      case ControlledPhase.conflict:
      case ControlledPhase.failed:
      case ControlledPhase.idle:
        break;
    }
    // 未监听时不再解释"点开启监听会发生什么"：按钮就在上面，连接方式分段就在上面
    // （用户 2026-12-19：这行说明与页面其它内容重复，整行删）。
    return '';
  }

  /// 点「开启监听」：把分段选的连接方式交给控制器，再真的开始监听。
  ///
  /// 模式在**这里**落到控制器上（而不是只在界面上高亮），因为宿主启动参数由控制器拼：
  /// 直连不带 --via-signaling，信令才带。信令模式缺一台可用服务器时先挡下来——
  /// 否则宿主管注册那一步会被静默跳过，界面写着"信令"，实际谁都找不到本机。
  void _startListening() {
    // 只有"这一页能让你挑服务器"时才有资格挡：没有列表（嵌入/测试）时挡下来
    // 等于把唯一的出路也堵了，那时由控制器按它手里的选中项决定挂不挂信令。
    if (_mode == LinkMode.signaling &&
        widget.signalingServers != null &&
        !_hasUsableSignalingServer) {
      setState(() {
        _listenBlocked = _hasSignalingServers
            ? '选中的信令服务器还没有确认身份（没有 pin）：先在下面换一台，或添加它并确认身份'
            : '还没有信令服务器：先在「连接方式 → 信令服务器」里添加一台，再开启监听';
      });
      return;
    }
    setState(() => _listenBlocked = null);
    controller.setListenMode(_mode);
    unawaited(controller.allow());
  }

  bool get _hasSignalingServers => (widget.signalingServers?.list.isNotEmpty) ?? false;

  bool get _hasUsableSignalingServer => widget.signalingServers?.selectedEntry?.hasPin ?? false;

  /// 「本机网络地址」折叠区（规格 §4.2）：对方要填的「地址:端口」与公网提醒。
  ///
  /// 默认展开：点完「开启监听」之后用户下一步就是把它念/发给对方，收起来等于多一次点击。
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
            // 不写「对方要连的地址」这个小标题：卡头已经是「本机网络地址」，
            // 同一张卡两个名字是重复（用户 2026-12-19）。下面这行说明直接接着讲。
            // 说明行只在有地址时说话；没有地址时它不在，刷新按钮仍靠右
            // （否则按钮会掉到 x=0，看起来像贴错了边）。
            if (hosts.isEmpty)
              const Spacer()
            else
              Expanded(
                child: Text(
                  // 兜底列出来的虚拟网卡地址必须自报家门：把它们写成"局域网里的地址"，
                  // 用户会照着念给对方、然后对方永远连不上（用户 2026-12-19 04:59）。
                  _lanVirtualOnly
                      ? '只找到虚拟网卡（vEthernet / WSL / Hyper-V 等）：对端通常连不到这些地址'
                      : (hosts.length == 1
                          ? '本机在局域网里的地址'
                          : '${hosts.length} 个候选，每行都能整条复制'),
                  key: _lanVirtualOnly ? const Key('controlledVirtualOnlyNotice') : null,
                  style: theme.textTheme.bodySmall?.copyWith(
                    color: _lanVirtualOnly ? theme.colorScheme.error : null,
                  ),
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
            // 不缩进 88：那个缩进是给已删掉的「对方要连的地址」小标题留的，
            // 留着会让这行红字凭空右移半屏（人审 M4）。
            padding: const EdgeInsets.only(bottom: 4),
            // 不拿 127.0.0.1 顶上：那是一个对方永远拨不通的地址，看起来像"能连"。
            child: Text(
              kNoLanAddressNotice,
              key: const Key('controlledNoLanAddress'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          )
        else
          ...<Widget>[
            for (final String host in hosts)
              _addressRow(context, host, port, code, virtualOnly: _lanVirtualOnly),
          ],
      ],
    );
  }

  Widget _addressRow(
    BuildContext context,
    String host,
    int port,
    String? code, {
    bool virtualOnly = false,
  }) {
    final ThemeData theme = Theme.of(context);
    final bool pasteable = controllerAcceptsHost(host);
    final String? line =
        pasteable ? connectString(pairCode: code, host: host, port: port) : null;
    return Padding(
      padding: const EdgeInsets.only(bottom: 4),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: <Widget>[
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
                  !pasteable
                      ? 'IPv6 字面量：主控端暂不支持'
                      : (virtualOnly ? '虚拟网卡（对端通常连不到）' : '局域网'),
                  key: Key('controlledAddressTag-$host'),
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
  /// 直连组里唯一一句跨网络的提醒：不承诺做不到的事。
  Widget _buildPublicNote(BuildContext context) => Text(
        '公网直连需要你在路由器上做端口映射，本页不探测公网地址；跨网络请让主控端走信令。',
        key: const Key('controlledPublicNote'),
        style: Theme.of(context).textTheme.bodySmall,
      );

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
            '被控只能由你发起：默认 App 启动时不监听、远端也无法唤起它；'
            '唯一的例外是设置 →「监听自启」，那是你自己打开的一件持久授权。'
            '断开后宿主进程立即结束，本机不再监听任何端口。',
            style: theme.textTheme.bodySmall,
          ),
          // 用户 2026-12-18 裁决：这段「关闭窗口 / 退出 / 断开」的语义说明删掉。
          // 三问答不全「必须」：托盘菜单里那几项的名字本身就是动作（显示主页面 / 设置 /
          // 停止被控 / 退出），底部状态条同一时刻也在说这台机器的状态；再来一段文字解释
          // 三个动作分别做什么，是替用户背菜单。
          const SizedBox(height: 8),
          Text(
            '「开机自启」只决定"重启后进程会不会回来"，"启动就监听"是设置 →「启动」里'
            '另一个开关（默认关闭）；两者都不改配对码 —— 能连上来的仍然只有知道它的人。',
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

/// 接管提示：只有「点了开启监听 + 本机已有外部宿主在服务」才会出现。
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


/// 状态卡：只回答"为什么 + 下一步"。状态词在壳的底部状态栏上（`controlledPhaseLabel`），
/// 这里不再抄一遍——同一屏两三个「正在被控」会让用户分不清哪个才是准的。
class _StatusCard extends StatelessWidget {
  const _StatusCard({required this.controller});

  final ControlledSessionController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    // 未监听态没有状态卡（用户 2026-12-19 裁决：卡片、内容、功能整体清除）：
    // 那个状态由连接方式卡与三态按钮呈现，再放一张「本机不监听任何端口」的等价卡是重复。
    // 但宿主自己的报告（失败原因、冲突提示）不是等价文案，有就仍然要显示出来。
    final _StatusStyle? style = _styleFor(theme, controller);
    if (style == null &&
        controller.failureMessage == null &&
        controller.hostNotices.isEmpty) {
      return const SizedBox.shrink();
    }
    return AppCard(
      key: const Key('controlledStatusCard'),
      color: style?.background ?? theme.cardColor,
      borderColor: Colors.transparent,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          if (style != null)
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
          // 动作按钮不在这里：它属于下面「开启监听」那张卡（用户 2026-12-18 定）。
          // 这张卡只回答"为什么 + 下一步是什么"，不再有两个入口都能开始/停止监听。
        ],
      ),
    );
  }
}

/// 启动 / 停止监听途中的那一行：进度圈 + 一句话。
///
/// 不给按钮：这两个阶段没有"再点一次"的语义（点了会被状态机忽略），
/// 画成可点的按钮只会让用户以为程序没理他。
class _ListenBusy extends StatelessWidget {
  const _ListenBusy({super.key, required this.label});

  final String label;

  @override
  Widget build(BuildContext context) {
    return Row(
      children: <Widget>[
        const SizedBox(
          width: 18,
          height: 18,
          child: CircularProgressIndicator(strokeWidth: 2),
        ),
        const SizedBox(width: 12),
        Text(label),
      ],
    );
  }
}

class _StatusStyle {
  const _StatusStyle({
    required this.detail,
    required this.icon,
    required this.background,
    required this.foreground,
  });

  final String detail;
  final IconData icon;
  final Color background;
  final Color foreground;
}

_StatusStyle? _styleFor(ThemeData theme, ControlledSessionController controller) {
  final ControlledPhase phase = controller.phase;
  switch (phase) {
    case ControlledPhase.idle:
      // 本机有另一个宿主在服务而本 App 没被授权：这时写「未启动 / 本机不监听任何端口」
      // 就是在说假话（2026-12-11 现场：手机连得上，界面写着未启动）。
      final HostServingStatus serving = controller.serving;
      if (serving.source == HostServingSource.external) {
        return _StatusStyle(
          detail: '本机有另一个宿主在服务（${serving.factsLine()}）。'
              '它不是本 App 起的，App 也没有授权被控；点下面的「开启监听」由你决定要不要接管它。',
          icon: Icons.dns,
          background: theme.colorScheme.tertiaryContainer,
          foreground: theme.colorScheme.onTertiaryContainer,
        );
      }
      // 未监听是默认状态，不需要一张卡来说它（用户 2026-12-19 裁决）。
      return null;
    case ControlledPhase.starting:
      // 「注册中」原来会一直挂着：端口绑不上时宿主不退出、只退避重试，用户看到的是
      // "点了开启监听，一直转圈"。先把真正的原因说出来。
      final ListenPortFailure? failure = controller.listenPortFailure;
      if (failure != null) {
        return _StatusStyle(
          detail: '${listenPortFailureText(failure.port, failure.reason)}。$kListenPortFailureHint',
          icon: Icons.error_outline,
          background: theme.colorScheme.errorContainer,
          foreground: theme.colorScheme.onErrorContainer,
        );
      }
      return _StatusStyle(
        detail: '宿主进程正在启动；在这一步之前没有任何端口被打开。',
        icon: Icons.hourglass_top,
        background: theme.cardColor,
        foreground: theme.colorScheme.onSurface,
      );
    case ControlledPhase.waiting:
      // 监听中也不放状态卡（用户 2026-12-19：那张「已授权：端口 / 配对码 / 来源 / 已运行…」
      // 与下方卡片的信息差别不大，整卡清除）。"在等谁接入"由黄灯与红色按钮说。
      return null;
    case ControlledPhase.controlling:
      return _StatusStyle(
        detail: '主控端已经接入并可以操作本机的鼠标与键盘。',
        icon: Icons.warning_amber_rounded,
        background: theme.colorScheme.errorContainer,
        foreground: theme.colorScheme.onErrorContainer,
      );
    case ControlledPhase.stopping:
      return _StatusStyle(
        detail: '宿主进程正在退出；退出完成才算回到未被控。',
        icon: Icons.stop_circle_outlined,
        background: theme.cardColor,
        foreground: theme.colorScheme.onSurface,
      );
    case ControlledPhase.conflict:
      // 不是红字：这是一件**有出路**的事。红字留给"自动处理也失败了"。
      return _StatusStyle(
        detail: '本机已有一个被控端在运行，且不能直接接管。'
            '点下面的按钮停掉它并重新启动——不需要打开任务管理器。',
        icon: Icons.sync_problem,
        background: theme.colorScheme.tertiaryContainer,
        foreground: theme.colorScheme.onTertiaryContainer,
      );
    case ControlledPhase.failed:
      return _StatusStyle(
        detail: '本机仍不接受远程控制。',
        icon: Icons.error_outline,
        background: theme.cardColor,
        foreground: theme.colorScheme.error,
      );
  }
}

/// 「本次会话」那一格里的 `已持续 mm:ss`（页面自己算，不另存一份状态）。
String _elapsedText(ControlledSessionController controller) {
  final DateTime? since = controller.controllingSince;
  if (since == null) {
    return '';
  }
  final Duration elapsed = DateTime.now().difference(since);
  final String minutes = elapsed.inMinutes.toString().padLeft(2, '0');
  final String seconds = (elapsed.inSeconds % 60).toString().padLeft(2, '0');
  return '$minutes:$seconds';
}
