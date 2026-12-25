// 被控端文件面的 FFI 实现（schema_rev 31，NYCD-264 的能力层 + NYCD-265 的界面；
// NYCD-416 接上跨机复制双向）。
//
// 三件事只能在这里做，界面与 controller 都不该知道：
//   * 请求 → 应答关联：原生侧按「发一条、回一条」的顺序投递事件，所以每次请求先在
//     [_expect] 里登记一个匹配器，再入队，避免「应答比登记快」丢事件；
//   * 超时：被控端不回话时不能让面板永远转圈（5 秒列表 / 30 秒动作 / 传输按进度续命）；
//   * 错误翻译：协议码 → 用户能做的下一步（[describeRemoteFileError]）。
//
// 跨机复制走 v1.28 的两条导出：
//   * 本机 → 被控端：`nycdesk_transfer_send_to`（file_offer.target_dir + 落盘名）；
//   * 被控端 → 本机：`nycdesk_file_get`（session.file_get）→ 对端回 file_offer →
//     `nycdesk_transfer_accept` 落到本机目录。
// 目录按「建目录 + 逐文件」递归：协议没有目录传输这一条消息，硬造一条会让断点续传、
// 冲突策略、进度口径全部变成两套。

import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart';

import '../transfer/file_manager_ffi.dart' as ffi;
import '../transfer/file_manager_ffi.dart' show FfiFileOpEvent, FileOpsChannel;
import '../transfer/file_transfer.dart';
import '../transfer/file_transfer_ffi.dart' show FfiTransferEvent, RemoteTransferChannel, TransferOutcome;
import '../../protocol/gen/messages_gen.dart' hide FileOpFailure;
import 'file_entry.dart';
import 'file_manager_binding.dart';
import 'file_ops.dart';
import 'file_source.dart';
import 'local_paths.dart';

/// 被控端一栏的数据源 + 动作面，背后是 FFI 的文件管理通道。
class FfiRemoteFiles implements RemoteFilesBinding, IncomingOfferClaimer, TransferQueueAware {
  FfiRemoteFiles(
    this.channel, {
    this.transfer,
    this.displayNameValue = '被控端',
    this.listTimeout = const Duration(seconds: 5),
    this.actionTimeout = const Duration(seconds: 30),
    this.transferTimeout = const Duration(minutes: 10),
  });

  final FileOpsChannel channel;

  /// v1.28 的跨机复制通道；老 DLL 缺导出时为 null（界面把跨机复制保持灰）。
  final RemoteTransferChannel? transfer;

  final String displayNameValue;

  /// 一次列目录最多等多久。被控端不回话时面板不能永远转圈。
  final Duration listTimeout;

  /// 一次动作（建目录/删除/改名/移动）最多等多久。
  final Duration actionTimeout;

  /// 一次跨机传输（含等 offer）最多等多久。传输本身可能很久，超时只兜「对端没回应」。
  final Duration transferTimeout;

  late final FfiRemoteFileSource _source = FfiRemoteFileSource(this);
  late final FfiRemoteFileOps _ops = FfiRemoteFileOps(this);

  @override
  FileSource get source => _source;

  @override
  FileSideOps get ops => _ops;

  /// 允许的根的绝对路径（只用于给用户看「你在对方哪台机器的哪个目录」）。
  String _rootLabel = '';

  String get rootLabel => _rootLabel;

  final List<_Pending> _pending = <_Pending>[];

  /// 已超时请求的墓碑：原生按「发一条、回一条」顺序投递，超时那条的迟到应答
  /// 一定先于任何新请求的应答到达。不先丢掉它，新请求会把旧结果当成自己的（D-13）。
  final List<_Pending> _stale = <_Pending>[];

  StreamSubscription<FfiFileOpEvent>? _subscription;

  /// 控制面板那条传输队列：文件管理器发起的传输也挂进去，用户在一个地方看到进度。
  FileTransferController? _queue;

  /// 正在由文件管理器认领的下载（按原生请求 id）。控制面板据此跳过「接收文件」弹窗。
  final Set<int> _claimedIncoming = <int>{};

