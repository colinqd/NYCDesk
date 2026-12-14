// 被控端文件面的 FFI 实现（schema_rev 31，NYCD-264 的能力层 + NYCD-265 的界面）。
//
// 三件事只能在这里做，界面与 controller 都不该知道：
//   * 请求 → 应答关联：原生侧按「发一条、回一条」的顺序投递事件，所以每次请求先在
//     [_expect] 里登记一个匹配器，再入队，避免「应答比登记快」丢事件；
//   * 超时：被控端不回话时不能让面板永远转圈（5 秒列表 / 30 秒动作 / 复制按进度续命）；
//   * 错误翻译：协议码 → 用户能做的下一步（[describeRemoteFileError]）。
//
// **跨机复制不在这里**：能力层这一版只做被控端命名空间内的操作（`file_copy_start` 的源是
// 被控端的路径），没有「把本机文件推到被控端某个目录 / 从被控端某个目录取回本机」的通路
// （`file_get` 没有 FFI 导出）。所以 [receive] / [send] 明确抛错，界面上那两排按钮保持灰：
// 与其假装能复制、复制到一半失败，不如说清还缺哪一段。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../transfer/file_manager_ffi.dart' as ffi;
import '../transfer/file_manager_ffi.dart' show FfiFileOpEvent, FileOpsChannel;
import '../../protocol/gen/messages_gen.dart' hide FileOpFailure;
import 'file_entry.dart';
import 'file_manager_binding.dart';
import 'file_ops.dart';
import 'file_source.dart';

/// 被控端一栏的数据源 + 动作面，背后是 FFI 的文件管理通道。
class FfiRemoteFiles implements RemoteFilesBinding {
  FfiRemoteFiles(
    this.channel, {
    this.displayNameValue = '被控端',
    this.listTimeout = const Duration(seconds: 5),
    this.actionTimeout = const Duration(seconds: 30),
    this.copyTimeout = const Duration(minutes: 30),
  }) {
    _source = FfiRemoteFileSource(this);
    _ops = FfiRemoteFileOps(this);
  }

  final FileOpsChannel channel;
  final String displayNameValue;

  /// 一次列目录最多等多久。被控端不回话时面板不能永远转圈。
  final Duration listTimeout;

  /// 一次动作（建目录/删除/改名/移动）最多等多久。
  final Duration actionTimeout;

  /// 一次复制最多等多久（进度事件不算「有回应」的话，大文件会被误判成断线）。
  final Duration copyTimeout;

  late final FfiRemoteFileSource _source;
  late final FfiRemoteFileOps _ops;

  @override
  FileSource get source => _source;

  @override
  FileSideOps get ops => _ops;

  /// 允许的根的绝对路径（只用于给用户看「你在对方哪台机器的哪个目录」）。
  String _rootLabel = '';

  String get rootLabel => _rootLabel;

  final List<_Pending> _pending = <_Pending>[];
  StreamSubscription<FfiFileOpEvent>? _subscription;

  void _ensureListening() {
    _subscription ??= channel.events.listen(_dispatch);
  }

