// 「一侧文件面」的读接口：列目录、路径口径。
//
// 两栏是两个不同的路径空间：本机侧是绝对路径（`C:\Users\me`），被控端侧是
// **相对被控端允许的根**（`. = 根`，`/` 分隔，见 native/common/.../file_browse.hpp）。
// 界面绝不能自己拼绝对路径 —— 越界判定在宿主那边做，客户端拼出来的一定是错的。
//
// 所以路径的拼/切/根判定放在 [FileSource] 后面：widget 只问「下一级是什么」，
// 不关心这一侧是磁盘还是协议。

import 'package:flutter/foundation.dart';

import 'file_entry.dart';

enum FileSide { local, remote }

String fileSideLabel(FileSide side) => side == FileSide.local ? '本机' : '被控端';

FileSide otherFileSide(FileSide side) =>
    side == FileSide.local ? FileSide.remote : FileSide.local;

@immutable
class FileListing {
  const FileListing({
    required this.path,
    this.rootLabel = '',
    this.items = const <FileItem>[],
    this.nextPageToken = '',
  });

  /// 服务端规范化之后的路径（`a/../b` → `b`）：以它为准，不要用请求时那份。
  final String path;

  /// 根的人类可读位置（被控端用来告诉用户「你能看到的最上层在哪」）。
  final String rootLabel;

  final List<FileItem> items;

  /// 非空 = 还有下一页（被控端一页 200 项）。
  final String nextPageToken;

  bool get hasMore => nextPageToken.isNotEmpty;
}

abstract class FileSource {
  FileSide get side;

  /// 栏标题（「本机」/「被控端」，被控端接上会话后可以带设备名）。
  String get displayName;

  /// 这一侧能不能读。false 时界面显示原因，不给一个按下去必然失败的面板。
  bool get available;

  String? get unavailableReason;

  /// 第一次打开落在哪。
  String get defaultPath;

  /// 允许访问的最上层（被控端是被控端配置的根）。
  String get rootPath;

  String childPath(String directory, String name);

  String parentPath(String path);

  bool atRoot(String path);

  /// 列一页。
  Future<FileListing> list(String path);

  /// 继续翻页；[pageToken] 来自上一次 [FileListing.nextPageToken]。
  Future<FileListing> listMore(String path, String pageToken);
}

/// 被控端路径口径的唯一实现：相对被控端允许的根，`.` = 根，`/` 分隔。
///
/// 界面绝不自己拼绝对路径（越界判定在宿主那边做，客户端拼出来的一定是错的），
/// 所以「进一级 / 上一级 / 是不是根」只有这一份实现，接上与没接上都用它。
abstract class RelativeRemoteSource implements FileSource {
  const RelativeRemoteSource();

  @override
  FileSide get side => FileSide.remote;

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
    return slash <= 0 ? '.' : path.substring(0, slash);
  }

  @override
  bool atRoot(String path) => path.isEmpty || path == '.';
}

/// 没有接入时的被控端读面：一条都列不出来，但原因说得清。
///
/// 界面上它是「本版本还没有接入被控端文件浏览」那一块，而不是一个转圈的空列表 ——
/// 两者在用户眼里差别很大：后者看起来像网络卡了，前者说明白要等版本。
class UnavailableRemoteFileSource extends RelativeRemoteSource {
  const UnavailableRemoteFileSource({
    required this.reason,
    this.displayNameValue = '被控端',
  });

  final String reason;
  final String displayNameValue;

  @override
  String get displayName => displayNameValue;

  @override
  bool get available => false;

  @override
  String? get unavailableReason => reason;

  @override
  Future<FileListing> list(String path) async => const FileListing(path: '.');

  @override
  Future<FileListing> listMore(String path, String pageToken) async =>
      const FileListing(path: '.');
}
