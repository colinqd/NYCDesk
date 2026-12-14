// 文件动作的接口与错误口径。
//
// 两条分工，决定了这个文件的形状：
//   * **本机侧**的动作直接落在磁盘上（LocalFileSideOps，dart:io）；
//   * **跨机复制**只有一个实现者：「被控端侧」。往被控端写、从被控端读，
//     都要经过会话（能力层 NYCD-264 的 FFI），本机侧不该知道协议。
//
// 因此每侧都有一份 [FileSideOps]：本机侧实现「本机内的删除/改名/建目录」，
// 被控端侧除了这些之外还要承担 [receive] / [send]（跨机复制）。
// 界面只问 available，不许出现「按下去才知道没接入」的按钮。

import 'dart:io' show FileSystemException;

import 'package:flutter/foundation.dart';

import 'file_source.dart';

enum FileOpKind { copy, move, delete, createDirectory, rename }

String fileOpLabel(FileOpKind kind) => switch (kind) {
      FileOpKind.copy => '复制',
      FileOpKind.move => '移动',
      FileOpKind.delete => '删除',
      FileOpKind.createDirectory => '新建文件夹',
      FileOpKind.rename => '重命名',
    };

/// 同名冲突的处置。默认 [ask]：界面上必须弹一次并把「对本次全部应用」摆在同一处。
enum ConflictPolicy { ask, overwrite, skip, rename }

String conflictPolicyLabel(ConflictPolicy policy) => switch (policy) {
      ConflictPolicy.ask => '每次询问',
      ConflictPolicy.overwrite => '覆盖',
      ConflictPolicy.skip => '跳过',
      ConflictPolicy.rename => '重命名（自动加序号）',
    };

/// 取消信号。用函数而不是对象：能力层（原生回调/协程）只需要问一句「还继续吗」。
typedef CancelCheck = bool Function();

class FileOpCancelled implements Exception {
  const FileOpCancelled();

  @override
  String toString() => '已取消';
}

/// 一次动作失败的原因，给用户看的那一句。协议码只留作诊断。
@immutable
class FileOpFailure {
  const FileOpFailure({required this.name, required this.reason, this.code});

  final String name;
  final String reason;
  final String? code;

  String get label => code == null ? '$name：$reason' : '$name：$reason（$code）';
}

/// 文件动作的失败。**消息必须能指导下一步**：一句 `file_denied` 帮不了任何人。
class FileOpError implements Exception {
  const FileOpError(this.message, {this.code});

  final String message;
  final String? code;

  @override
  String toString() => message;
}

typedef ByteProgress = void Function(int done, int total);

/// 一侧文件面的动作面。
abstract class FileSideOps {
  FileSide get side;

  bool get available;

  String? get unavailableReason;

  /// 目标目录里是否已经有这个名字。冲突处置要**在动手之前**问，不能等覆盖完再问。
  Future<bool> exists(String directory, String name);

  /// 跨机复制（本机 ↔ 这一侧）通不通。与 [available] 分开：
  /// 被控端可以在「远端内部能删能改名」的同时**没有**「把本机文件推进来」的通路，
  /// 两件事混成一个开关会让界面要么全部点亮、要么全部变灰。
  bool get transferAvailable => available;

  String? get transferUnavailableReason => unavailableReason;

  Future<void> remove({required String path, required bool isDirectory});

  Future<void> makeDirectory({required String directory, required String name});

  Future<void> rename({required String path, required String newName});

  /// 把本机 [localPath] 复制到本侧 [directory]（本侧负责落盘、递归、进度、冲突）。
  Future<void> receive({
    required String localPath,
    required bool isDirectory,
    required String directory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  });

  /// 把本侧 [path] 复制到本机 [localDirectory]。
  Future<void> send({
    required String path,
    required bool isDirectory,
    required String localDirectory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  });
}