  void _dispatch(FfiFileOpEvent event) {
    for (final _Pending pending in _pending.toList()) {
      if (!pending.match(event)) {
        continue;
      }
      _pending.remove(pending);
      pending.settle(event);
      return;
    }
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
    required String Function(FfiFileOpEvent) errorOf,
    required int Function() send,
    required Duration timeout,
  }) async {
    final _Pending pending = _expect(
      (FfiFileOpEvent event) => event.kind != ffi.FileOpKind.copyProgress && _isReply(event),
      timeout,
    );
    final int code = send();
    if (code != 0) {
      _pending.remove(pending);
      throw FileOpError(_ffiErrorText(code));
    }
    final FfiFileOpEvent reply = await pending.completer.future;
    final String error = errorOf(reply);
    if (error.isNotEmpty) {
      throw FileOpError(error, code: error);
    }
  }

  static bool _isReply(FfiFileOpEvent event) {
    final Object message = event.message;
    if (message is FileMkdir) {
      return message.reply;
    }
    if (message is FileDelete) {
      return message.reply;
    }
    if (message is FileMove) {
      return message.reply;
    }
    if (message is FileRename) {
      return message.reply;
    }
    return false;
  }

  static String Function(FfiFileOpEvent) _errorOfAction(String message) =>
      (FfiFileOpEvent event) {
        final Object reply = event.message;
        String code = '';
        String detail = '';
        bool ok = false;
        if (reply is FileMkdir) {
          ok = reply.ok;
          code = reply.errorCode;
          detail = reply.message;
        } else if (reply is FileDelete) {
          ok = reply.ok;
          code = reply.errorCode;
          detail = reply.message;
        } else if (reply is FileMove) {
          ok = reply.ok;
          code = reply.errorCode;
          detail = reply.message;
        } else if (reply is FileRename) {
          ok = reply.ok;
          code = reply.errorCode;
          detail = reply.message;
        }
        if (ok) {
          return '';
        }
        return code.isEmpty ? message : describeRemoteFileError(code, detail);
      };

  Future<void> makeDirectory(String path) => _action(
        errorOf: _errorOfAction('被控端拒绝了这次新建'),
        send: () => channel.mkdir(path),
        timeout: actionTimeout,
      );

  Future<void> remove(String path, {required bool recursive}) => _action(
        errorOf: _errorOfAction('被控端拒绝了这次删除'),
        send: () => channel.delete(path, recursive: recursive),
        timeout: actionTimeout,
      );

  Future<void> rename(String path, String name) => _action(
        errorOf: _errorOfAction('被控端拒绝了这次改名'),
        send: () => channel.rename(path, name),
        timeout: actionTimeout,
      );

  Future<void> move(String from, String to) => _action(
        errorOf: _errorOfAction('被控端拒绝了这次移动'),
        send: () => channel.move(from, to),
        timeout: actionTimeout,
      );

  /// 被控端内部的复制：源与目标都在被控端上（能力层的 `file_copy_start` 就是这个语义）。
  ///
  /// 进度来自 `file_copy_progress`（按 copy_id 认领），结束来自 `file_copy_done`。
  Future<void> copyWithin(
    List<String> sources,
    String destDir, {
    required bool recursive,
    ConflictPolicy policy = ConflictPolicy.ask,
    ByteProgress? onBytes,
  }) async {
    final String copyId =
        'fm-${DateTime.now().microsecondsSinceEpoch}-${sources.length}';
    final Completer<FileCopyDone> done = Completer<FileCopyDone>();
    void Function(FfiFileOpEvent)? listener;

    void onEvent(FfiFileOpEvent event) {
      final Object message = event.message;
      if (message is FileCopyProgress && message.copyId == copyId) {
        onBytes?.call(message.bytesDone, message.bytesTotal);
        return;
      }
      if (message is FileCopyDone && message.copyId == copyId) {
        if (!done.isCompleted) {
          done.complete(message);
        }
      }
    }

    listener = onEvent;
    final StreamSubscription<FfiFileOpEvent> subscription =
        channel.events.listen((FfiFileOpEvent event) => listener?.call(event));
    try {
      final int code = channel.copy(
        copyId,
        sources,
        destDir,
        recursive: recursive,
        conflict: ffi.FileConflictPolicy.values[_ffiConflict(policy)],
      );
      if (code != 0) {
        throw FileOpError(_ffiErrorText(code));
      }
      final FileCopyDone reply = await done.future.timeout(
        copyTimeout,
        onTimeout: () => throw const FileOpError('复制没有结束（被控端可能已断线）'),
      );
      final first = reply.failures.isEmpty ? null : reply.failures.first;
      if (!reply.ok && first != null) {
        throw FileOpError(
          describeRemoteFileError(first.errorCode, first.message),
          code: first.errorCode,
        );
      }
    } finally {
      await subscription.cancel();
    }
  }

  void dispose() {
    _subscription?.cancel();
    _subscription = null;
  }
}

int _ffiConflict(ConflictPolicy policy) => switch (policy) {
      ConflictPolicy.overwrite => ffi.FileConflictPolicy.overwrite.index,
      ConflictPolicy.rename => ffi.FileConflictPolicy.rename.index,
      _ => ffi.FileConflictPolicy.fail.index,
    };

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
class FfiRemoteFileSource implements FileSource {
  FfiRemoteFileSource(this.files);

  final FfiRemoteFiles files;

  @override
  FileSide get side => FileSide.remote;

  @override
  String get displayName => files.displayNameValue;

  @override
  bool get available => files.channel.available;

  @override
  String? get unavailableReason => available
      ? null
      : '被控端文件通道还没有挂上：连上会话之后再来（会话断了也会回到这里）';

  @override
  String get defaultPath => '.';

  @override
  String get rootPath => '.';

  @override
  String childPath(String directory, String name) =>
      directory == '.' || directory.isEmpty ? name : '$directory/$name';

  @override
  String parentPath(String path) {
    if (path.isEmpty || path == '.') {
      return '.';
    }
    final int slash = path.lastIndexOf('/');
    if (slash <= 0) {
      return '.';
    }
    return path.substring(0, slash);
  }

  @override
  bool atRoot(String path) => path.isEmpty || path == '.';

  @override
  Future<FileListing> list(String path) => files.list(path);

  @override
  Future<FileListing> listMore(String path, String pageToken) =>
      files.list(path, pageToken: pageToken);
}

/// 被控端的动作面：删除 / 改名 / 新建目录 / 移动都在被控端上完成（不下载再上传）。
///
/// 跨机收发（[receive] / [send]）明确不可用：能力层这一版没有「本机 ↔ 被控端指定目录」
/// 的字节通路，界面按 [transferAvailable] 把「复制到对侧 / 移动到对侧」保持灰。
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
  bool get transferAvailable => false;

  @override
  String? get transferUnavailableReason =>
      '跨机复制还没有通路：能力层这一版只有被控端内部的操作（本机 ↔ 被控端指定目录要等 file_get/file_put 的 FFI 导出）';

  @override
  Future<bool> exists(String directory, String name) async {
    final String path = directory == '.' || directory.isEmpty
        ? name
        : '$directory/$name';
    final _Pending pending = files._expect(
      (FfiFileOpEvent event) => event.message is FileStat,
      files.actionTimeout,
    );
    final int code = files.channel.stat(<String>[path]);
    if (code != 0) {
      files._pending.remove(pending);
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
  }) async =>
      throw FileOpError(transferUnavailableReason!);

  @override
  Future<void> send({
    required String path,
    required bool isDirectory,
    required String localDirectory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  }) async =>
      throw FileOpError(transferUnavailableReason!);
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
