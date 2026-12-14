// 文件管理器里的一行。
//
// 目录与文件共用同一个类型，但**必须**能分开：界面上「目录在前」「目录的大小显示 —」
// 「双击进目录」三条事实全部由 [FileItem.isDirectory] 这一个来源决定。多一个
// `kind` 字段就会有两份真相，迟早出现「图标是文件夹、双击却当文件处理」。

import 'package:flutter/foundation.dart';

import '../transfer/file_transfer.dart' show formatBytes;

@immutable
class FileItem {
  const FileItem({
    required this.name,
    required this.isDirectory,
    this.sizeBytes = 0,
    this.modified,
  });

  /// 只存基名，不存路径。路径由「当前目录 + 名字」表达：把绝对路径塞进每一行，
  /// 改名或移动之后列表里就会留一串永远指向老位置的行。
  final String name;
  final bool isDirectory;
  final int sizeBytes;
  final DateTime? modified;

  /// 目录没有「大小」这个事实。画成 `0 B` 会让人以为它是一个空文件。
  String get sizeLabel => isDirectory ? '—' : formatBytes(sizeBytes);

  String get typeLabel => isDirectory ? '文件夹' : fileTypeLabel(name);

  String get modifiedLabel => formatFileTime(modified);
}

/// 类型列的文案：有扩展名就给大写扩展名，没有就写「文件」。
///
/// 刻意不查「真实 MIME」：这里只用来让用户一眼分出 .txt / .png / .exe，
/// 把类型判成「文本文档」这类语义标签反而会让同一行出现两种分类标准。
String fileTypeLabel(String name) {
  final int dot = name.lastIndexOf('.');
  if (dot <= 0 || dot == name.length - 1) {
    return '文件';
  }
  return '${name.substring(dot + 1).toUpperCase()} 文件';
}

/// 修改时间列。null = 这一侧没有给出时间（协议里的 FileEntry 就没有时间字段），
/// 显示 `—` 而不是编一个当前时间。
String formatFileTime(DateTime? time) {
  if (time == null) {
    return '—';
  }
  final DateTime local = time.toLocal();
  String two(int value) => value.toString().padLeft(2, '0');
  return '${local.year}-${two(local.month)}-${two(local.day)} '
      '${two(local.hour)}:${two(local.minute)}';
}