  /// 进行中的传输的收尾钩子：dispose 时立刻结算，不让调用方等到超时。
  final Set<void Function(Object error)> _aborters = <void Function(Object error)>{};

  void _ensureListening() {
    _subscription ??= channel.events.listen(_dispatch);
  }

  void _dispatch(FfiFileOpEvent event) {
    for (int index = 0; index < _stale.length; index++) {
      if (_stale[index].match(event)) {
        _stale.removeAt(index);
        return;
      }
    }
    if (_pending.isEmpty) {
      return;
    }
    // 严格 FIFO：只认队首，且类型/动作必须对得上；对不上说明是更早的陈旧事件。
    final _Pending head = _pending.first;
    if (!head.match(event)) {
      return;
    }
    _pending.removeAt(0);
    head.settle(event);
  }

  /// 登记一个「等下一条满足条件的事件」，然后才让调用方发请求。
  ///
  /// 顺序反过来（先发后登记）在原生侧回得快时会丢应答 —— 那是最难查的一类空指针式卡死。
  _Pending _expect(bool Function(FfiFileOpEvent) match, Duration timeout) {
    _ensureListening();
    final _Pending pending = _Pending(match);
    _pending.add(pending);
    // 超时必须落到**同一个** completer 上：另起一个 `.timeout()` 只让那条派生 future 失败，
    // 真正在 await 的还是原来那条 —— 表现就是「超时没生效、面板一直转」。
    pending.timer = Timer(timeout, () {
      if (pending.completer.isCompleted) {
        return;
      }
      _pending.remove(pending);
      _stale.add(pending);
      if (_stale.length > 16) {
        _stale.removeAt(0);
      }
      pending.completer.completeError(
        const FileOpError('被控端没有回应（可能已断线）：刷新一下再试'),
      );
    });
    return pending;
  }

  /// 等一个「类型也对」的应答：匹配器只按 kind 认领，这里再确认解出来的消息类型。
  /// 两者都要：旧 DLL 若把 JSON 解成别的消息，宁可报一句「意外的应答」，也不许 cast 崩。
  Future<T> _awaitMessage<T extends Object>(_Pending pending) async {
    final FfiFileOpEvent event = await pending.completer.future;
    final Object message = event.message;
    if (message is T) {
      return message;
    }
    throw const FileOpError('被控端回了意外的应答：刷新一下再看');
  }

  /// 列一页。[pageToken] 为空 = 第一页。
  Future<FileListing> list(String path, {String pageToken = ''}) async {
    final _Pending pending = _expect(
      (FfiFileOpEvent event) =>
          event.kind == ffi.FileOpKind.list &&
          event.message is FileList &&
          (event.message as FileList).reply,
      listTimeout,
    );
    final int code = channel.list(path.isEmpty ? '.' : path, pageToken: pageToken);
    if (code != 0) {
      _pending.remove(pending);
      pending.timer?.cancel();
      throw FileOpError(_ffiErrorText(code));
    }
    final FileList reply = await _awaitMessage<FileList>(pending);
    if (reply.errorCode.isNotEmpty) {
      throw FileOpError(
        describeRemoteFileError(reply.errorCode, reply.message),
        code: reply.errorCode,
      );
    }
    if (reply.root.isNotEmpty) {
      _rootLabel = reply.root;
    }
    return FileListing(
      path: reply.path.isEmpty ? (path.isEmpty ? '.' : path) : reply.path,
      rootLabel: reply.root,
      nextPageToken: reply.pageToken,
      items: <FileItem>[
        for (final FileEntry entry in reply.entries)
          FileItem(
            name: entry.name,
            isDirectory: entry.isDir,
            sizeBytes: entry.size,
          ),
      ],
    );
  }

