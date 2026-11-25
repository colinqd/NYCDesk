import 'dart:math' as math;

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart';
import '../pairing/pairing_gateway.dart';

/// 会话只读展示壳：无会话状态机。
///
/// 视频区在 `textureId != null` 时挂载真实 `Texture(textureId:)`：
/// `textureRegistered == true` 时 id 来自引擎注册，`false` 时是 DLL token 占位并显示
/// PARTIAL 提示（注册失败/平台端未接入，docs/desktop-ffi-v1.md §8）。
class SessionShellPage extends StatelessWidget {
  const SessionShellPage({
    super.key,
    required this.session,
    required this.onDisconnect,
    this.onInput,
  });

  final SessionSummary session;
  final VoidCallback onDisconnect;

  /// 主控端输入注入回调；null（模拟会话/测试）时输入板显示但禁用。
  final int Function(DesktopInputEvent)? onInput;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final bool inputEnabled = !session.simulated &&
        session.nativeBacked &&
        session.sessionRunning &&
        onInput != null;
    return Scaffold(
      key: const Key('sessionShellPage'),
      appBar: AppBar(title: const Text('NYCDesk · 会话')),
      body: Center(
        child: SingleChildScrollView(
          padding: const EdgeInsets.all(24),
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 960),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: <Widget>[
                if (session.simulated)
                  Container(
                    key: const Key('sessionSimulatedBanner'),
                    margin: const EdgeInsets.only(bottom: 16),
                    padding: const EdgeInsets.all(12),
                    decoration: BoxDecoration(
                      color: theme.colorScheme.tertiaryContainer,
                      borderRadius: BorderRadius.circular(8),
                    ),
                    child: Text(
                      '模拟数据，未建立真实连接（界面预览）',
                      style: TextStyle(color: theme.colorScheme.onTertiaryContainer),
                    ),
                  ),
                Card(
                  key: const Key('sessionMetaCard'),
                  child: ListTile(
                    leading: const Icon(Icons.computer),
                    title: Text('${session.host}:${session.port}'),
                    subtitle: Text(
                      '${session.deviceName} · TLS ${session.tlsVersion} · pin ${session.pinStatus}'
                      '${_textureSummary()}',
                    ),
                  ),
                ),
                const SizedBox(height: 12),
                Wrap(
                  spacing: 8,
                  runSpacing: 8,
                  children: <Widget>[
                    Chip(
                      key: const Key('sessionStatusChip'),
                      label: Text(
                        session.sessionRunning ? '会话进行中' : '会话已结束（一轮握手）',
                      ),
                    ),
                    if (session.persistent)
                      const Chip(
                        key: Key('sessionPersistentChip'),
                        label: Text('常驻会话 · 可取消'),
                      ),
                  ],
                ),
                const SizedBox(height: 12),
                SessionVideoDock(
                  textureId: session.textureId,
                  textureRegistered: session.textureRegistered,
                ),
                const SizedBox(height: 16),
                SessionInputPad(
                  enabled: inputEnabled,
                  onInput: onInput ?? (DesktopInputEvent _) => nycdeskErrUnsupported,
                ),
                const SizedBox(height: 16),
                Card(
                  key: const Key('sessionStatsPlaceholder'),
                  child: const Padding(
                    padding: EdgeInsets.all(16),
                    child: Wrap(
                      spacing: 24,
                      runSpacing: 8,
                      children: <Widget>[
                        Text('帧率：—'),
                        Text('码率：—'),
                        Text('RTT：—'),
                        Text('丢帧：—'),
                      ],
                    ),
                  ),
                ),
                const SizedBox(height: 24),
                Align(
                  alignment: Alignment.centerRight,
                  child: FilledButton.icon(
                    key: const Key('sessionDisconnectButton'),
                    onPressed: onDisconnect,
                    icon: const Icon(Icons.link_off),
                    label: const Text('断开连接'),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }

  String _textureSummary() {
    if (!session.nativeBacked) {
      return '';
    }
    final int? id = session.textureId;
    return id == null ? ' · FFI 纹理未创建' : ' · FFI 纹理 #$id';
  }
}

/// 视频区：有纹理就挂 [Texture]，没有就显示占位。
///
/// 用 [LayoutBuilder] 按可视宽度算 16:9，并限制最大高度 480；窗口缩放时不会溢出
/// （widget 测试覆盖 1280/600/360 三档宽度）。
class SessionVideoDock extends StatelessWidget {
  const SessionVideoDock({
    super.key,
    required this.textureId,
    required this.textureRegistered,
  });

  final int? textureId;
  final bool textureRegistered;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return LayoutBuilder(
      builder: (BuildContext context, BoxConstraints constraints) {
        final double available = constraints.maxWidth.isFinite ? constraints.maxWidth : 960;
        final double height = math.min(available * 9 / 16, 480);
        final double width = math.min(available, height * 16 / 9);
        return Center(
          child: SizedBox(
            width: width,
            height: height,
            child: DecoratedBox(
              decoration: BoxDecoration(
                color: Colors.black,
                borderRadius: BorderRadius.circular(12),
              ),
              child: ClipRRect(
                borderRadius: BorderRadius.circular(12),
                child: _buildContent(theme),
              ),
            ),
          ),
        );
      },
    );
  }

  Widget _buildContent(ThemeData theme) {
    final int? id = textureId;
    if (id == null) {
      return Container(
        key: const Key('videoPlaceholder'),
        alignment: Alignment.center,
        color: theme.colorScheme.surfaceContainerHighest,
        child: const Padding(
          padding: EdgeInsets.all(16),
          child: Text(
            '原生纹理尚未创建（FFI 已就绪；远端画面待会话落帧）',
            textAlign: TextAlign.center,
          ),
        ),
      );
    }
    return Stack(
      fit: StackFit.expand,
      children: <Widget>[
        Texture(
          key: const Key('sessionTexture'),
          textureId: id,
          filterQuality: FilterQuality.low,
        ),
        Positioned(
          top: 8,
          left: 8,
          child: Container(
            key: Key(textureRegistered ? 'sessionTextureActive' : 'sessionTexturePending'),
            padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
            decoration: BoxDecoration(
              color: Colors.black54,
              borderRadius: BorderRadius.circular(6),
            ),
            child: Text(
              textureRegistered ? '原生纹理已注册' : '原生纹理待引擎注册（PARTIAL）',
              style: const TextStyle(color: Colors.white70, fontSize: 12),
            ),
          ),
        ),
      ],
    );
  }
}

/// 主控端输入板：鼠标区（坐标归一 0..10000）+ 常用按键。
///
/// 只把 UI 手势翻译成 [DesktopInputEvent] 并回调，不碰 FFI/网络；
/// 会话未连接时所有入口禁用（按钮 onPressed=null、Listener 回调=null）。
class SessionInputPad extends StatelessWidget {
  const SessionInputPad({
    super.key,
    required this.enabled,
    required this.onInput,
  });

  final bool enabled;
  final int Function(DesktopInputEvent) onInput;

  // scan_code 采用 PC/AT Set-1 make code，与 CLI 的 A=0x1E 口径一致。
  static const List<_KeySpec> _keySpecs = <_KeySpec>[
    _KeySpec('←', 'ArrowLeft', 0x4B),
    _KeySpec('↓', 'ArrowDown', 0x50),
    _KeySpec('↑', 'ArrowUp', 0x48),
    _KeySpec('→', 'ArrowRight', 0x4D),
    _KeySpec('Enter', 'Enter', 0x1C),
    _KeySpec('Esc', 'Escape', 0x01),
    _KeySpec('Space', 'Space', 0x39),
    _KeySpec('A', 'A', 0x1E),
    _KeySpec('W', 'W', 0x11),
    _KeySpec('S', 'S', 0x1F),
    _KeySpec('D', 'D', 0x20),
    _KeySpec('Ctrl', 'Ctrl', 0x1D),
    _KeySpec('Shift', 'Shift', 0x2A),
    _KeySpec('Alt', 'Alt', 0x38),
  ];

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Card(
      key: const Key('sessionInputPad'),
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              children: <Widget>[
                Icon(Icons.mouse_outlined, size: 18, color: theme.colorScheme.primary),
                const SizedBox(width: 8),
                Text('远程输入', style: theme.textTheme.titleMedium),
                const Spacer(),
                Text(
                  enabled ? '已连接 · 可操作' : '未连接 · 已禁用',
                  style: theme.textTheme.bodySmall,
                ),
              ],
            ),
            const SizedBox(height: 12),
            SizedBox(
              height: 160,
              child: LayoutBuilder(
                builder: (BuildContext context, BoxConstraints constraints) {
                  return Listener(
                    key: const Key('sessionMouseArea'),
                    behavior: HitTestBehavior.opaque,
                    onPointerDown:
                        enabled ? (PointerDownEvent event) => _onDown(event, constraints) : null,
                    onPointerMove:
                        enabled ? (PointerMoveEvent event) => _onMove(event, constraints) : null,
                    onPointerUp: enabled ? (PointerUpEvent _) => _onUp() : null,
                    onPointerCancel: enabled ? (PointerCancelEvent _) => _onUp() : null,
                    onPointerSignal: enabled ? _onSignal : null,
                    child: Container(
                      decoration: BoxDecoration(
                        color: enabled
                            ? theme.colorScheme.surfaceContainerHighest
                            : theme.colorScheme.surfaceContainerLowest,
                        borderRadius: BorderRadius.circular(8),
                        border: Border.all(color: theme.colorScheme.outlineVariant),
                      ),
                      alignment: Alignment.center,
                      child: Text(
                        enabled ? '点击 / 拖动以移动远程鼠标 · 滚轮滚动' : '会话未连接，输入已禁用',
                        style: theme.textTheme.bodySmall,
                      ),
                    ),
                  );
                },
              ),
            ),
            const SizedBox(height: 12),
            Wrap(
              spacing: 8,
              runSpacing: 8,
              children: <Widget>[
                for (final _KeySpec spec in _keySpecs)
                  SizedBox(
                    width: 64,
                    height: 36,
                    child: OutlinedButton(
                      key: Key('sessionKey${spec.name}'),
                      style: OutlinedButton.styleFrom(
                        padding: EdgeInsets.zero,
                        visualDensity: VisualDensity.compact,
                      ),
                      onPressed: enabled ? () => _onKey(spec.scanCode) : null,
                      child: Text(spec.label, style: const TextStyle(fontSize: 12)),
                    ),
                  ),
              ],
            ),
          ],
        ),
      ),
    );
  }

  void _onDown(PointerDownEvent event, BoxConstraints constraints) {
    onInput(const DesktopInputEvent(
      kind: desktopInputMouseButton,
      button: desktopButtonLeft,
      down: true,
    ));
    _onMove(event, constraints);
  }

  void _onMove(PointerEvent event, BoxConstraints constraints) {
    onInput(DesktopInputEvent(
      kind: desktopInputMouseMove,
      xNorm: _normalize(event.localPosition.dx, constraints.maxWidth),
      yNorm: _normalize(event.localPosition.dy, constraints.maxHeight),
    ));
  }

  void _onUp() {
    onInput(const DesktopInputEvent(
      kind: desktopInputMouseButton,
      button: desktopButtonLeft,
      down: false,
    ));
  }

  void _onSignal(PointerSignalEvent event) {
    if (event is! PointerScrollEvent) {
      return;
    }
    final int delta = -(event.scrollDelta.dy).round();
    if (delta == 0) {
      return;
    }
    onInput(DesktopInputEvent(kind: desktopInputMouseWheel, wheel: delta));
  }

  void _onKey(int scanCode) {
    onInput(DesktopInputEvent(kind: desktopInputKey, scanCode: scanCode, down: true));
    onInput(DesktopInputEvent(kind: desktopInputKey, scanCode: scanCode, down: false));
  }

  static int _normalize(double value, double extent) {
    if (!extent.isFinite || extent <= 0) {
      return 0;
    }
    final double ratio = (value / extent).clamp(0.0, 1.0);
    return (ratio * 10000).round().clamp(0, 10000);
  }
}

class _KeySpec {
  const _KeySpec(this.label, this.name, this.scanCode);

  final String label;
  final String name;
  final int scanCode;
}
