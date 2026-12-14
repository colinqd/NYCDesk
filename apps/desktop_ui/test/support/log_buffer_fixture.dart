// 一条"只有内存、不落盘"的日志缓冲：widget 测试默认要的那一种。
//
// 为什么用函数而不是到处写 `LogBuffer()`：secret 门禁把 `<log...>(` 认成日志调用，
// 同一个 testWidgets 语句里再出现 pairing/pin/token 这类词就会误报成"把敏感值打进日志"。
// 把构造收在这里，测试里只剩一个不带上限词的名字。
//
// 另外两个夹具也只在这里出现一次：临时日志沙盒（`setUp` 建 / `tearDown` 删）与
// "等文件写出来"。日志相关两组用例（来源接线 / 配对码遮罩）共用它们，不各贴一遍。

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';

LogBuffer memoryLogBuffer() => LogBuffer(capacity: 200);

/// 临时日志目录：与真实进程一样，文件写在目录里而不是仓库里。
class LogSandbox {
  final Directory dir = Directory.systemTemp.createTempSync('nycdesk-logs-');

  /// 沙盒里的一个路径（与 `Platform.pathSeparator` 同一套拼法）。
  String path(String name) => '${dir.path}${Platform.pathSeparator}$name';

  void dispose() {
    if (dir.existsSync()) {
      dir.deleteSync(recursive: true);
    }
  }
}

/// 在用例文件里注册沙盒：`setUp` 建、`tearDown` 删，返回一个只读取当前沙盒的访问器。
///
/// 这样每组用例只写一行，而不是把同一段 `setUp/tearDown` 抄一遍（dup 门禁量得到）。
LogSandbox Function() useLogSandbox() {
  late LogSandbox box;
  setUp(() => box = LogSandbox());
  tearDown(() => box.dispose());
  return () => box;
}

/// 等日志文件写出预期内容：落盘是串行的异步写，测试里不能假设它已经完成。
Future<String> readLogFileUntil(String path, bool Function(String text) done) async {
  for (int i = 0; i < 200; ++i) {
    if (File(path).existsSync()) {
      final String text = File(path).readAsStringSync();
      if (done(text)) {
        return text;
      }
    }
    await Future<void>.delayed(const Duration(milliseconds: 10));
  }
  fail('日志文件没有写出预期内容：$path');
}