  /// 被控端上的一个动作（请求 + 一条应答）。
  Future<void> _action({
    required String what,
    required ffi.FileOpKind kind,
    required int Function() send,
  }) async {
    final _Pending pending = _expect(
      (FfiFileOpEvent event) => event.kind == kind && _replyOf(event) != null,
      actionTimeout,
    );
    final int code = send();
    if (code != 0) {
      _pending.remove(pending);
      pending.timer?.cancel();
      throw FileOpError(_ffiErrorText(code));
    }
    final _Reply reply = _replyOf(await pending.completer.future)!;
    if (!reply.ok) {
      throw FileOpError(
        reply.code.isEmpty
            ? '被控端拒绝了这次$what'
            : describeRemoteFileError(reply.code, reply.detail),
        code: reply.code.isEmpty ? null : reply.code,
      );
    }
  }

  /// 四条动作应答（mkdir/delete/move/rename）形状相同：ok + error_code + message。
  /// 判别键是 `reply == true`（请求为 false），response 类型决定走哪一支。
  static _Reply? _replyOf(FfiFileOpEvent event) {
    final Object message = event.message;
    bool? reply;
    String code = '';
    String detail = '';
    bool ok = false;
    if (message is FileMkdir) {
      reply = message.reply;
      ok = message.ok;
      code = message.errorCode;
      detail = message.message;
    } else if (message is FileDelete) {
      reply = message.reply;
      ok = message.ok;
      code = message.errorCode;
      detail = message.message;
    } else if (message is FileMove) {
      reply = message.reply;
      ok = message.ok;
      code = message.errorCode;
      detail = message.message;
    } else if (message is FileRename) {
      reply = message.reply;
      ok = message.ok;
      code = message.errorCode;
      detail = message.message;
    }
    if (reply != true) {
      return null;
    }
    return _Reply(ok: ok, code: code, detail: detail);
  }

  Future<void> makeDirectory(String path) =>
      _action(what: '新建', kind: ffi.FileOpKind.mkdir, send: () => channel.mkdir(path));

  /// 建目录并允许父目录不存在（mkdir -p）：目录传输逐层建远端目录时用。
  Future<void> makeDirectoryParents(String path) => _action(
      what: '新建',
      kind: ffi.FileOpKind.mkdir,
      send: () => channel.mkdir(path, parents: true));

  Future<void> remove(String path, {required bool recursive}) => _action(
      what: '删除',
      kind: ffi.FileOpKind.delete,
      send: () => channel.delete(path, recursive: recursive));

  Future<void> rename(String path, String name) =>
      _action(what: '改名', kind: ffi.FileOpKind.rename, send: () => channel.rename(path, name));

  Future<void> move(String from, String to) =>
      _action(what: '移动', kind: ffi.FileOpKind.move, send: () => channel.move(from, to));

  // ---- 跨机复制（v1.28） ----

  @override
  void attachTransferQueue(FileTransferController controller) {
    _queue = controller;
  }

  @override
  void detachTransferQueue() {
    _queue = null;
  }

  @override
  bool claimIncoming(IncomingFileRequest request) {
    final int? id = int.tryParse(request.id);
    return id != null && _claimedIncoming.contains(id);
  }

  /// 本机 → 被控端：单文件直接发；目录先建远端目录树，再逐文件发。
  Future<void> receiveToRemote({
    required String localPath,
    required bool isDirectory,
    required String directory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  }) async {
    _requireTransfer();
    final String remoteDir = directory.isEmpty ? '.' : directory;
    if (!isDirectory) {
      final int total = await File(localPath).length();
      if (policy == ConflictPolicy.overwrite) {
        await _deleteRemoteIfExists(_remoteJoin(remoteDir, name));
      }
      await _uploadOne(
        localPath: localPath,
        remoteDirectory: remoteDir,
        name: name,
        onBytes: onBytes,
        cancelled: cancelled,
        totalBytes: total,
      );
      return;
    }
    final String remoteRoot = _remoteJoin(remoteDir, name);
    final List<_TreeEntry> entries = await _localTree(localPath);
    final int total = entries.where((_TreeEntry e) => !e.isDir).fold(0, (int sum, _TreeEntry e) => sum + e.size);
    if (policy == ConflictPolicy.overwrite) {
      await _deleteRemoteIfExists(remoteRoot);
    }
    bool created = false;
    try {
      await makeDirectoryParents(remoteRoot);
      created = true;
      for (final _TreeEntry entry in entries.where((_TreeEntry e) => e.isDir)) {
        if (cancelled()) {
          throw const FileOpCancelled();
        }
        await makeDirectoryParents(_remoteJoin(remoteRoot, entry.relative));
      }
      int done = 0;
      for (final _TreeEntry entry in entries.where((_TreeEntry e) => !e.isDir)) {
        if (cancelled()) {
          throw const FileOpCancelled();
        }
        final String target = _remoteJoin(remoteRoot, entry.relative);
        await _uploadOne(
          localPath: entry.path,
          remoteDirectory: _remoteParent(target),
          name: _remoteBaseName(target),
          onBytes: onBytes,
          cancelled: cancelled,
          completedBefore: done,
          totalBytes: total,
        );
        done += entry.size;
        onBytes(done, total);
      }
    } on Object {
      if (created) {
        try {
          await remove(remoteRoot, recursive: true);
        } on Object {
          // 清理失败不盖住原始失败原因。
        }
      }
      rethrow;
    }
  }

