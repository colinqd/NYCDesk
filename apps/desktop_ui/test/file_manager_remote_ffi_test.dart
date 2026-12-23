// 被控端文件面的 FFI 适配层验收（schema_rev 31）。
//
// 用**假通道**钉住四件事 —— 这些是「真 DLL」帮不上忙的部分：
//   1. 请求与应答的关联：先登记匹配器、再入队，所以「应答比登记快」不会丢事件；
//   2. 协议错误码翻成用户能做的下一步（不是把 FILE_ACCESS_DENIED 原样丢给用户）；
//   3. 被控端不回话时有超时，面板不会永远转圈；
//   4. `file_copy_start` 的语义是被控端内部的复制：本机 ↔ 被控端的收发明确不可用，
//      界面据此把「复制到对侧 / 移动到对侧」保持灰。

import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/protocol/gen/messages_gen.dart' as gen;
import 'package:nycdesk_desktop_ui/src/file_manager/file_ops.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/remote_files_ffi.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_manager_ffi.dart' as ffi;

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
    return _reply();
  }

  @override
  int mkdir(String path, {bool parents = false}) {
    calls.add('mkdir:$path');
    return _reply();
  }

  @override
  int delete(String path, {bool recursive = false}) {
    calls.add('delete:$path:${recursive ? 'recursive' : 'file'}');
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

}
