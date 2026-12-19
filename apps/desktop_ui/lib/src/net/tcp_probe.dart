library;

import 'dart:io';

/// 一次 TCP 握手：连上就立刻断开。
///
/// 为什么不看 netstat / 进程名：那两样在 Windows 上要再 shell 一次，
/// 而"这个地址能不能连"最便宜、最直接的答案是**对面接不接**。连不上（拒绝 / 超时）
/// 一律当"够不到"，不区分原因：界面要说的只是"现在连不上"。
///
/// 两个调用方（宿主冲突盘点、连接记录的在世探测）用的是同一次实现：
/// 各写一份的话，"超时多久算死"会分叉成两个数。
Future<bool> tcpReachable(
  String host,
  int port, {
  Duration timeout = const Duration(milliseconds: 400),
  Future<Socket> Function(String host, int port, {Duration? timeout})? connect,
}) async {
  if (port <= 0 || port > 65535 || host.isEmpty) {
    return false;
  }
  final Future<Socket> Function(String, int, {Duration? timeout}) dial = connect ??
      (String host, int port, {Duration? timeout}) =>
          Socket.connect(host, port, timeout: timeout);
  try {
    final Socket socket = await dial(host, port, timeout: timeout);
    socket.destroy();
    return true;
  } on Object {
    return false;
  }
}
