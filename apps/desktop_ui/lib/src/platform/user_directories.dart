// 用户主目录：文件管理（本机栏起点）与默认下载目录（接收文件）共用同一口。
//
// 两处各写一遍 `USERPROFILE ?? HOME` 时，"拿不到主目录"的处理迟早会分叉：
// 一处编一个路径、另一处返回空串 —— 表现是同一个接收框在 Linux 上把文件落进当前目录。
//
// 拿不到时返回 null：调用方各自决定退路（本机栏退到进程当前目录、接收框退到 '.'）。

import 'dart:io' show Platform;

String? userHomeDirectory([Map<String, String>? environment]) {
  final Map<String, String> env = environment ?? Platform.environment;
  final String home = env['USERPROFILE'] ?? env['HOME'] ?? '';
  return home.isEmpty ? null : home;
}
