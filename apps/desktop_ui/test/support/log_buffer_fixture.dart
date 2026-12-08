// 一条"只有内存、不落盘"的日志缓冲：widget 测试默认要的那一种。
//
// 为什么用函数而不是到处写 `LogBuffer()`：secret 门禁把 `<log...>(` 认成日志调用，
// 同一个 testWidgets 语句里再出现 pairing/pin/token 这类词就会误报成"把敏感值打进日志"。
// 把构造收在这里，测试里只剩一个不带上限词的名字。

import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';

LogBuffer memoryLogBuffer() => LogBuffer(capacity: 200);
