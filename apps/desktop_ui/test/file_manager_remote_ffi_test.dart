// 被控端文件面的 FFI 适配层验收（schema_rev 31）。
//
// 用**假通道**钉住四件事 —— 这些是「真 DLL」帮不上忙的部分：
//   1. 请求与应答的关联：先登记匹配器、再入队，所以「应答比登记快」不会丢事件；
//   2. 协议错误码翻成用户能做的下一步（不是把 FILE_ACCESS_DENIED 原样丢给用户）；
//   3. 被控端不回话时有超时，面板不会永远转圈；
//   4. `file_copy_start` 的语义是被控端内部的复制：本机 ↔ 被控端的收发明确不可用，
//      界面据此把「复制到对侧 / 移动到对侧」保持灰。

import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/protocol/gen/messages_gen.dart' as gen;
import 'package:nycdesk_desktop_ui/src/file_manager/file_ops.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/local_paths.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/remote_files_ffi.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_manager_ffi.dart' as ffi;
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer_ffi.dart';

import 'support/file_manager_fakes.dart';
import 'support/transfer_fakes.dart';

/// 假通道：记录收到什么，按调用方要求回什么（同步回事件也算一种，专门验「登记在前」）。
class FakeChannel implements ffi.FileOpsChannel {
  FakeChannel({this.availableValue = true});

  bool availableValue;

  final StreamController<ffi.FfiFileOpEvent> _events =
      StreamController<ffi.FfiFileOpEvent>.broadcast();

  @override
  Stream<ffi.FfiFileOpEvent> get events => _events.stream;

  @override
  bool get available => availableValue;

  final List<String> calls = <String>[];

  /// 下一次请求要回的事件；空 = 不回（验超时）。
  ffi.FfiFileOpEvent? nextReply;

  /// true = mkdir/delete 按请求内容自动回一条成功应答（目录传输要连发多条动作）。
  bool autoReply = false;

  /// 按路径给不同的列目录应答（目录递归要列多级）。
  final Map<String, ffi.FfiFileOpEvent> listReplies = <String, ffi.FfiFileOpEvent>{};

  void emit(ffi.FfiFileOpEvent event) => _events.add(event);

  int _reply() {
    final ffi.FfiFileOpEvent? reply = nextReply;
    if (reply != null) {
      // 同步投递：应答可能在 `_expect` 之后、`send()` 返回之前就到达。
      _events.add(reply);
    }
    return 0;
  }

  @override
  int list(String path, {String pageToken = ''}) {
    calls.add('list:$path:${pageToken.isEmpty ? '-' : pageToken}');
    final ffi.FfiFileOpEvent? perPath = listReplies[path];
    if (perPath != null) {
      _events.add(perPath);
      return 0;
    }
    return _reply();
  }

  @override
  int mkdir(String path, {bool parents = false}) {
    calls.add('mkdir:$path${parents ? ':parents' : ''}');
    if (autoReply) {
      _events.add(ffi.FfiFileOpEvent(
        ffi.FileOpKind.mkdir,
        gen.FileMkdir(path: path, parents: parents, reply: true, ok: true),
      ));
      return 0;
    }
    return _reply();
  }

  @override
  int delete(String path, {bool recursive = false}) {
    calls.add('delete:$path:${recursive ? 'recursive' : 'file'}');
    if (autoReply) {
      _events.add(ffi.FfiFileOpEvent(
        ffi.FileOpKind.delete,
        gen.FileDelete(path: path, recursive: recursive, reply: true, ok: true),
      ));
      return 0;
    }
    return _reply();
  }

  @override
  int move(String from, String to) {
    calls.add('move:$from->$to');
    return _reply();
  }

  @override
  int rename(String path, String name) {
    calls.add('rename:$path->$name');
    return _reply();
  }

  @override
  int stat(List<String> paths) {
    calls.add('stat:${paths.join(',')}');
    return _reply();
  }

