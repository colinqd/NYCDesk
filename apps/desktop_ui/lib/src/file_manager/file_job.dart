// 一次批量动作的可见状态：N/M 完成、当前那一个叫什么、取消了没有、结果是几张。
//
// 为什么批量进度必须带**当前文件名**：120 个文件的复制在弱链路上要跑几分钟，
// 只给一根进度条时用户没法判断「是不是卡在某一个大文件上」。文件名是唯一能
// 回答这个问题的信息，而它的成本只是每次推进换一个字符串。

import 'package:flutter/foundation.dart';

import 'file_ops.dart';

@immutable
class JobProgress {
  const JobProgress({
    required this.kind,
    required this.total,
    this.completed = 0,
    this.currentName = '',
    this.currentDone = 0,
    this.currentTotal = 0,
    this.summary,
  });

  final FileOpKind kind;
  final int total;

  /// 已经处理完的个数（成功 + 跳过 + 失败），不含正在处理的那一个。
  final int completed;

  final String currentName;

  /// 当前这一项已传字节（删除/建目录没有字节，恒 0）。
  final int currentDone;
  final int currentTotal;

  final JobSummary? summary;

  bool get running => summary == null;

  /// 0..1；不知道总大小时返回 null（进度条走不确定态），**不编一个比例**。
  double? get fraction {
    if (currentTotal <= 0) {
      return null;
    }
    return (currentDone / currentTotal).clamp(0.0, 1.0);
  }

  /// 「3/120 完成 · 正在复制 a.txt」
  String get label {
    if (running) {
      final String prefix = '$completed/$total 完成';
      if (currentName.isEmpty) {
        return '$prefix · 正在${fileOpLabel(kind)}';
      }
      return '$prefix · 正在${fileOpLabel(kind)} $currentName';
    }
    return summary!.label;
  }

  JobProgress copyWith({
    int? completed,
    String? currentName,
    int? currentDone,
    int? currentTotal,
    JobSummary? summary,
  }) =>
      JobProgress(
        kind: kind,
        total: total,
        completed: completed ?? this.completed,
        currentName: currentName ?? this.currentName,
        currentDone: currentDone ?? this.currentDone,
        currentTotal: currentTotal ?? this.currentTotal,
        summary: summary ?? this.summary,
      );
}

/// 一次批量动作的结局。
@immutable
class JobSummary {
  const JobSummary({
    required this.kind,
    required this.total,
    required this.succeeded,
    this.skipped = 0,
    this.failures = const <FileOpFailure>[],
    this.cancelled = false,
  });

  final FileOpKind kind;
  final int total;
  final int succeeded;
  final int skipped;
  final List<FileOpFailure> failures;
  final bool cancelled;

  bool get hasFailures => failures.isNotEmpty;

  /// 「完成 117/120 · 跳过 2 · 失败 1」；取消时说清停在哪。
  ///
  /// 失败数与原因必须同时可得：只报「有 1 个失败」而不说为什么，用户只能重试。
  String get label {
    final StringBuffer buffer = StringBuffer();
    if (cancelled) {
      buffer.write('已取消（完成 $succeeded/$total）');
    } else {
      buffer.write('完成 $succeeded/$total');
    }
    if (skipped > 0) {
      buffer.write(' · 跳过 $skipped');
    }
    if (failures.isNotEmpty) {
      buffer.write(' · 失败 ${failures.length}');
    }
    return buffer.toString();
  }
}
