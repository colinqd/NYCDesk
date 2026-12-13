import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/shell/status_bar.dart';

SessionSummary _session({
  String host = '192.168.1.20',
  int port = 47000,
  SessionTransport transport = SessionTransport.tls,
}) {
  return SessionSummary(
    host: host,
    port: port,
    deviceName: 'nycdesk-host',
    transport: transport,
    pinSourceLabel: '运维下发',
  );
}

void main() {
  final DateTime now = DateTime.utc(2026, 11, 28, 12, 0, 0);

  StatusBarSnapshot build({
    PairingPhase phase = PairingPhase.idle,
    PairingFailureKind failureKind = PairingFailureKind.none,
    String? errorWire,
    SessionSummary? session,
    DateTime? connectedAt,
    ControlledPhase controlled = ControlledPhase.idle,
    String? pairCode,
    int? port,
    String? controlledFailure,
    String? endedNote,
  }) {
    return buildStatusBarSnapshot(
      phase: phase,
      failureKind: failureKind,
      errorWire: errorWire,
      session: session,
      connectedAt: connectedAt,
      controlledPhase: controlled,
      pairCode: pairCode,
      controlledPort: port,
      controlledFailure: controlledFailure,
      endedNote: endedNote,
      now: now,
    );
  }

  group('连接状态机', () {
    test('未连接：只有状态词，没有 detail 与时长', () {
      // 「这条链路是直连、不经信令服务器」由主控页的方式分段与副标题说
      // （`LinkMode.direct.tagline`）——状态栏只说现在是什么，不再抄第二遍。
      final StatusBarSnapshot snapshot = build();
      expect(snapshot.linkPhase, LinkPhase.idle);
      expect(snapshot.linkValue, '未连接');
      expect(snapshot.linkTone, StatusTone.neutral);
      expect(snapshot.linkDetail, isNull);
      expect(snapshot.sessionElapsed, isNull);
    });

    test('连接中：progress 语气，没有对端与时长', () {
      final StatusBarSnapshot snapshot = build(phase: PairingPhase.connecting);
      expect(snapshot.linkPhase, LinkPhase.connecting);
      // 状态词三端共用四个（docs/ui-ia.md §3.3）：不在状态词上带省略号。
      expect(snapshot.linkValue, '连接中');
      expect(snapshot.linkTone, StatusTone.progress);
    });

    test('已连接：显示已持续时长，对端身份不在这里', () {
      // 对端 host:port 由会话区域（会话卡）持有：同一屏两处写同一个地址是重复，
      // 而状态栏在任何页面都在，会话卡只在用户操作的那一屏。
      final StatusBarSnapshot snapshot = build(
        phase: PairingPhase.connected,
        session: _session(),
        connectedAt: now.subtract(const Duration(minutes: 3, seconds: 7)),
      );
      expect(snapshot.linkPhase, LinkPhase.connected);
      expect(snapshot.linkValue, '已连接');
      expect(snapshot.linkTone, StatusTone.ok);
      expect(snapshot.sessionElapsed, '03:07');
      expect(snapshot.linkDetail, isNull,
          reason: '传输口径在控制面板「连接详情」；连接正常时 detail 行本来就不显示');
    });

    test('已连接超过一小时：时长带小时位', () {
      final StatusBarSnapshot snapshot = build(
        phase: PairingPhase.connected,
        session: _session(),
        connectedAt: now.subtract(const Duration(hours: 2, minutes: 5, seconds: 9)),
      );
      expect(snapshot.sessionElapsed, '2:05:09');
    });

    test('失败：显示具体错误原因，而不是只有"失败"两个字', () {
      final StatusBarSnapshot snapshot = build(
        phase: PairingPhase.failed,
        failureKind: PairingFailureKind.wire,
        errorWire: 'TLS_PIN_MISMATCH',
      );
      expect(snapshot.linkPhase, LinkPhase.failed);
      expect(snapshot.linkValue, '失败');
      expect(snapshot.linkTone, StatusTone.error);
      // 2026-12-08：先给结论「服务器身份变了」，再点名证书与下一步。
      expect(snapshot.linkDetail, contains('服务器身份变了'));
      expect(snapshot.linkDetail, contains('TLS_PIN_MISMATCH'));
    });

    test('失败：协议错误码走生成物的描述', () {
      final StatusBarSnapshot snapshot = build(
        phase: PairingPhase.failed,
        failureKind: PairingFailureKind.wire,
        errorWire: 'AUTH_FAILED',
      );
      expect(snapshot.linkDetail, contains('AUTH_FAILED'));
      expect(snapshot.linkDetail, isNot(contains('未知错误')));
    });

    test('失败：超时有独立文案（不冒充协议错误）', () {
      final StatusBarSnapshot snapshot =
          build(phase: PairingPhase.failed, failureKind: PairingFailureKind.timeout);
      expect(snapshot.linkDetail, contains('连接超时'));
    });

    test('会话结束后状态词仍是「未连接」，detail 说清这次是怎么结束的', () {
      // 状态词只留四个：结束不是第五种状态，而是一次「未连接」加一句原因；
      // 内部 phase 仍是 ended，壳靠它决定要不要显示那行原因。
      final StatusBarSnapshot snapshot = build(endedNote: '会话已结束（本端断开或对端关闭）');
      expect(snapshot.linkPhase, LinkPhase.ended);
      expect(snapshot.linkValue, '未连接');
      expect(snapshot.linkDetail, contains('会话已结束'));
    });
  });

  group('被控端状态', () {
    test('未被控：只有词，detail 留给「坏了」的两个阶段', () {
      // 常态（未启动 / 等待配对 / 正在被控）的「为什么 + 下一步」在被控页的状态卡里，
      // 那里有按钮；detail 行只在冲突/失败时出现，否则每一屏底部都挂着一句话。
      final StatusBarSnapshot snapshot = build();
      expect(snapshot.controlledValue, '未启动');
      expect(snapshot.controlledDetail, isNull);
      expect(snapshot.pairCode, isNull);
    });

    test('外部实例在服务：词与 detail 都要说清「不是本 App 起的」', () {
      final StatusBarSnapshot snapshot = buildStatusBarSnapshot(
        phase: PairingPhase.idle,
        failureKind: PairingFailureKind.none,
        controlledPhase: ControlledPhase.idle,
        controlledServing: HostServingSource.external,
        controlledPort: 47000,
        now: now,
      );
      expect(snapshot.controlledValue, '在服务（外部）');
      expect(snapshot.controlledTone, StatusTone.warning);
      expect(snapshot.controlledDetail, contains('不是本 App 起的'));
    });

    test('等待配对：显示配对码（要念给对方的那一项），不重复端口', () {
      // 端口在「被控页 → 直连设置 → 实际生效端口」与「本机网络地址」两处都写全了；
      // 状态栏再写一遍只会让人怀疑哪个才是真的。
      final StatusBarSnapshot snapshot = build(
        controlled: ControlledPhase.waiting,
        pairCode: '310002',
        port: 47000,
      );
      expect(snapshot.controlledValue, '等待配对');
      expect(snapshot.controlledTone, StatusTone.warning);
      expect(snapshot.pairCode, '310002');
      expect(snapshot.controlledDetail, isNull);
    });

    test('正在被控：error 语气，配对码仍然可见（对方可能刚接入）', () {
      final StatusBarSnapshot snapshot = build(
        controlled: ControlledPhase.controlling,
        pairCode: '310002',
        port: 47000,
      );
      expect(snapshot.controlledValue, '正在被控');
      expect(snapshot.controlledTone, StatusTone.error);
      expect(snapshot.pairCode, '310002');
    });

    test('启动/断开中：progress，不显示上一次的配对码', () {
      expect(build(controlled: ControlledPhase.starting).controlledTone, StatusTone.progress);
      expect(build(controlled: ControlledPhase.starting).controlledValue, '启动中');
      expect(build(controlled: ControlledPhase.stopping).controlledValue, '正在断开');
      expect(build(controlled: ControlledPhase.stopping).pairCode, isNull);
    });

    test('被控启动失败：原因来自宿主，不是"失败"', () {
      final StatusBarSnapshot snapshot = build(
        controlled: ControlledPhase.failed,
        controlledFailure: '找不到被控宿主程序（找过：C:\\x\\nycdesk_host.exe）',
      );
      expect(snapshot.controlledValue, '被控未启动');
      expect(snapshot.controlledDetail, contains('找不到被控宿主程序'));
    });
  });

  test('连接与被控可以同时成立：两条状态互不覆盖', () {
    final StatusBarSnapshot snapshot = build(
      phase: PairingPhase.connected,
      session: _session(transport: SessionTransport.plaintext),
      connectedAt: now,
      controlled: ControlledPhase.controlling,
      pairCode: '123456',
      port: 47000,
    );
    expect(snapshot.linkPhase, LinkPhase.connected);
    expect(snapshot.controlledValue, '正在被控');
    // 两条各有自己的词与码，谁也不覆盖谁；连接那一段不写传输口径（在控制面板里）。
    expect(snapshot.linkDetail, isNull);
    expect(snapshot.pairCode, '123456');
  });
}
