// 文件管理器的夹具：两侧的读面与动作面，全部在内存里。
//
// 为什么不复用生产的 LocalFileSource/LocalFileSideOps：widget 测试跑在 FakeAsync 里，
// 真磁盘的异步完成时机不可控（还会在用户机器上留文件）。这一层只回答「界面要什么」：
// 目录里有哪些项、跨机复制有没有被调用、取消有没有传到执行侧。

import 'dart:async';

import 'package:nycdesk_desktop_ui/src/file_manager/file_entry.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_binding.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_window_host.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_ops.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';

FileItem fileItem(String name, {int size = 10, DateTime? modified}) =>
    FileItem(name: name, isDirectory: false, sizeBytes: size, modified: modified);

FileItem dirItem(String name) => FileItem(name: name, isDirectory: true);

class FakeFileSource implements FileSource {
  FakeFileSource({
    required this.side,
    required this.displayName,
    this.defaultPathValue = '.',
    this.rootPathValue = '.',
    Map<String, List<FileItem>>? tree,
    this.unavailableReasonValue,
  }) : tree = tree ?? <String, List<FileItem>>{};

  @override
  final FileSide side;

  @override
  final String displayName;

  final String defaultPathValue;
  final String rootPathValue;
  final Map<String, List<FileItem>> tree;
  final String? unavailableReasonValue;
  int listCalls = 0;

  @override
  bool get available => unavailableReasonValue == null;

  @override
  String? get unavailableReason => unavailableReasonValue;

  @override
  String get defaultPath => defaultPathValue;

  @override
  String get rootPath => rootPathValue;

  @override
  String childPath(String directory, String name) {
    if (directory.isEmpty || directory == '.') {
      return name;
    }
    // 本机侧按平台分隔符接（假夹具也照这个走，否则夹具里的树键与真实产物对不上）；
    // 被控端侧恒为 '/'（协议口径）。
    final String separator = side == FileSide.local ? r'\' : '/';
    return directory.endsWith('/') || directory.endsWith(r'\')
        ? '$directory$name'
        : '$directory$separator$name';
  }

  @override
  String parentPath(String path) {
    if (path.isEmpty || path == '.') {
      return '.';
    }
    final int slash = path.lastIndexOf('/');
    return slash <= 0 ? '.' : path.substring(0, slash);
  }

  @override
  bool atRoot(String path) => path == rootPathValue;

  @override
  Future<FileListing> list(String path) async {
    listCalls++;
    final String? reason = unavailableReasonValue;
    if (reason != null) {
      throw FileOpError(reason);
    }
    return FileListing(
      path: path,
      rootLabel: rootPathValue,
      items: tree[path] ?? const <FileItem>[],
    );
  }

  @override
  Future<FileListing> listMore(String path, String pageToken) => list(path);
}

/// 一侧的动作面。记录「谁被传过来了」，并可选地在某一项上挂住/失败。
class FakeSideOps implements FileSideOps {
  FakeSideOps({required this.side, this.unavailableReasonValue});

  @override
  final FileSide side;

  final String? unavailableReasonValue;

  /// 这一侧执不执行跨机复制的收发。默认 true（测试里两侧都当能力齐全），
  /// 要验「被控端还没有通路」时置 false 并给一句原因。
  @override
  bool transferAvailable = true;

  @override
  String? transferUnavailableReason = '跨机复制还没有通路';

  /// 目标目录里已经存在的名字（冲突判定读它）。
  final Set<String> existing = <String>{};

  /// 传过来的「源路径 → 落在哪个名字下」。
  final List<({String from, String name})> received = <({String from, String name})>[];

  final List<String> removed = <String>[];
  final List<String> madeDirectories = <String>[];
  final List<({String path, String newName})> renames = <({String path, String newName})>[];

  /// 第几项开始挂住（1 = 第一项就挂）；挂住时等 [hold] 完成再检查取消信号。
  int holdAt = 0;
  Completer<void>? hold;

  /// 这一项抛错（模拟磁盘满/被占用）。
  String? failName;
  String failReason = '磁盘空间不足';

  int transferCalls = 0;

  @override
  bool get available => unavailableReasonValue == null;

  @override
  String? get unavailableReason => unavailableReasonValue;

  @override
  Future<bool> exists(String directory, String name) async => existing.contains(name);

  @override
  Future<void> remove({required String path, required bool isDirectory}) async {
    removed.add(path);
  }

  @override
  Future<void> makeDirectory({required String directory, required String name}) async {
    madeDirectories.add(name);
    existing.add(name);
  }

  @override
  Future<void> rename({required String path, required String newName}) async {
    renames.add((path: path, newName: newName));
  }

  @override
  Future<void> receive({
    required String localPath,
    required bool isDirectory,
    required String directory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  }) async {
    transferCalls++;
    onBytes(0, 100);
    if (holdAt > 0 && transferCalls >= holdAt) {
      await (hold ?? Completer<void>()).future;
      if (cancelled()) {
        throw const FileOpCancelled();
      }
    }
    if (failName == name) {
      throw FileOpError(failReason);
    }
    onBytes(100, 100);
    received.add((from: localPath, name: name));
  }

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
      receive(
        localPath: path,
        isDirectory: isDirectory,
        directory: localDirectory,
        name: name,
        policy: policy,
        onBytes: onBytes,
        cancelled: cancelled,
      );
}
/// 「打开文件管理窗口」那一步的假实现：只记账，不起第二个引擎。
///
/// widget 测试里没有插件（真窗口要 desktop_multi_window 的原生半边），而这件事恰恰
/// 是要断言的：点「文件」应当走窗口通道，而不是往会话页 push 一层面板。
class FakeFileManagerLauncher implements FileManagerWindowLauncher {
  /// 每次 open 收到的被控端通道（null = 这一侧本来就没有接上）。
  final List<RemoteFilesBinding?> opened = <RemoteFilesBinding?>[];

  /// 非 null 时 open 拒绝（模拟原生 createWindow / 插件失败）。
  Object? failWith;

  int closeAllCalls = 0;

  @override
  Future<void> open(RemoteFilesBinding? remote) async {
    final Object? failure = failWith;
    if (failure != null) {
      throw failure;
    }
    opened.add(remote);
  }

  @override
  Future<void> closeAll() async {
    closeAllCalls++;
  }
}