  @override
  int copy(
    String copyId,
    List<String> sources,
    String destDir, {
    bool recursive = false,
    ffi.FileConflictPolicy conflict = ffi.FileConflictPolicy.fail,
  }) {
    calls.add('copy:$copyId:${sources.join(',')}->$destDir:${conflict.name}');
    return _reply();
  }
}

ffi.FfiFileOpEvent listReply({
  String path = '.',
  String root = 'C:/Users/me',
  String pageToken = '',
  List<gen.FileEntry> entries = const <gen.FileEntry>[],
  String errorCode = '',
  String message = '',
}) =>
    ffi.FfiFileOpEvent(
      ffi.FileOpKind.list,
      gen.FileList(
        path: path,
        reply: true,
        pageToken: pageToken,
        entries: entries,
        root: root,
        errorCode: errorCode,
        message: message,
      ),
    );

/// 假的原生传输通道：记录发出的请求，事件由用例按需推（进度/结局/offer）。
class FakeTransferChannel implements RemoteTransferChannel {
  FakeTransferChannel({
    this.availableValue = true,
    this.supportsSendTo = true,
    this.fileGetOk = true,
  });

  bool availableValue;
  bool supportsSendTo;
  bool fileGetOk;

  final StreamController<FfiTransferEvent> _events =
      StreamController<FfiTransferEvent>.broadcast();

  @override
  Stream<FfiTransferEvent> get transferEvents => _events.stream;

  @override
  bool get transferAvailable => availableValue;

  @override
  bool get transferSupportsSendTo => supportsSendTo;

  @override
  bool get fileGetSupported => fileGetOk;

  final List<String> sent = <String>[];
  final List<String> gets = <String>[];
  final List<String> acceptedDirs = <String>[];
  final List<String> rejectedIds = <String>[];
  final List<String> cancelledIds = <String>[];
  int nextId = 1;
  bool autoCompleteSends = false;
  bool failNextSend = false;

  void emit(FfiTransferEvent event) => _events.add(event);

  @override
  int transferSendTo(String path, String targetDir, String name) {
    if (failNextSend) {
      failNextSend = false;
      return 0;
    }
    final int id = nextId++;
    sent.add('$path|$targetDir|$name');
    if (autoCompleteSends) {
      scheduleMicrotask(() {
        emit(FfiTransferEvent(
          id: id,
          incoming: false,
          outgoing: true,
          total: 10,
          transferred: 10,
          outcome: TransferOutcome.sent.index,
          name: name,
        ));
      });
    }
    return id;
  }

  @override
  int fileGet(String path, int offset) {
    gets.add('$path|$offset');
    return 0;
  }

  @override
  int transferAccept(int id, String directory) {
    acceptedDirs.add('$id|$directory');
    return 0;
  }

  @override
  int transferReject(int id) {
    rejectedIds.add('$id');
    return 0;
  }

  @override
  int transferCancel(int id) {
    cancelledIds.add('$id');
    return 0;
  }
}

