// 面包屑：把当前路径切成一段段可点的位置。
//
// 两侧的路径口径不同，切法也不同：
//   * 本机侧是绝对路径（`C:\Users\me\Downloads` / `/home/me`），每一段点回去就是它的前缀；
//   * 被控端侧是相对根（`.` = 根，`/` 分隔），最左一段恒为「根」，
//     且**不允许**出现 `..` —— 越界判定在宿主那边，客户端拼 `..` 是在伪造路径。
//
// 这一层是纯函数（不碰磁盘、不读 Platform）：widget 只负责画，
// 而「Windows 盘根最后一段是什么」这种边界直接在用例里钉住。

import 'package:flutter/foundation.dart';

import 'file_source.dart';

@immutable
class BreadcrumbSegment {
  const BreadcrumbSegment(this.label, this.path);

  final String label;

  /// 点这一段的跳转目标（这一侧路径口径）。
  final String path;
}

List<BreadcrumbSegment> breadcrumbSegments(FileSide side, String path) {
  if (side == FileSide.remote) {
    return _remoteSegments(path);
  }
  return _localSegments(path);
}

List<BreadcrumbSegment> _remoteSegments(String path) {
  final List<BreadcrumbSegment> segments = <BreadcrumbSegment>[
    const BreadcrumbSegment('根', '.'),
  ];
  String accumulated = '';
  for (final String part in path.split('/')) {
    if (part.isEmpty || part == '.') {
      continue;
    }
    accumulated = accumulated.isEmpty ? part : '$accumulated/$part';
    segments.add(BreadcrumbSegment(part, accumulated));
  }
  return segments;
}

List<BreadcrumbSegment> _localSegments(String path) {
  final List<BreadcrumbSegment> segments = <BreadcrumbSegment>[];
  final bool windows =
      RegExp(r'^[A-Za-z]:[\\/]').hasMatch(path) || path.contains(r'\');
  final String separator = windows ? r'\' : '/';
  String rest = path;
  String prefix;
  if (RegExp(r'^[A-Za-z]:[\\/]').hasMatch(path)) {
    prefix = path.substring(0, 3);
    rest = path.substring(3);
    segments.add(BreadcrumbSegment(path.substring(0, 2), prefix));
  } else if (path.startsWith('/')) {
    prefix = '/';
    rest = path.substring(1);
    segments.add(const BreadcrumbSegment('/', '/'));
  } else {
    prefix = '';
  }
  String accumulated = prefix;
  for (final String part in rest.split(RegExp(r'[\\/]'))) {
    if (part.isEmpty) {
      continue;
    }
    if (accumulated.isEmpty) {
      accumulated = part;
    } else if (accumulated.endsWith('/') || accumulated.endsWith(r'\')) {
      accumulated = '$accumulated$part';
    } else {
      accumulated = '$accumulated$separator$part';
    }
    segments.add(BreadcrumbSegment(part, accumulated));
  }
  if (segments.isEmpty) {
    segments.add(BreadcrumbSegment(path.isEmpty ? '本机' : path, path));
  }
  return segments;
}
