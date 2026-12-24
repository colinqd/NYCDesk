// 原生文件通道 → 界面层网关的翻译层。
//
// 这一层只做两件事：把 int id 与原生结局翻成界面认得的类型、把 offer 与进度分到两条流。
// 它必须单独测：真实现背后是 DLL + 会话线程，widget 测试里起不来；而翻译错了
// （比如 offer 被当成进度、id 拼错）界面上的表现是"点了没反应"或"进度挂在别人身上"，
// 在真机上极难看出来。

import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer_ffi.dart';

class _Channel implements TransferChannel {
  final StreamController<FfiTransferEvent> _events =
      StreamController<FfiTransferEvent>.broadcast();

  bool available = true;
  int sendId = 7;

  final List<String> sent = <String>[];
  final List<int> acceptedIds = <int>[];
  final List<String> acceptedDirs = <String>[];
  final List<int> rejected = <int>[];
  final List<int> cancelled = <int>[];

  void emit(FfiTransferEvent event) => _events.add(event);

  @override
  bool get transferAvailable => available;

  @override
  Stream<FfiTransferEvent> get transferEvents => _events.stream;

  @override
  int transferSend(String path) {
    sent.add(path);
    return sendId;
  }

  @override
  int transferAccept(int id, String directory) {
    acceptedIds.add(id);
    acceptedDirs.add(directory);
    return 0;
  }

  @override
  int transferReject(int id) {
    rejected.add(id);
    return 0;
  }

  @override
  int transferCancel(int id) {
    cancelled.add(id);
    return 0;
  }

  bool supportsPause = true;
  final List<int> paused = <int>[];
  final List<int> resumed = <int>[];

  @override
  bool get transferSupportsPause => supportsPause;

  @override
  bool transferPause(int id) {
    paused.add(id);
    return true;
  }

  @override
  bool transferResume(int id) {
    resumed.add(id);
    return true;
  }
}

FfiTransferEvent _event(
  int id, {
  bool incoming = false,
  bool outgoing = true,
  int total = 1000,
  int transferred = 400,
  TransferOutcome outcome = TransferOutcome.none,
  String name = '',
  String peer = '',
  String path = '',
  String detail = '',
}) =>
    FfiTransferEvent(
      id: id,
      incoming: incoming,
      outgoing: outgoing,
      total: total,
      transferred: transferred,
      outcome: outcome.index,
      name: name,
      peer: peer,
      path: path,
      detail: detail,
    );

void main() {
  test('对端 offer 只上报成接收请求，不许混进进度流', () async {
    final _Channel channel = _Channel();
    final FfiFileTransferGateway gateway = FfiFileTransferGateway(channel);
    final List<IncomingFileRequest> requests = <IncomingFileRequest>[];
    final List<TransferProgress> progress = <TransferProgress>[];
    final StreamSubscription<IncomingFileRequest> a = gateway.incomingRequests.listen(requests.add);
    final StreamSubscription<TransferProgress> b = gateway.progress.listen(progress.add);

    channel.emit(_event(
      42,
      incoming: true,
      outgoing: false,
      total: 8 * 1024 * 1024,
      transferred: 0,
      name: '会议纪要.pdf',
      peer: 'DESKTOP-ABC',
      path: r'C:\Users\DHL\Downloads\会议纪要.pdf',
    ));
    channel.emit(_event(
      43,
      incoming: true,
      outgoing: false,
      total: 1,
      transferred: 0,
      name: '无路径.bin',
      peer: 'DESKTOP-ABC',
    ));
    await Future<void>.delayed(Duration.zero);

    expect(requests, hasLength(2));
    expect(requests[0].id, '42');
    expect(requests[0].fileName, '会议纪要.pdf');
    expect(requests[0].totalBytes, 8 * 1024 * 1024);
    expect(requests[0].peerName, 'DESKTOP-ABC');
    expect(requests[0].savePath, r'C:\Users\DHL\Downloads\会议纪要.pdf');
    expect(requests[1].savePath, isNull, reason: '空路径按「还没定」处理，不传空串');
    // 接受之前没有"传输"这回事：此刻给进度条就是在告诉用户已经开始收了。
    expect(progress, isEmpty);

    gateway.dispose();
    await a.cancel();
    await b.cancel();
  });

  test('进度事件：id 转字符串、字节原样、方向原样', () async {
    final _Channel channel = _Channel();
    final FfiFileTransferGateway gateway = FfiFileTransferGateway(channel);
    final List<TransferProgress> progress = <TransferProgress>[];
    final StreamSubscription<TransferProgress> sub = gateway.progress.listen(progress.add);

    channel.emit(_event(9, outgoing: false, total: 5000, transferred: 1234));
    await Future<void>.delayed(Duration.zero);

    expect(progress.single.id, '9');
    expect(progress.single.outgoing, isFalse);
    expect(progress.single.total, 5000);
    expect(progress.single.transferred, 1234);
    expect(progress.single.outcome, TransferOutcomeKind.none);
    expect(progress.single.finished, isFalse);

    gateway.dispose();
    await sub.cancel();
  });

  test('结局事件：失败原文与落盘路径都要带上来', () async {
    final _Channel channel = _Channel();
    final FfiFileTransferGateway gateway = FfiFileTransferGateway(channel);
    final List<TransferProgress> progress = <TransferProgress>[];
    final StreamSubscription<TransferProgress> sub = gateway.progress.listen(progress.add);

    channel.emit(_event(3, outcome: TransferOutcome.failed, detail: 'write failed: ENOSPC'));
    channel.emit(_event(4, outgoing: false, outcome: TransferOutcome.received, path: r'C:\Users\DHL\Downloads\a.zip'));
    await Future<void>.delayed(Duration.zero);

    expect(progress[0].outcome, TransferOutcomeKind.failed);
    expect(progress[0].detail, 'write failed: ENOSPC');
    expect(progress[0].finished, isTrue);
    expect(progress[1].outcome, TransferOutcomeKind.received);
    expect(progress[1].path, r'C:\Users\DHL\Downloads\a.zip');

    gateway.dispose();
    await sub.cancel();
  });

  test('startSend 返回原生 id；原生不接单（0）时返回 null 而不是编一个假 id', () async {
    final _Channel channel = _Channel();
    final FfiFileTransferGateway gateway = FfiFileTransferGateway(channel);

    expect(await gateway.startSend(r'C:\tmp\a.bin'), '7');
    expect(channel.sent, <String>[r'C:\tmp\a.bin']);

    channel.sendId = 0;
    expect(await gateway.startSend(r'C:\tmp\b.bin'), isNull);

    gateway.dispose();
  });

  test('accept 把用户选的目录原样交给原生；reject / cancel 传回同一个 id', () async {
    final _Channel channel = _Channel();
    final FfiFileTransferGateway gateway = FfiFileTransferGateway(channel);

    await gateway.accept('11', directory: r'D:\收件');
    await gateway.reject('12');
    await gateway.cancel('13');

    expect(channel.acceptedIds, <int>[11]);
    expect(channel.acceptedDirs, <String>[r'D:\收件']);
    expect(channel.rejected, <int>[12]);
    expect(channel.cancelled, <int>[13]);

    gateway.dispose();
  });
}
