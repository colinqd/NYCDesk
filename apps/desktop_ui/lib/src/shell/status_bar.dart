// 顶部状态条：一眼回答「现在连上了没有、谁在等我、配对码是多少、对面是谁」。
//
// 状态机做成纯函数（[buildStatusBarSnapshot]）而不是散在 widget 的 if 里：
// 这些组合（连接中 + 正在被控 + 有配对码 + 失败原因）是排障时最常被问到的，
// 必须能逐条断言，而不是靠"看着像"。

import 'package:flutter/material.dart';

import '../controlled/controlled_session_controller.dart';
import '../pairing/pairing_controller.dart';
import '../pairing/pairing_error_text.dart';
import '../pairing/pairing_gateway.dart';

/// 状态条的语气：决定颜色，不影响文案。
enum StatusTone { neutral, progress, ok, warning, error }

/// 连接（会话通道）的五个状态。
///
/// `ended` 与 `idle` 分开：两者都没有活动会话，但 `ended` 是"刚才有过、现在没了"，
/// 用户需要知道**为什么没了**（本端断开 / 对端结束），而 `idle` 只是还没开始。
enum LinkPhase { idle, connecting, connected, failed, ended }

class StatusBarSnapshot {
  const StatusBarSnapshot({
    required this.linkPhase,
    required this.linkValue,
    required this.linkTone,
    required this.controlledValue,
    required this.controlledTone,
    this.linkDetail,
    this.controlledDetail,
    this.pairCode,
    this.sessionPeer,
    this.sessionElapsed,
  });

  final LinkPhase linkPhase;
  final String linkValue;
  final StatusTone linkTone;

  /// 具体原因/对端/传输；null = 没有可补充的事实。
  final String? linkDetail;

  final String controlledValue;
  final StatusTone controlledTone;
  final String? controlledDetail;

  /// 仅在等待配对/被控中时非空——这时它是要念给对方的那个数。
  final String? pairCode;

  final String? sessionPeer;
  final String? sessionElapsed;
}

/// 由两个状态机（连接 / 被控）拼出状态条。
///
/// [endedNote] 是"上一次会话是怎么结束的"（由壳在 connected → idle 的那次跳变时记下）；
/// 没有它就只能说"已断开"，而"为什么断开"正是用户最想知道的。
StatusBarSnapshot buildStatusBarSnapshot({
  required PairingPhase phase,
  required PairingFailureKind failureKind,
  String? errorWire,
  SessionSummary? session,
  DateTime? connectedAt,
  required ControlledPhase controlledPhase,
  String? pairCode,
  int? controlledPort,
  String? controlledFailure,
  String? endedNote,
  DateTime? now,
}) {
  final _Link link = _link(
    phase: phase,
    failureKind: failureKind,
    errorWire: errorWire,
    session: session,
    connectedAt: connectedAt,
    endedNote: endedNote,
    now: now,
  );
  final _Controlled controlled = _controlled(
    phase: controlledPhase,
    pairCode: pairCode,
    port: controlledPort,
    failure: controlledFailure,
  );
  return StatusBarSnapshot(
    linkPhase: link.phase,
    linkValue: link.value,
    linkTone: link.tone,
    linkDetail: link.detail,
    controlledValue: controlled.value,
    controlledTone: controlled.tone,
    controlledDetail: controlled.detail,
    pairCode: controlled.pairCode,
    sessionPeer: link.peer,
    sessionElapsed: link.elapsed,
  );
}

class _Link {
  const _Link(this.phase, this.value, this.tone, {this.detail, this.peer, this.elapsed});

  final LinkPhase phase;
  final String value;
  final StatusTone tone;
  final String? detail;
  final String? peer;
  final String? elapsed;
}

