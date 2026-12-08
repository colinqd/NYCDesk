// 连接页测试夹具：假端点层、假网关、假服务器簿。
//
// 为什么集中放这里：连接页与 TOFU 的用例需要同一套替身，而复制门禁（dupcheck.py）会把
// 每个文件里再贴一遍的骨架算成重复。夹具本身不产生新断言。

import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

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

/// 内存版端点层：连接页只用它的 load/clearUser（saveUser 不再由这一页调用）。
class FakeEndpointStore extends EndpointStore {
  FakeEndpointStore({this.resolved, this.loadError})
      : super(paths: const EndpointPaths(configPath: 'unused', userPath: 'unused'));

  final ResolvedEndpoint? resolved;
  final String? loadError;
  EndpointSpec? savedUser;
  int clearCalls = 0;

  @override
  Future<ResolvedEndpoint> load() async {
    final String? error = loadError;
    if (error != null) {
      throw EndpointConfigException(error);
    }
    final ResolvedEndpoint base = resolved!;
    final EndpointSpec? user = savedUser;
    if (user == null) {
      return base;
    }
    // 与真实实现一致：用户层只覆盖地址，pins / session_pins 继承配置层。
    return ResolvedEndpoint(
      spec: user.copyWith(pins: base.spec.pins, sessionPins: base.spec.sessionPins),
      source: EndpointSource.user,
      pinSource: base.pinSource,
      sessionPinSource: base.sessionPinSource,
      version: base.version,
    );
  }

  @override
  Future<void> saveUser(EndpointSpec spec) async => savedUser = spec;

  @override
  Future<void> clearUser() async => clearCalls++;
}