  /// 被控端 → 本机：单文件走 file_get + accept；目录递归列远端、建本地目录、逐文件取。
  Future<void> sendToLocal({
    required String path,
    required bool isDirectory,
    required String localDirectory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  }) async {
    _requireTransfer();
    if (!isDirectory) {
      if (policy == ConflictPolicy.overwrite) {
        await _deleteLocalIfExists(localJoin(localDirectory, name));
      }
      await _downloadOne(
        remotePath: path,
        localDirectory: localDirectory,
        name: name,
        onBytes: onBytes,
        cancelled: cancelled,
      );
      return;
    }
    final String localRoot = localJoin(localDirectory, name);
    if (policy == ConflictPolicy.overwrite) {
      await _deleteLocalIfExists(localRoot);
    }
    final List<_TreeEntry> entries = await _remoteTree(path);
    final int total = entries.where((_TreeEntry e) => !e.isDir).fold(0, (int sum, _TreeEntry e) => sum + e.size);
    bool created = false;
    try {
      await Directory(localRoot).create(recursive: true);
      created = true;
      for (final _TreeEntry entry in entries.where((_TreeEntry e) => e.isDir)) {
        if (cancelled()) {
          throw const FileOpCancelled();
        }
        await Directory(localJoin(localRoot, entry.relative)).create(recursive: true);
      }
      int done = 0;
      for (final _TreeEntry entry in entries.where((_TreeEntry e) => !e.isDir)) {
        if (cancelled()) {
          throw const FileOpCancelled();
        }
        final String target = localJoin(localRoot, entry.relative);
        await _downloadOne(
          remotePath: entry.path,
          localDirectory: localParent(target),
          name: localBaseName(target),
          onBytes: onBytes,
          cancelled: cancelled,
          completedBefore: done,
          totalBytes: total,
        );
        done += entry.size;
        onBytes(done, total);
      }
    } on Object {
      if (created) {
        try {
          await Directory(localRoot).delete(recursive: true);
        } on Object {
          // 清理失败不盖住原始失败原因。
        }
      }
      rethrow;
    }
  }

  RemoteTransferChannel _requireTransfer() {
    final RemoteTransferChannel? t = transfer;
    if (t == null || !_ops.transferAvailable) {
      throw FileOpError(_ops.transferUnavailableReason ?? kRemoteTransferUnavailableReason);
    }
    return t;
  }