/// 没有实现者时的那一份：不可用、任何动作都给出同一句原因。
///
/// 界面拿它当占位，就不会出现「按钮亮着，点下去弹一个英文异常」。
class UnavailableFileSideOps implements FileSideOps {
  const UnavailableFileSideOps({required this.side, required this.reason});

  @override
  final FileSide side;

  final String reason;

  @override
  bool get available => false;

  @override
  String? get unavailableReason => reason;

  Never _deny() => throw FileOpError(reason);

  @override
  bool get transferAvailable => false;

  @override
  String? get transferUnavailableReason => reason;

  @override
  Future<bool> exists(String directory, String name) async => false;

  @override
  Future<void> remove({required String path, required bool isDirectory}) async => _deny();

  @override
  Future<void> makeDirectory({required String directory, required String name}) async => _deny();

  @override
  Future<void> rename({required String path, required String newName}) async => _deny();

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
      _deny();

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
      _deny();
}

/// 错误 → 一句人话。白名单式：认得的才给具体原因，其余保留原文 + 系统错误码。
///
/// Windows 的错误码来自 Win32（5=拒绝访问、32=被占用、112=磁盘满、206=路径太长、
/// 2/3=不存在）；被控端的错误码来自协议（errors.toml 的 FILE_*）。两张表都只映射
/// 「用户的下一步动作不同」的那几条 —— 其余归到「原文 + 码」，不做猜测。
String describeFileError(Object error) {
  if (error is FileOpError) {
    return error.message;
  }
  if (error is FileSystemException) {
    final int? code = error.osError?.errorCode;
    switch (code) {
      case 2:
      case 3:
        return '文件或目录已不存在（可能已被移动或删除）';
      case 5:
        return '没有权限：这个位置被系统保护，或被其他账户占用';
      case 32:
        return '文件正被其他程序使用，关掉它再试';
      case 112:
        return '磁盘空间不足';
      case 206:
        return '路径太长，系统不接受';
      case 183:
        return '目标已经存在同名项目';
    }
    final String detail = error.osError == null
        ? error.message
        : '${error.message}（系统错误 ${error.osError!.errorCode}）';
    return detail.isEmpty ? '操作失败（系统未给出原因）' : detail;
  }
  final String text = error.toString();
  return text.isEmpty ? '操作失败（未给出原因）' : text;
}

/// 被控端协议错误码 → 一句人话。**这句必须在按钮旁边可见**，
/// 因为「被控端只允许访问它的用户目录」是用户唯一能自己解决的那一类失败。
String describeRemoteFileError(String code, [String detail = '']) {
  switch (code) {
    case 'FILE_DENIED':
      return '被控端没有开启文件通道：请到被控端的「被控端」页确认「允许文件传输」是开的';
    case 'FILE_ACCESS_DENIED':
      return '被控端只允许访问它自己的用户目录，当前路径在外面 —— 用「上一级」回到根目录再试';
    case 'FILE_NOT_FOUND':
      return '被控端上已经没有这个文件（可能被移动或删除），刷新一下再看';
    case 'FILE_IS_DIRECTORY':
      return '这是一个目录，要下载它请先进入目录、逐项选择';
    case 'FILE_NOT_DIRECTORY':
      return '目标不是一个目录，被控端拒绝了这次列表请求';
    case 'FILE_BUSY':
      return '被控端正在传另一个文件，等它结束再试';
    case 'FILE_EXISTS':
      return '目标里已经有同名项目：换一个名字、选覆盖，或先删掉目标';
    case 'FILE_RECURSIVE_REQUIRED':
      return '这是一个目录：删除/复制要确认「含子项」，再点一次那个选项';
    case 'FILE_DISK_FULL':
      return '被控端磁盘空间不足：清理对方的磁盘再试';
    case 'FILE_IO_ERROR':
      return '被控端磁盘写失败了（多为介质问题或跨卷删源失败），看下面的原文';
    case '':
      return detail.isEmpty ? '被控端没有说明原因' : detail;
  }
  return detail.isEmpty ? '被控端拒绝了这次操作（$code）' : '$detail（$code）';
}
