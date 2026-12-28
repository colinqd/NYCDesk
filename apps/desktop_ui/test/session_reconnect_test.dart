// D6（NYCD-450）：会话断开后的重连状态机。
//
// 现场形态：会话建立后立刻死掉（或对端中途断开），旧实现只把 live.sessionRunning
// 置 false，界面停在「连接中…」且没有任何重试出口。这里钉住用户看得见的行为：
//   * 会话建立即死（无错误原因）→ 自动进入重连，不显示「连接中」；
//   * 对端断开 → 倒计时后自动重连，成功回到已连接；
//   * 可重试失败 → 继续重连并保留原因；安全/配置类失败 → 停止自动重连，等用户手动点；
//   * 显式失败（sessionError 非空）→ 不自动重试（安全错误不许被重试逻辑洗掉）；
//   * 用户断开 → 取消重连定时器，回表单。

import 'package:flutter/foundation.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/session_page.dart';

class _ReconnectGateway extends PairingGateway {
  _ReconnectGateway(this.responses);

  final List<Future<PairingResult> Function()> responses;
  final ValueNotifier<SessionLiveState> live =
      ValueNotifier<SessionLiveState>(const SessionLiveState());
  final List<PairingRequest> requests = <PairingRequest>[];
  int disconnects = 0;

  @override
  Future<PairingResult> pair(PairingRequest request) {
    final int index = requests.length < responses.length ? requests.length : responses.length - 1;
    requests.add(request);
    return responses[index]();
  }

  @override
  ValueListenable<SessionLiveState> get liveState => live;

  @override
  Future<void> disconnect() async {
    disconnects++;
  }
}

PairingController _controller(PairingGateway gateway) => PairingController(
      gateway: gateway,
      host: '127.0.0.1',
      port: '3389',
      code: '123456',
      timeout: const Duration(milliseconds: 50),
      retryBackoff: const <Duration>[Duration(milliseconds: 10), Duration(milliseconds: 20)],
    );

SessionSummary _summary() => sessionSummaryForTests();

void main() {
  testWidgets('会话建立即死（无错误原因）：自动进入重连，不留在连接中', (WidgetTester tester) async {
    late _ReconnectGateway gateway;
    gateway = _ReconnectGateway(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: false);
        return PairingSuccess(_summary());
      },
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
    ]);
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
    late final _ReconnectGateway gateway;
    gateway = _ReconnectGateway(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
    ]);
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
  });

  testWidgets('重连失败（可重试）：保持重连中并记录原因，下一次成功', (WidgetTester tester) async {
    late final _ReconnectGateway gateway;
    gateway = _ReconnectGateway(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
      () async => const PairingFailure('NETWORK_UNREACHABLE', detail: '网络不可达'),
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
    ]);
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
    late final _ReconnectGateway gateway;
    gateway = _ReconnectGateway(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
      () async => const PairingFailure('AUTH_FAILED', detail: '配对认证失败'),
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
    ]);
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
    late final _ReconnectGateway gateway;
    gateway = _ReconnectGateway(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
    ]);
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

  testWidgets('重连中用户断开：取消定时器并回 idle，不再拨号', (WidgetTester tester) async {
    late final _ReconnectGateway gateway;
    gateway = _ReconnectGateway(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(_summary());
      },
      () async => PairingSuccess(_summary()),
    ]);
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