  Future<void> _uploadOne({
    required String localPath,
    required String remoteDirectory,
    required String name,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
    int completedBefore = 0,
    int totalBytes = 0,
  }) async {
    final RemoteTransferChannel t = transfer!;
    final int id = t.transferSendTo(localPath, remoteDirectory, name);
    if (id == 0) {
      throw const FileOpError('文件通道不可用：发送请求没能发出去');
    }
    _queue?.trackExternal(
      id: '$id',
      fileName: name,
      totalBytes: totalBytes,
      direction: TransferDirection.send,
    );
    final Completer<FfiTransferEvent> result = Completer<FfiTransferEvent>();
    Timer? poll;
    Timer? timeout;
    late final StreamSubscription<FfiTransferEvent> sub;
    void abort(Object error) {
      if (!result.isCompleted) {
        result.completeError(error);
      }
    }
    _aborters.add(abort);
    sub = t.transferEvents.listen((FfiTransferEvent event) {
      if (event.incoming || event.id != id) {
        return;
      }
      if (event.outcomeKind == TransferOutcome.none) {
        onBytes(completedBefore + event.transferred, totalBytes > 0 ? totalBytes : event.total);
        return;
      }
      if (event.total > 0) {
        onBytes(completedBefore + event.transferred, totalBytes > 0 ? totalBytes : event.total);
      }
      if (!result.isCompleted) {
        result.complete(event);
      }
    });
    poll = Timer.periodic(const Duration(milliseconds: 20), (_) {
      if (!cancelled()) {
        return;
      }
      t.transferCancel(id);
      abort(const FileOpCancelled());
    });
    timeout = Timer(transferTimeout, () {
      t.transferCancel(id);
      abort(FileOpError('传输超时：被控端没有回应'));
    });
    try {
      final FfiTransferEvent done = await result.future;
      if (done.outcomeKind == TransferOutcome.sent) {
        return;
      }
      throw _transferFailure(done);
    } finally {
      _aborters.remove(abort);
      poll.cancel();
      timeout.cancel();
      unawaited(sub.cancel());
    }
  }

  Future<void> _downloadOne({
    required String remotePath,
    required String localDirectory,
    required String name,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
    int completedBefore = 0,
    int totalBytes = 0,
  }) async {
    final RemoteTransferChannel t = transfer!;
    final String offerName = _remoteBaseName(remotePath);
    final Completer<FfiTransferEvent> offer = Completer<FfiTransferEvent>();
    final Completer<FfiTransferEvent> result = Completer<FfiTransferEvent>();
    int? requestId;
    Timer? poll;
    Timer? timeout;
    late final StreamSubscription<FfiTransferEvent> sub;
    void abort(Object error) {
      if (!offer.isCompleted) {
        offer.completeError(error);
      } else if (!result.isCompleted) {
        result.completeError(error);
      }
    }
    _aborters.add(abort);
    sub = t.transferEvents.listen((FfiTransferEvent event) {
      if (event.incoming) {
        if (requestId != null && event.id == requestId && !offer.isCompleted) {
          offer.complete(event);
        }
        return;
      }
      if (requestId == null) {
        if (event.outgoing || event.name != offerName) {
          return;
        }
        if (event.outcomeKind == TransferOutcome.none) {
          // native 在 kGet 入队时先发一条「请求已排队」的进度：它的 id 就是这次
          // file_get 的请求 id，后续 offer/结局都按它对应。
          requestId = event.id;
          _claimedIncoming.add(event.id);
          return;
        }
        // 还没等到 offer 就失败（FILE_NOT_FOUND / 会话结束 / 超时）。
        if (!offer.isCompleted) {
          offer.complete(event);
        }
        return;
      }
      if (event.id != requestId) {
        return;
      }
      if (event.outcomeKind == TransferOutcome.none) {
        onBytes(completedBefore + event.transferred, totalBytes > 0 ? totalBytes : event.total);
        return;
      }
      if (event.total > 0) {
        onBytes(completedBefore + event.transferred, totalBytes > 0 ? totalBytes : event.total);
      }
      if (!result.isCompleted) {
        result.complete(event);
      }
    });
    poll = Timer.periodic(const Duration(milliseconds: 20), (_) {
      if (!cancelled()) {
        return;
      }
      final int? id = requestId;
      if (id != null) {
        t.transferCancel(id);
      }
      abort(const FileOpCancelled());
    });
    timeout = Timer(transferTimeout, () {
      final int? id = requestId;
      if (id != null) {
        t.transferCancel(id);
      }
      abort(FileOpError('传输超时：被控端没有回应'));
    });
    try {
      final int code = t.fileGet(remotePath, 0);
      if (code != 0) {
        throw FileOpError(_ffiErrorText(code));
      }
      final FfiTransferEvent first = await offer.future;
      if (first.outcomeKind != TransferOutcome.none) {
        throw _transferFailure(first);
      }
      if (cancelled()) {
        t.transferReject(first.id);
        throw const FileOpCancelled();
      }
      t.transferAccept(first.id, localDirectory);
      final FfiTransferEvent done = await result.future;
      if (done.outcomeKind != TransferOutcome.received) {
        throw _transferFailure(done);
      }
      final String saved =
          done.path.isNotEmpty ? done.path : localJoin(localDirectory, offerName);
      final String target = localJoin(localDirectory, name);
      if (saved != target) {
        await _renameLocal(saved, target);
      }
    } finally {
      _aborters.remove(abort);
      final int? id = requestId;
      if (id != null) {
        _claimedIncoming.remove(id);
      }
      poll.cancel();
      timeout.cancel();
      unawaited(sub.cancel());
    }
  }

