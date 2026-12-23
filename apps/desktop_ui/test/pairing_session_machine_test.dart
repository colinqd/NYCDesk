// 会话意图状态机（COL-248，schema_rev 28）：连上即终态 / 逐腿原因 / 后台重试。
//
// 这几条是**用户看得见**的判据，所以断言全部落在"用户最终看到什么"上，而不是内部字段：
//   1. 腿 A 失败 + 腿 B 成功 → 最终只有「已连接」，失败文案与失败原因表都必须是空的；
//   2. 全部腿都失败 → 「失败」且每一条原因都在（不是一句"连接失败"）；
//   3. 失败之后后台重试（第 n 次递增），连上之后计数清零、原因表清空；
//   4. 连上之后再来的失败事件一律幂等丢弃；
//   5. 首帧到达（原生会话其实早就跑起来了）也能把界面从"失败"改回"已连接" ——
//      这就是现场那句"提示连不上但已出画面"。
//
// 一律用 `testWidgets` + `tester.pump()` 驱动假时钟（CREW 2026-12-01 的教训）：
// 普通 `test()` 里的 `await Future.delayed(...)` 在这套 harness 下是死等，
// 单独跑这个文件看不出来，和别的测试文件一起跑就会整轮卡住。

import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_error_text.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/pairing_fakes.dart';

/// 带可控 liveState 的网关：腿的结论由 responses 给，首帧由 [publishLive] 推。
class _LivePairingGateway extends FakePairingGateway {
  _LivePairingGateway(super.responses);

  final ValueNotifier<SessionLiveState> live = ValueNotifier<SessionLiveState>(
    const SessionLiveState(),
  );

  @override
  ValueListenable<SessionLiveState> get liveState => live;

  void publishLive(SessionLiveState state) {
    live.value = state;
  }
}

SignalingPairingRequest _request() => SignalingPairingRequest(
      serverHost: 'signaling.example.test',
      serverPort: 8443,
      code: 'ABCD1234',
      serverPin: 'aa' * 32,
    );

SessionSummary _summary() => const SessionSummary(
      host: '192.168.110.16',
      port: 24800,
      deviceName: 'dhl198',
      transport: SessionTransport.tls,
      nativeBacked: true,
    );

PairingController _controller(PairingGateway gateway) => PairingController(
      gateway: gateway,
      timeout: const Duration(milliseconds: 50),
      // 退避不能用 0：0 会让重试循环在同一拍里无限自旋（假时钟永远推不动），
      // 表现是整轮测试卡死而不是一条红。10/20 毫秒足够 pump 出结果。
      retryBackoff: const <Duration>[Duration(milliseconds: 10), Duration(milliseconds: 20)],
    );

/// 推进假时钟直到 [done]，最多 40 拍；返回是否达成。
Future<bool> _pumpUntil(WidgetTester tester, bool Function() done) async {
  for (int step = 0; step < 40; step++) {
    if (done()) {
      return true;
    }
    await tester.pump(const Duration(milliseconds: 10));
  }
  return done();
}

