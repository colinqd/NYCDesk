// 外部可执行文件的路径解析：候选列表 + 「第一个真实存在且可执行的」。
//
// 为什么单独一层：被控宿主（nycdesk_host.exe）、远程解锁 ctl（nycdesk_unlock_ctl.exe）
// 与信令自检客户端（nycdesk_client.exe）走的是同一条三层纪律——环境变量覆盖 → 与本 App
// 同目录 → 上一级/子目录/系统目录。三处各写一遍「遍历候选、返回第一个能用的」就是同一段
// 逻辑抄三份，改一处漏一处的表现是「一个程序找得到、另一个找不到」，而两边报错文案还不一样。
//
// 平台口径必须由**参数**决定，而不是由跑测试的这台机器决定：Windows 带 `.exe`、PATH 之外
// 还有 Program Files；Linux 没有扩展名，二进制在 `/usr/local/bin`、`/usr/bin`、
// `/opt/nycdesk/bin`。判据写成纯函数后，两个平台的候选表在任一平台上都能单测。
import 'dart:io';

/// POSIX 上可执行程序的固定安装目录：发行版包、手工 `make install`、便携布局各占一条。
/// 三条共用一张表，宿主 / ctl / 客户端不再各写一份（写歪一条就是「装好了却找不到」）。
const List<String> kPosixExecutableDirectories = <String>[
  '/usr/local/bin',
  '/usr/bin',
  '/opt/nycdesk/bin',
];

/// 路径分隔符按**目标平台**取。用 `Platform.pathSeparator` 会让 Windows 机器永远拼出
/// `\`，于是 Linux 的候选表在 Windows 上测不了、只能跳过——缺口就是这么被藏起来的。
String pathSeparatorFor(bool isWindows) => isWindows ? r'\' : '/';

/// 同一个程序在两个平台上的文件名：Windows 带 `.exe`，其余平台不带扩展名。
String executableNameFor(String baseName, {required bool isWindows}) =>
    isWindows ? '$baseName.exe' : baseName;

/// 纯字符串的父目录。不用 `Directory.parent`：它按**宿主**平台解析路径，在 Windows 上
/// 给 `/opt/app` 求父目录会得到 `\opt`，Linux 候选表就再也拼不对了。
String parentDirectoryOf(String path, String separator) {
  final int index = path.lastIndexOf(separator);
  if (index <= 0) {
    return path;
  }
  return path.substring(0, index);
}

/// 在候选路径里挑第一个真实存在（且可执行）的；都不行返回 null。
///
/// [exists] / [isExecutable] 只为测试注入：生产路径用文件系统。Windows 不看可执行位
/// （NTFS 没有这个概念），POSIX 必须看——一个同名但没 `+x` 的文件交给 `Process.start`
/// 只会得到 EACCES，那比「找不到」更难解释。
String? resolveFirstExisting(
  List<String> candidates, {
  bool? isWindows,
  bool Function(String path)? exists,
  bool Function(String path)? isExecutable,
}) {
  final bool windows = isWindows ?? Platform.isWindows;
  final bool Function(String) present =
      exists ?? (String path) => File(path).existsSync();
  final bool Function(String) runnable = isExecutable ??
      (windows ? (String _) => true : _hasExecutableBit);
  for (final String candidate in candidates) {
    if (present(candidate) && runnable(candidate)) {
      return candidate;
    }
  }
  return null;
}

/// 0o111 的任意一位（属主/组/其他人可执行）。Dart 没有 chmod，只有读。
bool _hasExecutableBit(String path) {
  try {
    return File(path).statSync().mode & 0x49 != 0;
  } on Object {
    return false;
  }
}

/// 三层候选目录的共同部分：环境变量覆盖 → 同目录（可选子目录）→ 平台目录。
///
/// Windows 的第三层是上一级目录（portable 包里 GUI 在 `desktop/`、CLI 在包根）；
/// Linux 的第三层是固定的系统目录表——那里才是包管理器装出来的二进制。
List<String> executableCandidates({
  required String appDirectory,
  Map<String, String>? environment,
  required String envVariable,
  required String executable,
  String? subdirectory,
  bool? isWindows,
}) {
  final bool windows = isWindows ?? Platform.isWindows;
  final String separator = pathSeparatorFor(windows);
  final List<String> candidates = <String>[];
  final String? override = (environment ?? const <String, String>{})[envVariable];
  if (override != null && override.trim().isNotEmpty) {
    candidates.add(override.trim());
  }
  candidates.add('$appDirectory$separator$executable');
  if (subdirectory != null) {
    candidates.add('$appDirectory$separator$subdirectory$separator$executable');
  }
  if (windows) {
    final String parent = parentDirectoryOf(appDirectory, separator);
    candidates.add('$parent$separator$executable');
    if (subdirectory != null) {
      candidates.add('$parent$separator$subdirectory$separator$executable');
    }
  } else {
    for (final String directory in kPosixExecutableDirectories) {
      candidates.add('$directory$separator$executable');
    }
  }
  return candidates;
}