  Future<void> _deleteRemoteIfExists(String path) async {
    try {
      await remove(path, recursive: true);
    } on FileOpError catch (error) {
      if (error.code != 'FILE_NOT_FOUND') {
        rethrow;
      }
    }
  }

  Future<List<_TreeEntry>> _localTree(String root) async {
    final List<_TreeEntry> out = <_TreeEntry>[];
    await for (final FileSystemEntity entity
        in Directory(root).list(recursive: true, followLinks: false)) {
      final String relative = _relativeLocal(root, entity.path);
      if (entity is Directory) {
        out.add(_TreeEntry(relative: relative, isDir: true, path: entity.path, size: 0));
      } else if (entity is File) {
        out.add(_TreeEntry(
          relative: relative,
          isDir: false,
          path: entity.path,
          size: await entity.length(),
        ));
      }
    }
    out.sort(_compareTreeEntries);
    return out;
  }

  Future<List<_TreeEntry>> _remoteTree(String root) async {
    final List<_TreeEntry> out = <_TreeEntry>[];
    Future<void> walk(String directory, String prefix) async {
      String token = '';
      do {
        final FileListing page = token.isEmpty
            ? await list(directory)
            : await list(directory, pageToken: token);
        for (final FileItem item in page.items) {
          final String relative = prefix.isEmpty ? item.name : '$prefix/${item.name}';
          final String child = _remoteJoin(directory, item.name);
          out.add(_TreeEntry(
            relative: relative,
            isDir: item.isDirectory,
            path: child,
            size: item.sizeBytes,
          ));
          if (item.isDirectory) {
            await walk(child, relative);
          }
        }
        token = page.nextPageToken;
      } while (token.isNotEmpty);
    }

    await walk(root, '');
    out.sort(_compareTreeEntries);
    return out;
  }

  void dispose() {
    const FileOpError closed = FileOpError('文件通道已关闭');
    for (final void Function(Object error) abort in List<void Function(Object error)>.of(_aborters)) {
      abort(closed);
    }
    _aborters.clear();
    _claimedIncoming.clear();
    _queue = null;
    _subscription?.cancel();
    _subscription = null;
    // 关窗/断线时把挂起的 await 立刻结算掉，不让调用方等到 5–30 秒超时（D-13）。
    for (final _Pending pending in <_Pending>[..._pending, ..._stale]) {
      pending.fail(closed);
    }
    _pending.clear();
    _stale.clear();
  }
}

/// 目录在前、同组按相对路径：目录传输的进度与测试断言都按这个稳定序走。
int _compareTreeEntries(_TreeEntry left, _TreeEntry right) {
  if (left.isDir != right.isDir) {
    return left.isDir ? -1 : 1;
  }
  return left.relative.compareTo(right.relative);
}

/// 一次目录遍历里的一项（相对路径用 `/` 分隔，与远端口径一致）。
class _TreeEntry {
  const _TreeEntry({
    required this.relative,
    required this.isDir,
    required this.path,
    required this.size,
  });

