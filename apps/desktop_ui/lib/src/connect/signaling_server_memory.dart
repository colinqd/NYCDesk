library;

import 'dart:convert';

/// 「上次用的信令服务器」：只记一个地址，供连接页下次预填。
///
/// 为什么不复用服务器簿：那是**被控端**的簿（每台一个 TOFU 身份）。把信令地址写进去，
/// 2026-12-05 现场已经撞过一次——桌面端照着簿里的"服务器"直拨信令端口，TLS 通了、
/// 会话协议永远没回应，界面上只剩"握手超时"（NYCD-151）。地址的对象不同就不能共用一份表。
///
/// 读永不抛：坏文件 = 没有记录（本次按端点配置的默认地址预填），文件坏了不该把人挡在
/// 连接页外面——连接页正是他要修它的地方。
class SignalingServerMemory {
  const SignalingServerMemory({this.address});

  /// `host:port`；null = 没有记录。
  final String? address;

  static const int kSchema = 1;

  String encode() => const JsonEncoder.withIndent('  ')
      .convert(<String, Object?>{'schema': kSchema, if (address != null) 'server': address});

  /// 解析；坏内容按"没有记录"处理（不抛）。
  static SignalingServerMemory decode(String text) {
    try {
      final Object? raw = jsonDecode(text);
      if (raw is! Map<String, Object?>) {
        return const SignalingServerMemory();
      }
      if (raw['schema'] != kSchema) {
        return const SignalingServerMemory();
      }
      final Object? server = raw['server'];
      if (server is! String || server.isEmpty) {
        return const SignalingServerMemory();
      }
      return SignalingServerMemory(address: server);
    } on FormatException {
      return const SignalingServerMemory();
    }
  }
}
