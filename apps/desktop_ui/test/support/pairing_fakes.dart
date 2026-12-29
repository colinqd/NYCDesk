// 连接页测试夹具：假端点层、假网关、假服务器簿。
//
// 为什么集中放这里：连接页与 TOFU 的用例需要同一套替身，而复制门禁（dupcheck.py）会把
// 每个文件里再贴一遍的骨架算成重复。夹具本身不产生新断言。

import 'dart:async';

import 'package:flutter/foundation.dart';

import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'session_page.dart';

/// 内存版服务器簿：widget 测试跑在 FakeAsync 里，真实文件 IO 的 await 永远不会完成。
class FakeServerBookStore extends ServerBookStore {
  FakeServerBookStore([this._book = const ServerBook()])
      : super(paths: const ServerBookPaths(path: 'unused'));

  ServerBook _book;
  int saves = 0;

  ServerBook get book => _book;

  @override
  Future<ServerBook> load() async => _book;

  @override
  Future<void> save(ServerBook book) async {
    saves++;
    _book = book;
  }
}

/// 按调用顺序返回预设结果的假网关，并把每个请求记下来（断言"发出去的是什么"）。
class FakePairingGateway extends PairingGateway {
  FakePairingGateway(this.responses);

  final List<Future<PairingResult> Function()> responses;
  final List<PairingRequest> requests = <PairingRequest>[];
  int disconnects = 0;

  int get calls => requests.length;

  @override
  Future<PairingResult> pair(PairingRequest request) {
    final int index = requests.length < responses.length ? requests.length : responses.length - 1;
    requests.add(request);
    return responses[index]();
  }

  /// 信令方式的请求（NYCD-178）：与直连分开记，断言"这次发出去的是服务器还是被控端"。
  final List<SignalingPairingRequest> signalingRequests = <SignalingPairingRequest>[];

  @override
  bool get signalingCapable => true;

  @override
  Future<PairingResult> pairViaSignaling(SignalingPairingRequest request) {
    final int index = signalingRequests.length < responses.length
        ? signalingRequests.length
        : responses.length - 1;
    signalingRequests.add(request);
    return responses[index]();
  }

  @override
  Future<void> disconnect() async {
    disconnects++;
  }
}

/// 重连用例的一步：本次连接前写入的 live 状态（可空）与结果（空 = 成功）。
class ReconnectStep {
  const ReconnectStep({this.live, this.failure});

  const ReconnectStep.live(SessionLiveState state)
      : live = state,
        failure = null;

  const ReconnectStep.failure(PairingResult result)
      : live = null,
        failure = result;

  final SessionLiveState? live;
  final PairingResult? failure;
}

/// 带实时状态、按调用顺序返回预设结果的假网关（D6 重连状态机与连接页闭环共用）。
class ReconnectPairingGateway extends FakePairingGateway {
  ReconnectPairingGateway(super.responses);

  factory ReconnectPairingGateway.fromSteps(
    List<ReconnectStep> steps, {
    SessionSummary? summary,
  }) {
    final SessionSummary session = summary ?? sessionSummaryForTests();
    late final ReconnectPairingGateway gateway;
    gateway = ReconnectPairingGateway(<Future<PairingResult> Function()>[
      for (final ReconnectStep step in steps)
        () async {
          final SessionLiveState? state = step.live;
          if (state != null) {
            gateway.live.value = state;
          }
          final PairingResult? failure = step.failure;
          if (failure != null) {
            return failure;
          }
          return PairingSuccess(session);
        },
    ]);
    return gateway;
  }

  /// 进场即死：第一次连接返回成功但 live 立即是断开，第二次重连成功。
  factory ReconnectPairingGateway.sessionDiedThenReconnects() =>
      ReconnectPairingGateway.fromSteps(const <ReconnectStep>[
        ReconnectStep.live(SessionLiveState(sessionRunning: false)),
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
      ]);

  /// 正常连上后对端断开，再重连成功。
  factory ReconnectPairingGateway.connectedThenReconnects() =>
      ReconnectPairingGateway.fromSteps(const <ReconnectStep>[
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
        ReconnectStep.live(SessionLiveState(sessionRunning: true)),
      ]);

  /// 连上后断开、重连结果由 [second] 决定：第一次连接成功并置 live 为运行中。
  factory ReconnectPairingGateway.connectThen(
    Future<PairingResult> Function() second,
  ) {
    final ReconnectPairingGateway gateway =
        ReconnectPairingGateway(<Future<PairingResult> Function()>[]);
    gateway.responses.addAll(<Future<PairingResult> Function()>[
      () async {
        gateway.live.value = const SessionLiveState(sessionRunning: true);
        return PairingSuccess(sessionSummaryForTests());
      },
      second,
    ]);
    return gateway;
  }

  /// 连上后断开、重连拨号挂起：第二次返回 [pending]。
  factory ReconnectPairingGateway.pendingReconnect(Completer<PairingResult> pending) =>
      ReconnectPairingGateway.connectThen(() => pending.future);

  final ValueNotifier<SessionLiveState> live =
      ValueNotifier<SessionLiveState>(const SessionLiveState());

  @override
  ValueListenable<SessionLiveState> get liveState => live;

  @override
  Future<void> disconnect() async {
    await super.disconnect();
    // 真实 FfiPairingGateway.disconnect() 会把 live 重置成 const（sessionRunning=null）；
    // 假网关也照做，否则「重连拨号期间 UI 回退旧摘要显示已连接」这类问题测不出来。
    live.value = const SessionLiveState();
  }
}

/// 内存版端点层：连接页只用它的 load。
class FakeEndpointStore extends EndpointStore {
  FakeEndpointStore({this.resolved, this.loadError})
      : super(paths: const EndpointPaths(configPath: 'unused', userPath: 'unused'));

  final ResolvedEndpoint? resolved;
  final String? loadError;

  @override
  Future<ResolvedEndpoint> load() async {
    final String? error = loadError;
    if (error != null) {
      throw EndpointConfigException(error);
    }
    return resolved!;
  }
}

/// 带实时状态的假网关：能模拟「收到首帧 → 纹理重建 → 引擎 id 变化」，也能模拟
/// 对端先断（`sessionRunning` 变 false）。
///
/// 为什么放在夹具里：连接页与 lane 断线清理都要用它，各写一份会让"实时状态怎么变"
/// 出现两套说法（NYCD-18：夹具与实现错在同一个假设上，单测会永远绿）。
class LiveFakePairingGateway extends PairingGateway {
  LiveFakePairingGateway(this.session);

  final SessionSummary session;
  final ValueNotifier<SessionLiveState> live = ValueNotifier<SessionLiveState>(const SessionLiveState());

  @override
  Future<PairingResult> pair(PairingRequest request) async => PairingSuccess(session);

  @override
  ValueListenable<SessionLiveState> get liveState => live;

  @override
  Future<void> disconnect() async {}
}
