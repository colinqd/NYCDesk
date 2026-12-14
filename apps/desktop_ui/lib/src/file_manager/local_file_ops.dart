// 本机侧的动作（dart:io）。
//
// 跨机复制不在这里：那是被控端侧的事（见 file_ops.dart 的头注释）。本机侧只做
// 「这台机器上的删除 / 改名 / 建目录」，因此 [receive] 与 [send] 是 UnsupportedError ——
// 真的被调用到就是接线错了，不该悄悄当成「复制成功」。

import 'dart:io';

import 'file_ops.dart';
import 'file_source.dart';
import 'local_paths.dart';

class LocalFileSideOps implements FileSideOps {
  const LocalFileSideOps();

  @override
  FileSide get side => FileSide.local;

  @override
  bool get available => true;

  @override
  String? get unavailableReason => null;

  /// 跨机复制的字节由被控端那一侧执行，本机侧只提供源与落点 —— 所以这一侧永远是 false，
  /// 判据落在 remoteOps（见 file_manager_controller 的 _transferBlockedReason）。
  @override
  bool get transferAvailable => false;

  @override
  String? get transferUnavailableReason =>
      '本机侧不承担跨机复制的收发：那一半由被控端/能力层提供';

  @override
  Future<bool> exists(String directory, String name) async {
    final String path = localJoin(directory, name);
    return await FileSystemEntity.type(path, followLinks: false) !=
        FileSystemEntityType.notFound;
  }

  @override
  Future<void> remove({required String path, required bool isDirectory}) async {
    final FileSystemEntityType type =
        await FileSystemEntity.type(path, followLinks: false);
    if (type == FileSystemEntityType.notFound) {
      throw const FileOpError('文件或目录已不存在（可能已被移动或删除）');
    }
    if (type == FileSystemEntityType.directory) {
      await Directory(path).delete(recursive: true);
      return;
    }
    await File(path).delete();
  }

  @override
  Future<void> makeDirectory({required String directory, required String name}) async {
    if (name.trim().isEmpty) {
      throw const FileOpError('名字不能为空');
    }
    final String path = localJoin(directory, name);
    if (await FileSystemEntity.type(path, followLinks: false) !=
        FileSystemEntityType.notFound) {
      throw const FileOpError('这个名字已经存在');
    }
    await Directory(path).create();
  }

  @override
  Future<void> rename({required String path, required String newName}) async {
    if (newName.trim().isEmpty) {
      throw const FileOpError('名字不能为空');
    }
    if (newName.contains('/') || newName.contains(r'\')) {
      throw const FileOpError('名字里不能带路径分隔符');
    }
    final String parent = localParent(path);
    final String target = localJoin(parent, newName);
    final FileSystemEntityType type =
        await FileSystemEntity.type(path, followLinks: false);
    if (type == FileSystemEntityType.directory) {
      await Directory(path).rename(target);
      return;
    }
    await File(path).rename(target);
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
  }) =>
      throw UnsupportedError('本机侧不承担跨机复制：调用方应当走被控端那一侧');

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
      throw UnsupportedError('本机侧不承担跨机复制：调用方应当走被控端那一侧');
}
