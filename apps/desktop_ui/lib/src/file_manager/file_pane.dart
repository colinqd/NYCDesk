// 一栏的可见状态（路径、条目、排序、选区、错误）。
//
// 它是可变对象但只在 controller 里改：widget 每次都从 controller 读，
// 不会出现「界面拿着上一帧的列表点删除」这种两套状态。

import 'file_entry.dart';
import 'file_ops.dart';
import 'file_selection.dart';
import 'file_sort.dart';
import 'file_source.dart';

class FilePane {
  FilePane({required this.side, required this.source, required this.ops});

  final FileSide side;
  final FileSource source;
  final FileSideOps ops;

  /// 当前目录（这一侧的路径口径：本机绝对路径 / 被控端相对根）。
  String path = '';

  /// 被控端给的根位置（给人看的那一句）；本机侧为空。
  String rootLabel = '';

  List<FileItem> items = const <FileItem>[];

  /// 下一页 token（被控端一页 200 项）；空 = 没有更多。
  String nextPageToken = '';

  FileSort sort = const FileSort();
  FileSelection selection = const FileSelection();
  bool loading = false;

  /// 正在取下一页（与 [loading] 分开：刷新目录时列表还在，底部不该说「正在加载更多」）。
  bool loadingMore = false;

  /// 这一栏最近一次失败的**人话**（权限拒绝、通道没开…）；null = 没有错误。
  String? error;

  List<FileItem> get view => sortFileItems(items, sort);

  List<String> get viewNames =>
      view.map((FileItem item) => item.name).toList(growable: false);

  bool get available => source.available;

  bool get hasMore => nextPageToken.isNotEmpty;

  FileItem? itemNamed(String name) {
    for (final FileItem item in items) {
      if (item.name == name) {
        return item;
      }
    }
    return null;
  }

  /// 当前排序视图里的选中项（顺序跟屏幕一致：批量动作按用户看到的顺序执行）。
  List<FileItem> get selectedItems => view
      .where((FileItem item) => selection.contains(item.name))
      .toList(growable: false);

  bool get allSelected =>
      items.isNotEmpty && selection.count >= items.length;
}
