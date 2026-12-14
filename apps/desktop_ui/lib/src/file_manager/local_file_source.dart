// 本机文件面的读实现（dart:io）。
//
// 本机侧不需要协议、也不需要原生库：桌面进程本来就能直接读自己的磁盘，
// 走 FFI 反而多一层「能力层没接入」的空档。被控端侧才是协议那一侧。
//
// 允许从用户主目录一路往上翻到盘根：桌面上的文件管理器（资源管理器）就是这个行为，
// 人为设一个根会让用户在自己的机器上被挡住。被控端的根由宿主决定，不在这里。

import 'dart:io';

import 'file_entry.dart';
import 'file_source.dart';
import 'local_paths.dart';

class LocalFileSource implements FileSource {
  LocalFileSource({String? startPath, Map<String, String>? environment})
      : _start = startPath ?? homeDirectory(environment);

  final String _start;

  @override
  FileSide get side => FileSide.local;

  @override
  String get displayName => '本机';

  @override
  bool get available => true;

  @override
  String? get unavailableReason => null;

  @override
  String get defaultPath => _start;

  /// 本机侧没有「被允许的根」：磁盘根就是边界，[atRoot] 用父路径判定。
  @override
  String get rootPath => '';

  @override
  String childPath(String directory, String name) => localJoin(directory, name);

  @override
  String parentPath(String path) => localParent(path);

  @override
  bool atRoot(String path) => localParent(path) == path;

  @override
  Future<FileListing> list(String path) => _list(path);

  // 本机目录一次列完（不做分页）：磁盘上的目录很少超过几千项，而被控端一页 200 项
  // 是协议定的（一页约 16 KB，见 kBrowsePageItems）。带 token 只为接口同形。
  @override
  Future<FileListing> listMore(String path, String pageToken) => _list(path);

  Future<FileListing> _list(String path) async {
    final Directory directory = Directory(path);
    final List<FileItem> items = <FileItem>[];
    await for (final FileSystemEntity entity in directory.list(followLinks: false)) {
      final String name = entity.path.split(RegExp(r'[\\/]')).last;
      if (name.isEmpty) {
        continue;
      }
      final bool isDirectory = entity is Directory;
      int size = 0;
      DateTime? modified;
      try {
        final FileStat stat = await entity.stat();
        modified = stat.modified;
        // 目录的大小在界面上显示 `—`，这里仍然读它（排序/空目录判断要用）。
        size = isDirectory ? 0 : stat.size;
      } on FileSystemException {
        // 单项读不到（权限/竞态删除）不该让整页列不出来：名字与类型照常显示。
      }
      items.add(FileItem(
        name: name,
        isDirectory: isDirectory,
        sizeBytes: size,
        modified: modified,
      ));
    }
    return FileListing(path: path, rootLabel: '', items: items);
  }
}

/// 用户主目录。拿不到时退到当前目录 —— 不编一个 `C:\Users\unknown` 出来。
String homeDirectory([Map<String, String>? environment]) {
  final Map<String, String> env = environment ?? Platform.environment;
  final String home = env['USERPROFILE'] ?? env['HOME'] ?? '';
  if (home.isNotEmpty) {
    return home;
  }
  return Directory.current.path;
}
