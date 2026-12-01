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
import '../session/effective_settings.dart';

class SessionDiagnosticsOverlay extends StatelessWidget {
  const SessionDiagnosticsOverlay({
    super.key,
    required this.session,
    this.live,
    this.quality,
  });

  final SessionSummary session;
  final SessionLiveState? live;

  /// 「设置 / 生效 / 编码器输出 / 实际发送」与自适应目标；null = 本会话还没上报。
  final QualityDiagnosticsData? quality;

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
      if (quality != null) ...quality!.rows,
    ];
    return IgnorePointer(
      child: DiagnosticsPanel(rows: rows, warns: quality?.warns ?? const <String>{}),
    );
  }
}

/// 应用级诊断（被控宿主 + 本端状态）。与 [SessionDiagnosticsOverlay] 共用面板样式。
class AppDiagnosticsOverlay extends StatelessWidget {
  const AppDiagnosticsOverlay({
    super.key,
    required this.controlled,
    this.session,
    this.quality,
  });

  final ControlledSessionController controlled;
  final SessionSummary? session;

  /// 被控端的「设置 / 生效 / 编码器输出 / 实际发送」四联对比。
  final QualityDiagnosticsData? quality;

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: controlled,
      builder: (BuildContext context, Widget? _) {
        final List<(String, String)> rows = <(String, String)>[
          ('被控', controlledPhaseLabel(controlled.phase)),
          ('被控端口', controlled.port?.toString() ?? '—'),
          ('注入条数', '${controlled.appliedInputs}'),
          if (controlled.sessionPin != null)
            ('会话 pin', '${controlled.sessionPin!.substring(0, 16)}…'),
          if (controlled.lastHostError != null) ('宿主 stderr', controlled.lastHostError!),
          if (session != null) ('会话对端', '${session!.host}:${session!.port}'),
          if (quality != null) ...quality!.rows,
        ];
        return IgnorePointer(
          child: DiagnosticsPanel(rows: rows, warns: quality?.warns ?? const <String>{}),
        );
      },
    );
  }
}

/// 叠加层面板本体：半透明底 + 等宽小字，深浅两种主题下都能读。
class DiagnosticsPanel extends StatelessWidget {
  const DiagnosticsPanel({super.key, required this.rows, this.warns = const <String>{}});

  final List<(String, String)> rows;

  /// 需要标黄的标签：值本身已经写明差异原因，标黄只是让它在二十行里跳出来。
  final Set<String> warns;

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
                    // 标黄用底色而不是只改字色：深浅主题下太浅的颜色都会读不出来，
                    // 而"对不上"这件事必须一眼看见。
                    child: Container(
                      key: warns.contains(label) ? Key('diagnosticsWarn_$label') : null,
                      decoration: warns.contains(label)
                          ? BoxDecoration(
                              color: scheme.tertiaryContainer,
                              borderRadius: BorderRadius.circular(3),
                            )
                          : null,
                      padding: warns.contains(label)
                          ? const EdgeInsets.symmetric(horizontal: 3)
                          : EdgeInsets.zero,
                      child: Text(
                        value,
                        style: theme.textTheme.labelSmall?.copyWith(
                          fontFamily: 'monospace',
                          color: warns.contains(label)
                              ? scheme.onTertiaryContainer
                              : scheme.onSurface,
                        ),
                      ),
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
