// 被控端页面：本机用户的唯一授权入口，以及「现在是否在被控」的常驻面板。
//
// 这里只做三件事：显式发起、把对方需要的三样东西（端口 / 配对码 / 会话 pin）摆出来、
// 一键断开。不做设置、不做白名单、不做常驻开关 —— 默认关闭才是安全默认。

import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'controlled_session_controller.dart';

class ControlledPage extends StatelessWidget {
  const ControlledPage({super.key, required this.controller, this.embedded = false});

  final ControlledSessionController controller;

  /// 嵌在应用壳里：不画自己的 Scaffold/AppBar（壳负责导航与状态条）。
  final bool embedded;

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
                    const SizedBox(height: 16),
                    _buildSessionCard(context),
                    const SizedBox(height: 16),
                    Text(
                      '被控只能由你在这里发起：App 启动时不会被控、远端也无法唤起它。'
                      '授权不做持久化——重启 App 即回到未被控。断开后宿主进程立即结束，'
                      '本机不再监听任何端口。',
                      style: Theme.of(context).textTheme.bodySmall,
                    ),
                  ],
                ),
              ),
            ),
          );
        },
    );
    if (embedded) {
      return body;
    }
    return Scaffold(
      appBar: AppBar(title: const Text('NYCDesk · 被控端')),
      body: body,
    );
  }

  Widget _buildSessionCard(BuildContext context) {
    final ControlledPhase phase = controller.phase;
    if (phase != ControlledPhase.waiting && phase != ControlledPhase.controlling) {
      return const SizedBox.shrink();
    }
    return Card(
      key: const Key('controlledConnectionCard'),
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text('把这个告诉控制端', style: Theme.of(context).textTheme.titleMedium),
            const SizedBox(height: 4),
            Text(
              '对方用「连接与配对」连进来，三样缺一不可。',
              style: Theme.of(context).textTheme.bodySmall,
            ),
            const SizedBox(height: 12),
            _valueRow(context, '配对码', controller.pairCode ?? '', const Key('controlledPairCode'),
                mono: true),
            const SizedBox(height: 8),
            _valueRow(context, '端口', '${controller.port ?? ''}', const Key('controlledPort'),
                copyable: false),
            const SizedBox(height: 8),
            _valueRow(context, '会话 pin', controller.sessionPin ?? '（等待证书就绪）',
                const Key('controlledPin')),
          ],
        ),
      ),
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
            style: mono
                ? const TextStyle(fontFamily: 'monospace', fontSize: 22, letterSpacing: 6)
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

class _StatusCard extends StatelessWidget {
  const _StatusCard({required this.controller});

  final ControlledSessionController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ControlledPhase phase = controller.phase;
    final _StatusStyle style = _styleFor(theme, phase);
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
                    style: theme.textTheme.titleLarge?.copyWith(color: style.foreground),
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
            const SizedBox(height: 16),
            _buildAction(context, phase),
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
          onPressed: () => unawaited(controller.allow()),
        );
      case ControlledPhase.starting:
        return const Row(
          children: <Widget>[
            SizedBox(width: 18, height: 18, child: CircularProgressIndicator(strokeWidth: 2)),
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
          label: Text(phase == ControlledPhase.controlling ? '立即断开' : '一键断开（取消等待）'),
          onPressed: () => unawaited(controller.deny()),
        );
      case ControlledPhase.stopping:
        return const Row(
          children: <Widget>[
            SizedBox(width: 18, height: 18, child: CircularProgressIndicator(strokeWidth: 2)),
            SizedBox(width: 12),
            Text('正在断开…'),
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

_StatusStyle _styleFor(ThemeData theme, ControlledPhase phase) {
  switch (phase) {
    case ControlledPhase.idle:
      return _StatusStyle(
        title: '未被控',
        detail: '本机不监听任何端口，也不接受远程控制。',
        icon: Icons.shield_outlined,
        background: theme.cardColor,
        foreground: theme.colorScheme.onSurface,
      );
    case ControlledPhase.starting:
      return _StatusStyle(
        title: '正在启动被控能力',
        detail: '宿主进程正在启动；在这一步之前没有任何端口被打开。',
        icon: Icons.hourglass_top,
        background: theme.cardColor,
        foreground: theme.colorScheme.onSurface,
      );
    case ControlledPhase.waiting:
      // 走主题的 container 角色：写死的浅绿字在浅色主题下等于看不见。
      return _StatusStyle(
        title: '等待连接（已授权）',
        detail: '端口已打开，还没有主控端接入。不需要了就一键断开。',
        icon: Icons.wifi_tethering,
        background: theme.colorScheme.secondaryContainer,
        foreground: theme.colorScheme.onSecondaryContainer,
      );
    case ControlledPhase.controlling:
      return _StatusStyle(
        title: '正在被控制',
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
  const ControlledIndicator({super.key, required this.controller, required this.child});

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
                color: controlling ? const Color(0xFFB3261E) : const Color(0xFF5D4200),
                child: SizedBox(
                  width: double.infinity,
                  child: Padding(
                    padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 6),
                    child: Row(
                      children: <Widget>[
                        Icon(
                          controlling ? Icons.warning_amber_rounded : Icons.wifi_tethering,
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
                            key: controller.isBeingControlled
                                ? const Key('controlledIndicatorControlling')
                                : const Key('controlledIndicatorWaiting'),
                            style: const TextStyle(color: Colors.white, fontSize: 12),
                            overflow: TextOverflow.ellipsis,
                          ),
                        ),
                        TextButton(
                          key: const Key('controlledIndicatorStop'),
                          onPressed: () => unawaited(controller.deny()),
                          child: const Text('断开', style: TextStyle(color: Colors.white)),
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
