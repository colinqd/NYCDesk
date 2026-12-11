// 底部状态栏（规格 §2）：一眼回答「现在连上了没有、谁在等我、配对码是多少、对面是谁」。
//
// 状态机做成纯函数（[buildStatusBarSnapshot]）而不是散在 widget 的 if 里：
// 这些组合（连接中 + 正在被控 + 有配对码 + 失败原因）是排障时最常被问到的，
// 必须能逐条断言，而不是靠"看着像"。
//
// NYCD-184 把它从顶部搬到 ycdesk 的位置：白底、上描边、32px、三段
// （连接状态 · 被控状态 · 版本）。搬位置不动语义：同样的快照、同样的四个状态词。

import 'package:flutter/material.dart';

import '../controlled/controlled_session_controller.dart';
import '../pairing/pairing_controller.dart';
import '../pairing/pairing_error_text.dart';
import '../pairing/pairing_gateway.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import 'app_info.dart';

// StatusTone 由组件层定义（徽标与状态栏共用一套语气），这里转出去，
// 让 `import 'status_bar.dart'` 的老调用点与测试照常拿到它。
export '../theme/components.dart' show StatusTone;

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
  /// 失败后仍在后台重试的次数（COL-248）：0 = 没有在重试。明细那行据此写「重试中（第 n 次）」，
  /// 状态词仍然只留四个 —— 重试是"失败还在继续自救"，不是第五种状态。
  int retryAttempt = 0,
  required ControlledPhase controlledPhase,
  /// 本机此刻谁在服务（见 [HostServingStatus]）。只有"外部实例"会改变状态词：
  /// 那时写「未启动 / 本机不监听任何端口」就是在说假话。
  HostServingSource controlledServing = HostServingSource.none,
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
    retryAttempt: retryAttempt,
    now: now,
  );
  final _Controlled controlled = _controlled(
    phase: controlledPhase,
    serving: controlledServing,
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
  int retryAttempt = 0,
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
      return _Link(LinkPhase.failed, '失败', StatusTone.error,
          detail: retryAttempt > 0 ? '重试中（第 $retryAttempt 次）· $reason' : reason);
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
  HostServingSource serving = HostServingSource.none,
  String? pairCode,
  int? port,
  String? failure,
}) {
  final String portText = port == null ? '端口待分配' : '端口 $port';
  switch (phase) {
    case ControlledPhase.idle:
      // 外部宿主在服务时不能写「未启动」：底部状态栏是用户最先看到的那一行，
      // 而手机此刻可能正连着（2026-12-11 现场）。
      if (serving == HostServingSource.external) {
        return _Controlled(
          '在服务（外部）',
          StatusTone.warning,
          detail: '${port == null ? '外部实例在监听' : '端口 $port · 外部实例在监听'} · 不是本 App 起的',
        );
      }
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

/// 底部状态栏本体：连接状态 · 被控状态 · 版本。
///
/// 三段用 [Expanded] 分配而不是固定宽度：最小窗口 900 宽时，右侧的版本号不该被
/// 一段长状态词挤掉，而状态词自己是允许省略号的（完整原因在上面的 detail 行）。
class StatusBar extends StatelessWidget {
  const StatusBar({super.key, required this.snapshot});

  final StatusBarSnapshot snapshot;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final String? pairCode = snapshot.pairCode;
    final String? elapsed = snapshot.sessionElapsed;
    return Container(
      key: const Key('statusBar'),
      height: kStatusbarHeight,
      padding: const EdgeInsets.symmetric(horizontal: 16),
      decoration: BoxDecoration(
        color: theme.colorScheme.surfaceContainerHigh,
        border: Border(top: BorderSide(color: theme.colorScheme.outlineVariant)),
      ),
      child: Row(
        children: <Widget>[
          Flexible(
            child: _Segment(
              key: const Key('statusLinkChip'),
              label: '连接',
              value: elapsed == null ? snapshot.linkValue : '${snapshot.linkValue} $elapsed',
              tone: snapshot.linkTone,
            ),
          ),
          if (snapshot.sessionPeer != null) ...<Widget>[
            const SizedBox(width: 10),
            Flexible(
              child: Text(
                '对端 ${snapshot.sessionPeer}',
                key: const Key('statusSessionPeer'),
                overflow: TextOverflow.ellipsis,
                style: theme.textTheme.bodySmall,
              ),
            ),
          ],
          const SizedBox(width: 16),
          Flexible(
            child: _Segment(
              key: const Key('statusControlledChip'),
              label: '被控',
              value: snapshot.controlledValue,
              tone: snapshot.controlledTone,
            ),
          ),
          const Spacer(),
          if (pairCode != null) ...<Widget>[
            _PairCode(code: pairCode),
            const SizedBox(width: 12),
          ],
          Text(
            'v$kAppVersion',
            key: const Key('statusVersion'),
            style: theme.textTheme.bodySmall?.copyWith(color: kTextMuted),
          ),
        ],
      ),
    );
  }
}

/// 一段状态：圆点（语气色）+ 「连接 已连接」。
class _Segment extends StatelessWidget {
  const _Segment({super.key, required this.label, required this.value, required this.tone});

  final String label;
  final String value;
  final StatusTone tone;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final Color dot = switch (tone) {
      StatusTone.ok => kSuccess,
      StatusTone.progress => kWarning,
      StatusTone.warning => kWarning,
      StatusTone.error => kDanger,
      StatusTone.neutral => kTextMuted,
    };
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: <Widget>[
        Container(
          width: 7,
          height: 7,
          decoration: BoxDecoration(color: dot, shape: BoxShape.circle),
        ),
        const SizedBox(width: 7),
        Text(
          '$label ',
          style: theme.textTheme.bodySmall?.copyWith(color: kTextSecondaryAa),
        ),
        Flexible(
          child: Text(
            value,
            overflow: TextOverflow.ellipsis,
            style: theme.textTheme.bodySmall?.copyWith(
              color: theme.colorScheme.onSurface,
              fontWeight: FontWeight.w600,
            ),
          ),
        ),
      ],
    );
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
      padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 2),
      decoration: BoxDecoration(
        color: theme.colorScheme.tertiaryContainer,
        borderRadius: BorderRadius.circular(kRadiusSm),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: <Widget>[
          Icon(Icons.pin_outlined, size: 13, color: theme.colorScheme.onTertiaryContainer),
          const SizedBox(width: 6),
          Text(
            spaced,
            style: uiMono(
              size: 12,
              weight: FontWeight.w600,
              color: theme.colorScheme.onTertiaryContainer,
              letterSpacing: 1.5,
            ),
          ),
        ],
      ),
    );
  }
}