  final String relative;
  final bool isDir;
  final String path;
  final int size;
}

/// 传输结局 → 异常。协议错误码（`FILE_*: detail`）翻成用户能做的下一步。
Object _transferFailure(FfiTransferEvent event) {
  switch (event.outcomeKind) {
    case TransferOutcome.cancelled:
      return const FileOpCancelled();
    case TransferOutcome.declined:
      return const FileOpError('对方拒绝接收');
    case TransferOutcome.failed:
      final String detail = event.detail;
      if (detail.startsWith('FILE_')) {
        final int colon = detail.indexOf(':');
        final String code = colon < 0 ? detail : detail.substring(0, colon);
        final String message = colon < 0 ? '' : detail.substring(colon + 1).trim();
        return FileOpError(describeRemoteFileError(code, message), code: code);
      }
      return FileOpError(detail.isEmpty ? '传输失败' : detail);
    default:
      return const FileOpError('传输失败');
  }
}

String _remoteJoin(String directory, String name) {
  if (directory.isEmpty || directory == '.') {
    return name;
  }
  return directory.endsWith('/') ? '$directory$name' : '$directory/$name';
}

String _remoteParent(String path) {
  final int slash = path.lastIndexOf('/');
  return slash <= 0 ? '.' : path.substring(0, slash);
}

String _remoteBaseName(String path) {
  final int slash = path.lastIndexOf('/');
  return slash < 0 ? path : path.substring(slash + 1);
}

