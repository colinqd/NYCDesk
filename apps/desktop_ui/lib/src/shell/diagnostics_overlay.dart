// 诊断叠加层：会话画面上的一小块实时指标。
//
// 为什么叠在画面上而不是单独一页：这些数（分辨率、传输方式、输入 RTT、拒收条数）
// 只有在**操作的同时**看才有意义——切到另一页去读，被测的那次点击已经过去了。
//
// 只读、不吃鼠标事件（IgnorePointer）：诊断层不能改变被测行为，
// 否则"打开诊断后操作就正常了"这种假象会浪费掉整轮排查。

import 'package:flutter/material.dart';

import '../controlled/controlled_session_controller.dart';
import '../pairing/pairing_gateway.dart';

class SessionDiagnosticsOverlay extends StatelessWidget {
  const SessionDiagnosticsOverlay({super.key, required this.session, this.live});

  final SessionSummary session;
  final SessionLiveState? live;

  @override
  Widget build(BuildContext context) {
    final SessionLiveState? state = live;
    final int? width = state?.remoteWidth ?? session.remoteWidth;
    final int? height = state?.remoteHeight ?? session.remoteHeight;
    final List<(String, String)> rows = <(String, String)>[
      ('对端', '${session.host}:${session.port}'),
      ('分辨率', width == null || height == null ? '未收到帧' : '$width×$height'),
      ('传输', session.transportLabel),
      ('纹理', '${state?.textureId ?? session.textureId ?? 0}'),
      ('输入 RTT', state == null || state.inputRttMs == 0 ? '—' : '${state.inputRttMs} ms'),
      ('被拒 / 投递失败', '${state?.inputRejected ?? 0} / ${state?.inputDeliveryErrors ?? 0}'),
      if ((state?.displays.length ?? 0) > 1)
        ('目标屏', '${state!.selectedDisplayId}（共 ${state.displays.length} 块）'),
      if (state?.frameError != null) ('帧错误', state!.frameError!),
    ];
    return IgnorePointer(
      child: DiagnosticsPanel(rows: rows),
    );
  }
}

/// 应用级诊断（被控宿主 + 本端状态）。与 [SessionDiagnosticsOverlay] 共用面板样式。
class AppDiagnosticsOverlay extends StatelessWidget {
  const AppDiagnosticsOverlay({super.key, required this.controlled, this.session});

  final ControlledSessionController controlled;
  final SessionSummary? session;

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: controlled,
      builder: (BuildContext context, Widget? _) {
        final List<(String, String)> rows = <(String, String)>[
          ('被控', _phaseLabel(controlled.phase)),
          ('被控端口', controlled.port?.toString() ?? '—'),
          ('注入条数', '${controlled.appliedInputs}'),
          if (controlled.sessionPin != null)
            ('会话 pin', '${controlled.sessionPin!.substring(0, 16)}…'),
          if (controlled.lastHostError != null) ('宿主 stderr', controlled.lastHostError!),
          if (session != null) ('会话对端', '${session!.host}:${session!.port}'),
        ];
        return IgnorePointer(child: DiagnosticsPanel(rows: rows));
      },
    );
  }
}

String _phaseLabel(ControlledPhase phase) {
  switch (phase) {
    case ControlledPhase.idle:
      return '未被控';
    case ControlledPhase.starting:
      return '启动中';
    case ControlledPhase.waiting:
      return '等待配对';
    case ControlledPhase.controlling:
      return '正在被控';
    case ControlledPhase.stopping:
      return '正在断开';
    case ControlledPhase.failed:
      return '失败';
  }
}

/// 叠加层面板本体：半透明底 + 等宽小字，深浅两种主题下都能读。
class DiagnosticsPanel extends StatelessWidget {
  const DiagnosticsPanel({super.key, required this.rows});

  final List<(String, String)> rows;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ColorScheme scheme = theme.colorScheme;
    return Container(
      key: const Key('diagnosticsOverlay'),
      constraints: const BoxConstraints(maxWidth: 340),
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
      decoration: BoxDecoration(
        color: scheme.surface.withValues(alpha: 0.92),
        border: Border.all(color: scheme.outlineVariant),
        borderRadius: BorderRadius.circular(8),
      ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text('诊断', style: theme.textTheme.labelSmall?.copyWith(color: scheme.primary)),
          const SizedBox(height: 4),
          for (final (String label, String value) in rows)
            Padding(
              padding: const EdgeInsets.only(top: 2),
              child: Row(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: <Widget>[
                  SizedBox(
                    width: 96,
                    child: Text(label,
                        style: theme.textTheme.labelSmall
                            ?.copyWith(color: scheme.onSurfaceVariant)),
                  ),
                  Expanded(
                    child: Text(
                      value,
                      style: theme.textTheme.labelSmall
                          ?.copyWith(fontFamily: 'monospace', color: scheme.onSurface),
                    ),
                  ),
                ],
              ),
            ),
        ],
      ),
    );
  }
}
