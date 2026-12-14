// 多选状态：Ctrl 单选切换、Shift 连选、表头全选。
//
// 纯逻辑 + 不可变：选区是界面上最容易「看起来对了但漏了一项」的地方（例如 Shift 连选
// 后 Ctrl 点一下把锚点丢了），把它从 widget 里拿出来就能直接对三键行为写用例。
//
// 顺序由调用方给（当前排序后的可见顺序）：连选的意义是「屏幕上从 A 到 B 这一段」，
// 不是「模型里的下标」。排序一变，同一个锚点 + 同一个目标必须跟着屏幕走。

import 'dart:math' as math;

import 'package:flutter/foundation.dart';

@immutable
class FileSelection {
  const FileSelection({this.names = const <String>{}, this.anchor});

  final Set<String> names;

  /// Shift 连选的起点：最近一次**不带 Shift** 的点击。
  final String? anchor;

  int get count => names.length;
  bool get isEmpty => names.isEmpty;
  bool get isNotEmpty => names.isNotEmpty;

  bool contains(String name) => names.contains(name);

  /// 一次点击。[ctrl] = 切换选中，[shift] = 从锚点连选到 [name]。
  ///
  /// Shift 连选**替换**现有选区（资源管理器行为）：保留旧选区再加一段，
  /// 会让「复制这一段」变成复制两段中间夹着的所有东西。
  FileSelection tap({
    required String name,
    required List<String> order,
    bool ctrl = false,
    bool shift = false,
  }) {
    if (shift) {
      final String? from = anchor;
      if (from != null && from != name) {
        final int start = order.indexOf(from);
        final int end = order.indexOf(name);
        if (start >= 0 && end >= 0) {
          final int low = math.min(start, end);
          final int high = math.max(start, end);
          return FileSelection(
            names: order.sublist(low, high + 1).toSet(),
            anchor: from,
          );
        }
      }
      // 锚点不在当前页（刚换过目录/刷新过）：退回单选，不猜一段不存在的区间。
      return FileSelection(names: <String>{name}, anchor: name);
    }
    if (ctrl) {
      final Set<String> next = <String>{...names};
      if (!next.remove(name)) {
        next.add(name);
      }
      return FileSelection(names: next, anchor: name);
    }
    return FileSelection(names: <String>{name}, anchor: name);
  }

  FileSelection selectAll(List<String> order) => FileSelection(
        names: order.toSet(),
        anchor: order.isEmpty ? null : order.first,
      );

  FileSelection cleared() => const FileSelection();

  /// 刷新后把已经不存在的名字剔掉：目录变了还留着旧选区，按「删除」会删到
  /// 一个用户看不见的条目（名字还在、行已经不在了）。
  FileSelection retained(Iterable<String> visible) {
    final Set<String> keep = names.where(visible.toSet().contains).toSet();
    if (keep.length == names.length) {
      return this;
    }
    return FileSelection(
      names: keep,
      anchor: keep.contains(anchor) ? anchor : null,
    );
  }
}
