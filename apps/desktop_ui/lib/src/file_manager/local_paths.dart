// 本机路径的拼装与切分（纯字符串，不碰磁盘）。
//
// 为什么不引 `path` 包：桌面壳的依赖表只装真正需要的东西（pubspec 里没有 path），
// 而这里要的只是「按平台分隔符接一段」这一个动作。单独成文件是为了让
// LocalFileSource（列表）与 LocalFileSideOps（动作）用**同一套**规则 ——
// 两边各拼一次，总有一边在 `C:\` 这种以分隔符结尾的根上多出一个 `\`。

import 'dart:io' show Platform;

String localSeparator({bool? windows}) =>
    (windows ?? Platform.isWindows) ? r'\' : '/';

/// [directory] 后面接一段名字。目录已经以分隔符结尾时不再补一个（根目录 `C:\`）。
String localJoin(String directory, String name, {bool? windows}) {
  final String separator = localSeparator(windows: windows);
  if (directory.isEmpty) {
    return name;
  }
  if (directory.endsWith('/') || directory.endsWith(r'\')) {
    return '$directory$name';
  }
  return '$directory$separator$name';
}

/// 上一级。已经在根上时返回自己 —— 界面据此把「上一级」按钮变灰，
/// 而不是让用户点出一个空路径。
String localParent(String path, {bool? windows}) {
  final String separator = localSeparator(windows: windows);
  String trimmed = path;
  while (trimmed.length > 1 && (trimmed.endsWith('/') || trimmed.endsWith(r'\'))) {
    trimmed = trimmed.substring(0, trimmed.length - 1);
  }
  if (trimmed.length <= 1) {
    return trimmed;
  }
  // Windows 盘根 `C:\`（去掉尾部分隔符后是 `C:`）：再往上没有东西。
  if (trimmed.length == 2 && trimmed.codeUnitAt(1) == 0x3A) {
    return '$trimmed$separator';
  }
  final int slash = trimmed.lastIndexOf('/');
  final int backslash = trimmed.lastIndexOf(r'\');
  final int cut = slash > backslash ? slash : backslash;
  if (cut < 0) {
    return trimmed;
  }
  if (cut == 0) {
    return trimmed.substring(0, 1);
  }
  if (cut == 2 && trimmed.codeUnitAt(1) == 0x3A) {
    return trimmed.substring(0, 3);
  }
  return trimmed.substring(0, cut);
}

/// 路径末段（面包屑与「当前目录名」用）。根路径返回它自己。
String localBaseName(String path) {
  String trimmed = path;
  while (trimmed.length > 1 && (trimmed.endsWith('/') || trimmed.endsWith(r'\'))) {
    trimmed = trimmed.substring(0, trimmed.length - 1);
  }
  final int slash = trimmed.lastIndexOf('/');
  final int backslash = trimmed.lastIndexOf(r'\');
  final int cut = slash > backslash ? slash : backslash;
  if (cut < 0) {
    return trimmed;
  }
  return trimmed.substring(cut + 1);
}
