// 外部可执行文件的路径解析：候选列表 + 「第一个真实存在的」。
//
// 为什么单独一层：被控宿主（nycdesk_host.exe）与远程解锁 ctl（nycdesk_unlock_ctl.exe）
// 走的是同一条三层纪律——环境变量覆盖 → 与本 App 同目录 → 上一级/子目录。
// 两处各写一遍「遍历候选、返回第一个存在的」就是同一段逻辑抄两份，改一处漏一处的
// 表现是「一个程序找得到、另一个找不到」，而两边报错文案还不一样。
import 'dart:io';

/// 在候选路径里挑第一个真实存在的；都不存在返回 null。
///
/// [exists] 只为测试注入：生产路径一律用 `File.existsSync`。
String? resolveFirstExisting(
  List<String> candidates, {
  bool Function(String path)? exists,
}) {
  final bool Function(String) present = exists ?? (String path) => File(path).existsSync();
  for (final String candidate in candidates) {
    if (present(candidate)) {
      return candidate;
    }
  }
  return null;
}

/// 三层候选目录的共同部分：环境变量覆盖 → 同目录 → 上一级目录（可选子目录）。
///
/// 三个调用方（被控宿主、解锁 ctl）只差「环境变量名」「可执行文件名」「要不要多看
/// 一个子目录」，所以把固定的三步写在一处，差异用参数表达——这样"找得到"的规则
/// 只有一个版本，不会出现一个程序找得到、另一个找不到。
List<String> executableCandidates({
  required String appDirectory,
  Map<String, String>? environment,
  required String envVariable,
  required String executable,
  String? subdirectory,
}) {
  final String separator = Platform.pathSeparator;
  final List<String> candidates = <String>[];
  final String? override = (environment ?? const <String, String>{})[envVariable];
  if (override != null && override.trim().isNotEmpty) {
    candidates.add(override.trim());
  }
  final Directory app = Directory(appDirectory);
  candidates.add('${app.path}$separator$executable');
  if (subdirectory != null) {
    candidates.add('${app.path}$separator$subdirectory$separator$executable');
  }
  candidates.add('${app.parent.path}$separator$executable');
  if (subdirectory != null) {
    candidates.add('${app.parent.path}$separator$subdirectory$separator$executable');
  }
  return candidates;
}
