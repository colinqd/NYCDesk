import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../native/cursor_clip.dart';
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
  });

  final PairingGateway gateway;
  final Duration timeout;

  /// 进程启动时自动连接目标（NYCDESK_AUTOCONNECT）；测试/默认路径为 null。
  final String? autoHost;
  final String? autoPort;
  final String? autoCode;

  /// 鼠标锁定的原生夹取通道；测试注入假实现（真实通道需要 Windows runner）。
  final CursorClip cursorClip;

  @override
  State<PairingPage> createState() => _PairingPageState();
}

class _PairingPageState extends State<PairingPage> {
  late final PairingController _controller;
  late final TextEditingController _hostController;
  late final TextEditingController _portController;
  late final TextEditingController _codeController;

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
    }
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
            const SizedBox(height: 16),
            _field(
              fieldKey: const Key('pairingHostField'),
              controller: _hostController,
              label: '主机地址',
              hint: '192.168.1.10',
              errorText: _controller.hostError,
              enabled: !_controller.busy,
              onChanged: _controller.updateHost,
            ),
            const SizedBox(height: 12),
            _field(
              fieldKey: const Key('pairingPortField'),
              controller: _portController,
              label: '端口',
              hint: '3389',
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
                  onPressed: _controller.busy ? null : _controller.submit,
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
                    onPressed: _controller.retry,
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

  Widget _buildErrorBox(ThemeData theme) {
    final bool timeout = _controller.failureKind == PairingFailureKind.timeout;
    return Container(
      key: const Key('pairingErrorText'),
      margin: const EdgeInsets.only(top: 8),
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: theme.colorScheme.errorContainer,
        borderRadius: BorderRadius.circular(8),
      ),
      child: Text(
        timeout ? '连接超时，请检查地址与配对码后重试' : pairingErrorMessage(_controller.errorWire!),
        style: TextStyle(color: theme.colorScheme.onErrorContainer),
      ),
    );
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