String _relativeLocal(String root, String path) {
  String prefix = root;
  while (prefix.length > 1 && (prefix.endsWith('/') || prefix.endsWith(r'\'))) {
    prefix = prefix.substring(0, prefix.length - 1);
  }
  String relative = path.startsWith(prefix) ? path.substring(prefix.length) : path;
  while (relative.startsWith('/') || relative.startsWith(r'\')) {
    relative = relative.substring(1);
  }
  return relative.replaceAll(r'\', '/');
}

Future<void> _deleteLocalIfExists(String path) async {
  final FileSystemEntityType type = await FileSystemEntity.type(path, followLinks: false);
  if (type == FileSystemEntityType.notFound) {
    return;
  }
  if (type == FileSystemEntityType.directory) {
    await Directory(path).delete(recursive: true);
    return;
  }
  await File(path).delete();
}

Future<void> _renameLocal(String from, String to) async {
  if (from == to) {
    return;
  }
  final FileSystemEntityType type = await FileSystemEntity.type(from, followLinks: false);
  if (type == FileSystemEntityType.notFound) {
    return;
  }
  await _deleteLocalIfExists(to);
  await File(from).rename(to);
}

/// FFI 入队失败的统一文案：这些码在 `nycdeskErr*` 里有定义，与「被控端拒绝」不同 ——
/// 前者是「这句话没能发出去」，后者是「对面拒绝了」。
String _ffiErrorText(int code) {
  if (code == -2) {
    return '这一侧的 DLL 还不支持文件管理：请更新桌面端';
  }
  if (code == -9) {
    return '没有可用会话：先连上被控端';
  }
  return '文件管理请求没能发出去（代码 $code）';
}

/// 被控端的读面：路径口径是「相对被控端允许的根」，`.` = 根，`/` 分隔。
class FfiRemoteFileSource extends RelativeRemoteSource {
  FfiRemoteFileSource(this.files);

  final FfiRemoteFiles files;

  @override
  String get displayName => files.displayNameValue;

  @override
  bool get available => files.channel.available;

  @override
  String? get unavailableReason => available
      ? null
      : '被控端文件通道还没有挂上：连上会话之后再来（会话断了也会回到这里）';

  @override
  Future<FileListing> list(String path) => files.list(path);

  @override
  Future<FileListing> listMore(String path, String pageToken) =>
      files.list(path, pageToken: pageToken);
}

/// 被控端的动作面：删除 / 改名 / 新建目录 / 移动都在被控端上完成（不下载再上传）。
///
/// 跨机收发（[receive] / [send]）走 v1.28 的 `transfer_send_to` 与 `file_get`：
/// 上传落到被控端当前目录（`file_offer.target_dir`），下载由被控端把文件推回来再
/// 落到本机当前目录。老 DLL 缺导出时 [transferAvailable] 为 false，界面保持灰。
class FfiRemoteFileOps implements FileSideOps {
  FfiRemoteFileOps(this.files);

  final FfiRemoteFiles files;

  @override
  FileSide get side => FileSide.remote;

  @override
  bool get available => files.channel.available;

  @override
  String? get unavailableReason => available
      ? null
      : '被控端文件通道还没有挂上：连上会话之后再来（会话断了也会回到这里）';

  @override
  bool get transferAvailable {
    final RemoteTransferChannel? t = files.transfer;
    return files.channel.available &&
        t != null &&
        t.transferAvailable &&
        t.transferSupportsSendTo &&
        t.fileGetSupported;
  }

  @override
  String? get transferUnavailableReason {
    if (transferAvailable) {
      return null;
    }
    if (!files.channel.available) {
      return unavailableReason;
    }
    return kRemoteTransferUnavailableReason;
  }

  @override
  Future<bool> exists(String directory, String name) async {
    final String path = directory == '.' || directory.isEmpty
        ? name
        : '$directory/$name';
    final _Pending pending = files._expect(
      (FfiFileOpEvent event) =>
          event.kind == ffi.FileOpKind.stat && event.message is FileStat,
      files.actionTimeout,
    );
    final int code = files.channel.stat(<String>[path]);
    if (code != 0) {
      files._pending.remove(pending);
      pending.timer?.cancel();
      throw FileOpError(_ffiErrorText(code));
    }
    final FileStat reply = await files._awaitMessage<FileStat>(pending);
    if (reply.stats.isEmpty) {
      return false;
    }
    return reply.stats.first.exists;
  }

  @override
  Future<void> remove({required String path, required bool isDirectory}) =>
      files.remove(path, recursive: isDirectory);

  @override
  Future<void> makeDirectory({
    required String directory,
    required String name,
  }) {
    final String path =
        directory == '.' || directory.isEmpty ? name : '$directory/$name';
    return files.makeDirectory(path);
  }

  @override
  Future<void> rename({required String path, required String newName}) =>
      files.rename(path, newName);

  @override
  Future<void> receive({
    required String localPath,
    required bool isDirectory,
    required String directory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  }) =>
      files.receiveToRemote(
        localPath: localPath,
        isDirectory: isDirectory,
        directory: directory,
        name: name,
        policy: policy,
        onBytes: onBytes,
        cancelled: cancelled,
      );

  @override
  Future<void> send({
    required String path,
    required bool isDirectory,
    required String localDirectory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  }) =>
      files.sendToLocal(
        path: path,
        isDirectory: isDirectory,
        localDirectory: localDirectory,
        name: name,
        policy: policy,
        onBytes: onBytes,
        cancelled: cancelled,
      );
}

/// 四条动作应答的共同形状。
class _Reply {
  const _Reply({required this.ok, required this.code, required this.detail});

  final bool ok;
  final String code;
  final String detail;
}

/// 一条待匹配的事件。
class _Pending {
  _Pending(this.match);

  final bool Function(FfiFileOpEvent) match;
  final Completer<FfiFileOpEvent> completer = Completer<FfiFileOpEvent>();
  Timer? timer;

  /// 有结果就收掉超时定时器：留下一个空跑的 Timer 会让测试在收尾时等它。
  void settle(FfiFileOpEvent event) {
    timer?.cancel();
    if (!completer.isCompleted) {
      completer.complete(event);
    }
  }

  void fail(Object error) {
    timer?.cancel();
    if (!completer.isCompleted) {
      completer.completeError(error);
    }
  }
}

/// 只在调试里用：把事件铺成一行（排查「为什么没匹配上」时看它）。
@visibleForTesting
String debugFileOpEvent(FfiFileOpEvent event) =>
    'kind=${event.kind.name} message=${event.message.runtimeType}';