_Link _link({
  required PairingPhase phase,
  required PairingFailureKind failureKind,
  String? errorWire,
  SessionSummary? session,
  DateTime? connectedAt,
  String? endedNote,
  DateTime? now,
}) {
  switch (phase) {
    case PairingPhase.idle:
      final String? note = endedNote;
      if (note != null) {
        // 状态词只留四个（未连接 / 连接中 / 已连接 / 失败）：结束也显示「未连接」。
        // 内部仍用 [LinkPhase.ended] 区分「有过会话、现在结束了」，壳据此把 detail 那行
        // （怎么结束的）显示出来 —— 文字口径统一，不丢信息。
        return _Link(LinkPhase.ended, '未连接', StatusTone.neutral, detail: note);
      }
      return const _Link(
        LinkPhase.idle,
        '未连接',
        StatusTone.neutral,
        // 说清"这条链路是什么"：主控端这一版只有直连，不经过信令服务器。
        detail: '直连（不经信令服务器）：填被控端地址与配对码后连接',
      );
    case PairingPhase.connecting:
      return const _Link(LinkPhase.connecting, '连接中', StatusTone.progress);
    case PairingPhase.connected:
      final String peer = session == null ? '未知对端' : '${session.host}:${session.port}';
      final String? transport = session?.transportLabel;
      final String? elapsed = _elapsed(connectedAt, now);
      return _Link(
        LinkPhase.connected,
        '已连接',
        StatusTone.ok,
        peer: peer,
        elapsed: elapsed,
        detail: transport,
      );
    case PairingPhase.failed:
      final String reason = failureKind == PairingFailureKind.timeout
          ? kPairingTimeoutMessage
          : pairingErrorMessage(errorWire ?? '');
      return _Link(LinkPhase.failed, '失败', StatusTone.error, detail: reason);
  }
}

class _Controlled {
  const _Controlled(this.value, this.tone, {this.detail, this.pairCode});

  final String value;
  final StatusTone tone;
  final String? detail;
  final String? pairCode;
}

_Controlled _controlled({
  required ControlledPhase phase,
  String? pairCode,
  int? port,
  String? failure,
}) {
  final String portText = port == null ? '端口待分配' : '端口 $port';
  switch (phase) {
    case ControlledPhase.idle:
      return const _Controlled('未启动', StatusTone.neutral, detail: '本机不监听任何端口');
    case ControlledPhase.starting:
      return const _Controlled('启动被控中…', StatusTone.progress);
    case ControlledPhase.waiting:
      return _Controlled('等待配对', StatusTone.warning,
          detail: '$portText · 把配对码念给控制端', pairCode: pairCode);
    case ControlledPhase.controlling:
      return _Controlled('正在被控', StatusTone.error,
          detail: '$portText · 远端正在操作本机键鼠', pairCode: pairCode);
    case ControlledPhase.stopping:
      return const _Controlled('正在断开…', StatusTone.progress);
    case ControlledPhase.conflict:
      return _Controlled('被控端被占用', StatusTone.warning,
          detail: failure ?? '本机已有被控端在运行，可在被控页一键重启');
    case ControlledPhase.failed:
      return _Controlled('被控未启动', StatusTone.error,
          detail: failure ?? '原因未上报（详见日志）');
  }
}

/// `mm:ss`，超过一小时用 `h:mm:ss`。null = 还没有起始时间。
String? _elapsed(DateTime? since, DateTime? now) {
  if (since == null || now == null) {
    return null;
  }
  final Duration duration = now.difference(since);
  if (duration.isNegative) {
    return '00:00';
  }
  final String minutes = duration.inMinutes.remainder(60).toString().padLeft(2, '0');
  final String seconds = duration.inSeconds.remainder(60).toString().padLeft(2, '0');
  if (duration.inHours > 0) {
    return '${duration.inHours}:$minutes:$seconds';
  }
  return '$minutes:$seconds';
}

/// 顶部状态条本体。
///
/// 布局刻意用 [Wrap]：窗口最小 900×640，窄一点时两块内容要能换行而不是被裁掉。
class StatusBar extends StatelessWidget {
  const StatusBar({super.key, required this.snapshot});

