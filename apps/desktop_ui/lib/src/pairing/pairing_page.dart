import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../native/cursor_clip.dart';
import '../../native/ffi_error_map.dart';
import '../../protocol/gen/errors_gen.dart';
import '../controlled/controlled_page.dart';
import '../controlled/controlled_session_controller.dart';
import '../endpoint/endpoint_config.dart';
import '../trust/desktop_trust.dart';
import '../trust/manifest_trust.dart';
import '../session/control_panel.dart';
import '../session/session_shell_page.dart';
import '../transfer/file_transfer.dart';
import 'pairing_controller.dart';
import 'pairing_error_text.dart';
import 'pairing_gateway.dart';

/// 连接与配对页：表单校验 + 网关调用 + 错误/超时/重试/取消。
/// 默认网关为「原生后端未接入」，预览入口使用模拟网关。
class PairingPage extends StatefulWidget {
  const PairingPage({
    super.key,
    required this.gateway,
    this.timeout = const Duration(seconds: 15),
    this.autoHost,
    this.autoPort,
    this.autoCode,
    this.cursorClip = const MethodChannelCursorClip(),
    this.endpointStore,
    this.trust,
    this.controlled,
    this.controller,
    this.embedded = false,
    this.showDiagnostics = false,
    this.panelLayoutStore,
    this.endpointRevision = 0,
    this.fileTransfer,
  });

  final PairingGateway gateway;

  /// 文件互传通道；null = 原生库没有 transfer 导出（或测试没注入），会话页禁用入口。
  final FileTransferGateway? fileTransfer;

  /// 外部（应用壳）持有的控制器：壳要读它的状态来画顶部状态条。
  /// null = 本页自己建一个（旧调用点/测试保持原行为）。
  final PairingController? controller;

  /// 嵌在应用壳的导航布局里：不画自己的 Scaffold/AppBar（壳已经有导航与状态条）。
  final bool embedded;

  /// 会话里是否叠加诊断层（来自设置页的开关）。
  final bool showDiagnostics;

  /// 会话浮动面板的布局落盘；null = 只活在这一次页面里（测试默认）。
  final ControlPanelLayoutStore? panelLayoutStore;

  /// 端点设置变更时由壳自增；本页据此重新读一次配置。
  final int endpointRevision;
  final Duration timeout;

  /// 进程启动时自动连接目标（NYCDESK_AUTOCONNECT）；测试/默认路径为 null。
  final String? autoHost;
  final String? autoPort;
  final String? autoCode;

  /// 鼠标锁定的原生夹取通道；测试注入假实现（真实通道需要 Windows runner）。
  final CursorClip cursorClip;

  /// 端点配置的三层来源。null = 不读写配置（widget 测试与旧调用点保持原行为）。
  final EndpointStore? endpointStore;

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
  late final TextEditingController _hostController;
  late final TextEditingController _portController;
  late final TextEditingController _codeController;

  /// 当前解析出的端点；null 表示还没读到或读取失败（见 [_endpointError]）。
  ResolvedEndpoint? _resolved;
  String? _endpointError;
  String? _persistWarning;

  @override
  void initState() {
    super.initState();
    final PairingController? external = widget.controller;
    _ownsController = external == null;
    _controller =
        external ?? PairingController(gateway: widget.gateway, timeout: widget.timeout);
    _hostController = TextEditingController(text: _controller.host);
    _portController = TextEditingController(text: _controller.port);
    _codeController = TextEditingController(text: _controller.code);
    if (widget.endpointStore != null) {
      // 即使走 NYCDESK_AUTOCONNECT，也必须先把配置里的 pin 读进来：地址可以被命令行覆盖，
      // 身份（pin）不行——没有 pin 就没有身份证据，连接会被拒绝（2026-12-01 起不再退回明文）。
      unawaited(_bootstrap());
    } else if (widget.autoHost != null && widget.autoPort != null) {
      _applyAutoConnect();
    }
  }