void main() {
  testWidgets('腿 A 失败 + 腿 B 成功：最终只有「已连接」，不留任何失败字样', (WidgetTester tester) async {
    final _LivePairingGateway gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure('NETWORK_UNREACHABLE', detail: '打洞 3 秒无回包（对端未开始打洞）'),
      () async => PairingSuccess(_summary()),
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    unawaited(controller.submitViaSignaling(_request()));
    final bool reached = await _pumpUntil(tester, () => controller.phase == PairingPhase.connected);
    expect(reached, isTrue, reason: '腿 B 成功之后必须进「已连接」');

    expect(controller.failureKind, PairingFailureKind.none);
    expect(controller.errorWire, isNull, reason: '连上之后不该还挂着 wire 错误码');
    expect(controller.errorDetail, isNull, reason: '连上之后不该还挂着失败文案');
    expect(controller.failureReasons, isEmpty, reason: '连上之后的失败原因表必须清空');
    expect(controller.retryAttempt, 0);
    expect(controller.retrying, isFalse);
    expect(gateway.signalingRequests.length, 2, reason: '第一次失败之后应该真的重试过一次');
  });

  testWidgets('全部腿都失败：出「失败」且两条原因都在，后台继续重试', (WidgetTester tester) async {
    const PairingFailure legA = PairingFailure(
      'NETWORK_UNREACHABLE',
      detail: '打洞 58.58.42.170:34674 —— 3 秒无回包（对端未开始打洞）',
    );
    const PairingFailure legB = PairingFailure(
      'RELAY_REQUIRED',
      detail: '中继 100.27.204.28:8443 —— 对端未到（票据 12 秒后过期）',
    );
    final _LivePairingGateway gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      () async => legA,
      () async => legB,
      () async => legB, // 之后的重试同一条原因，不该被重复列出来
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    unawaited(controller.submitViaSignaling(_request()));
    await _pumpUntil(tester, () => controller.failureReasons.length >= 2);

    expect(controller.phase, PairingPhase.failed);
    expect(controller.failed, isTrue);
    expect(controller.failureReasons.length, 2, reason: '两条路径各一条原因，重复的不再列');
    expect(controller.failureReasons[0], contains('打洞'));
    expect(controller.failureReasons[1], contains('中继'));
    expect(controller.retrying, isTrue, reason: '失败之后必须还在后台重试');
    expect(controller.retryAttempt, greaterThan(0));

    // 用户点取消：重试必须停，界面回到未连接（不是永远转着）。
    final int callsBeforeCancel = gateway.signalingRequests.length;
    controller.cancel();
    await tester.pump(const Duration(seconds: 20));
    expect(controller.phase, PairingPhase.idle);
    expect(controller.retrying, isFalse);
    expect(gateway.signalingRequests.length, callsBeforeCancel,
        reason: '取消之后不许再发起新的尝试');
  });

  testWidgets('连上即终态：晚到的失败事件被幂等丢弃', (WidgetTester tester) async {
    final _LivePairingGateway gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      () async => PairingSuccess(_summary()),
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);
    unawaited(controller.submitViaSignaling(_request()));
    await _pumpUntil(tester, () => controller.phase == PairingPhase.connected);
    expect(controller.phase, PairingPhase.connected);

    // 首帧之后再来一次"腿失败"的 live 状态：不许把界面拉回失败。
    gateway.publishLive(const SessionLiveState(sessionRunning: true, frameError: null));
    await tester.pump();
    expect(controller.phase, PairingPhase.connected);
    expect(controller.failureReasons, isEmpty);
  });

  // review #2（COL-248）：后台重试必须和用户点按钮走**同一个**守卫。
  //
  // 现场形态：本端 15 秒没等到结论就判"这一轮失败"，而原生那条会话线程还在建链；
  // 后台重试 1 秒后又拨一次 —— 两条腿各自计时、重复开洞，先成功的那次还会被后到的
  // 失败覆盖。判据：上一轮的原生调用没返回之前，不许发起第二次尝试。
  // review #3-2（PR #3，medium）：后台重试期间再点连接，不许把界面卡在「连接中」。
  //
  // 现场形态：失败后 phase=failed（busy=false），按钮仍可点；点下去 _run 推进 generation
  // 并置 connecting，可新尝试马上被「上一轮还在途」的守卫丢弃 —— 界面永远停在「连接中」。
  // 判据：重试周期进行中再提交，既不许发起新尝试，也不许把阶段改成 connecting。
  testWidgets('后台重试进行中再点连接，不会卡在「连接中」', (WidgetTester tester) async {
    final _LivePairingGateway gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure('NETWORK_UNREACHABLE', detail: '腿 A 失败'),
      () async => const PairingFailure('NETWORK_UNREACHABLE', detail: '腿 A 又一次失败'),
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    unawaited(controller.submitViaSignaling(_request()));
    await _pumpUntil(tester, () => controller.phase == PairingPhase.failed);
    expect(controller.retrying, isTrue, reason: '失败之后必须已经排上后台重试');

    // 用户在这一刻又点了一次「连接」。
    final int callsBefore = gateway.signalingRequests.length;
    unawaited(controller.submitViaSignaling(_request()));
    await tester.pump(const Duration(milliseconds: 5));

    expect(controller.phase, isNot(PairingPhase.connecting),
        reason: '重试周期进行中再提交，界面不许进「连接中」——那会被守卫丢弃并永远停在那里');
    expect(gateway.signalingRequests.length, callsBefore,
        reason: '重试周期进行中，新的点击不该产生一次新尝试');

    // 收工：停掉重试周期，把已经排上的那一拍退避走完（否则 harness 判"还有定时器在跑"）。
    controller.cancel();
    await tester.pump(const Duration(milliseconds: 50));
    expect(controller.phase, PairingPhase.idle);
  });

  // review #3-1（PR #3，high）：第一次**成功**的连接不许把会话摘要丢掉。
  //
  // 现场形态：`FfiPairingGateway._finish()` 先发布 `sessionRunning=true`，再返回
  // `PairingSuccess`。新装的 live listener 在摘要还没落地时就调了 `_settleConnected(null)`
  // （连上即终态置位），随后 `_attemptLoop` 的 `_settled` 判断把那次**成功的返回**整个丢掉 ——
  // 界面显示「已连接」，`session` 却是 null（对端/时长那一行退化成「未知对端」）。
  // 判据：首次成功之后 `session` 非空，且后续 live 事件不许把它改掉。
  testWidgets('首次成功连接后会话摘要不会丢，后续 live 事件也不覆盖它', (WidgetTester tester) async {
    late _LivePairingGateway gateway;
    gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      () async {
        // 顺序与真实网关一致：先把「会话在跑」推给界面，再返回成功。
        gateway.publishLive(const SessionLiveState(sessionRunning: true));
        return PairingSuccess(_summary());
      },
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(controller.dispose);

    unawaited(controller.submitViaSignaling(_request()));
    await _pumpUntil(tester, () => controller.phase == PairingPhase.connected);
    // 再推两拍：成功返回要能落到 _session 上，不能因为"已经 settled"被丢掉。
    await tester.pump();
    await tester.pump();

    expect(controller.phase, PairingPhase.connected);
    expect(controller.session, isNotNull, reason: '连上就终态，但摘要必须跟着落地（否则界面对端未知）');
    expect(controller.session!.deviceName, 'dhl198');

    // 后续 live 事件（例如对端改了分辨率）不得清掉摘要。
    gateway.publishLive(const SessionLiveState(sessionRunning: true, remoteWidth: 2560, remoteHeight: 1440));
    await tester.pump();
    expect(controller.session, isNotNull, reason: 'live 事件只更新实时状态，不该覆盖会话摘要');
    expect(controller.session!.deviceName, 'dhl198');
    expect(controller.remoteWidth, 2560);
  });

  testWidgets('上一轮调用还没返回时，后台重试不得再拨一次', (WidgetTester tester) async {
    final Completer<PairingResult> slowCall = Completer<PairingResult>();
    final _LivePairingGateway gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      () async => const PairingFailure('NETWORK_UNREACHABLE', detail: '腿 A 失败'),
      () => slowCall.future,
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(() {
      controller.dispose();
      if (!slowCall.isCompleted) {
        slowCall.complete(PairingSuccess(_summary()));
      }
    });

    unawaited(controller.submitViaSignaling(_request()));
    await _pumpUntil(tester, () => controller.phase == PairingPhase.failed);
    expect(controller.phase, PairingPhase.failed);

    // 退避窗口（10ms）早就过了：后台重试这时会试图拨第二次。
    // 但第一次调用的 future 还没返回，所以必须等它，而不是并存第二条腿。
    await tester.pump(const Duration(milliseconds: 200));
    expect(gateway.signalingRequests.length, 2,
        reason: '这条用例里第二次尝试发起后即挂起；不允许出现第三次（重试叠加）');

    // 那条挂起的调用最终成功：连上即终态，且不许再拨第三次。
    slowCall.complete(PairingSuccess(_summary()));
    await tester.pump();
    await tester.pump();
    expect(controller.phase, PairingPhase.connected);
    expect(gateway.signalingRequests.length, 2, reason: '连上之后不许再发起新尝试');
  });

  testWidgets('超时先报失败、首帧后到：界面必须改回「已连接」并清掉失败文案', (WidgetTester tester) async {
    // 尝试一直不返回（原生会话线程还在建链），本端 50ms 后按超时处理。
    // 用可控的 Completer 而不是"永不完成"的 future：测试结束时把它们收掉。
    final List<Completer<PairingResult>> pending = <Completer<PairingResult>>[];
    Future<PairingResult> hang() {
      final Completer<PairingResult> pendingCall = Completer<PairingResult>();
      pending.add(pendingCall);
      return pendingCall.future;
    }

    final _LivePairingGateway gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      hang,
      hang,
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(() {
      controller.dispose();
      for (final Completer<PairingResult> call in pending) {
        if (!call.isCompleted) {
          call.complete(PairingSuccess(_summary()));
        }
      }
    });

    unawaited(controller.submitViaSignaling(_request()));
    await _pumpUntil(tester, () => controller.phase == PairingPhase.failed);
    expect(controller.phase, PairingPhase.failed, reason: '本端这一轮确实没在预算内建链');
    expect(controller.failureReasons, contains(kPairingTimeoutMessage));

    // 事实来了：原生那边其实已经建起了会话（首帧）。
    gateway.publishLive(
        const SessionLiveState(sessionRunning: true, remoteWidth: 1920, remoteHeight: 1080));
    await tester.pump();

    expect(controller.phase, PairingPhase.connected, reason: '首帧到达就是连上了，界面必须改');
    expect(controller.failureReasons, isEmpty, reason: '连上即终态要清掉失败文案');
    expect(controller.retrying, isFalse);
    expect(controller.errorDetail, isNull);

    // 把已经排上的那一拍退避走完：它醒来只会看到「已连上」然后退出。
    // 不推完的话，harness 的 invariants 会以"还有定时器在跑"判这条用例失败。
    await tester.pump(const Duration(milliseconds: 60));
    expect(controller.phase, PairingPhase.connected, reason: '退避醒来也不许把终态改回去');
  });

  // D-02：取消/重试后旧 pair() 仍在途时，新提交不许被判 discarded 直接 return ——
  // 那会让 phase 永久停在 connecting（界面没有超时兜底，只能再点一次取消）。
  testWidgets('取消后旧调用仍在途：新提交等它收尾后真的发起并收敛（D-02）',
      (WidgetTester tester) async {
    final Completer<PairingResult> oldCall = Completer<PairingResult>();
    final _LivePairingGateway gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      () => oldCall.future,
      () async => PairingSuccess(_summary()),
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(() {
      controller.dispose();
      if (!oldCall.isCompleted) {
        oldCall.complete(const PairingTimeout());
      }
    });

    unawaited(controller.submitViaSignaling(_request()));
    await tester.pump();
    expect(controller.phase, PairingPhase.connecting);
    expect(gateway.signalingRequests.length, 1);

    // 本端超时后进入 failed + 后台重试；用户点取消。
    await _pumpUntil(tester, () => controller.phase == PairingPhase.failed);
    controller.cancel();
    await tester.pump();
    expect(controller.phase, PairingPhase.idle);

    // 再点连接：旧调用还在途，新的一轮必须等它收尾，而不是被判 discarded 卡在 connecting。
    unawaited(controller.submitViaSignaling(_request()));
    await tester.pump();
    expect(controller.phase, PairingPhase.connecting);
    expect(gateway.signalingRequests.length, 1, reason: '旧调用未收尾前不许并存第二条腿');

    oldCall.complete(const PairingTimeout());
    final bool reached = await _pumpUntil(tester, () => controller.phase == PairingPhase.connected);
    expect(reached, isTrue, reason: '旧调用收尾后新轮必须真的发起并连上');
    expect(gateway.signalingRequests.length, 2);
  });

  testWidgets('retry() 在旧调用仍在途时同样等它收尾（D-02）', (WidgetTester tester) async {
    final Completer<PairingResult> oldCall = Completer<PairingResult>();
    final _LivePairingGateway gateway = _LivePairingGateway(<Future<PairingResult> Function()>[
      () => oldCall.future,
      () async => PairingSuccess(_summary()),
    ]);
    final PairingController controller = _controller(gateway);
    addTearDown(() {
      controller.dispose();
      if (!oldCall.isCompleted) {
        oldCall.complete(const PairingTimeout());
      }
    });

    unawaited(controller.submitViaSignaling(_request()));
    await _pumpUntil(tester, () => controller.phase == PairingPhase.failed);
    expect(controller.retrying, isTrue);

    unawaited(controller.retry());
    await tester.pump();
    expect(controller.phase, PairingPhase.connecting);
    expect(gateway.signalingRequests.length, 1);

    oldCall.complete(const PairingTimeout());
    final bool reached = await _pumpUntil(tester, () => controller.phase == PairingPhase.connected);
    expect(reached, isTrue);
    expect(gateway.signalingRequests.length, 2);
  });

  // D-07：网关同步抛错或 future 以非超时异常失败时，异常不许穿透到 unawaited 调用方
  // 把 phase 留在 connecting；必须收敛到 failed 并带出原因。
  testWidgets('网关同步抛错/异步失败：phase 收敛到 failed 并带原因（D-07）',
      (WidgetTester tester) async {
    final _LivePairingGateway syncThrow = _LivePairingGateway(<Future<PairingResult> Function()>[
      () => throw StateError('通道未建立'),
    ]);
    final PairingController a = _controller(syncThrow);
    addTearDown(a.dispose);
    unawaited(a.submitViaSignaling(_request()));
    await tester.pump();
    await tester.pump();
    expect(a.phase, PairingPhase.failed);
    expect(a.errorDetail, contains('通道未建立'));
    expect(a.retrying, isFalse);

    final _LivePairingGateway asyncFail = _LivePairingGateway(<Future<PairingResult> Function()>[
      () async => throw StateError('异步炸了'),
    ]);
    final PairingController b = _controller(asyncFail);
    addTearDown(b.dispose);
    unawaited(b.submitViaSignaling(_request()));
    await tester.pump();
    await tester.pump();
    expect(b.phase, PairingPhase.failed);
    expect(b.errorDetail, contains('异步炸了'));
  });
}
