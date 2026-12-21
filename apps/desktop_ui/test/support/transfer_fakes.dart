// 文件互传网关的共享假实现（widget 测试用）。
//
// 抽到 support 里而不是每个测试文件各贴一份：这些用例的 setup 本来就一样，
// 复制三次之后 dup 门禁的余量会被逐批吃掉（CREW.md 的 2026-12-01 条）。
//
// 形状与真实链路一致：进度与结局都从一条流上来（`Stream<TransferProgress>`），
// 接收请求走另一条流，accept 必须带落盘目录。

import 'dart:async';

import 'package:nycdesk_desktop_ui/src/transfer/file_transfer.dart';

class FakeTransferGateway implements FileTransferGateway {
  FakeTransferGateway({this.available = true});

  @override
  bool available;

  final StreamController<TransferProgress> progressCtl =
      StreamController<TransferProgress>.broadcast();
  final StreamController<IncomingFileRequest> incomingCtl =
      StreamController<IncomingFileRequest>.broadcast();

  /// `id|directory`：目录一起记下来，才能断言"用户选的目录真的交给了网关"。
  final List<String> accepted = <String>[];
  final List<String> rejected = <String>[];
  final List<String> cancelled = <String>[];
  final List<String> sentPaths = <String>[];

  /// 下一次 startSend 返回的 id；null = 当场失败（原生不接单）。
  String? nextSendId = 'n-1';

  @override
  Stream<TransferProgress> get progress => progressCtl.stream;

  @override
  Stream<IncomingFileRequest> get incomingRequests => incomingCtl.stream;

  @override
  Future<String?> startSend(String path) async {
    sentPaths.add(path);
    return nextSendId;
  }

  @override
  Future<void> accept(String id, {required String directory}) async =>
      accepted.add('$id|$directory');

  @override
  Future<void> reject(String id) async => rejected.add(id);

  @override
  Future<void> cancel(String id) async => cancelled.add(id);

  /// 暂停/继续：默认支持（独立文件通道），用例可以关掉来验"按钮该不该出现"。
  @override
  bool supportsPause = true;
  final List<String> paused = <String>[];
  final List<String> resumed = <String>[];

  @override
  Future<void> pause(String id) async => paused.add(id);

  @override
  Future<void> resume(String id) async => resumed.add(id);

  /// 模拟原生推上来的一条进度/结局事件。
  void emit(TransferProgress event) => progressCtl.add(event);

  /// 模拟对端发来的接收请求。
  void incoming(IncomingFileRequest request) => incomingCtl.add(request);
}