  /// 先取端点配置（至少取到 pin），再决定是否按 AUTOCONNECT 自动拨号。
  Future<void> _bootstrap() async {
    final bool autoConnect = widget.autoHost != null && widget.autoPort != null;
    // NYCDESK_AUTOCONNECT 是显式覆盖：地址不该被配置文件改回去，但 pin 仍从配置来。
    await _loadEndpoint(fillForm: !autoConnect);
    if (!mounted || !autoConnect) {
      return;
    }
    _applyAutoConnect();
  }

  void _applyAutoConnect() {
    _controller.updateHost(widget.autoHost!);
    _controller.updatePort(widget.autoPort!);
    _controller.updateCode(widget.autoCode ?? '');
    // 自动连接没给 code = 期望「不启用 SRP」。必须显式豁免校验，否则空码会被
    // validateCode 拦下、自动连接根本不发起（此前的做法是填占位 '000000'，
    // 但那会让客户端对未开 --require-code 的 host 发起 SRP 并超时）。
    _controller.allowEmptyCode = (widget.autoCode == null || widget.autoCode!.isEmpty);
    _hostController.text = widget.autoHost!;
    _portController.text = widget.autoPort!;
    _codeController.text = widget.autoCode ?? '';
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) unawaited(_controller.submit());
    });
  }

  /// 解析三层来源并回填表单。
  ///
  /// 三层都没有可用端点时把地址**清空**并报错：绝不留一个内置局域网地址当兜底
  /// （那会让「其实没配置」表现为「连不上某台机器」，排查方向整个跑偏）。
  Future<void> _loadEndpoint({bool fillForm = true}) async {
    final EndpointStore? store = widget.endpointStore;
    if (store == null) {
      return;
    }
    try {
      final ResolvedEndpoint resolved = await store.load();
      if (!mounted) {
        return;
      }
      // 身份来自签名 manifest；拿不到就不连（fail-closed），与"地址未配置"同等对待。
      final ResolvedTrustAndEndpoint trusted = await _requireTrust(resolved);
      setState(() {
        _resolved = trusted.endpoint;
        _endpointError = null;
      });
      // 会话身份跟随 manifest 的 session_pins（桌面表单没有 pin 输入框，见 docs §4.2）；
      // 信令的 pins 与会话的 session_pins 是两张证书，这里只把后者交给会话通道。
      _controller.updateSessionPins(trusted.merged.sessionPins, trusted.pinSourceLabel);
      if (!fillForm) {
        return;
      }
      _controller.updateHost(trusted.endpoint.spec.host);
      _controller.updatePort(trusted.endpoint.spec.port.toString());
      _hostController.text = trusted.endpoint.spec.host;
      _portController.text = trusted.endpoint.spec.port.toString();
    } on EndpointConfigException catch (error) {
      if (!mounted) {
        return;
      }
      setState(() {
        _resolved = null;
        _endpointError = error.message;
      });
      _controller.updateSessionPins(const <String>[], null);
      if (!fillForm) {
        return;
      }
      _controller.updateHost('');
      _controller.updatePort('');
      _hostController.text = '';
      _portController.text = '';
    } on ManifestTrustException catch (error) {
      // 信任失败 = 没有可信的服务端身份。这里把地址也清空并如实报错：
      // 「地址有了、身份没有」最容易变成"先连上再说"，而那正是要拦住的。
      if (!mounted) {
        return;
      }
      setState(() {
        _resolved = null;
        _endpointError = '没有可信的服务端身份：$error';
      });
      _controller.updateSessionPins(const <String>[], null);
      _controller.updateHost('');
      _controller.updatePort('');
      _hostController.text = '';
      _portController.text = '';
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

  /// 提交前把用户填写的地址持久化：下次启动仍是它。
  ///
  /// 与配置层相同时**删除**用户层，让运维后来下发的地址重新生效——把配置层的值抄进用户层，
  /// 会让那条过期的用户层永久压住新配置。
  Future<void> _onSubmit() async {
    final EndpointStore? store = widget.endpointStore;
    final ResolvedEndpoint? resolved = _resolved;
    final String host = _hostController.text.trim();
    final int? port = int.tryParse(_portController.text.trim());
    if (store != null &&
        resolved != null &&
        PairingController.validateHost(host) == null &&
        port != null &&
        PairingController.validatePort('$port') == null) {
      try {
        if (host == resolved.spec.host && port == resolved.spec.port) {
          await store.clearUser();
        } else {
          await store.saveUser(EndpointSpec(host: host, port: port));
        }
        await _loadEndpoint();
      } on FileSystemException catch (error) {
        // 保存失败不该拦住连接，但要如实说「这次不会被记住」。
        if (mounted) {
          setState(() => _persistWarning = '地址未能保存到本地：${error.osError?.message ?? error.message}');
        }
      }
    }
    await _controller.submit();
  }

  /// 删除用户层 = 恢复配置默认。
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

  /// 地址当前实际来自哪一层：表单与配置层不同 → 用户填写。
  EndpointSource _currentSource(ResolvedEndpoint resolved) {
    final String host = _hostController.text.trim();
    final int? port = int.tryParse(_portController.text.trim());
    if (host == resolved.spec.host && port == resolved.spec.port) {
      return resolved.source;
    }
    return EndpointSource.user;
  }

  @override
  void didUpdateWidget(PairingPage oldWidget) {
    super.didUpdateWidget(oldWidget);
    // 设置页保存了新的端点 → 重新读一次，否则表单还停在上一个地址。
    if (oldWidget.endpointRevision != widget.endpointRevision &&
        widget.endpointStore != null) {
      unawaited(_loadEndpoint());
    }
  }

  @override
  void dispose() {
    _hostController.dispose();
    _portController.dispose();
    _codeController.dispose();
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
    final Widget body = Center(
      child: SingleChildScrollView(
        padding: const EdgeInsets.all(24),
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 960),
          child: Row(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: <Widget>[
              Expanded(child: _buildPairingCard(theme)),
              const SizedBox(width: 24),
              Expanded(child: _buildInfoCard(theme)),
            ],
          ),
        ),
      ),
    );
    if (widget.embedded) {
      // 壳已经提供了导航与状态条：这里只交内容，避免出现两条 AppBar。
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
                        color: active ? const Color(0xFFFF8A80) : null),
                    label: Text(active ? '正在被控' : '被控端'),
                    onPressed: () => Navigator.of(context).push(
                      MaterialPageRoute<void>(
                        builder: (_) => ControlledPage(controller: widget.controlled!),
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

  Widget _buildPairingCard(ThemeData theme) {
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Text('连接到被控端', style: theme.textTheme.titleLarge),
            const SizedBox(height: 8),
            _buildEndpointOrigin(theme),
            const SizedBox(height: 8),
            _field(
              fieldKey: const Key('pairingHostField'),
              controller: _hostController,
              label: '主机地址',
              // 提示串不给具体地址：默认值来自端点配置（内置默认 / endpoint.json / 上次填写）。
              hint: '来自端点配置',
              errorText: _controller.hostError,
              enabled: !_controller.busy,
              onChanged: _controller.updateHost,
            ),
            const SizedBox(height: 12),
            _field(
              fieldKey: const Key('pairingPortField'),
              controller: _portController,
              label: '端口',
              hint: '来自端点配置',
              errorText: _controller.portError,
              enabled: !_controller.busy,
              keyboardType: TextInputType.number,
              onChanged: _controller.updatePort,
            ),
            const SizedBox(height: 12),
            _field(
              fieldKey: const Key('pairingCodeField'),
              controller: _codeController,
              label: '配对码（6 位数字）',
              hint: '123456',
              errorText: _controller.codeError,
              enabled: !_controller.busy,
              keyboardType: TextInputType.number,
              maxLength: 6,
              inputFormatters: <TextInputFormatter>[FilteringTextInputFormatter.digitsOnly],
              onChanged: _controller.updateCode,
            ),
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
                  onPressed: _controller.busy ? null : _onSubmit,
                  child: Text(_controller.busy ? '连接中…' : '连接'),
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
          ],
        ),
      ),
    );
  }

  /// 界面必须显示「当前实际生效的是哪一级」：地址与 pin 分成两个来源显示。
  ///
  /// 两者不同源正是「连不上」最难查的一类——用户改了地址、pin 还是配置层那份，
  /// 握手必然被证书校验拒掉，而界面上只有一个地址看不出来。
  Widget _buildEndpointOrigin(ThemeData theme) {
    final String? error = _endpointError;
    if (error != null) {
      return Text(
        key: const Key('endpointOriginError'),
        '没有可用的信令端点：$error',
        style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
      );
    }
    final ResolvedEndpoint? resolved = _resolved;
    if (resolved == null) {
      return Text(key: const Key('endpointOriginText'), '端点来源：读取中…', style: theme.textTheme.bodySmall);
    }
    final EndpointSource source = _currentSource(resolved);
    final int? port = int.tryParse(_portController.text.trim());
    final String addr = source == EndpointSource.user
        ? '${_hostController.text.trim()}:${port?.toString() ?? '?'}'
        : resolved.spec.addr;
    final String? warning = _persistWarning;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: <Widget>[
        Row(
          children: <Widget>[
            Expanded(
              child: Text(
                key: const Key('endpointOriginText'),
                '端点来源：${source.label} · 身份（pin）来源：${resolved.pinSource.label} · $addr',
                style: theme.textTheme.bodySmall,
              ),
            ),
            TextButton(
              key: const Key('endpointResetButton'),
              onPressed: _controller.busy ? null : _resetEndpoint,
              child: const Text('恢复配置默认'),
            ),
          ],
        ),
        if (warning != null)
          Text(
            key: const Key('endpointPersistWarning'),
            warning,
            style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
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
            : '${pairingErrorMessage(wire!)}${_identityMismatchHint(wire)}',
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

  /// 连接前能说清的**会话身份**事实：有几条、来自哪一层。没有时明说连不上。
  ///
  /// 这里只报 `session_pins`：信令的 `pins` 证明不了会话对端是谁（两张不同的证书）。
  String _pinSummary() {
    final ResolvedEndpoint? resolved = _resolved;
    if (resolved == null) {
      return '读取端点配置中…';
    }
    if (resolved.spec.sessionPins.isEmpty) {
      return '会话身份未配置（缺 session_pins）：无法建立 TLS 会话通道，连接会被拒绝';
    }
    return '${resolved.spec.sessionPins.length} 条 · 来源：${resolved.sessionPinSource.label}';
  }

  Widget _buildInfoCard(ThemeData theme) {
    return Card(
      key: const Key('pairingStaticInfo'),
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text('设备与安全信息', style: theme.textTheme.titleLarge),
            const SizedBox(height: 16),
            const _InfoRow(label: '设备发现', value: '未发现设备（待原生后端）'),
            // 这两行是**连接前的事实**：会话通道默认 TLS 1.3，pin 从端点配置来。
            // 真正连上之后是否真的加密，由会话页那一行传输状态负责（它读拨号层的返回值）。
            const _InfoRow(label: '会话通道', value: 'TLS 1.3（握手时以 pin 校验服务端证书）'),
            _InfoRow(label: 'pin（身份）', value: _pinSummary()),
            const _InfoRow(label: '配对码', value: '6 位数字，TTL 10 分钟'),
            const SizedBox(height: 12),
            Text(
              'FFI v1 已接线：连接走 nycdesk_ffi.dll 的既有会话 runner；'
              '远端画面纹理的引擎注册仍为 PARTIAL（详见 docs/desktop-ffi-v1.md）。',
              style: theme.textTheme.bodySmall,
            ),
          ],
        ),
      ),
    );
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
  const _InfoRow({required this.label, required this.value});

  final String label;
  final String value;

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 6),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          SizedBox(width: 88, child: Text(label)),
          Expanded(child: Text(value)),
        ],
      ),
    );
  }
}
