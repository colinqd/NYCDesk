// 列表排序：目录恒在前，组内按点击的列排。
//
// 为什么「目录在前」不受升降序影响：用户点「大小 ▼」是想看最大的文件，
// 不是想把目录沉到列表底部。资源管理器、Total Commander、Finder 都是这个口径，
// 而混排之后「进目录」这个高频动作就要在整页里找。
//
// 这一层是纯函数：排序口径只有一份，widget 与测试都读它，
// 不会出现「测试里目录在前、界面上按名字混排」这种两套真相。

import 'package:flutter/foundation.dart';

import 'file_entry.dart';

enum FileSortKey { name, size, modified, type }

enum SortOrder { ascending, descending }

@immutable
class FileSort {
  const FileSort({this.key = FileSortKey.name, this.order = SortOrder.ascending});

  final FileSortKey key;
  final SortOrder order;

  bool get ascending => order == SortOrder.ascending;

  /// 点表头：同一列切换升降，换一列从升序开始。
  ///
  /// 「第一次点某列是升序」是用户唯一能预测的行为；反过来（先降序）会让
  /// 第一次点「大小」时看到最大项在顶部，与资源管理器相反。
  FileSort toggled(FileSortKey next) {
    if (next != key) {
      return FileSort(key: next);
    }
    return FileSort(
      key: key,
      order: ascending ? SortOrder.descending : SortOrder.ascending,
    );
  }

  /// 只比较同一组内（同是目录或同是文件）的两项；方向只作用于主键，
  /// 平手时一律按名字升序 —— 平手项的顺序不该随方向翻来翻去。
  int compare(FileItem a, FileItem b) {
    final int primary = switch (key) {
      FileSortKey.name => compareFileNames(a.name, b.name),
      FileSortKey.size => a.sizeBytes.compareTo(b.sizeBytes),
      FileSortKey.modified => (a.modified?.millisecondsSinceEpoch ?? 0)
          .compareTo(b.modified?.millisecondsSinceEpoch ?? 0),
      FileSortKey.type => a.typeLabel.compareTo(b.typeLabel),
    };
    if (primary != 0) {
      return ascending ? primary : -primary;
    }
    return compareFileNames(a.name, b.name);
  }
}

/// 名字比较：大小写不敏感，完全相同时再按原串兜底（保证确定性）。
int compareFileNames(String a, String b) {
  final int result = a.toLowerCase().compareTo(b.toLowerCase());
  return result != 0 ? result : a.compareTo(b);
}

/// 排好序的视图。**每次都新建一份**：调用方拿到的列表不会被下一次刷新改写。
List<FileItem> sortFileItems(Iterable<FileItem> items, FileSort sort) {
  final List<FileItem> sorted = items.toList();
  sorted.sort((FileItem a, FileItem b) {
    if (a.isDirectory != b.isDirectory) {
      return a.isDirectory ? -1 : 1;
    }
    return sort.compare(a, b);
  });
  return sorted;
}
