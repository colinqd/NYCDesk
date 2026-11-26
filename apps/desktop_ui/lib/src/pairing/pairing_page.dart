import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../native/cursor_clip.dart';
import '../../protocol/gen/errors_gen.dart';
import '../endpoint/endpoint_config.dart';
import '../session/session_shell_page.dart';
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
  });

  final PairingGateway gateway;
  final Duration timeout;

  /// 进程启动时自动连接目标（NYCDESK_AUTOCONNECT）；测试/默认路径为 null。
  final String? autoHost;
  final String? autoPort;
  final String? autoCode;

  /// 鼠标锁定的原生夹取通道；测试注入假实现（真实通道需要 Windows runner）。
  final CursorClip cursorClip;

  /// 端点配置的三层来源。null = 不读写配置（widget 测试与旧调用点保持原行为）。
  final EndpointStore? endpointStore;

  @override
  State<PairingPage> createState() => _PairingPageState();
}

class _PairingPageState extends State<PairingPage> {
  late final PairingController _controller;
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
    _controller = PairingController(gateway: widget.gateway, timeout: widget.timeout);
    _hostController = TextEditingController(text: _controller.host);
    _portController = TextEditingController(text: _controller.port);
    _codeController = TextEditingController(text: _controller.code);
    if (widget.autoHost != null && widget.autoPort != null) {
      _controller.updateHost(widget.autoHost!);
      _controller.updatePort(widget.autoPort!);
      _controller.updateCode(widget.autoCode ?? '000000');
      _hostController.text = widget.autoHost!;
      _portController.text = widget.autoPort!;
      _codeController.text = widget.autoCode ?? '000000';
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted) unawaited(_controller.submit());
      });
    } else if (widget.endpointStore != null) {
      // NYCDESK_AUTOCONNECT 是显式覆盖，不该被配置文件改回去；其余情况按三层来源取地址。
      unawaited(_loadEndpoint());
    }
  }

  /// 解析三层来源并回填表单。
  ///
  /// 三层都没有可用端点时把地址**清空**并报错：绝不留一个内置局域网地址当兜底
  /// （那会让「其实没配置」表现为「连不上某台机器」，排查方向整个跑偏）。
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
      setState(() {
        _resolved = resolved;
        _endpointError = null;
      });
      _controller.updateHost(resolved.spec.host);
      _controller.updatePort(resolved.spec.port.toString());
      _hostController.text = resolved.spec.host;
      _portController.text = resolved.spec.port.toString();
    } on EndpointConfigException catch (error) {
      if (!mounted) {
        return;
      }
      setState(() {
        _resolved = null;
        _endpointError = error.message;
      });
      _controller.updateHost('');
      _controller.updatePort('');
      _hostController.text = '';
      _portController.text = '';
    }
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
  void dispose() {
    _hostController.dispose();
    _portController.dispose();
    _codeController.dispose();
    _controller.dispose();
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
            live: _controller.live,
            onDisconnect: _controller.disconnect,
            onInput: _controller.sendInput,
            onText: _controller.sendText,
            cursorClip: widget.cursorClip,
            relativePointer: widget.gateway.relativePointer,
          );
        }
        return _buildForm(context);
      },
    );
  }

  Widget _buildForm(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Scaffold(
      appBar: AppBar(title: const Text('NYCDesk · 连接与配对')),
      body: Center(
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
      ),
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
            ? '连接超时，请检查地址与配对码后重试'
            : '${pairingErrorMessage(wire!)}${_identityMismatchHint(wire)}',
        style: TextStyle(color: theme.colorScheme.onErrorContainer),
      ),
    );
  }

  /// 证书/pin 被拒时，若地址与身份来自不同层级，必须明说病根。
  ///
  /// 只报 pin 不匹配会让运维去查 pin，而真实原因是「改了地址没换身份」——pin 是证书公钥的
  /// 指纹，换服务器必然换 pin。桌面端的 FFI v1 把证书拒绝统一映射成 AUTH_FAILED，
  /// 所以这里按「认证类错误 + 两个来源不同」判定，而不是去猜某个传输层字符串。
  String _identityMismatchHint(String wire) {
    final ResolvedEndpoint? resolved = _resolved;
    if (resolved == null) {
      return '';
    }
    if (wire != ProtocolErrorCode.authFailed.wire) {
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
            const _InfoRow(label: 'TLS 版本', value: '未协商'),
            const _InfoRow(label: 'pin 状态', value: '未设置'),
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