  final StatusBarSnapshot snapshot;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final String? pairCode = snapshot.pairCode;
    return Material(
      color: theme.colorScheme.surfaceContainerHigh,
      child: Padding(
        padding: const EdgeInsets.fromLTRB(16, 10, 16, 10),
        child: Row(
          crossAxisAlignment: CrossAxisAlignment.center,
          children: <Widget>[
            Expanded(
              child: Wrap(
                spacing: 10,
                runSpacing: 6,
                crossAxisAlignment: WrapCrossAlignment.center,
                children: <Widget>[
                  _Chip(
                    key: const Key('statusLinkChip'),
                    label: '连接',
                    value: snapshot.linkValue,
                    tone: snapshot.linkTone,
                  ),
                  _Chip(
                    key: const Key('statusControlledChip'),
                    label: '被控端',
                    value: snapshot.controlledValue,
                    tone: snapshot.controlledTone,
                  ),
                  if (snapshot.sessionPeer != null)
                    Text(
                      '对端 ${snapshot.sessionPeer}'
                      '${snapshot.sessionElapsed == null ? '' : ' · 已持续 ${snapshot.sessionElapsed}'}',
                      key: const Key('statusSessionPeer'),
                      style: theme.textTheme.bodySmall,
                    ),
                ],
              ),
            ),
            if (pairCode != null) ...<Widget>[
              const SizedBox(width: 16),
              _PairCode(code: pairCode),
            ],
          ],
        ),
      ),
    );
  }
}

class _Chip extends StatelessWidget {
  const _Chip({super.key, required this.label, required this.value, required this.tone});

  final String label;
  final String value;
  final StatusTone tone;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final (Color background, Color foreground) = _tones(theme, tone);
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
      decoration: BoxDecoration(
        color: background,
        borderRadius: BorderRadius.circular(999),
      ),
      child: Text.rich(
        TextSpan(
          children: <InlineSpan>[
            // 不用 alpha 压暗标签：75% 透明度会把对比度从 4.5 以上拉到 3 左右。
            TextSpan(text: '$label ', style: TextStyle(fontWeight: FontWeight.w400)),
            TextSpan(text: value, style: const TextStyle(fontWeight: FontWeight.w600)),
          ],
        ),
        style: theme.textTheme.bodySmall?.copyWith(color: foreground),
      ),
    );
  }
}

/// 色板走主题的 container 角色，两种主题下都保持文字对比度（不用写死深色）。
(Color, Color) _tones(ThemeData theme, StatusTone tone) {
  final ColorScheme scheme = theme.colorScheme;
  switch (tone) {
    case StatusTone.neutral:
      return (scheme.surfaceContainerHighest, scheme.onSurfaceVariant);
    case StatusTone.progress:
      return (scheme.secondaryContainer, scheme.onSecondaryContainer);
    case StatusTone.ok:
      return (scheme.primaryContainer, scheme.onPrimaryContainer);
    case StatusTone.warning:
      return (scheme.tertiaryContainer, scheme.onTertiaryContainer);
    case StatusTone.error:
      return (scheme.errorContainer, scheme.onErrorContainer);
  }
}

class _PairCode extends StatelessWidget {
  const _PairCode({required this.code});

  final String code;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    // 三位一组：口头念「123 456」比念六位连串数字不容易错。
    final String spaced =
        code.length == 6 ? '${code.substring(0, 3)} ${code.substring(3)}' : code;
    return Container(
      key: const Key('statusPairCode'),
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 6),
      decoration: BoxDecoration(
        color: theme.colorScheme.tertiaryContainer,
        borderRadius: BorderRadius.circular(10),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: <Widget>[
          Icon(Icons.pin_outlined, size: 18, color: theme.colorScheme.onTertiaryContainer),
          const SizedBox(width: 8),
          Text(
            spaced,
            style: theme.textTheme.headlineSmall?.copyWith(
              color: theme.colorScheme.onTertiaryContainer,
              fontFamily: 'monospace',
              letterSpacing: 4,
              fontWeight: FontWeight.w600,
            ),
          ),
        ],
      ),
    );
  }
}
