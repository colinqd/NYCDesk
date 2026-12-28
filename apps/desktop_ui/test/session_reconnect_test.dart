// D6（NYCD-450）：会话断开后的重连状态机。
//
// 现场形态：会话建立后立刻死掉（或对端中途断开），旧实现只把 live.sessionRunning
// 置 false，界面停在「连接中…」且没有任何重试出口。这里钉住用户看得见的行为：
//   * 会话建立即死（无错误原因）→ 自动进入重连，不显示「连接中」；
//   * 对端断开 → 倒计时后自动重连，成功回到已连接；
//   * 可重试失败 → 继续重连并保留原因；安全/配置类失败 → 停止自动重连，等用户手动点；
//   * 显式失败（sessionError 非空）→ 不自动重试（安全错误不许被重试逻辑洗掉）；
//   * 用户断开 → 取消重连定时器，回表单。

import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/pairing_fakes.dart';
import 'support/session_page.dart';

PairingController _controller(PairingGateway gateway) => PairingController(
      gateway: gateway,
      host: '127.0.0.1',
      port: '3389',
      code: '123456',
      timeout: const Duration(milliseconds: 50),
      retryBackoff: const <Duration>[Duration(milliseconds: 10), Duration(milliseconds: 20)],
    );

void main() {
  testWidgets('会话建立即死（无错误原因）：自动进入重连，不留在连接中', (WidgetTester tester) async {
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway.sessionDiedThenReconnects();
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    expect(controller.phase, PairingPhase.connected);
    expect(controller.reconnecting, isTrue, reason: '会话建立即死必须进入重连，不能停在连接中');
    expect(controller.reconnectIn, isNotNull, reason: '自动重连必须给出倒计时');

    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();
    expect(controller.reconnecting, isFalse);
    expect(controller.phase, PairingPhase.connected);
    expect(gateway.requests.length, 2, reason: '倒计时到点必须真的再拨一次');
  });

  testWidgets('对端断开：倒计时后自动重连，成功回到已连接', (WidgetTester tester) async {
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway.connectedThenReconnects();
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    expect(controller.phase, PairingPhase.connected);
    expect(controller.reconnecting, isFalse);

    gateway.live.value = const SessionLiveState(sessionRunning: false);
    expect(controller.reconnecting, isTrue);
    expect(controller.reconnectIn, isNotNull);

    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();
    expect(controller.reconnecting, isFalse);
    expect(controller.phase, PairingPhase.connected);
    expect(gateway.requests.length, 2);
    expect(gateway.disconnects, 1,
        reason: '重连前必须收掉旧会话（旧 renderer 不释放会让纹理 BUSY 黑屏）');
  });

  testWidgets('重连失败（可重试）：保持重连中并记录原因，下一次成功', (WidgetTester tester) async {
    final ReconnectPairingGateway gateway = ReconnectPairingGateway.fromSteps(
      const <ReconnectStep>[
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
        ReconnectStep.failure(PairingFailure('NETWORK_UNREACHABLE', detail: '网络不可达')),
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
      ],
      summary: sessionSummaryForTests(),
    );
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();

    expect(controller.reconnecting, isTrue, reason: '可重试失败必须继续自动重连');
    expect(controller.reconnectError, contains('网络不可达'));
    expect(controller.reconnectIn, isNotNull);

    await tester.pump(const Duration(milliseconds: 20));
    await tester.pump();
    expect(controller.reconnecting, isFalse);
    expect(controller.reconnectError, isNull, reason: '重连成功后旧失败原因必须清掉');
    expect(gateway.requests.length, 3);
  });

  testWidgets('重连失败（安全/配置类）：停止自动重连，保留原因，手动重连可再试',
      (WidgetTester tester) async {
    final ReconnectPairingGateway gateway = ReconnectPairingGateway.fromSteps(
      const <ReconnectStep>[
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
        ReconnectStep.failure(PairingFailure('AUTH_FAILED', detail: '配对认证失败')),
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
      ],
      summary: sessionSummaryForTests(),
    );
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();

    expect(controller.reconnecting, isFalse, reason: '安全/配置类失败不许自动重试');
    expect(controller.reconnectError, contains('配对认证失败'));
    expect(controller.reconnectIn, isNull);
    final int callsAfterFailure = gateway.requests.length;
    await tester.pump(const Duration(seconds: 1));
    expect(gateway.requests.length, callsAfterFailure, reason: '停止后不许再自动拨号');

    controller.reconnectNow();
    await tester.pump();
    await tester.pump();
    expect(controller.reconnecting, isFalse);
    expect(controller.reconnectError, isNull);
    expect(gateway.requests.length, callsAfterFailure + 1, reason: '用户手动点重新连接必须真的再试一次');
  });

  testWidgets('显式失败（sessionError 非空）：不自动重连，等用户点重新连接',
      (WidgetTester tester) async {
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway.connectedThenReconnects();
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(
      sessionRunning: false,
      sessionError: '配对认证失败',
    );
    expect(controller.reconnecting, isFalse, reason: '有明确失败原因时不许自动重试');
    await tester.pump(const Duration(seconds: 1));
    expect(gateway.requests.length, 1);

    controller.reconnectNow();
    await tester.pump();
    await tester.pump();
    expect(controller.phase, PairingPhase.connected);
    expect(gateway.requests.length, 2);
  });


  testWidgets('非可重试失败后 live 再报断开：不重新拉起自动重连', (WidgetTester tester) async {
    final ReconnectPairingGateway gateway = ReconnectPairingGateway.fromSteps(
      const <ReconnectStep>[
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
        ReconnectStep.failure(PairingFailure('AUTH_FAILED', detail: '配对认证失败')),
      ],
      summary: sessionSummaryForTests(),
    );
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();
    expect(controller.reconnecting, isFalse);
    expect(controller.reconnectError, contains('配对认证失败'));
    final int calls = gateway.requests.length;

    // 后续 live 再报断开（例如 DISCONNECTED 事件）不许重新触发自动重连。
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump();
    expect(controller.reconnecting, isFalse);
    await tester.pump(const Duration(seconds: 1));
    expect(gateway.requests.length, calls);
  });

  testWidgets('重连超时后迟到成功：收敛为已连接，不再重拨', (WidgetTester tester) async {
    final Completer<PairingResult> late = Completer<PairingResult>();
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway(<Future<PairingResult> Function()>[]);
    gateway.responses.addAll(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(sessionSummaryForTests());
      },
      () => late.future,
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();
    expect(gateway.requests.length, 2, reason: '前置：倒计时到点已发起重连');
    await tester.pump(const Duration(milliseconds: 50));
    await tester.pump();
    expect(controller.reconnecting, isTrue, reason: '超时后仍在重连中（等下一拍）');

    late.complete(PairingSuccess(sessionSummaryForTests()));
    await tester.pump();
    await tester.pump();
    expect(controller.reconnecting, isFalse, reason: '迟到成功必须收敛，不能继续重拨');
    expect(controller.phase, PairingPhase.connected);
    expect(controller.reconnectError, isNull);
    await tester.pump(const Duration(seconds: 1));
    expect(gateway.requests.length, 2, reason: '收敛后不许再自动拨号');
  });

  testWidgets('重连超时后 live 报已连接：同样收敛，不再重拨', (WidgetTester tester) async {
    final Completer<PairingResult> pending = Completer<PairingResult>();
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway(<Future<PairingResult> Function()>[]);
    gateway.responses.addAll(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(sessionSummaryForTests());
      },
      () => pending.future,
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 50));
    await tester.pump();
    expect(controller.reconnecting, isTrue);

    gateway.live.value = const SessionLiveState(sessionRunning: true);
    await tester.pump();
    expect(controller.reconnecting, isFalse, reason: 'live 报已连接也要收敛（迟到建链成功）');
    expect(controller.phase, PairingPhase.connected);
    await tester.pump(const Duration(seconds: 1));
    expect(gateway.requests.length, 2, reason: '收敛后不许再自动拨号');

    pending.complete(PairingSuccess(sessionSummaryForTests()));
    await tester.pump();
  });

  testWidgets('重连同步抛错：归 INTERNAL 不可重试，停止自动重连', (WidgetTester tester) async {
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway(<Future<PairingResult> Function()>[]);
    gateway.responses.addAll(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(sessionSummaryForTests());
      },
      () => throw StateError('通道错误'),
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();
    expect(controller.reconnecting, isFalse, reason: '同步抛错不可重试，必须停止自动重连');
    expect(controller.reconnectError, contains('通道错误'));
    await tester.pump(const Duration(seconds: 1));
    expect(gateway.requests.length, 2, reason: '停止后不许再自动拨号');
  });

  testWidgets('重连成功但会话立即再死：再次进入重连', (WidgetTester tester) async {
    final ReconnectPairingGateway gateway = ReconnectPairingGateway.fromSteps(
      const <ReconnectStep>[
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
        ReconnectStep.live(SessionLiveState(sessionRunning: false)),
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
      ],
      summary: sessionSummaryForTests(),
    );
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();
    expect(controller.reconnecting, isTrue, reason: '重连成功但 live 说没在跑，必须继续重连');
    expect(controller.reconnectIn, isNotNull);
    expect(gateway.requests.length, 2);

    await tester.pump(const Duration(milliseconds: 10));
    await tester.pump();
    expect(controller.reconnecting, isFalse);
    expect(controller.phase, PairingPhase.connected);
    expect(gateway.requests.length, 3);
  });

  testWidgets('重连中用户断开：取消定时器并回 idle，不再拨号', (WidgetTester tester) async {
    final ReconnectPairingGateway gateway = ReconnectPairingGateway.fromSteps(
      const <ReconnectStep>[
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
        ReconnectStep(),
      ],
      summary: sessionSummaryForTests(),
    );
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    await controller.submit();
    gateway.live.value = const SessionLiveState(sessionRunning: false);
    expect(controller.reconnecting, isTrue);

    controller.disconnect();
    expect(controller.phase, PairingPhase.idle);
    expect(controller.reconnecting, isFalse);
    expect(controller.reconnectIn, isNull);
    await tester.pump(const Duration(seconds: 1));
    expect(gateway.requests.length, 1, reason: '用户断开后不许再自动重连');
  });
}