void main() {
  late FakeChannel channel;
  late FfiRemoteFiles files;

  setUp(() {
    channel = FakeChannel();
    files = FfiRemoteFiles(
      channel,
      listTimeout: const Duration(milliseconds: 50),
      actionTimeout: const Duration(milliseconds: 50),
    );
  });

  tearDown(() => files.dispose());

  test('列目录：应答里的目录/文件分得开，根标签与续页标记都带回来', () async {
    channel.nextReply = listReply(
      entries: <gen.FileEntry>[
        const gen.FileEntry(name: 'docs', isDir: true),
        const gen.FileEntry(name: 'a.txt', size: 12),
      ],
      pageToken: 'p2',
    );
    final listing = await files.list('.');
    expect(channel.calls, <String>['list:.:-']);
    expect(listing.rootLabel, 'C:/Users/me');
    expect(listing.nextPageToken, 'p2');
    expect(listing.hasMore, isTrue);
    expect(listing.items.map((item) => item.name), <String>['docs', 'a.txt']);
    expect(listing.items.first.isDirectory, isTrue);
    // 目录没有大小这个事实：画成 0 B 会让人以为它是空文件。
    expect(listing.items.first.sizeLabel, '—');
    expect(listing.items[1].sizeBytes, 12);
  });

  test('翻页：page_token 原样带给被控端（客户端不解析它）', () async {
    channel.nextReply = listReply(pageToken: '');
    await files.source.listMore('.', 'p2');
    expect(channel.calls.single, 'list:.:p2');
  });

  test('列目录失败：文案是「用户的下一步」，不是协议码', () async {
    channel.nextReply = listReply(errorCode: 'FILE_ACCESS_DENIED');
    await expectLater(
      files.list('../..'),
      throwsA(isA<FileOpError>().having(
        (FileOpError error) => error.message,
        'message',
        contains('只允许访问它自己的用户目录'),
      )),
    );
  });

  test('被控端不回话：列目录有超时，不会永远转圈', () async {
    await expectLater(
      files.list('.'),
      throwsA(isA<FileOpError>().having(
        (FileOpError error) => error.message,
        'message',
        contains('没有回应'),
      )),
    );
    // 超时之后那条待匹配必须被收掉，否则下一轮的应答会被它吃掉。
    expect(await files.list('.').then<Object?>((_) => null, onError: (_) => null), isNull);
    expect(channel.calls.length, 2);
  });

  test('超时请求的迟到应答不许认领下一个同形请求（D-13）', () async {
    // A 超时（50ms），没有应答。
    await expectLater(files.list('A'), throwsA(isA<FileOpError>()));
    // B 登记并发出。
    final Future<FileListing> listingB = files.list('B');
    // 旧应答 A 迟到：必须被墓碑吃掉，不能当成 B 的结果。
    channel.emit(listReply(
        path: 'A', entries: <gen.FileEntry>[const gen.FileEntry(name: 'from-a')]));
    await Future<void>.delayed(Duration.zero);
    // B 自己的应答到达。
    channel.emit(listReply(
        path: 'B', entries: <gen.FileEntry>[const gen.FileEntry(name: 'from-b')]));
    final FileListing listing = await listingB;
    expect(listing.path, 'B');
    expect(listing.items.single.name, 'from-b');
  });

  test('动作应答按类型匹配：别的动作应答不许认领当前动作（D-13）', () async {
    final Future<void> renaming = files.rename('a.txt', 'b.txt');
    channel.emit(ffi.FfiFileOpEvent(
      ffi.FileOpKind.mkdir,
      const gen.FileMkdir(path: 'x', reply: true, ok: true),
    ));
    await Future<void>.delayed(Duration.zero);
    bool settled = false;
    unawaited(renaming.then((_) => settled = true));
    await Future<void>.delayed(Duration.zero);
    expect(settled, isFalse, reason: 'mkdir 的应答不能被 rename 认领');

    channel.emit(ffi.FfiFileOpEvent(
      ffi.FileOpKind.rename,
      const gen.FileRename(path: 'a.txt', name: 'b.txt', reply: true, ok: true),
    ));
    await renaming;
  });

  test('dispose 立刻结算挂起的请求，不让调用方等到超时（D-13）', () async {
    final Future<FileListing> pending = files.list('.');
    files.dispose();
    await expectLater(
      pending,
      throwsA(isA<FileOpError>().having(
        (FileOpError error) => error.message,
        'message',
        contains('文件通道已关闭'),
      )),
    );
  });

  test('删除：目录带 recursive，文件不带', () async {
    channel.nextReply = ffi.FfiFileOpEvent(
      ffi.FileOpKind.delete,
      const gen.FileDelete(path: 'docs', recursive: true, permanent: true, reply: true, ok: true),
    );
    await files.remove('docs', recursive: true);
    channel.nextReply = ffi.FfiFileOpEvent(
      ffi.FileOpKind.delete,
      const gen.FileDelete(path: 'a.txt', reply: true, ok: true),
    );
    await files.remove('a.txt', recursive: false);
    expect(channel.calls, <String>['delete:docs:recursive', 'delete:a.txt:file']);
  });

  test('删非空目录被拒：翻成「要不要确认含子项」那句', () async {
    channel.nextReply = ffi.FfiFileOpEvent(
      ffi.FileOpKind.delete,
      const gen.FileDelete(reply: true, ok: false, errorCode: 'FILE_RECURSIVE_REQUIRED'),
    );
    await expectLater(
      files.remove('docs', recursive: false),
      throwsA(isA<FileOpError>().having(
        (FileOpError error) => error.message,
        'message',
        contains('含子项'),
      )),
    );
  });

  test('新建与改名：路径按「当前目录 + 名字」拼给被控端', () async {
    channel.nextReply = ffi.FfiFileOpEvent(
      ffi.FileOpKind.mkdir,
      const gen.FileMkdir(path: 'docs/new', reply: true, ok: true),
    );
    await files.ops.makeDirectory(directory: 'docs', name: 'new');
    channel.nextReply = ffi.FfiFileOpEvent(
      ffi.FileOpKind.rename,
      const gen.FileRename(path: 'a.txt', name: 'b.txt', reply: true, ok: true),
    );
    await files.ops.rename(path: 'a.txt', newName: 'b.txt');
    expect(channel.calls, <String>['mkdir:docs/new', 'rename:a.txt->b.txt']);
  });

  test('存在性：走 file_stat，而不是先列一遍目录', () async {
    channel.nextReply = ffi.FfiFileOpEvent(
      ffi.FileOpKind.stat,
      const gen.FileStat(
        reply: true,
        ok: true,
        stats: <gen.FileStatEntry>[gen.FileStatEntry(path: 'a.txt', exists: true)],
      ),
    );
    expect(await files.ops.exists('docs', 'a.txt'), isTrue);
    expect(channel.calls.single, 'stat:docs/a.txt');
  });

  test('跨机复制明确不可用：界面据此把「复制到对侧」保持灰', () {
    expect(files.ops.available, isTrue);
    expect(files.ops.transferAvailable, isFalse);
    expect(files.ops.transferUnavailableReason, contains('file_get'));
  });

  test('通道不可用（会话断了）：读面和动作面都说明原因', () {
    channel.availableValue = false;
    expect(files.source.available, isFalse);
    expect(files.source.unavailableReason, contains('连上会话'));
    expect(files.ops.available, isFalse);
  });


  test('跨机复制可用性：v1.28 两条导出与文件通道都在才可用，缺一个就保持灰', () {
    final FakeTransferChannel transfer = FakeTransferChannel();
    final FfiRemoteFiles withTransfer = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(withTransfer.dispose);
    expect(withTransfer.ops.transferAvailable, isTrue);
    expect(withTransfer.ops.transferUnavailableReason, isNull);

    transfer.supportsSendTo = false;
    expect(withTransfer.ops.transferAvailable, isFalse);
    expect(withTransfer.ops.transferUnavailableReason, contains('file_get'));
    transfer.supportsSendTo = true;
    transfer.fileGetOk = false;
    expect(withTransfer.ops.transferAvailable, isFalse);
    transfer.fileGetOk = true;
    transfer.availableValue = false;
    expect(withTransfer.ops.transferAvailable, isFalse);
  });

  test('本机→被控端单文件：transferSendTo 带目标目录与落盘名，进度与结局回到 onBytes', () async {
    final Directory temp = Directory.systemTemp.createTempSync('nycd416-send-');
    addTearDown(() {
      if (temp.existsSync()) {
        temp.deleteSync(recursive: true);
      }
    });
    final String source = localJoin(temp.path, 'a.txt');
    File(source).writeAsStringSync('hello');
    final FakeTransferChannel transfer = FakeTransferChannel();
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    final List<String> progress = <String>[];
    final Future<void> sending = receiveToRemote(
      files.ops,
      localPath: source,
      directory: 'docs',
      name: 'renamed.txt',
      onBytes: (int done, int total) => progress.add('$done/$total'),
    );
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(transfer.sent.single, '$source|docs|renamed.txt');
    transfer.emit(const FfiTransferEvent(
      id: 1,
      incoming: false,
      outgoing: true,
      total: 5,
      transferred: 4,
      outcome: 0,
      name: 'renamed.txt',
    ));
    transfer.emit(const FfiTransferEvent(
      id: 1,
      incoming: false,
      outgoing: true,
      total: 5,
      transferred: 5,
      outcome: 1,
      name: 'renamed.txt',
    ));
    await sending;
    expect(progress, <String>['4/5', '5/5']);
  });

  test('本机→被控端覆盖：先删远端同名再上传', () async {
    final Directory temp = Directory.systemTemp.createTempSync('nycd416-overwrite-');
    addTearDown(() {
      if (temp.existsSync()) {
        temp.deleteSync(recursive: true);
      }
    });
    final String source = localJoin(temp.path, 'a.txt');
    File(source).writeAsStringSync('hello');
    channel.autoReply = true;
    final FakeTransferChannel transfer = FakeTransferChannel()..autoCompleteSends = true;
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    await receiveToRemote(
      files.ops,
      localPath: source,
      directory: 'docs',
      name: 'a.txt',
      policy: ConflictPolicy.overwrite,
    );
    expect(channel.calls, <String>['delete:docs/a.txt:recursive']);
    expect(transfer.sent.single, '$source|docs|a.txt');
  });

  test('本机→被控端目录：先建远端目录树再逐文件上传', () async {
    final Directory temp = Directory.systemTemp.createTempSync('nycd416-upload-');
    addTearDown(() {
      if (temp.existsSync()) {
        temp.deleteSync(recursive: true);
      }
    });
    File(localJoin(temp.path, 'a.txt')).writeAsStringSync('aaa');
    Directory(localJoin(temp.path, 'sub')).createSync();
    File(localJoin(localJoin(temp.path, 'sub'), 'b.txt')).writeAsStringSync('bbbb');
    channel.autoReply = true;
    final FakeTransferChannel transfer = FakeTransferChannel()..autoCompleteSends = true;
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    final List<String> progress = <String>[];
    await receiveToRemote(
      files.ops,
      localPath: temp.path,
      isDirectory: true,
      name: 'tree',
      onBytes: (int done, int total) => progress.add('$done/$total'),
    );
    expect(
      channel.calls.where((String call) => call.startsWith('mkdir:')).toList(),
      <String>['mkdir:tree:parents', 'mkdir:tree/sub:parents'],
    );
    expect(
      transfer.sent.map((String entry) => entry.split('|').sublist(1).join('|')).toSet(),
      <String>{'tree|a.txt', 'tree/sub|b.txt'},
    );
    expect(progress.last, '7/7');
  });

  test('本机→被控端目录失败：清理已建的远端根目录', () async {
    final Directory temp = Directory.systemTemp.createTempSync('nycd416-fail-');
    addTearDown(() {
      if (temp.existsSync()) {
        temp.deleteSync(recursive: true);
      }
    });
    File(localJoin(temp.path, 'a.txt')).writeAsStringSync('aaa');
    channel.autoReply = true;
    final FakeTransferChannel transfer = FakeTransferChannel()..failNextSend = true;
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    await expectLater(
      receiveToRemote(files.ops, localPath: temp.path, isDirectory: true, name: 'tree'),
      throwsA(isA<FileOpError>()),
    );
    expect(channel.calls, contains('delete:tree:recursive'));
  });

  test('被控端→本机单文件：file_get 后按 offer 认领并 accept，进度与落盘路径回来', () async {
    final Directory temp = Directory.systemTemp.createTempSync('nycd416-download-');
    addTearDown(() {
      if (temp.existsSync()) {
        temp.deleteSync(recursive: true);
      }
    });
    final FakeTransferChannel transfer = FakeTransferChannel();
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    final List<String> progress = <String>[];
    final Future<void> downloading = sendToLocal(
      files.ops,
      path: 'docs/report.txt',
      localDirectory: temp.path,
      name: 'report.txt',
      onBytes: (int done, int total) => progress.add('$done/$total'),
    );
    await Future<void>.delayed(Duration.zero);
    expect(transfer.gets.single, 'docs/report.txt|0');
    transfer.emit(const FfiTransferEvent(
      id: 7,
      incoming: false,
      outgoing: false,
      total: 0,
      transferred: 0,
      outcome: 0,
      name: 'report.txt',
    ));
    await Future<void>.delayed(Duration.zero);
    expect(
      files.claimIncoming(const IncomingFileRequest(
        id: '7',
        fileName: 'report.txt',
        totalBytes: 12,
        peerName: '被控端',
      )),
      isTrue,
    );
    transfer.emit(const FfiTransferEvent(
      id: 7,
      incoming: true,
      outgoing: false,
      total: 12,
      transferred: 0,
      outcome: 0,
      name: 'report.txt',
      peer: '被控端',
    ));
    await Future<void>.delayed(Duration.zero);
    expect(transfer.acceptedDirs.single, '7|${temp.path}');
    transfer.emit(const FfiTransferEvent(
      id: 7,
      incoming: false,
      outgoing: false,
      total: 12,
      transferred: 5,
      outcome: 0,
      name: 'report.txt',
    ));
    transfer.emit(FfiTransferEvent(
      id: 7,
      incoming: false,
      outgoing: false,
      total: 12,
      transferred: 12,
      outcome: TransferOutcome.received.index,
      name: 'report.txt',
      path: localJoin(temp.path, 'report.txt'),
    ));
    await downloading;
    expect(progress, <String>['5/12', '12/12']);
    expect(
      files.claimIncoming(const IncomingFileRequest(
        id: '7',
        fileName: 'report.txt',
        totalBytes: 12,
        peerName: '被控端',
      )),
      isFalse,
    );
  });

  test('被控端→本机：file_get 失败回包翻成用户能做的下一步', () async {
    final FakeTransferChannel transfer = FakeTransferChannel();
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    final Future<void> downloading = sendToLocal(
      files.ops,
      path: 'docs/missing.txt',
      name: 'missing.txt',
    );
    await Future<void>.delayed(Duration.zero);
    transfer.emit(const FfiTransferEvent(
      id: 3,
      incoming: false,
      outgoing: false,
      total: 0,
      transferred: 0,
      outcome: 3,
      name: 'missing.txt',
      detail: 'FILE_NOT_FOUND: no such file',
    ));
    await expectLater(downloading, throwsFileOpError('已经没有这个文件'));
  });

  test('被控端→本机：offer 到达前取消，不 accept 而是 cancel 请求', () async {
    final FakeTransferChannel transfer = FakeTransferChannel();
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    bool cancelled = false;
    final Future<void> downloading = sendToLocal(
      files.ops,
      path: 'docs/big.bin',
      name: 'big.bin',
      cancelled: () => cancelled,
    );
    await Future<void>.delayed(Duration.zero);
    transfer.emit(const FfiTransferEvent(
      id: 9,
      incoming: false,
      outgoing: false,
      total: 0,
      transferred: 0,
      outcome: 0,
      name: 'big.bin',
    ));
    await Future<void>.delayed(Duration.zero);
    cancelled = true;
    await expectLater(downloading, throwsA(isA<FileOpCancelled>()));
    expect(transfer.cancelledIds, contains('9'));
    expect(transfer.acceptedDirs, isEmpty);
  });

  test('被控端→本机目录：递归列远端、建本地目录、逐文件取回', () async {
    final Directory temp = Directory.systemTemp.createTempSync('nycd416-tree-');
    addTearDown(() {
      if (temp.existsSync()) {
        temp.deleteSync(recursive: true);
      }
    });
    channel.listReplies['tree'] = listReply(
      path: 'tree',
      entries: <gen.FileEntry>[
        const gen.FileEntry(name: 'sub', isDir: true),
        const gen.FileEntry(name: 'a.txt', size: 3),
      ],
    );
    channel.listReplies['tree/sub'] = listReply(
      path: 'tree/sub',
      entries: <gen.FileEntry>[const gen.FileEntry(name: 'b.txt', size: 4)],
    );
    final FakeTransferChannel transfer = FakeTransferChannel();
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    final List<String> progress = <String>[];
    final Future<void> downloading = sendToLocal(
      files.ops,
      path: 'tree',
      isDirectory: true,
      localDirectory: temp.path,
      name: 'tree',
      onBytes: (int done, int total) => progress.add('$done/$total'),
    );
    Future<void> complete(int id, String name, String saved, int total) async {
      transfer.emit(FfiTransferEvent(
        id: id,
        incoming: false,
        outgoing: false,
        total: 0,
        transferred: 0,
        outcome: 0,
        name: name,
      ));
      await Future<void>.delayed(Duration.zero);
      transfer.emit(FfiTransferEvent(
        id: id,
        incoming: true,
        outgoing: false,
        total: total,
        transferred: 0,
        outcome: 0,
        name: name,
      ));
      await Future<void>.delayed(Duration.zero);
      transfer.emit(FfiTransferEvent(
        id: id,
        incoming: false,
        outgoing: false,
        total: total,
        transferred: total,
        outcome: TransferOutcome.received.index,
        name: name,
        path: saved,
      ));
      await Future<void>.delayed(Duration.zero);
    }

    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(transfer.gets, <String>['tree/a.txt|0']);
    await complete(1, 'a.txt', localJoin(localJoin(temp.path, 'tree'), 'a.txt'), 3);
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(transfer.gets, <String>['tree/a.txt|0', 'tree/sub/b.txt|0']);
    await complete(
      2,
      'b.txt',
      localJoin(localJoin(localJoin(temp.path, 'tree'), 'sub'), 'b.txt'),
      4,
    );
    await downloading;
    expect(Directory(localJoin(localJoin(temp.path, 'tree'), 'sub')).existsSync(), isTrue);
    expect(progress.last, '7/7');
  });

  test('跨机复制挂进控制面板队列：上传开始就有一条进行中的记录', () async {
    final Directory temp = Directory.systemTemp.createTempSync('nycd416-queue-');
    addTearDown(() {
      if (temp.existsSync()) {
        temp.deleteSync(recursive: true);
      }
    });
    final String source = localJoin(temp.path, 'a.txt');
    File(source).writeAsStringSync('hello');
    final FakeTransferChannel transfer = FakeTransferChannel();
    final FfiRemoteFiles files = FfiRemoteFiles(channel, transfer: transfer);
    addTearDown(files.dispose);
    final FakeTransferGateway gateway = FakeTransferGateway();
    final FileTransferController queue = FileTransferController(gateway: gateway);
    addTearDown(queue.dispose);
    files.attachTransferQueue(queue);
    final Future<void> sending = receiveToRemote(
      files.ops,
      localPath: source,
      name: 'a.txt',
    );
    await Future<void>.delayed(const Duration(milliseconds: 10));
    expect(queue.entries.single.fileName, 'a.txt');
    expect(queue.entries.single.direction, TransferDirection.send);
    transfer.emit(const FfiTransferEvent(
      id: 1,
      incoming: false,
      outgoing: true,
      total: 10,
      transferred: 10,
      outcome: 1,
      name: 'a.txt',
    ));
    await sending;
  });

}
